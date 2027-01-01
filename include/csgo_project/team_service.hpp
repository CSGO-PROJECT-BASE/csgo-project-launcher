#pragma once
// ---------------------------------------------------------------------------
// TeamService: the host side of the 5v5 team mode.
//
// One HTTP surface -- POST /v1/team/{action} with a JSON body, JSON back --
// served by LocalCoordinator through the handler installed in
// host_runtime.cpp, exactly like the inventory service and Elo. The launcher
// reaches it through TeamClient (team_client.hpp), which on the host machine
// calls handle() directly and everywhere else POSTs.
//
// THE RELEASE GATE lives here and nowhere else (docs/TEAM_MODE.md):
//
//   * every action passes through authorise(), which checks the shared api
//     token, the caller's per-player identity token, and then the gate:
//     team_mode_enabled, or team_mode_admin_preview with an admin_whitelist
//     row. A caller the gate refuses gets HTTP 404 with the coordinator's
//     generic not-found body, so the route is indistinguishable from one
//     that does not exist.
//   * the only actions that bypass the gate are the ones that OPERATE it
//     (admin_config, admin_config_set, admin_wipe) and `features`, which is
//     how a launcher learns whether to draw anything -- both still require
//     identity, and the admin ones require admin_whitelist.can_spawn_items.
//   * the maintenance tick (season rollover, invite/LFT expiry) does nothing
//     while both gate keys are off.
//
// Request body: {"token": <api token>, "steam": "<steam64>", "ptoken": "<identity>",
//                "p": { ...action parameters... }}
// Response body: {"ok": true, ...} or {"ok": false, "error": "<sentence>"}.
//
// Steam ids and every other 64-bit id cross as STRINGS: json::Value keeps
// numbers as doubles and a steam64 does not survive that.
// ---------------------------------------------------------------------------

