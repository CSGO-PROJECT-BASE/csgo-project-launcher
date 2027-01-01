// The queue and lobby service itself: start, stop, the timer, settings, shared
// look-ups. Features are in src/matchmaking_service.

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <deque>
#include <ostream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "csgo_project/duel_gate.hpp"
#include "csgo_project/match_start_rules.hpp"
#include "csgo_project/party_invites.hpp"
#include "csgo_project/party_rank_rules.hpp"
#include "csgo_project/team_split.hpp"
#include "csgo_project/stats_types.hpp"

namespace cs {

// Authoritative 5v5 matchmaking backend: FIFO search queue, lobby formation
// and map-veto sync. Starting sides are decided by the knife round on the
// game server (no side pick). Hosted inside whichever launcher instance
// owns the embedded LocalCoordinator (a player's own machine for local play,
// or the community VPS host that already serves the inventory service).
//
// Clients never mutate veto state locally — they POST intents and render the
// state the server sends back. Wire protocol matches the rest of the hosted
// services: plain-text "key=value" lines (see handle_request / build_state).
//
// REST surface (wired into LocalCoordinator as POST /v1/mm/{action}):
//   search  body: steamId=, name=            -> state response (enqueues)
//   cancel  body: steamId=                   -> state response (dequeues, or
//                                               leaves the lobby at any phase)
//   ban     body: steamId=, map=<display>    -> state response (captain only,
//                                               on their team's turn)
//   accept  body: steamId=                   -> state response (ready check:
//                                               "I am at my launcher". The veto
//                                               only starts once EVERY player
//                                               on the roster has accepted)
//   decline body: steamId=                   -> state response (ready check:
//                                               ends the prompt; the accepters
//                                               go back in the queue and
//                                               everyone else is dropped)

//   state   body: steamId=                   -> state response (reconnect /
//                                               poll path; never mutates)
//
// Additionally the coordinator serves GET /v1/mm/match_config?lobbyId=<id>
// (handler action "match_config", body "lobbyId=<id>"): a plain-text Valve
// KeyValues match config for the game server's CS:GO Project SourceMod
// plugin (roster whitelist + decider map), generated live from the lobby.
// 404/error unless the lobby exists and is phase "complete".
// The plugin pushes GET /v1/mm/server_ready?lobbyId=<id>&map=<map> as soon as
// it is set up on the decider map, unlocking CONNECT instantly; the RCON
// status poll only remains as a fallback for plugins without SteamWorks.
// State response ("key=value" lines):
//   ok=1|0            error=<message when ok=0>
//   phase=idle|searching|ready_check|veto|changing_map|complete|failed
//     ("ready_check": a full roster was found and every player is being asked
//     to accept; "changing_map": veto done, waiting for the game server to
//     confirm it switched to the decider map; "complete": confirmed, CONNECT
//     unlocks -- so a lobby with no serverIp is "failed", never "complete";
//     "failed": no server took the match, serverMessage says why)
//   queued=, needed=                          (phase=searching)
//   readyEndsAt=<epoch seconds>, readyAccepted=, readyTotal=,
//   readyYou=0|1                              (phase=ready_check)
//   lobbyId=, myTeam=0|1, maps=A|B|C, banOrder=3,0,7,
//   turnTeam=<absolute team on the clock>, turnEndsAt=<epoch seconds>,
//   serverIp=<game server for CONNECT; never empty on phase=complete>,
//   serverMessage=<why the veto ended as it did; empty until it does>,
//   teamNName=, teamNCaptain=, teamNPlayers=id:name|id:name  (N = 0,1)
//
// Every state transition additionally broadcasts a WebSocket nudge event
// "mm.state" with payload {"lobbyId":..,"phase":..} — clients re-fetch the
// authoritative state over REST when they see it (single parser, and the
// REST fetch doubles as the reconnect path).

// The three ways a player can bail on a match, each carrying its own ban and
// warning wording but sharing the one escalating penalty ladder.
enum class OffenseKind {
    NotAccept = 0,  // declined the ready check or let it time out
    LeaveVeto = 1,  // left the lobby during the map ban (veto) phase
    NotJoin = 2,    // never connected to the game server (connect window)
    // 16 Dec 2026: left a live match and did not come back -- the game
    // server's 5 minute reconnect clock ran out, or they were still gone when
    // the match ended (plugin player_abandoned). Starts at a 30 minute ban.
    LeaveMatch = 3,
};

class MatchmakingService {
public:
    using Broadcast = std::function<void(const std::string& eventName, const std::string& payloadJson)>;
    using Logger = std::function<void(const std::string& line)>;

    MatchmakingService();
    ~MatchmakingService();

    MatchmakingService(const MatchmakingService&) = delete;
    MatchmakingService& operator=(const MatchmakingService&) = delete;

    // Reads optional csgo_project_matchmaking.cfg from configDirectory:
    //   needed=10        players per lobby (clamped to an even 2..10; small
    //                    values make local multi-window testing practical)
    //   turn_seconds=30  per-ban timer
    //   ready_seconds=20 how long the accept-match prompt stays up before the
    //                    lobby is torn down (clamped 5..60). The default
    //                    matches the length of assets/accept timer
    //                    countdown.mp3, which the launcher plays under it.
    //   server=          game server pool entry, repeatable (one line per
    //                    server): "server=<connect ip:port>[,<rcon ip:port>]".
    //                    Each new lobby is allocated an empty/idle server from
    //                    the pool (probed via RCON "status" when a password is
    //                    set); clients' CONNECT button targets the allocated
    //                    server, and the match-config push goes to it too.
    //   server_ip=       legacy single-server key (folded into the pool;
    //                    rcon_address= optionally overrides its RCON endpoint)
    //   rcon_password=   shared RCON password for the pool. Required for the
    //                    idle probe and the csgop_loadmatch_url match-config
    //                    push (whitelists the roster + switches the map)
    //   presence_poll_seconds= how often every game server is asked "status"
    //                    + sm_cs_scoreboard over RCON (default 30, 5..40). Each
    //                    sweep is a new RCON connection and ~20 console lines on
    //                    the game server's own thread. It stays well under the
    //                    60 s a sweep counts as fresh (kPresenceFreshSeconds).
    //   public_base_url= this coordinator's base URL as reachable FROM THE
    //                    GAME SERVERS (e.g. http://203.0.113.20:3100); embedded
    //                    in the csgop_loadmatch_url push. Defaults to the
    //                    coordinator's own URL (0.0.0.0 -> 127.0.0.1), which
    //                    only works for a same-machine game server.
    void configure(const std::filesystem::path& configDirectory);

    // Fallback for public_base_url: the coordinator's own listen URL (set by
    // the launcher right after the coordinator starts).
    void set_default_public_base_url(const std::string& url);

    void set_broadcast(Broadcast broadcast);
    void set_logger(Logger logger);
    // A player's recent form as a string of W/L/D, newest first, at most
    // `limit` letters -- the Elo service answers it. Optional; without one the
    // veto page shows the other team as five blank dots.
    using FormLookup = std::function<std::string(const std::string& playerId, int limit)>;
    void set_form_lookup(FormLookup lookup);

    using StatsSink = std::function<void(const StatsMinute& minute, const std::vector<StatsSearchEnd>& searches)>;
    void set_stats_sink(StatsSink sink);
    // A player's rank tier name ("Star", "A1" ... "E3"), or "" for a player
    // still in placements -- the Elo service answers it. Optional; without one
    // the match config carries no ranks and the game server tags nobody.
    // `mode` is "competitive" or "wingman": a Wingman lobby tags names with
    // the Wingman tier, since Wingman has its own rating.
    using RankLookup = std::function<std::string(const std::string& playerId, const std::string& mode)>;
    void set_rank_lookup(RankLookup lookup);
    // 6 Dec 2026: told who queued together when a lobby forms (lobby id, then
    // each party player's id with their party id). Called from a worker,
    // never with the matchmaking lock held. Optional.
    using PartyRecorder =
        std::function<void(const std::string& lobbyId, const std::vector<std::pair<std::string, std::string>>& parties)>;
    void set_party_recorder(PartyRecorder recorder);
    // 20 Dec 2026: told about every normal 5v5 lobby the moment it forms:
    // both sides, each player's id with the party they queued in ("" =
    // alone). The new League is counted from it (league_record.hpp).
    // Called WITH the matchmaking lock held, so it may only make a note and
    // must never read the database, write a file or call back in here.
    using RosterRecorder = std::function<void(
        const std::string& lobbyId, long long formedAt,
        const std::array<std::vector<std::pair<std::string, std::string>>, 2>& sides)>;
    void set_roster_recorder(RosterRecorder recorder);
    // 24 Dec 2026: told when such a lobby ends WITHOUT being played
    // ("cancelled": somebody did not accept or left before it started;
    // "no_server"), so the league does not wait for a result that never comes.
    // Same rules as above: called with the lock held, a note only.
    using LobbyEndRecorder = std::function<void(const std::string& lobbyId, const std::string& outcome)>;
    void set_lobby_end_recorder(LobbyEndRecorder recorder);
    // 9 Dec 2026: told about every launcher team chat message during the map
    // veto (lobby id, sender's id, sender's name, the cleaned text) so it can
    // be kept for abusive chat reports (report_chat.hpp). Called on a worker
    // thread, never with the matchmaking lock held. Optional.
    using ChatRecorder = std::function<void(const std::string& lobbyId, const std::string& playerId,
                                            const std::string& playerName, const std::string& text)>;
    void set_chat_recorder(ChatRecorder recorder);
    // A player's name as the host's own database has it: their chosen
    // CS:GO Project name, or their Steam name while they have none ("" when
    // unknown). Asked once per player when a search starts, and it replaces
    // the name their launcher sent, so the game server always forces the
    // current name - the one the Discord bot also uses - and never an old one
    // a launcher or a party was still holding (8 Oct 2026). Optional.
    using NameLookup = std::function<std::string(const std::string& playerId)>;
    void set_name_lookup(NameLookup lookup);
    // 23 Dec 2026: is this player banned from matchmaking right now, and the
    // words to show them. Asked for every seat when a lobby forms and again
    // before the map ban, never with the matchmaking lock held.
    using BanLookup = std::function<bool(const std::string& playerId, std::string& message)>;
    void set_ban_lookup(BanLookup lookup);
    // 19 Dec 2026: the host just saved a new name for this player (it has
    // passed every name check by then). The party, queue, lobby and match they
    // are in each hold a copy of the name; this brings those up to date and
    // tells the game server they are playing on. Returns at once and does the
    // work on a worker without taking this service's lock on the calling
    // thread, so it is safe to call from inside the inventory service.
    void player_renamed(const std::string& playerId, const std::string& name);
    // A player's skill rating, used only to split a formed match into two
    // fair teams. Asked once per player when they start a search. Optional:
    // without one, teams are dealt in queue order as before.
    // `mode` as above: a Wingman search is balanced on the Wingman rating.
    using RatingLookup = std::function<int(const std::string& playerId, const std::string& mode)>;
    void set_rating_lookup(RatingLookup lookup);
    // How many matches a player has ever played (5 Dec 2026: over their whole
    // history, not this season's placements), for the newcomer rule
    // (cfg newcomer_avoid_rating; 0 switches the rule off). Optional.
    using MatchesLookup = std::function<int(const std::string& playerId)>;
    void set_matches_lookup(MatchesLookup lookup);
    // A player's usual role ("awper", "entry", "lurker", "anchor", "support",
    // "allround", or "" when not known), from their analysed maps. Asked once
    // per player when they start a search, like the rating. Used to spread
    // the roles fairly between the two teams when two splits are about as
    // fair as each other, and shown beside each player on the lobby screen.
    // Optional (2 Nov 2026).
    using RoleLookup = std::function<std::string(const std::string& playerId)>;
    void set_role_lookup(RoleLookup lookup);
    // 6 Dec 2026: takes rating off a player who broke up a full lobby (ten
    // players in competitive, four in Wingman): left the map ban, left while
    // the server changed map, or never joined the game. `mode` is "wingman"
    // for the Wingman rating, else the competitive one. `key` is unique to
    // that player and that lobby, so a second call for the same leave changes
    // nothing. Returns
    // false when it could not be saved yet (the database was not there); it
    // is then tried again a few times. Called on its own thread, never with
    // the matchmaking lock held. Optional: without one nobody loses rating.
    // cfg leave_elo_penalty sets the amount (0 = off).
    // 23 Dec 2026: an amount below 0 gives back whatever that key took, once.
    using LeavePenaltyHandler = std::function<bool(const std::string& playerId, int amount, const std::string& key,
                                                   const std::string& mode)>;
    void set_leave_penalty_handler(LeavePenaltyHandler handler);
    // Runs one RCON command on a game server ("ip[:port]"), the same client
    // matchmaking uses. Blocking (about 5 seconds at most); never call it
    // with a lock held. Used by the honour duels (duel_service.cpp).
    static bool rcon(const std::string& address, const std::string& password, const std::string& command,
                     std::string& errorOut);
    // The same, with what the server answered.
    static bool rcon_reply(const std::string& address, const std::string& password, const std::string& command,
                           std::string& replyOut, std::string& errorOut);
    // The busiest four hours of the day in UK time (from the numbers
    // recorder), passed on to every launcher for its news panel. -1 = unknown.
    void set_busy_window(int fromHour, int toHour);
    // Where the game servers' upload script puts finished demos (cfg
    // demo_base_url=, e.g. the public address of a Cloudflare R2 bucket).
    // A demo's link is <this>/<file name>.gz. "" = not set.
    std::string demo_base_url() const;

    // ---- the 5v5 team mode (TeamService) --------------------------------
    //
    // A queue group can carry a team: the host's /v1/mm/search wrapper
    // (host_runtime.cpp) validates the party against the team roster with
    // TeamService and appends teamId= / teamName= / teamTag= / teamPoints=
    // to the search body. Team groups are matched ONLY against team groups
    // (closest season points, window widening with wait), never backfilled,
    // and the lobby they form is a team match. When one forms, this handler
    // tells TeamService which two teams (and rosters) are in which lobby, so
    // the Elo result for that lobby id can be scored as a team match later.
    using TeamLobbyHandler = std::function<void(const std::string& lobbyId, const std::string& teamA,
                                                const std::string& teamB, const std::vector<std::string>& playersA,
                                                const std::vector<std::string>& playersB)>;
    void set_team_lobby_handler(TeamLobbyHandler handler);
    // The Major (10 Nov 2026): a lobby whose id starts "major-" that ended --
    // "cancelled" or "failed" before the match, "ended" once played. Called
    // on a thread of its own, never with the matchmaking lock held.
    using MajorLobbyEndedHandler =
        std::function<void(const std::string& lobbyId, const std::string& state, const std::string& reason)>;
    void set_major_lobby_ended_handler(MajorLobbyEndedHandler handler);

    // Extra lines for the "cvars" block of every match config, asked for each
    // time a game server fetches one (7 Oct 2026: the end of match drops the
    // memberships give, see member_perks.hpp). Each line is `    "name" "value"`
    // with a line break. Called with no matchmaking lock held.
    using MatchCvarsProvider = std::function<std::string()>;
    void set_match_cvars_provider(MatchCvarsProvider provider);
    /** Honour duels and searching (22 Dec 2026, duel_gate.hpp). Called by the duel service. */
    duel_gate::Answer hold_for_duel(const std::vector<duel_gate::Player>& players, const std::string& asker,
                                    bool agreed, std::string& inMatchOut);
    void sync_duels(const std::vector<duel_gate::Player>& players);
    /** In a ready check, a map vote or a match. */
    bool is_in_match(const std::string& playerId) const;
    struct LiveMatchView {
        bool seatInMatch = false;    // a seat in a lobby whose map vote is done, not failed, not ended
        bool sweepFresh = false;     // the game servers answered within kPresenceFreshSeconds
        bool onMatchServer = false;  // past loading on that lobby's own server, in this sweep and the one before
        long long inGameSeconds = 0; // since the host first saw them in the game for this match
        bool scoreKnown = false;     // that server's own scoreboard answered
        int scoreCt = 0;
        int scoreT = 0;
        std::string mode;            // the lobby's: "competitive" or "wingman"
        std::string lobbyId;
        std::string server;
        std::string map;
    };
    LiveMatchView live_match_view(const std::string& playerId) const;
    bool is_in_duel(const std::string& playerId) const;
    /** The party the player is in (leader first), or just the player. */
    std::vector<std::string> party_member_ids(const std::string& playerId) const;
    // 18 Nov 2026: whether this player got into this match (lobby id) from a
    // search started on the launcher's "come and play" pop-up. True once: the
    // answer is used up, so a best of 3 pays the bonus for one map only.
    bool came_from_idle_nudge(const std::string& playerId, const std::string& matchId);
    /**
     * The League map pool as (display name, engine name) pairs.
     * Team mode reads it for its map radar. (Until 8 Oct 2026 the league
     * shared the normal 5v5 pool, which is why the name is not more exact.)
     */
    std::vector<std::pair<std::string, std::string>> map_pool() const;
    /** The Wingman map pool, the same pairs (24 Dec 2026, the Wednesday 2v2 cup). */
    std::vector<std::pair<std::string, std::string>> wingman_map_pool() const;
    /** How many team groups are searching right now. */
    int teams_searching() const;
    /** The same teams, as (team id, team name), for the Discord bot's feed. */
    std::vector<std::pair<std::string, std::string>> teams_searching_list() const;

    void start();
    void stop();

    // Entry point wired into LocalCoordinator (thread-safe).
    std::string handle_request(const std::string& action, const std::string& body);

    // Whether a match report (the plugin's POST to /v1/elo/event) may come
    // from this address. That endpoint moves skill ratings, writes match
    // history, and match history pays missions -- so it must not accept a
    // report from just anyone who can reach port 3100, which is every player.
    // Trusted: this machine itself (a tunnel or reverse proxy), every game
    // server in the pool (the address part of each server= line), and any
    // address listed in trusted_report_ips= in csgo_project_matchmaking.cfg.
    // With no pool configured at all there is nothing to check against, so
    // everything is accepted (and the host log says so).
    bool trusts_report_source(const std::string& peerAddress) const;

    // require_player_token=1 in csgo_project_matchmaking.cfg: refuse any
    // player request that carries no identity token. Off by default so that
    // launchers from before tokens were sent keep working until they update.
    bool requires_player_token() const { return requirePlayerToken_.load(); }