#include "csgo_project/elo_service.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/league_points.hpp"
#include "csgo_project/league_record.hpp"
#include "csgo_project/league_season.hpp"
#include "csgo_project/major_rules.hpp"
#include "csgo_project/team_repository.hpp"

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace cs {

/** What a /v1/team route sends back: the status code and the JSON body. */
struct TeamHttpReply {
    int status = 200;
    std::string body;
};

class TeamService {
public:
    using Logger = std::function<void(const std::string&)>;
    using Broadcaster = std::function<void(const std::string& eventName, const std::string& payloadJson)>;

    TeamService() = default;
    ~TeamService();
    TeamService(const TeamService&) = delete;
    TeamService& operator=(const TeamService&) = delete;

    /** Reads csgo_project_db.cfg from the launcher's folder (EloService does the same). */
    void configure(const std::filesystem::path& configDirectory);
    void set_logger(Logger logger);
    /** LocalCoordinator::broadcast -- how every launcher hears "team.update". */
    void set_broadcaster(Broadcaster broadcaster);

    /** Starts the maintenance tick. Idempotent. */
    void start();
    /** Stops and joins the tick. Idempotent; safe to call without start(). */
    void stop();

    /** The whole HTTP surface. Never throws; a malformed body is a 400. */
    TeamHttpReply handle(const std::string& action, const std::string& body);

    /** True when the tick is running (the host panel shows it). */
    bool running() const { return running_.load(); }

    // ---- the queue and the match pipeline (step 3) -------------------------
    //
    // Called by the host's matchmaking wrapper (host_runtime.cpp) BEFORE a
    // "search" carrying team=1 reaches MatchmakingService: checks the gate,
    // the roster (exactly five active members of ONE team, the caller among
    // them), the roster lock and the season, and hands back what the queue
    // group needs. `errorOut` is the sentence the queue button shows.
    struct TeamQueueInfo {
        unsigned long long teamId = 0;
        std::string name;
        std::string tag;
        bool hasLogo = false;           // the launcher installs it on every client before CONNECT
        long long points = 0;           // shown season points, for the window
        std::string challengeTeamId;    // the team an open Major match pairs this one with
        long long windowStart = 10;
        long long windowStep = 10;
        long long windowInterval = 30;
        // The Major (10 Nov 2026): set while this team's Major match is open.
        // Both teams carry the same key, which is what makes the lobby a Major
        // match ("major-<key>-..."); bestOf 3 gets the ban-and-pick veto, and
        // the better seed bans first.
        std::string majorKey;           // "<season id>-<match number>"
        int majorBestOf = 0;
        int majorSeed = 0;
    };
    bool validate_team_queue(unsigned long long steamId, const std::vector<std::string>& partyIds,
                             TeamQueueInfo& infoOut, std::string& errorOut);
    /** Why this player's League or Major match is too close for an honour duel, or "" (match_due.hpp). */
    std::string match_due(unsigned long long steamId, long long now, long long withinSeconds);
    /** MatchmakingService formed a team lobby: remember which teams are in it. */
    void on_team_lobby(const std::string& lobbyId, const std::string& teamA, const std::string& teamB,
                       const std::vector<std::string>& playersA, const std::vector<std::string>& playersB);
    /** EloService applied a map result: score it as a team match if the lobby was one.
     *  False only when it could not be saved for now (the database failed), so the
     *  game server is told to send the result again (26 Oct 2026). */
    bool on_match_result(const EloMatchReport& report);
    /** Who queued together in every normal 5v5 match (20 Dec 2026, league_record.hpp). */
    LeagueRecord& league_record() { return league_; }
    /** EloService applied a normal 5v5 map result: kept for the new league, nothing is
     *  scored. False only when it could be stored nowhere (the server sends it again). */
    bool note_league_result(const EloMatchReport& report);
    /** The plugin's series_result for a Major lobby ("major-..."): moves the bracket on. */
    /** False when it could not be saved (it is then sent again; a repeat changes nothing). */
    bool on_major_series_result(const EloSeriesResult& result);
    /** MatchmakingService: a Major lobby ended before it was played out ("cancelled",
     *  "failed") or was played ("ended"). Called with matchmaking's lock held. */
    void on_major_lobby_ended(const std::string& lobbyId, const std::string& state, const std::string& reason);
    /** The active map pool (display, engine) -- the radar's axes. From matchmaking. */
    using MapPoolProvider = std::function<std::vector<std::pair<std::string, std::string>>()>;
    void set_map_pool_provider(MapPoolProvider provider);
    /** How many team groups are searching -- shown on the queue panel. From matchmaking. */
    using TeamsSearchingProvider = std::function<int()>;
    void set_teams_searching_provider(TeamsSearchingProvider provider);
    /**
     * The Major's check that a match showing "Playing now" really has a game
     * behind it (10 Nov 2026, round 2): every Major lobby matchmaking holds,
     * and who is on a pool game server right now (serversChecked false when
     * that cannot be told). From matchmaking; read by the tick OUTSIDE mutex_.
     */
    struct MajorLiveView {
        std::vector<std::string> majorLobbyIds;
        std::vector<std::string> onServers;
        bool serversChecked = false;
        // Team groups searching right now: (team id, the Major key they carry or "").
        std::vector<std::pair<std::string, std::string>> searchingTeams;
    };
    using MajorLiveProvider = std::function<MajorLiveView()>;
    void set_major_live_provider(MajorLiveProvider provider);
    /**
     * A team that was already searching when its Major match opened is
     * switched over to the Major match in the queue (10 Nov 2026, round 2):
     * its search gets the match's key, and is paired only with its opponent.
     * True when a search was found and changed. Called by the tick OUTSIDE
     * mutex_; matchmaking may form the lobby (and call on_team_lobby) inside.
     */
    using MajorRetagHandler = std::function<bool(const std::string& teamId, const std::string& opponentTeamId,
                                                 const std::string& majorKey, int bestOf, int seed)>;
    void set_major_retag_handler(MajorRetagHandler handler);
    /**
     * How the League's prizes reach an inventory (team_rewards.hpp).
     * Installed by host_runtime.cpp over InventoryManager; without one the
     * season still finishes, and the payout is logged as skipped so an admin
     * can run it later (admin_rewards_pay).
     */
    void set_reward_granter(std::shared_ptr<TeamRewardGranter> granter);

    // ---- the typed view of team_config, rebuilt from the table per request --
    struct Config {
        std::map<std::string, std::string> values;
        bool b(const std::string& key) const;
        long long i(const std::string& key) const;
        std::string s(const std::string& key) const;
    };

private:
    struct Caller {
        unsigned long long steamId = 0;
        TeamAdminFlags admin;
        bool banned = false;
        long long now = 0;
        Config config;
        json::Value params;   // the "p" object
        // Prefetched OUTSIDE mutex_ (see handle): matchmaking holds its own
        // lock while it calls on_team_lobby, so nothing under mutex_ may
        // call back into matchmaking -- these are read first and carried.
        int teamsSearching = 0;
        std::vector<std::pair<std::string, std::string>> mapPool;
    };
    enum class Access { Identity, Gated, ControlPlane };

    // Identity + gate. Fills `callerOut`; on failure `replyOut` is the answer.
    bool authorise(const json::Value& root, Access access, Caller& callerOut, TeamHttpReply& replyOut);
    bool gate_passes(const Config& config, const TeamAdminFlags& admin) const;
    bool load_config_locked(Config& configOut);

    // Actions (all under mutex_).
    TeamHttpReply act_features(const Caller& caller);
    TeamHttpReply act_admin_config(const Caller& caller);
    TeamHttpReply act_admin_config_set(const Caller& caller);
    TeamHttpReply act_admin_wipe(const Caller& caller);
    TeamHttpReply act_admin_seasons(const Caller& caller);
    TeamHttpReply act_admin_season_create(const Caller& caller);
    TeamHttpReply act_admin_season_update(const Caller& caller);
    TeamHttpReply act_admin_season_delete(const Caller& caller);
    TeamHttpReply act_seasons(const Caller& caller);

    // Step 2 -- teams, joining, LFT (src/team_service_teams.cpp).
    TeamHttpReply act_home(const Caller& caller);
    TeamHttpReply act_team_get(const Caller& caller);
    TeamHttpReply act_team_list(const Caller& caller);
    TeamHttpReply act_team_of(const Caller& caller);
    TeamHttpReply act_team_create(const Caller& caller);
    TeamHttpReply act_team_rename(const Caller& caller);
    TeamHttpReply act_team_logo_set(const Caller& caller);
    TeamHttpReply act_team_logo_clear(const Caller& caller);
    TeamHttpReply act_team_disband(const Caller& caller);
    TeamHttpReply act_team_transfer(const Caller& caller);
    TeamHttpReply act_team_role(const Caller& caller);
    TeamHttpReply act_team_kick(const Caller& caller);
    TeamHttpReply act_team_leave(const Caller& caller);
    TeamHttpReply act_team_claim(const Caller& caller);
    TeamHttpReply act_request_create(const Caller& caller);
    TeamHttpReply act_request_cancel(const Caller& caller);
    TeamHttpReply act_request_resolve(const Caller& caller);
    TeamHttpReply act_invite_create(const Caller& caller);
    TeamHttpReply act_invite_cancel(const Caller& caller);
    TeamHttpReply act_invite_resolve(const Caller& caller);
    TeamHttpReply act_lft_set(const Caller& caller);
    TeamHttpReply act_lft_list(const Caller& caller);
    TeamHttpReply act_player_search(const Caller& caller);
    TeamHttpReply act_admin_teams(const Caller& caller);
    TeamHttpReply act_admin_team_action(const Caller& caller);

    // Step 3 -- matches, leaderboard, stats, availability
    // (src/team_service_matches.cpp).
    TeamHttpReply act_leaderboard(const Caller& caller);
    TeamHttpReply act_team_stats(const Caller& caller);
    TeamHttpReply act_team_matches(const Caller& caller);
    TeamHttpReply act_match_get(const Caller& caller);
    TeamHttpReply act_availability_get(const Caller& caller);
    TeamHttpReply act_availability_set(const Caller& caller);

    // The new League's points, 24 Dec 2026
    // (src/team_service_league_points.cpp).
    TeamHttpReply act_league_matches(const Caller& caller);
    league_points::Rules league_rules(const Config& config) const;
    /** The numbers the players' texts need (rounds, home and away, starting matches). */
    json::Value league_rules_json(const Config& config) const;
    /** True for a season of the new league: its table is league_scores. */
    bool new_league_season_locked(const Config& config, const TeamSeasonRow& season) const;
    /** Scores saved matches with no score row yet, in the order their lobbies formed. Once a minute. */
    void score_league_locked(const Config& config, long long now);
    void league_score_failed_locked(const std::string& what);
    /**
     * Closes finished new league seasons once their last matches are counted
     * (at most 4 hours after the end): then the prizes and the Major. See
     * the top of team_service_league_points.cpp.
     */
    void close_league_seasons_locked(const Config& config, long long now);
    /** team_config key marking a season's table as closing ("paying") or closed ("done"). */
    static std::string league_close_key(unsigned long long seasonId);
    /** The new league's table: rows summed from league_scores, sorted by the league's rules. */
    bool league_leaderboard_locked(const Config& config, const TeamSeasonRow& season,
                                   std::vector<TeamSeasonPointsRow>& rowsOut, std::map<unsigned long long, int>& rankOut);
    long long lastLeagueScoreAt_ = 0;
    bool leagueScoreFailing_ = false;
    // Finished new league seasons whose last matches are still being counted
    // (refreshed every maintenance tick; shown to players and admins).
    std::set<unsigned long long> countingSeasons_;
    // Why a finished season's prizes or Major still wait, for the admin page.
    std::map<unsigned long long, std::string> closeNotes_;
    // When the closer last tried a season's prizes and Major, and how often in this run.
    std::map<unsigned long long, std::pair<long long, int>> closeTries_;
    // Prizes given in this run whose "given" could not be saved: never given
    // again here, only saved (kind:season:steam).
    std::set<std::string> givenNotSaved_;
    // Team challenges and matches booked for a set time were here until
    // 24 Dec 2026 (the owner: "Gone"); the dispatcher answers an older launcher.
    /** Every member of a team (managersOnly: the owner and managers) gets the same notification. */
    void notify_team_locked(unsigned long long teamId, bool managersOnly, const std::string& kind,
                            const std::string& title, const std::string& detail, const std::string& payload,
                            long long now);
    TeamHttpReply act_admin_match_void(const Caller& caller);
    TeamHttpReply act_admin_points_adjust(const Caller& caller);

    // League rewards, 8 Oct 2026 (src/team_service_rewards.cpp).
    TeamHttpReply act_rewards(const Caller& caller);
    TeamHttpReply act_admin_rewards_set(const Caller& caller);
    TeamHttpReply act_admin_rewards_pay(const Caller& caller);
    TeamHttpReply act_admin_reward_grants(const Caller& caller);
    /** 24 Dec 2026: an admin answers for a prize on the list: it arrived, or give it again. */
    TeamHttpReply act_admin_reward_grant_check(const Caller& caller);
    json::Value reward_tiers_json_locked(const std::string& kind);
    /**
     * Pays `kind`'s table to every rostered member of every team in
     * `placements` (team id -> placement), through the granter, with the
     * ledger making it safe to call again. `summaryOut` counts paid /
     * already / skipped / failed and carries the per-team lines.
     */
    bool pay_rewards_locked(const std::string& kind, const TeamSeasonRow& season,
                            const std::map<unsigned long long, int>& placements,
                            const std::map<unsigned long long, int>& matchesPlayed,
                            unsigned long long actor, long long now, json::Value& summaryOut,
                            std::string& errorOut);
    /** The season leaderboard paid: on_season_finished_locked and admin_rewards_pay. */
    bool pay_league_rewards_locked(const TeamSeasonRow& season, unsigned long long actor, long long now,
                                   json::Value& summaryOut, std::string& errorOut);
    json::Value match_json(const TeamMatchRow& match, unsigned long long perspectiveTeamId) const;
    /** Season points as the leaderboard shows them (floored when configured). */
    long long shown_points(const Config& config, long long raw) const;
    /** Sorted leaderboard rows for a season; `rankOut` per team id (0 = unranked). */
    bool leaderboard_locked(const Config& config, unsigned long long seasonId, std::vector<TeamSeasonPointsRow>& rowsOut,
                            std::map<unsigned long long, int>& rankOut);
    /** The season a read should default to: running, else the latest. */
    bool default_season_locked(long long now, TeamSeasonRow& seasonOut, bool& foundOut);
    // Guarded by providerMutex_, never called under mutex_ (lock order:
    // matchmaking -> team service, never the reverse).
    mutable std::mutex providerMutex_;
    MapPoolProvider mapPoolProvider_;
    TeamsSearchingProvider teamsSearchingProvider_;
    MajorLiveProvider majorLiveProvider_;
    MajorRetagHandler majorRetagHandler_;
    // Searches maintain_major_locked wants switched to their Major match; sent
    // by the tick with mutex_ let go (guarded by mutex_).
    struct MajorRetag {
        std::string teamId;
        std::string opponentTeamId;
        std::string majorKey;
        int bestOf = 1;
        int seed = 0;
    };
    std::vector<MajorRetag> pendingMajorRetags_;
    // The last MajorLiveView the tick read, and when (guarded by mutex_).
    MajorLiveView majorLive_;
    long long majorLiveAt_ = 0;
    std::shared_ptr<TeamRewardGranter> rewardGranter_;

    // Shared by the team actions.
    json::Value team_json(const TeamRow& team, const std::string& logo64) const;
    json::Value member_json(const TeamMemberRow& member) const;
    json::Value request_json(const TeamJoinRequestRow& request) const;
    json::Value invite_json(const TeamInviteRow& invite) const;
    /** True while a Major has this team's roster frozen (step 4; false until then). */
    bool roster_locked(unsigned long long teamId, std::string& reasonOut);
    /** When a leave/kick now would let the player join again, and which ladder rung. */
    long long cooldown_after_leave(const Caller& caller, unsigned long long steamId, bool kicked, int& rungOut);
    void notify_locked(unsigned long long steamId, const std::string& kind, const std::string& title,
                       const std::string& detail, const std::string& payload, long long now);
    /** Removes a member with the right cooldown and the right notifications. */
    bool remove_member_locked(const Caller& caller, const TeamRow& team, const TeamMemberRow& member,
                              const std::string& reason, std::string& errorOut);

    // The Major, 10 Nov 2026 (src/team_service_major.cpp). Its whole state is
    // one JSON document per season in the majors table.
    struct MajorTeam {
        int seed = 0;
        unsigned long long teamId = 0;
        std::string name, tag;
        std::vector<major::Range> times;   // what the captain ticked, unix seconds
        unsigned long long timesBy = 0;
        long long timesAt = 0;
        bool remindedTimes = false;        // the "a day left to tick your times" nudge
        bool out = false;
        int place = 0;                     // 1, 2, 3-4, 5-8 once out (or the winner)
    };
    struct MajorMatch {
        int matchNo = 0;
        int round = 1;                     // 1 = first round ... rounds = the final
        int slot = 0;
        int seedA = 0;                     // 0 = not known yet
        int seedB = 0;
        bool bye = false;
        int bestOf = 1;
        // waiting | scheduled | live | done | stuck
        std::string status = "waiting";
        long long scheduledAt = 0;
        bool fallback = false;             // no shared time: the fallback time was used
        long long windowClosesAt = 0;      // a team that never queued by now loses
        long long presentA = 0;            // when each team last queued for it
        long long presentB = 0;
        int reminders = 0;                 // bits: 1 the day before, 2 the hour before, 4 open
        int extensions = 0;                // both queued but no lobby: more time given
        int lobbyFails = 0;                // lobbies that fell through before the match
        std::string lobbyId;
        long long lobbyEndedAt = 0;        // the lobby ended; the series result is due
        // 10 Nov 2026 (round 2): since when "live" has had no lobby and nobody
        // from either team on a game server (0 = something is behind it).
        long long orphanSince = 0;
        int winner = 0;                    // a seed
        int scoreA = 0;
        int scoreB = 0;
        long long finishedAt = 0;
        std::string note;
    };
    struct Major {
        unsigned long long seasonId = 0;
        std::string seasonName;
        std::string status = "times";      // times | running | finished | cancelled
        long long createdAt = 0;
        long long anchorAt = 0;            // the season's end; the days count from here
        long long timesDeadline = 0;       // captains tick until here; matches start from here
        long long quarterBy = 0;
        long long semiBy = 0;
        long long finalBy = 0;
        int rounds = 0;
        std::vector<MajorTeam> teams;
        std::vector<MajorMatch> matches;
        bool paid = false;
        std::string note;
    };
    static json::Value major_to_json(const Major& major);
    static Major major_from_json(const json::Value& value);
    bool load_major_locked(unsigned long long seasonId, Major& majorOut, bool& foundOut);
    bool save_major_locked(const Major& major, long long now);
    /** The Major a player-facing read means: the newest one (any status). */
    bool current_major_locked(Major& majorOut, bool& foundOut);
    /** Made at the season's end (or by an admin): seeds, bracket, notifications. */
    bool create_major_locked(const TeamSeasonRow& season, long long now, Major& majorOut, std::string& errorOut);
    /** Times, reminders, windows, no-shows, results that never came. */
    void maintain_majors_locked(long long now);
    bool maintain_major_locked(Major& major, const Config& config, long long now);
    /** True when a "live" Major match has a lobby or a player on a game server
     *  behind it, or when that cannot be told (10 Nov 2026, round 2). */
    bool major_match_has_game_locked(const Major& major, const MajorMatch& match, long long now);
    /** Tells every Major admin (admin_whitelist, can_spawn_items) in their notifications. */
    void notify_major_admins_locked(const std::string& title, const std::string& detail, long long now);
    void schedule_match_locked(Major& major, MajorMatch& match, const Config& config, long long now);
    void advance_major_locked(Major& major, MajorMatch& match, int winnerSeed, int scoreA, int scoreB,
                              const std::string& note, long long now);
    void finish_major_locked(Major& major, long long now);
    MajorTeam* major_team(Major& major, int seed);
    const MajorTeam* major_team(const Major& major, int seed) const;
    void notify_major_match_locked(const Major& major, const MajorMatch& match, const std::string& kind,
                                   const std::string& title, const std::string& detail, long long now);
    std::string major_round_name(const Major& major, const MajorMatch& match) const;
    /** The open Major match this team should be paired for right now, if any. */
    bool major_queue_info_locked(unsigned long long teamId, long long now, TeamQueueInfo& infoOut);
    TeamHttpReply act_major_state(const Caller& caller);
    TeamHttpReply act_major_times_set(const Caller& caller);
    TeamHttpReply act_admin_major_action(const Caller& caller);

    // Maintenance.
    void tick_loop();
    void maintain_locked(long long now);
    bool rollover_locked(long long now, unsigned long long actor);
    void on_season_finished_locked(const TeamSeasonRow& finished, long long now);

    // The change from the old league to the new one (20 Dec 2026).
    /** Reads the normal seasons' dates. False = could not be read: decide nothing now. */
    bool refresh_league_dates_locked();
    /** True for a season of the OLD league: no Major, and it ends when the new one starts. */
    bool old_league_season_locked(const Config& config, const TeamSeasonRow& season) const;
    /** True when the old team queue and challenges are closed; why is what the player reads. */
    bool old_league_closed_locked(const Config& config, long long now, std::string& whyOut);
    /** An old season's Major is stored as called off, so nothing can make one. No pool money moves. */
    bool call_off_old_major_locked(const TeamSeasonRow& season, long long now);
    /** This team's Major match that is open right now, without marking anybody present. */
    bool major_match_open_locked(unsigned long long teamId, long long now);
    league_season::StoredWindows normalSeasons_;
    long long newLeagueStart_ = league_season::new_league_start({});
    LeagueRecord league_;

    // Helpers.
    TeamHttpReply ok(json::Value result) const;
    TeamHttpReply fail(int status, const std::string& message) const;
    TeamHttpReply not_found() const;
    void broadcast_locked(const std::string& scope, const json::Value& extra);
    void log(const std::string& line) const;
    json::Value season_json(const TeamSeasonRow& season) const;

    mutable std::mutex mutex_;
    // 7 Oct 2026: messages for the connected launchers, noted while mutex_ is
    // held (broadcast_locked) and sent once it is let go. Sending one means
    // writing to every connected launcher in turn, each with a five-second
    // limit, and that used to happen with the lock held: one launcher that
    // had stopped reading stalled the whole team service.
    std::vector<std::pair<std::string, std::string>> pendingBroadcasts_;
    // Holds mutex_; on the way out lets it go, then sends pendingBroadcasts_.
    struct BroadcastLock {
        TeamService& owner;
        explicit BroadcastLock(TeamService& service);
        ~BroadcastLock();
        BroadcastLock(const BroadcastLock&) = delete;
        BroadcastLock& operator=(const BroadcastLock&) = delete;
    };
    TeamRepository repository_;
    Logger logger_;
    Broadcaster broadcaster_;
    std::string apiToken_;
    std::atomic<bool> running_{false};
    std::thread tickThread_;
    std::condition_variable tickWake_;
    long long lastMaintainedAt_ = 0;
    long long lastPruneAt_ = 0;
};

}  // namespace cs