    // Server-authoritative presence for the given player id (steam id 64 as
    // text). Thread-safe. Returns a presence wire code, or -1 when this
    // service has no opinion:
    //   4  connected to a pool game server right now (15s RCON status probe),
    //      or committed to a live lobby (veto / changing map / connect window)
    //   3  waiting in the search queue
    //   1  lobby complete but a fresh probe of its server proves the player
    //      is NOT connected (they left the server; launcher decides on/offline)
    //  -1  not tracked here — fall back to the launcher heartbeat
    int presence_code_for(const std::string& playerId) const;

    long long launcher_last_seen(const std::string& playerId) const;

    std::string public_overview();

    // -- The Weekly Cup (25 Oct 2026) --------------------------------------
    //
    // A cup match is a lobby the cup service makes with fixed rosters: no
    // queue, no map ban. Everyone gets the usual ready check (a minute to
    // accept); then the server is switched straight to the cup's map (or the
    // first of three, for the final, which the plugin plays as a series).
    // Nobody is put back in the queue when one is called off, and nobody is
    // penalised for missing its ready check (the cup deals with no-shows).
    struct CupMatchSpec {
        std::string lobbyId;                        // starts "cup-"
        std::array<std::string, 2> teamNames;
        std::array<std::vector<std::pair<std::string, std::string>>, 2> players;  // (steam id, name)
        std::vector<std::string> maps;              // display names from map_pool(); 1 or 3
        int readySeconds = 60;
        // 24 Dec 2026: "wingman" for the Wednesday 2v2 cup (two a side, the
        // plugin's Wingman rules); anything else is a 5v5. A 2v2 cup lobby
        // does not count against the evening Wingman server limit.
        std::string mode = "competitive";
    };
    /** Starts one. False (with the reason) when there is no free server or a player is in a live match. */
    bool start_cup_match(const CupMatchSpec& spec, std::string& errorOut);
    struct CupLobbyStatus {
        bool exists = false;           // still a lobby here
        std::string phase;             // its phase while it exists
        bool ended = false;            // it existed and is gone
        std::string endState;          // "cancelled" | "failed" | "ended"
        std::string reason;
        std::vector<std::string> notAccepted;  // a ready check that was not answered by these
        long long endedAt = 0;
    };
    CupLobbyStatus cup_lobby_status(const std::string& lobbyId) const;

    // -- The Major's "is anything really being played?" check (10 Nov 2026) --
    // Every Major lobby this host holds (any phase), and who is on a pool game
    // server right now. serversChecked is false while the server sweep is not
    // fresh or no server answered it: then nothing can be proved either way.
    struct MajorLiveView {
        std::vector<std::string> majorLobbyIds;
        std::vector<std::string> onServers;
        bool serversChecked = false;
        std::vector<std::pair<std::string, std::string>> searchingTeams;  // (team id, Major key or "")
    };
    MajorLiveView major_live_view() const;
    /**
     * A team already searching when its Major match opened (10 Nov 2026,
     * round 2): its queued search is given the Major match's key and paired
     * only with its opponent, with no cancel and search again. True when a
     * search was found and changed. May form the lobby straight away.
     */
    bool retag_major_search(const std::string& teamId, const std::string& opponentTeamId, const std::string& majorKey,
                            int bestOf, int seed);
    /** Free match servers right now, as the queue would judge it. */
    int free_server_seats() const;

    // -- Phone notifications (25 Oct 2026) ----------------------------------
    /** One ready check that is open now: who has not pressed Accept yet. */
    struct ReadyCheckView {
        std::string lobbyId;
        std::string mode;        // "competitive" | "wingman"
        bool league = false;     // a League team match
        bool cup = false;        // a Weekly Cup match
        long long endsAt = 0;    // when the ready check runs out (unix seconds)
        std::vector<std::string> waiting;  // steam ids still to accept
    };
    /** Every lobby in its ready check. PushService asks every two seconds to send "Match found". */
    std::vector<ReadyCheckView> ready_checks() const;

    // -- Community bans reach the game servers (4 Oct 2026) ----------------
    //
    // An admin banned this player in the launcher, so they have to come out
    // of whatever match they are in NOW, not when it ends. This takes them
    // out of the search queue and sends every game server in the pool one
    // RCON command, `csgop_communityban <steam64> "<reason>"`, which the
    // plugin answers by kicking them, telling the lobby, and refusing them if
    // they try to come back (plugin: csgo_project/communityban.sp).
    //
    // A server whose plugin is older than that command is handled too: the
    // player is found in the engine's own `status` and removed with `kickid`.
    // That kicks them but cannot stop a rejoin, which is why the plugin
    // command is the real one.
    //
    // Every server is told, not just the one the last sweep saw the player
    // on: the sweep is up to fifteen seconds old, and a ban should not be.
    // The ban is also remembered here, so a sweep that later finds the player
    // on a server anyway (the kick was lost to a map change, say) sends it
    // again.
    //
    // Both return at once and do the work on a worker thread, and neither
    // takes this service's lock on the calling thread, so they are safe to
    // call from inside the inventory service. No-ops without an RCON password.
    void enforce_community_ban(const std::string& steamId64, const std::string& reason);
    // The ban was lifted: forget it, and tell the game servers to let the
    // player back in.
    void lift_community_ban(const std::string& steamId64);
    // 20 Dec 2026: the two calls above also work without start(). For an admin
    // launcher on the database beside the real host, which must not run
    // matchmaking itself. Ends with stop().
    void allow_community_bans_without_start() { communityBansOnly_.store(true); }

    // -- The moderator's view of the server pool ---------------------------
    //
    // One player on a game server, as the last RCON sweep saw them.
    struct ServerPlayerView {
        std::string steamId;       // steam64 as text; empty for a bot
        std::string name;
        int team = 0;              // 2 = T, 3 = CT, 1 = spectator, 0 = unknown
        int kills = 0;
        int deaths = 0;
        int ping = 0;
        bool statsKnown = false;   // false: nobody counted, not "none scored"
        int suspicion = -1;        // 0-100 from the plugin; -1 = never scored
        std::string suspicionReason;
    };

    // One game server in the pool, as of the last sweep.
    struct ServerView {
        std::string connect;       // ip:port players connect to
        std::string rcon;          // the endpoint that was polled
        std::string label;         // "Server 1" -- the pool's own order
        std::string mode;          // casual servers: "casual" or "deathmatch" (25 Oct 2026)
        std::string hostname;
        std::string map;           // engine name, "de_mirage"
        bool reachable = false;
        std::string error;         // why not, when not
        int humans = 0;
        int bots = 0;
        int maxPlayers = 0;
        bool scoreKnown = false;
        int scoreCt = 0;
        int scoreT = 0;
        bool pluginAnswered = false;  // the scoreboard command answered
        int waitingForHost = -1;      // results and drops still to reach the host, -1 = not known
        int notSent = -1;             // kept on the server to be put in by hand
        std::vector<ServerPlayerView> players;
    };

    // Both of the above are answered over the wire, by the "admin_servers"
    // action in handle_request, rather than through a method on this class:
    // the launcher's admin page talks to the matchmaking HOST, which is not
    // in its process. What that action returns is the CACHE -- the sweep the
    // presence probe already did -- because a fresh one would put a blocking
    // RCON round trip per server inside a request, on the thread the whole
    // community's matchmaking runs on.

private:
    struct Player {
        std::string id;    // steam id 64 as text, or a local test identity
        std::string name;
    };

    // A pending party invitation addressed to one player (party_invites.hpp).
    using PartyInvite = party_invites::Invite;

    // A pre-made group: friends who have grouped up and matchmake together,
    // always landing on the same team. members[0] is the leader.
    struct Party {
        std::string partyId;
        std::string leaderId;
        std::vector<Player> members;
        std::vector<PartyInvite> invites;
        bool searching = false;  // true once the leader has hit FIND MATCH
    };

    // One entry in the search queue: a solo player (partyId empty) or a whole
    // party. The players in a group are always placed on the same team.
    struct QueueGroup {
        std::string partyId;  // empty = solo
        // "competitive" (5v5) or "wingman" (2v2). Groups only ever meet
        // groups of the same mode. A team group (teamId below) is its own
        // queue and keeps "competitive" here.
        std::string mode = "competitive";
        std::vector<Player> players;
        long long queuedAt = 0;
        // Anti-AFK: a group that has been searching for kQueueConfirmInterval
        // is asked to confirm it is still there. confirmAskedAt is when the
        // prompt went out (0 = not asked); lastConfirmedAt restarts the clock.
        long long confirmAskedAt = 0;
        long long lastConfirmedAt = 0;
        // Team mode: set when this group is a whole team queueing as one.
        std::string teamId;          // empty = an ordinary group
        std::string teamName;
        std::string teamTag;
        bool teamLogo = false;       // the team has a logo the launcher can install
        long long teamPoints = 0;    // season points, for the pairing window
        std::string challengeTeamId; // a direct challenge: pair with this team at once
        long long windowStart = 10;  // points window at t=0 ...
        long long windowStep = 10;   // ... widened by this ...
        long long windowInterval = 30;  // ... every this many seconds
        // The Major (10 Nov 2026), written by the host's search wrapper from
        // TeamService: two groups with the same key form a Major lobby.
        std::string majorKey;        // "<season>-<match>"
        int majorBestOf = 0;
        int majorSeed = 0;           // the better (lower) seed is team 0 and bans first
    };

    struct Team {
        std::string name;
        std::string captainId;
        std::vector<Player> players;
    };

    struct GameServer {
        std::string connect;  // ip:port players connect to
        std::string rcon;     // RCON endpoint; empty = same as connect
    };

    struct Lobby {
        std::string lobbyId;
        // "competitive" or "wingman": which rules the game server plays,
        // sent as "mode" in the match config.
        std::string mode = "competitive";
        // "ready_check" | "veto" | "changing_map" | "complete" | "failed"
        std::string phase;
        // Team mode: both set when this lobby is a team match (teams[i] is
        // teamIds[i]); empty for ordinary matchmaking.
        std::array<std::string, 2> teamIds;
        std::array<std::string, 2> teamTags;
        std::array<bool, 2> teamLogos{{false, false}};
        // Ready check. A lobby is born here rather than in the veto: ten
        // players being MATCHED is not ten players being PRESENT, and the
        // difference is a veto that stalls on a captain who walked away.
        // `accepted` holds everyone who has pressed Accept; `readyEndsAt` is
        // when the prompt expires.
        std::unordered_set<std::string> accepted;
        long long readyEndsAt = 0;
        std::vector<std::string> maps;
        std::vector<int> banOrder;    // indices into maps, in ban order
        std::array<Team, 2> teams;    // team 0 always bans first
        long long turnEndsAt = 0;     // epoch seconds; 0 when complete
        long long completedAt = 0;
        // Last time a fresh presence probe saw one of this lobby's players on
        // a game server. The lobby record is what serves the CONNECT button,
        // so a "complete" lobby is kept alive while this keeps moving —
        // collecting it mid-match locked out anyone whose game had crashed.
        // 0 = nobody from the roster has been seen yet.
        long long lastPresenceAt = 0;
        // Roster player ids the presence probe has seen on the game server at
        // any point during the connect window. Used to tell who never joined
        // when the match fails to start (the connect countdown expiring).
        std::unordered_set<std::string> connectedPlayers;
        std::unordered_map<std::string, long long> connectedAt;
        // 18 Nov 2026: roster players already given a "did not join the game"
        // offence for this lobby (they pressed Leave on the CONNECT screen
        // before ever reaching the server), so the game server's
        // match_start_failed does not give them a second one for the same match.
        std::unordered_set<std::string> noShowPenalised;
        // 23 Dec 2026: fully in the game on the server (not still loading),
        // and when that was first seen. Only for the numbers and the "waiting
        // for" line; who is penalised still goes by connectedPlayers.
        std::unordered_map<std::string, long long> inGameAt;
        // Whose launcher says the game crashed or would not start before they
        // got in: "crash" or "launch_failed" (see settle_no_show_locked).
        std::unordered_map<std::string, std::string> gameFailed;
        // Why this lobby is about to end, set just before it does, and what
        // the game server counted. Saved in stats_lobby_end.
        std::string endReason;
        match_start::ServerCount serverCount;
        // Game server allocated from the pool at lobby formation (empty
        // until the async allocation probe finds an idle server).
        std::string serverConnect;
        std::string serverRcon;
        bool serverAllocationPending = false;
        bool configPushPending = false;  // veto ended before allocation finished
        bool mapChangeCheckRunning = false;  // status-poll worker is live
        // 18 Nov 2026: when the lobby moved to "changing_map" (unix seconds).
        // Leaving while the server is still switching map counts as not
        // joining the game -- unless the switch has dragged on long enough
        // that the server, not the player, is the problem.
        long long mapChangeStartedAt = 0;
        // What happened at the end of the veto, in the host's own words --
        // "game server 1.2.3.4:27015 confirmed the map change to de_nuke." or
        // "no empty/idle game server was available." It is set alongside every
        // move into `complete` or `failed` and sent to the client, because the
        // reason a match did not start is a fact only the host has and the
        // player is the one who has to decide what to do about it.
        std::string statusMessage;
        // Each roster player's recent form, newest first, one letter per map
        // ("WLWWL": W won, L lost, D drawn). Read from the Elo history once,
        // when the lobby forms, through the form lookup the host installs;
        // empty for a player with no history or when no lookup is set. It is
        // what the veto page shows for the OTHER team in place of names.
        std::unordered_map<std::string, std::string> formByPlayer;
        // Each roster player's rank tier name at formation ("C1", "Star"; ""
        // while in placements), read once through the rank lookup. Written
        // into the match config as a per-team "ranks" block so the game
        // server plugin can show it next to the player's name.
        std::unordered_map<std::string, std::string> rankByPlayer;
        // Each roster player's usual role at formation (see RoleLookup); ""
        // or missing when not known. Shown on the lobby screen.
        std::unordered_map<std::string, std::string> roleByPlayer;
        // 6 Dec 2026: the party each roster player queued in, for players who
        // queued with others ("" / missing = alone). Saved when the lobby
        // forms (PartyRecorder), so a cheater's ban can take back what the
        // players who queued with them won.
        std::unordered_map<std::string, std::string> partyByPlayer;
        // The Weekly Cup (25 Oct 2026): a lobby with fixed rosters and fixed
        // maps -- maps[] is the whole series in order, played without a ban.
        bool cup = false;
        // The Major (10 Nov 2026): lobby ids "major-<season>-<match>-<time>".
        // A best of 3 bans AND picks: vetoPlan is the step list ('b' a ban,
        // 'p' a pick, in turn from team 0) and banOrder holds every step's map
        // in order, picks included. seriesOrder is the maps to play once the
        // veto is done: the two picks, then the map left over.
        bool major = false;
        std::string vetoPlan;
        std::vector<int> seriesOrder;
        // 16 Dec 2026: players given the ban for leaving this match while it
        // was being played (action "match_left"), with the message the ban
        // wrote. When the match ends their "match ended" notice is this
        // message, and a timed ban starts again from the end of the match, so
        // sitting out the rest of the match does not use the ban up.
        std::unordered_map<std::string, std::string> leaveBanMessage;

        // TEAM CHAT during the veto (and on until the lobby ends). One list
        // per team, and a player only ever reads their OWN team's list: the
        // opposing side's messages never leave this process, the same way
        // their names do not. `seq` counts per team, so the other team typing
        // cannot even move a number this player can see.
        struct TeamChatLine {
            long long seq = 0;
            long long at = 0;          // epoch seconds
            std::string senderId;
            std::string senderName;
            std::string text;
        };
        std::array<std::vector<TeamChatLine>, 2> teamChat;
        std::array<long long, 2> teamChatSeq{{0, 0}};
        // Per sender, the steady-clock milliseconds of their recent messages,
        // for the flood limit in "team_chat".
        std::unordered_map<std::string, std::vector<long long>> teamChatSentMs;
    };

    // One player's standing on the shared "bailed on a match" penalty ladder.
    struct MatchOffense {
        int level = 0;              // ladder position; 0 = clean, 1 = warned
        long long lastOffenseAt = 0;
        long long banUntil = 0;     // epoch seconds a timed ban ends; 0 = none
        bool permanent = false;
        OffenseKind lastKind = OffenseKind::NotAccept;  // reason for the ban shown
    };

    // All the following expect mutex_ to be held.
    std::string build_state_locked(const std::string& playerId) const;
    // The public server list lines (the "servers" action). Lock held.
    std::string public_servers_locked();
    // Attempts to form a lobby by first-fit packing queued groups into two
    // teams of needed_/2 without ever splitting a party. Returns true (and
    // pops the selected groups) when a full lobby was formed. Called in a
    // loop after each enqueue so several lobbies can form back to back.
    bool try_form_lobby_locked();
    bool try_form_team_lobby_locked();
    void seat_lobby_locked(std::shared_ptr<Lobby> lobby, const std::vector<std::size_t>& selectedGroups,
                           const std::array<std::vector<std::size_t>, 2>& binGroups);
    // True when the game-server pool has a seat free for a NEW lobby, judged
    // the same way start_server_allocation_locked will judge it a moment
    // later (MM-1, 2026-09-06). A lobby before "complete" holds its server
    // outright (or an unnamed one while allocation is still probing). A
    // "complete" lobby holds its server only while it plausibly still needs
    // it: inside the connect window, or for as long as the presence sweep
    // has not proved the server EMPTY. A server the last fresh sweep found
    // with 0 humans is free, whatever lobby record still names it -- the
    // record is the CONNECT button, not the seat. Counting every "complete"
    // record as a seat (the previous rule) froze the queue behind matches
    // that had ended without saying so, while the allocator, asked the same
    // question, would have handed the server out. An empty pool
    // (misconfigured host) returns true so the usual "no game servers
    // configured" diagnostic still fires instead of freezing everyone in the
    // queue. mutex_ held.
    bool a_server_seat_is_free_locked() const;
    // What a_server_seat_is_free_locked() reasons from: the connect addresses
    // some lobby still holds, and (out) lobbies needing an unnamed server.
    std::unordered_set<std::string> held_server_addresses_locked(int& unnamedHolds) const;
    // Whether one lobby still needs its game server, by the rule
    // held_server_addresses_locked documents. Shared by that, the Wingman
    // server limit and the "matches running" figure so all three agree.
    bool lobby_holds_server_locked(const Lobby& lobby, long long now, bool probeFresh) const;
    // How many Wingman lobbies hold (or are about to need) a game server.
    int wingman_servers_in_use_locked() const;
    // True when Wingman already uses as many servers as it is allowed.
    bool wingman_full_locked() const;
    // True outside the busy hours (wingman_peak_hours=, UK time).
    bool wingman_off_peak_locked() const;
    // Servers nobody holds, less the lobbies still waiting to be given one.
    int free_server_seats_locked() const;
    // How many pool servers are in use right now, by the same rule.
    int busy_server_count_locked() const;
    // How many players are IN A GAME right now, for the lobby card's
    // population line (MM-1). Seated players only -- a roster is who was
    // matched, the seat map is who is still here -- and, once a "complete"
    // lobby is past its connect window and its own server answered a fresh
    // sweep, only the ones that sweep actually saw on it. mutex_ held.
    int players_in_game_locked() const;
    // Seats still pointing at this lobby. mutex_ held.
    int seats_in_lobby_locked(const std::string& lobbyId) const;

    // --- Party helpers (mutex_ held) ---
    Party* party_for_player_locked(const std::string& playerId);
    std::string build_party_state_locked(const std::string& playerId) const;

    // ---- looking for group ------------------------------------------------
    //
    // "I want teammates now": a player puts themselves on a short list the
    // other launchers show, with their rank and the maps they like, and
    // anyone can invite them to a party in one click. Kept in memory only.
    // An entry goes when its launcher goes quiet, when they start searching
    // or join a match, when their party is full, or after 30 minutes.
    struct LfgEntry {
        std::string name;
        std::string tier;   // rank tier, "" in placements
        std::string maps;   // comma separated, from this host's own pools
        std::string mode;   // "competitive" or "wingman"
        long long postedAt = 0;
        // 2 Nov 2026: Looking to Play in the game shares this list. The
        // rating (for the game's rank badge) and whether the post came from
        // the game's own Looking to Play button.
        int rating = 0;
        bool fromGame = false;
    };
    std::unordered_map<std::string, LfgEntry> lfg_;
    std::string build_lfg_locked(const std::string& playerId);
    // Removes a player from their party, promoting a new leader or disbanding
    // the party when it empties. Also drops any queued group for that party.
    void leave_party_locked(const std::string& playerId);
    // Drops every queued group containing ANY of these players, clearing the
    // searching flag on the parties behind them. A player must appear in the
    // queue at most once: two entries for one player let the first-fit packer
    // deal them onto BOTH teams of the same lobby.
    void dequeue_players_locked(const std::vector<std::string>& playerIds);
    // Records that a player's launcher is alive (called for every request it
    // makes). A launcher that stops checking in is treated as gone.
    void touch_player_locked(const std::string& playerId);
    // Tears a lobby down and puts everyone still present back in the queue,
    // parties intact. Used when someone leaves a match that has not started.
    //
    // During a ready check the drop set is WIDENED to everyone who had not
    // accepted yet: a prompt that dies takes the silent players with it, and
    // only the players who proved they were there are re-queued. That is the
    // whole point of the phase, so it is applied here rather than at each of
    // the three call sites (decline, cancel, launcher gone) that can end one.
    void cancel_lobby_and_requeue_locked(Lobby& lobby, const std::string& leaverId, const std::string& reason);
    // The general form: every id in `dropIds` loses its seat, everyone else on
    // the roster is re-queued.
    //
    // NOBODY WHO IS ON A GAME SERVER IS RE-QUEUED. An automatic requeue can
    // complete a lobby on the spot, and the ready check that follows is a
    // 20-second prompt in a launcher window the player is not looking at --
    // they are in the game. Silence there is a NotAccept offence, so the
    // courtesy of a priority requeue was earning people bans. A player the
    // last presence sweep saw on a server is dropped to idle with the reason
    // instead, and given a priority place (priorityUntilByPlayer_) for their
    // next Find Match. `requeueSurvivors` false does that for the WHOLE
    // roster: a failed match start is reported by a server the players are
    // still on, about to be kicked from, and the sweep may not have seen
    // every one of them yet.
    void cancel_lobby_and_requeue_locked(Lobby& lobby, const std::unordered_set<std::string>& dropIds,
                                         const std::string& reason, bool requeueSurvivors = true);
    // Everyone accepted: the ready check becomes the veto. Allocates nothing
    // that formation did not already allocate; it starts the ban clock.
    void begin_veto_locked(Lobby& lobby);
    // Every player on the lobby roster, both teams.
    static int roster_size(const Lobby& lobby);
    // True while losing a player should cancel the match rather than play on:
    // the ready check and the veto, i.e. everything before the roster is
    // handed to a game server. A "complete" lobby is a live match and is never
    // abandonable - only the server's own match_start_failed ends one.
    static bool lobby_is_abandonable(const Lobby& lobby);
    // 6 Dec 2026: a lobby whose break-up costs the leaver rating: a normal
    // competitive match with all ten players, or a Wingman match with all
    // four (not a smaller stuck-queue match, not League, the Weekly
    // Cup or the Major).
    bool lobby_charges_leave_rating(const Lobby& lobby) const;
    // How much rating `playerId` would lose by leaving `lobby` right now: the
    // cfg amount during the map ban, while the server changes map, or on the
    // CONNECT screen before they reach the server; 0 at any other time.
    int leave_rating_cost_locked(const Lobby& lobby, const std::string& playerId) const;
    // Takes `amount` rating off the player on a worker thread (see
    // LeavePenaltyHandler) and adds a line saying so to the message their
    // launcher shows. Call AFTER record_match_offense_locked, which replaces
    // that message.
    // `mode` is the lobby's mode: a Wingman lobby costs Wingman rating.
    void charge_leave_rating_locked(const std::string& lobbyId, const std::string& playerId, int amount,
                                    const std::string& mode);
    // 6 Dec 2026: after a game server says a match failed to start, the
    // players who DID join are put back in the queue by themselves -- but only
    // once a server check that started after they were kicked shows them on
    // no game server, their launcher is answering, and (for a party) the
    // whole party is ready. See tick_pending_requeues_locked.
    struct PendingRequeue {
        std::string lobbyId;
        std::string mode;
        std::string serverRcon;  // the server the failed match was on
        Player player;
        long long cancelledAt = 0;
    };
    std::unordered_map<std::string, PendingRequeue> pendingRequeues_;
    // Honour duels (matchmaking_service_duels.cpp).
    struct DuelHold {
        std::string name;
        std::string duelId;
        bool live = false;
        long long confirmedAt = 0;  // when the duel service last said so
        int minutesLeft = 0;
        bool open = false;  // only a challenge they sent (duel_gate::Player)
    };
    struct DuelStopped {
        long long at = 0;
        std::string name;  // who in the party started a duel
    };
    std::unordered_map<std::string, DuelHold> duelHolds_;
    std::unordered_map<std::string, DuelStopped> duelStopped_;
    const DuelHold* duel_hold_locked(const std::string& playerId) const;
    bool dueling_locked(const std::string& playerId) const;
    bool in_match_locked(const std::string& playerId) const;
    int searching_with_locked(const std::string& playerId) const;
    void stop_search_for_duel_locked(const std::string& playerId, const std::string& name);
    std::string duel_refusal_locked(const std::string& playerId) const;
    void append_duel_state_locked(std::ostream& out, const std::string& playerId) const;
    void append_duel_lobby_locked(std::ostream& out, const Lobby& lobby, int team, const std::string& playerId) const;
    void tick_pending_requeues_locked(long long now);
    long long lastPendingRequeueProbeAt_ = 0;
    // Drops one player out of a live lobby without touching the rest of it:
    // their seat is freed and they are told why, the other nine play on and
    // nobody is requeued.
    void release_seat_locked(Lobby& lobby, const std::string& playerId, const std::string& reason);
    // Queue confirmations + dropping players whose launcher went away.
    void tick_queue_health_locked(long long now);
    // 7 Oct 2026: party upkeep, every few seconds from the timer. Members
    // whose launcher has been gone a while leave their party, and invitations
    // nobody answered run out. mutex_ held.
    void tick_party_health_locked(long long now);
    long long lastPartySweepAt_ = 0;
    // 7 Oct 2026: recent form and rank for a new lobby's players, read from
    // the database on a worker with the lock NOT held, then written into the
    // lobby (it used to be read under the lock, at formation).
    // `first`, when given, runs on the same worker before the reads: it is the
    // team service being told a team lobby formed (a database write and a
    // broadcast, which also used to happen under the lock).
    void start_lobby_lookups_locked(const Lobby& lobby, std::function<void()> first = nullptr);
    // 7 Oct 2026: who a "search" from this player would queue (their party,
    // or just them), read under the lock so the ratings can then be looked up
    // without it. Empty when they are already in the queue.
    std::vector<std::string> search_lookup_ids(const std::string& playerId) const;
    void apply_ban_locked(Lobby& lobby, int mapIndex, bool byTimeout);
    // Marks the lobby "complete" (unlocks the clients' CONNECT button) and
    // broadcasts the transition. Idempotent.
    void finalize_match_locked(Lobby& lobby, const std::string& reason);
    void fail_match_locked(Lobby& lobby, const std::string& reason);
    // Releases a lobby whose match is over: the record is erased and everyone
    // who was in it is told why, so their launcher leaves the veto page with a
    // sentence instead of blinking to an empty matchmaking tab.
    //
    // Not cancel_lobby_and_requeue_locked: nobody is put back in the queue.
    // A finished match is finished, and re-queueing ten people who are still
    // looking at a scoreboard would drop them into a fresh ready check.
    void end_match_locked(Lobby& lobby, const std::string& reason, bool completed);
    void record_arrivals_locked(const Lobby& lobby, const std::string& outcome);
    std::vector<StatsMatchArrival> pendingArrivals_;
    // ---- matches that never start (23 Dec 2026, matchmaking_service_match_start.cpp) ----
    std::vector<StatsLobbyEnd> pendingLobbyEnds_;
    void note_lobby_end_locked(const Lobby& lobby, const std::string& outcome);
    // 1 on its server and in the game, 0 not, -1 cannot tell right now.
    int there_now_locked(const Lobby& lobby, const std::string& playerId) const;
    void track_in_game_locked(long long now);
    std::unordered_map<std::string, std::vector<match_start::LetOff>> crashLetOffs_;
    int crashLetOffCount_ = 1;  // crash_let_offs: how many crashes before getting in are let off...
    int crashLetOffDays_ = 7;   // ...in any this many days (crash_let_off_days)
    bool note_game_failed_locked(const std::string& playerId, const std::string& lobbyId, const std::string& kind);
    // The last no-show each player was penalised for, so that a crash their
    // launcher could only report later still counts (kLateReportSeconds).
    struct NoShow {
        long long at = 0;
        std::string lobbyId;
        std::string mode;
        int ratingCost = 0;
        bool hadOffense = false;
        MatchOffense before;
    };
    std::unordered_map<std::string, NoShow> lastNoShow_;
    bool let_off_afterwards_locked(const std::string& playerId, const std::string& lobbyId, const std::string& kind);
    void change_leave_rating_locked(const std::string& lobbyId, const std::string& playerId, int amount,
                                    const std::string& ratingMode);
    bool crash_would_be_let_off_locked(const Lobby& lobby, const std::string& playerId) const;
    // Somebody never got into their match: let off, or the ban and the rating
    // loss as always. Call once per player and match, after the lobby is gone.
    void settle_no_show_locked(const std::string& lobbyId, const std::string& mode, const std::string& playerId,
                               const std::string& playerName, const std::string& gameFailed, int ratingCost);
    void load_crash_let_offs_locked();
    void save_crash_let_offs_locked();
    BanLookup banLookup_;  // callbackMutex_
    void remove_banned_player_locked(const std::string& playerId, const std::string& message);
    void check_lobby_bans_locked(const Lobby& lobby);
    std::unordered_map<std::string, long long> launchProblemAt_;
    void note_launch_problem_locked(const std::string& playerId,
                                    const std::unordered_map<std::string, std::string>& values);
    std::string party_launch_refusal_locked(const std::string& playerId);
    Lobby* lobby_for_player_locked(const std::string& playerId);
    std::vector<int> available_maps_locked(const Lobby& lobby) const;

    // Shared "bailed on a match" penalty ladder, tracked per player id. Not
    // accepting a ready check, leaving during the map ban phase, and never
    // joining the game are each one offence. The first is a warning, then
    // escalating bans (5m, 10m, 30m, 3h, 12h, 1d, 1w, 1mo) and finally a
    // permanent ban -- all three offence kinds share the one ladder but carry
    // their own ban/warning wording. record_ escalates the offender one step
    // and writes the message into lobbyEndedByPlayer_ so the launcher shows it;
    // is_match_banned_locked reports a live ban for blocking a new search; the
    // ladder decays over time per decayed_offense_level_locked. Persisted to
    // csgo_project_match_bans.tsv so bans survive a restart.
    void record_match_offense_locked(const std::string& playerId, const std::string& playerName,
                                     OffenseKind kind);
    bool is_match_banned_locked(const std::string& playerId, std::string& outMessage) const;
    // 18 Nov 2026: whether walking away from this lobby now counts as not
    // joining the game: during the map change (unless it has taken over
    // kMapChangeNoBlameSeconds), or on the CONNECT screen inside the connect
    // window without ever having reached the server.
    bool leaving_is_no_show_locked(const Lobby& lobby, const std::string& playerId) const;
    int decayed_offense_level_locked(const MatchOffense& offense, long long now) const;
    void load_match_bans_locked();
    void save_match_bans_locked() const;
    // 17 Dec 2026: the leave bans already given (leaveBansGiven_), kept in
    // csgo_project_leave_bans_given.tsv beside the host so a restart
    // neither bans the same leave twice nor stops an unban from working.
    void load_leave_bans_locked();
    void save_leave_bans_locked() const;
    // The map pools the admin Map Pool page saves (8 Oct 2026), kept in
    // csgo_project_map_pools.cfg beside the host so they survive a restart.
    void load_map_pools_locked();
    void save_map_pools_locked() const;
    std::string map_pools_reply_locked() const;
    // The admin Balancing page (27 Oct 2026): party size and the party rank
    // limits, kept in csgo_project_balancing.cfg beside the host. Lines
    // saved there win over max_party_size= and party_rank_limits= in the
    // matchmaking cfg.
    void load_balancing_locked();
    void save_balancing_locked() const;
    std::string balancing_reply_locked() const;

    static int ban_slots(const Lobby& lobby)
    {
        return lobby.vetoPlan.empty() ? static_cast<int>(lobby.maps.size()) - 1
                                      : static_cast<int>(lobby.vetoPlan.size());
    }
    static bool bans_complete(const Lobby& lobby) { return static_cast<int>(lobby.banOrder.size()) >= ban_slots(lobby); }
    static int turn_team(const Lobby& lobby) { return static_cast<int>(lobby.banOrder.size()) % 2; }
    static int decider_index(const Lobby& lobby);

    void log(const std::string& line) const;
    void emit_state_nudge(const std::string& lobbyId, const std::string& phase);
    // Broadcasts a "party.state" nudge so connected clients re-fetch their
    // party roster/invites promptly (invite delivery, member join/leave).
    void emit_party_nudge();
    // Allocates an empty/idle game server from the pool to the lobby on a
    // detached worker: candidates are servers not assigned to another live
    // lobby; with an RCON password each candidate is probed via "status" and
    // only picked when it has zero human players (protects servers whose
    // lobby record was already garbage-collected mid-match). Broadcasts a
    // state nudge once assigned; retried at completion if it failed.
    void start_server_allocation_locked(Lobby& lobby);
    // RCON `csgop_loadmatch_url "<match config URL>"` to the lobby's
    // allocated game server when the veto completes: the CS:GO Project
    // SourceMod plugin fetches the config, whitelists the roster, kicks
    // everyone else and changes to the decider map (detached thread; never
    // blocks requests). The lobby stays in "changing_map" until the worker
    // confirms via RCON `status` that the server runs the decider map, and
    // only then flips it to "complete" (which unlocks CONNECT client-side).
    // Paths that can never verify (no RCON password / no reachable config
    // URL) finalize immediately so players are not locked out forever.
    void push_map_to_game_server_locked(Lobby& lobby);
    // Detached-worker body: polls RCON `status` until the server reports
    // mapName (or a timeout elapses), then finalizes the lobby.
    void verify_map_change(const std::string& lobbyId, const std::string& address,
                           const std::string& password, const std::string& mapName);
    // Renders the lobby as a Valve KeyValues match config for the plugin.
    // team1/team2 = lobby teams 0/1 (Team A / Team B); with skip_knife 0 the
    // knife round on the game server decides the starting sides.
    std::string build_match_config_locked(const Lobby& lobby, const std::string& extraCvars = std::string()) const;
    // Every ~15s: RCON `status` every pool server on a detached worker and
    // record which steam ids are connected — the live "in game" signal behind
    // friend presence. No-op without an RCON password.
    void start_presence_probe_locked();
    void timer_loop();

    mutable std::mutex mutex_;
    // Nudges raised while mutex_ is held. They are sent after the lock is
    // let go (StateLock), so a slow /events subscriber cannot hold up
    // matchmaking, and launchers a nudge wakes do not queue on the lock.
    std::vector<std::pair<std::string, std::string>> pendingNudges_;
    // Holds mutex_; on the way out lets it go, then sends pendingNudges_.
    struct StateLock {
        MatchmakingService& owner;
        // 7 Oct 2026: log lines written while this lock is held. They go to
        // the log file after the lock is let go (see log() in the .cpp), so
        // a slow disk no longer holds up every player's matchmaking.
        std::vector<std::string> logLines;
        explicit StateLock(MatchmakingService& service);
        ~StateLock();
        StateLock(const StateLock&) = delete;
        StateLock& operator=(const StateLock&) = delete;
    };
    std::vector<QueueGroup> queue_;
    // Last time each player's launcher made any request. Closing the launcher
    // stops the 1 Hz state poll, so a stale entry means "gone" - they leave the
    // queue and give up their lobby seat instead of holding both forever.
    std::unordered_map<std::string, long long> lastSeenAt_;
    std::unordered_map<std::string, std::shared_ptr<Lobby>> lobbiesById_;
    std::unordered_map<std::string, std::string> lobbyIdByPlayer_;
    /**
     * Why the last lobby a player was in ended, and when.
     *
     * A cancelled lobby is ERASED -- lobbiesById_ and lobbyIdByPlayer_ both
     * lose it -- so the next state poll finds nothing and answers "idle". That
     * is correct and it is also the entire problem: from the launcher's side a
     * veto screen full of maps simply became an empty one, with no way to tell
     * a match that was called off from a poll that arrived a moment early.
     *
     * So the reason outlives the lobby, here, for a minute. Time-boxed rather
     * than cleared on delivery because delivery is a 1 Hz poll that may be
     * answered more than once and by more than one window; an entry that
     * expires on its own is idempotent, and one that is consumed by the first
     * reader is a race.
     */
    struct LobbyEnded {
        long long at = 0;
        std::string reason;
        // Did the match happen? A match that was played and a match that was
        // called off both leave a player with no lobby and a sentence, and the
        // launcher needs to tell them apart: one is news and the other is an
        // apology, and drawing the end of a normal match as a warning teaches
        // people to ignore the warning.
        bool completed = false;
        // For the launcher to say in the player's language (23 Dec 2026):
        // "crash_let_off", "launch_let_off" or "" (the reason is all there is).
        std::string code;
    };
    std::unordered_map<std::string, LobbyEnded> lobbyEndedByPlayer_;
    // Players owed a place at the FRONT of the queue on their next search,
    // and until when. Written where an automatic requeue was withheld because
    // the player was in a game (see cancel_lobby_and_requeue_locked); consumed
    // by "search". Not persisted: it is worth minutes, not restarts.
    std::unordered_map<std::string, long long> priorityUntilByPlayer_;
    // Shared "bailed on a match" penalty ladder, per player id, persisted to
    // csgo_project_match_bans.tsv under stateDirectory_.
    std::unordered_map<std::string, MatchOffense> matchOffenses_;
    // 16 Dec 2026, bans for leaving a live match ("match_left"). Per
    // "<lobbyId>#<playerId>": the player's standing before the ban, so a
    // moderator's unban on the game server can put it back exactly, and so
    // the same leave never bans twice. Saved since 17 Dec 2026 (a host
    // restart used to forget it), kept for 24 hours.
    struct LeaveBanGiven {
        bool hadBefore = false;
        MatchOffense before;
        long long at = 0;
        bool undone = false;
    };
    std::unordered_map<std::string, LeaveBanGiven> leaveBansGiven_;
    // Whether a lobby that has already ended gave leave bans (normal 5v5 and
    // Wingman do; League, the Weekly Cup and the Major do not), for
    // a game server's report that arrives just after the match ended.
    std::unordered_map<std::string, std::pair<bool, long long>> endedLobbyLeaveBans_;
    static bool lobby_gives_leave_ban(const Lobby& lobby);
    // 18 Nov 2026: when each game server (by connect address) last had a match
    // end on it, so the next match goes to a different free server and this
    // one gets a few minutes to finish up (the recording, the demo upload, the
    // match analysis). Not saved: it is worth minutes, not restarts.
    std::unordered_map<std::string, long long> serverLastFreedAt_;
    // 18 Nov 2026, the "come and play" bonus: when each player last started a
    // search (any search), when they last started one from the pop-up (only
    // counted after 25 quiet minutes, so a launcher that says "pop-up" on
    // every search gets nothing), and the lobby such a search got them into.
    std::unordered_map<std::string, long long> lastSearchAt_;
    std::unordered_map<std::string, long long> nudgeSearchAt_;
    std::unordered_map<std::string, std::string> nudgeLobbyByPlayer_;
    // How long a server rests after a match before it is picked again, when
    // another free server is there to take the match instead. Seconds;
    // server_rest_seconds= in csgo_project_matchmaking.cfg (0 turns it off).
    int serverRestSeconds_ = 300;
    std::filesystem::path stateDirectory_;  // where match bans are read/written
    // Pre-made parties, keyed by id, plus a member -> party id index.
    std::unordered_map<std::string, std::shared_ptr<Party>> partiesById_;
    std::unordered_map<std::string, std::string> partyIdByPlayer_;
    // Last presence-probe sweep: steam64 ids seen in RCON `status` across the
    // pool, which RCON addresses answered, and when the sweep finished.
    std::unordered_set<std::string> connectedSteamIds_;
    std::unordered_set<std::string> inGameSteamIds_;  // of those, past the loading screen
    std::unordered_set<std::string> inGamePreviousSweep_;  // the same, one sweep earlier (23 Dec 2026)
    std::unordered_set<std::string> presencePolledAddresses_;
    // Bans issued since this host started: steam64 -> the reason to show.
    // Read by the sweep, which re-sends the removal for anybody on this list
    // it still finds on a server. mutex_ held.
    std::unordered_map<std::string, std::string> communityBans_;
    void start_community_ban_worker(const std::string& steamId64, const std::string& reason);
    // RCON addresses the same sweep found with 0 humans -- the allocator's
    // own emptiness test, recorded here so formation can apply it (MM-1).
    std::unordered_set<std::string> presenceEmptyAddresses_;
    long long presencePollAt_ = 0;
    // 6 Dec 2026: when the sweep behind connectedSteamIds_ STARTED. A sweep
    // that started before a player was kicked can still list them, so the
    // automatic search again only trusts a sweep that started after.
    long long presenceSnapshotStartedAt_ = 0;
    bool presenceProbeRunning_ = false;
    int presencePollCounter_ = 0;
    int presencePollTicks_ = 60;  // timer ticks (500 ms) between sweeps: 30 s
    /**
     * The same sweep, kept whole, for the admin Servers page.
     *
     * Seeded from the pool at configure() so the page can name the servers
     * before any sweep has finished, with reachable=false until one does.
     */
    std::vector<ServerView> serverViews_;
    // 22 Oct 2026: casual servers, from repeatable cfg lines
    // "casual_server=<ip:port>[,<rcon>][|<label>]". Open to anyone from the
    // launcher's server list; never handed a match, never part of the pool.
    // The presence sweep reads their `status` for the list only: who is on a
    // casual server is NOT "in a game" for matchmaking (connectedSteamIds_).
    struct CasualServer {
        std::string connect;
        std::string rcon;
        std::string label;
        std::string mode;  // "casual" or "deathmatch" (25 Oct 2026)
        // 11 Dec 2026: this server's own RCON password, when the line gives
        // one (the honour duel server has its own). Empty = rcon_password.
        std::string rconPassword;
    };
    std::vector<CasualServer> casualServers_;
    std::vector<ServerView> casualViews_;
    /**
     * 9 Dec 2026: the deathmatch server lent out as a match server.
     *
     * When every match server is busy and enough players are searching to
     * fill a 5v5 (or two teams are waiting), the deathmatch casual server is
     * taken off the launcher's server list and put in the match pool for one
     * match. The plugin (csgop_dm_lend) switches it to
     * competitive when the match loads; once the match is over and the server
     * is empty it is sent back to deathmatch and listed again. cfg dm_lend=0
     * turns this off. Only a server running deathmatch right now is lent, so
     * never on the Thursday fun modes day.
     */
    struct LentDeathmatch {
        bool active = false;
        CasualServer server;      // its casual_server= line, to put back
        std::size_t slot = 0;     // where it sat in the casual list
        ServerView lastView;      // its last casual sweep
        long long lentAt = 0;
        bool used = false;        // a lobby has been given it
    };
    LentDeathmatch lentDm_;
    bool dmLendEnabled_ = true;
    long long dmLendBlockedUntil_ = 0;  // set for an hour when its plugin is too old to be lent
    std::unordered_map<std::string, long long> dmSendBackAt_;  // when each was last sent back to deathmatch
    bool lend_deathmatch_server_locked();
    void review_lent_deathmatch_locked();
    void return_deathmatch_server_locked(const std::string& why);
    void send_back_to_deathmatch_locked(const std::string& connect, const std::string& rcon, const std::string& why);
    long long lastNoServerFormLogAt_ = 0;  // throttles the "pool full, staying in queue" log

    int needed_ = 10;
    // The largest party the ORDINARY queue accepts (cfg key max_party_size,
    // default 3). A full team of five only ever queues through the team
    // queue, where the party has to be exactly needed_/2 -- so a 4- or
    // 5-stack asking for a normal match is refused with the reason.
    int maxPartySize_ = 3;
    // How each cup lobby ended, kept for a day so the cup service can read it
    // after the lobby itself is gone (25 Oct 2026).
    std::unordered_map<std::string, CupLobbyStatus> cupOutcomes_;
    void note_cup_outcome_locked(const Lobby& lobby, const std::string& state, const std::string& reason);
    // Party rank limits at FIND MATCH (25 Oct 2026). cfg party_rank_limits=0 turns them off.
    bool partyRankLimits_ = true;
    // The four rank groups' limits (party_rank_rules.hpp), set on the admin
    // Balancing page. Defaults are the 25 Oct 2026 table.
    party_rank::Settings partyRankSettings_;
    long long balancingSavedAt_ = 0;
    std::string balancingSavedBy_;
    int turnSeconds_ = 30;
    // Matches the length of assets/accept timer countdown.mp3 (20.2s), which
    // the launcher plays for exactly as long as this prompt is up.
    int readySeconds_ = 20;
    std::vector<GameServer> servers_;    // game server pool (order = priority)
    std::string rconPassword_;           // shared; empty = no probe/config push
    std::vector<std::string> trustedReportIps_;  // cfg trusted_report_ips= (comma separated)
    std::string demoBaseUrl_;                    // cfg demo_base_url= (see demo_base_url())
    std::atomic<bool> requirePlayerToken_{false};  // cfg require_player_token=1
    std::atomic<int> busyFromHour_{-1};  // see set_busy_window
    std::atomic<int> busyToHour_{-1};
    std::string publicBaseUrl_;          // cfg override for the config URL host
    std::string fallbackPublicBaseUrl_;  // coordinator's own URL (same-box only)
    std::vector<std::string> mapPool_ = {"Mirage", "Dust 2", "Ancient", "Anubis", "Inferno",
                                         "Overpass", "Nuke", "Cache", "Vertigo"};
    // League (the 5v5 team mode) has its own pool from 8 Oct 2026.
    // It starts as the same maps as the normal 5v5 pool.
    std::vector<std::string> leagueMapPool_ = {"Mirage", "Dust 2", "Ancient", "Anubis", "Inferno",
                                               "Overpass", "Nuke", "Cache", "Vertigo"};
    // Who last saved a pool on the Map Pool page, and when (epoch seconds).
    long long mapPoolsSavedAt_ = 0;
    std::string mapPoolsSavedBy_;
    // Wingman's own maps (cfg key wingman_maps=, comma separated). Every one
    // must be installed on the game servers; the plugin loads it by the
    // engine name (Shortdust -> de_shortdust, Cobblestone -> de_cbble).
    // Cobblestone and Shortnuke added 8 Oct 2026; both are in the game's own
    // Wingman list (csgo/gamemodes.txt). Full Nuke is not: it has two sites.
    std::vector<std::string> wingmanMapPool_ = {"Shortdust", "Lake", "Inferno", "Overpass", "Vertigo",
                                                "Cobblestone", "Shortnuke"};
    // cfg wingman_enabled=0 turns the mode off without a launcher update:
    // a Wingman search is then refused with a plain sentence.
    bool wingmanEnabled_ = true;
    // How many game servers Wingman may use at the same time
    // (wingman_max_servers=, default 1; 0 means no limit). Keeps a busy
    // Wingman evening from taking the servers the 5v5 queue needs.
    int wingmanMaxServers_ = 1;
    // Outside the busy hours Wingman may spread onto more servers, as long as
    // one server is always left free for a 5v5.
    //   wingman_offpeak_max_servers=  most servers Wingman may use off peak.
    //                                 0 (default) = every server but one;
    //                                 1 = the same as the busy hours.
    //   wingman_peak_hours=17-23      the busy hours, UK time, start hour to
    //                                 end hour (the end hour is not included;
    //                                 22-2 runs past midnight). "none" means
    //                                 there are no busy hours.
    int wingmanOffPeakMaxServers_ = 0;
    int wingmanPeakFromHour_ = 17;  // -1 = no busy hours
    int wingmanPeakToHour_ = 23;
    long long lastWingmanFullLogAt_ = 0;  // throttles the "Wingman server in use" log

    Broadcast broadcast_;
    Logger logger_;
    FormLookup formLookup_;
    PartyRecorder partyRecorder_;
    RosterRecorder rosterRecorder_;
    LobbyEndRecorder lobbyEndRecorder_;  // callbackMutex_
    ChatRecorder chatRecorder_;

    struct SearchTrack {
        long long startedAt = 0;
        std::string mode;
        int partySize = 1;
    };
    StatsSink statsSink_;
    std::unordered_map<std::string, SearchTrack> searchTrack_;   // player -> search in progress
    std::unordered_map<std::string, std::string> searchEndHint_; // player -> why their search is about to end
    std::unordered_map<std::string, std::string> countryByPlayer_;  // player -> "GB", from the launcher
    struct ActivityNote {
        std::string state;
        std::string screen;
        std::string installId;
        long long at = 0;
        int pingMs = -1;
        int lossPercent = -1;
        // Seconds since the player last touched the keyboard or mouse, as
        // their launcher said with this note; -1 from a launcher that does
        // not say (19 Nov 2026).
        long long idleSeconds = -1;
    };
    std::unordered_map<std::string, ActivityNote> activityByPlayer_;
    std::vector<StatsSearchEnd> pendingSearchEnds_;
    long long lastStatsMinute_ = 0;
    // Recent searches that ended in a match: when, which mode, how long. The
    // Play screen's "typical wait" is the middle value of the last hour.
    struct RecentWait {
        long long endedAt = 0;
        std::string mode;
        int seconds = 0;
    };
    std::deque<RecentWait> recentWaits_;
    int typical_wait_seconds_locked(const std::string& mode, long long now) const;
    // The Play screen's population figures, refreshed once a second by the
    // timer so a state request (every launcher, every second) only reads them.
    struct Population {
        int online = 0;
        int matchesRunning = 0;
        int typicalWait = -1;
        int typicalWaitWingman = -1;
        // 7 Oct 2026: the rest of what every state answer starts with, also
        // worked out by the timer (twice a second) instead of once for every
        // launcher's every poll. Each of these walks the whole queue or
        // every lobby.
        int playersSearching = 0;
        int playersInGame = 0;
        int teamsSearching = 0;
        int wingmanSearching = 0;
        bool wingmanFull = false;
        int serversBusy = 0;
        bool serversFull = false;
        std::string pingTargets;
    };
    Population population_;
    long long lastSeenPrunedAt_ = 0;
    void refresh_population_locked(long long now);
    void track_searches_locked(long long now);
    void emit_stats_minute_locked(long long now);
    static std::string lobby_mode(const Lobby& lobby);
    RankLookup rankLookup_;
    NameLookup nameLookup_;
    // Renames waiting for the timer, newest name per player, so two changes
    // close together can never be put in place in the wrong order.
    std::mutex renameMutex_;
    std::unordered_map<std::string, std::string> pendingRenames_;
    void apply_renames_locked();
    // Names their game server has still to be told, by player. Also under
    // renameMutex_, which is taken inside the state lock and never the other
    // way round.
    struct ServerName {
        std::string lobbyId;
        std::string sentName;  // what that server was last told
        std::chrono::steady_clock::time_point nextAt{};
        std::chrono::steady_clock::time_point giveUpAt{};  // set by the first try that failed
        bool waiting = false;
    };
    // The most often one player can cause a command on a live match server.
    static constexpr std::chrono::seconds kServerNameGap{20};
    // A server that is still loading the match, or cannot be reached.
    static constexpr std::chrono::seconds kServerNameRetry{5};
    static constexpr std::chrono::seconds kServerNameTries{120};
    // Names go out one at a time, so one switched off server must not hold up
    // the others' names for long.
    static constexpr int kServerNameConnectMs = 4000;
    std::unordered_map<std::string, ServerName> serverNames_;
    bool serverNameWorker_ = false;
    void queue_server_name(const std::string& playerId, const std::string& lobbyId);
    Lobby* seated_lobby_locked(const std::string& playerId, const std::string& lobbyId);
    void tick_server_names_locked();
    void send_server_names();
    static void name_teams_after_captains(Lobby& lobby);
    RatingLookup ratingLookup_;
    LeavePenaltyHandler leavePenaltyHandler_;
    // 6 Dec 2026: rating lost for breaking up a full lobby (competitive or
    // Wingman). cfg leave_elo_penalty; 0 = off.
    int leaveEloPenalty_ = 25;
    std::unordered_map<std::string, int> ratingByPlayer_;  // filled at search time
    MatchesLookup matchesLookup_;
    std::unordered_map<std::string, int> matchesByPlayer_;  // filled at search time
    RoleLookup roleLookup_;
    std::unordered_map<std::string, std::string> roleByPlayer_;                              // Every role read lately, for the party card (2 Nov 2026): id -> (when
    // it was read, role). Its own lock, taken on its own or inside the state
    // lock, never the other way round, so a party poll never waits on the
    // database with the state lock held.
    mutable std::mutex roleMutex_;
    std::unordered_map<std::string, std::pair<long long, std::string>> knownRoles_;
    // Reads the roles of these players that were not read in the last hour.
    // Called WITHOUT the state lock.
    void refresh_known_roles(const std::vector<std::string>& ids);
    std::string known_role(const std::string& id) const;
    // Newcomers are kept away from players rated this high or more (A and up
    // by default; 2800, A1 and Star, until 5 Dec 2026) while those players'
    // searches are under five minutes old. cfg newcomer_avoid_rating; 0 = the
    // whole rule off.
    int newcomerAvoidRating_ = 2400;
    // 5 Dec 2026: and from players rated this high or more (B and up) while
    // their searches are under two minutes old. cfg newcomer_strong_rating; 0 = off.
    int newcomerStrongRating_ = 1800;
    TeamLobbyHandler teamLobbyHandler_;
    MajorLobbyEndedHandler majorLobbyEndedHandler_;
    MatchCvarsProvider matchCvarsProvider_;
    std::unordered_map<std::string, std::string> lastOpponentByTeam_;  // anti back-to-back pairing
    mutable std::mutex callbackMutex_;

    std::thread timerThread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> communityBansOnly_{false};
    bool may_send_community_bans() const { return running_.load() || communityBansOnly_.load(); }

    // H3(3): the RCON probe, server-allocation, map-change and saving workers
    // are DETACHED, and every one of them calls back into this object (log(),
    // broadcast_, the state maps). stop() waits for all of them. Counted rather
    // than joined because they are started from inside the state lock and
    // joining there would deadlock. Shared with the workers, so the last one
    // out never touches a service that is already gone.
    struct WorkerCount {
        std::mutex mutex;
        std::condition_variable idle;
        int running = 0;
        std::atomic<bool> stopping{false};  // cuts short every wait on a game server
    };
    std::shared_ptr<WorkerCount> workers_ = std::make_shared<WorkerCount>();
    // The ONLY way to start a background thread in here (not the timer).
    void spawn_worker(const char* name, std::function<void()> body);
    std::mt19937 rng_{std::random_device{}()};
    int lobbyCounter_ = 0;
    int partyCounter_ = 0;
};

// The game's own name for a map the matchmaking lists by its display name
// ("Mirage" -> "de_mirage"), as the host tells the game server (11 Oct 2026:
// for the name of the match recording the launcher starts with the join).
std::string engine_map_for(const std::string& displayName);

}  // namespace cs
