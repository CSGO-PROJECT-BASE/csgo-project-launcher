// The rating service: takes match results in, saves them, profiles, history,
// rankings, chat, leaving.

#pragma once

#include "csgo_project/database_manager.hpp"
#include "csgo_project/database_settings.hpp"
#include "csgo_project/elo_calculator.hpp"

#include <filesystem>
#include <functional>
#include <mutex>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace cs {

// Skill-rating backend hosted by the launcher instance that owns the
// database (same hosting rule as the inventory service). Wired into the
// LocalCoordinator as:
//
//   POST /v1/elo/event    — ingestion endpoint for the game server plugin.
//     The plugin POSTs every match event as JSON to csgop_remote_log_url;
//     point that cvar at this route. Only "map_elo_result" events mutate
//     ratings — everything else is acknowledged and ignored, so the full
//     event stream can share the URL. The map played is taken from the
//     payload's common "map" field (which reporting.sp's SendRemoteEvent has
//     always emitted) and stored on elo_history, so match history can show
//     what was played.
//   GET  /v1/elo/profile?steamId=<id64> — read endpoint for UIs.
//     Returns skill rating + display rank tier. While a player is still in
//     placements (< EloConfig::placementMatchCount matches) the rating and
//     tier are withheld (null) so no UI can show them.
//   GET  /v1/elo/matches?steamId=<id64>[&limit=N][&season=N] — recent match
//     history for the profile page. Returns the newest elo_history rows for
//     that player (rating before/after/delta, K/D/damage, round score, map,
//     timestamp) plus an aggregate computed from the same table. Rating figures
//     are withheld while the player is still in placements, exactly like the
//     profile route — the round score and K/D are not, so a player in
//     placements still sees their own matches. `season` narrows BOTH the rows
//     and the aggregate to one season; absent (or 0) means every season.
//   GET  /v1/elo/leaderboard[?season=N][&mode=wingman] — the ladder for the Rankings tab.
//     Real players only: player_elo joined with players for persona names,
//     map wins/losses aggregated from elo_history. Players still in
//     placements are excluded entirely (same hiding rule as the profile).
//     `season` asks for a PAST season's final standing instead of the live
//     ladder; see handle_leaderboard_locked for how that is reconstructed.
//
// SEASONS ARE DERIVED, NOT STORED. elo_history has no season column: a row's
// season is the one containing its `timestamp`, per cs::season_for. That is the
// same rule ProfileStats.tsx already draws its season dividers with, it needs
// no migration, and it makes every season that was ever played queryable
// retroactively — including the ones that predate the feature.
//
// WINGMAN HAS ITS OWN RATING (added 24 Sep 2026). The plugin puts "mode" on
// every event; a map_elo_result with mode "wingman" is scored with exactly the
// same calculation as a competitive map, but against player_elo_wingman -- its
// own rating and its own ten placement matches -- instead of player_elo. Every
// elo_history row carries the mode it was played in, so the two ladders, the
// two placement gates and the two rating lines never mix. Every read that
// names a mode takes "wingman" for the Wingman figures; anything else (or
// nothing) is competitive, which is what every older launcher asks for.
//
// The tables (player_elo, player_elo_wingman, elo_history) live in the one shared
// csgo_project database; the DDL is applied by
// InventoryRepository::ensure_schema() and mirrored in
// sql/csgo_project_schema.sql. elo_history is append-only: rows are only
// ever inserted, and its (match_id, steam_id) primary key doubles as the
// idempotency guard against a re-POSTed match report.
/**
 * One applied map_elo_result, as the team mode consumes it: the lobby id,
 * the score, and every player's line. Handed to the match-result handler
 * AFTER the Elo transaction committed and never for a duplicate report, so
 * whatever hangs off it (team points, the Major bracket) sees each map once.
 */
struct EloMatchReport {
    std::string matchId;       // the matchmaking lobby id ("matchid")
    std::string mode;          // "competitive", "wingman" or "league" (a League map: no rating moved)
    int mapNumber = 0;
    std::string map;           // engine name, e.g. de_mirage
    int teamRounds[2] = {0, 0};
    int winnerTeam = -1;       // 0 / 1 / -1 (team1 = lobby team 0)
    bool forfeit = false;      // given up, or everybody on one side left (20 Dec 2026)
    long long timestamp = 0;
    struct PlayerLine {
        unsigned long long steamId = 0;
        int team = -1;
        int kills = 0;
        int deaths = 0;
        int headshots = 0;
        int damage = 0;
        bool disconnected = false;
    };
    std::vector<PlayerLine> players;
};

// The end of a Weekly Cup series (25 Oct 2026): the plugin's series_result
// event for a lobby whose id starts "cup-". winner 0 = team1, 1 = team2,
// -1 = nobody.
struct EloSeriesResult {
    std::string matchId;
    int winner = -1;
    int seriesScore[2] = {0, 0};
    bool forfeit = false;
};

class EloService {
public:
    using Logger = std::function<void(const std::string& line)>;
    // Returns false when what hangs off the result (league points) could not be
    // saved yet; the game server is then told to send the result again (26 Oct 2026).
    using MatchResultHandler = std::function<bool(const EloMatchReport& report)>;
    // Called with the plugin's "matchid" every time a map_elo_result arrives.
    //
    // That id IS the matchmaking lobby id -- the match config the plugin loads
    // sets `matchid` to it -- so this event, which the host already receives
    // for every finished map, is also the only notification anywhere that a
    // match is over. It was being used for ratings and thrown away, while the
    // lobby record it names sat on every player's screen for another fifteen
    // minutes waiting for a presence sweep to infer what this had already
    // said outright.
    //
    // Fired on the ARRIVAL of a well-formed result, not on its successful
    // persistence: a match whose Elo could not be written is still a match
    // that ended, and leaving ten people on a dead veto page because the
    // database was down would be the wrong failure to add to the first one.
    //
    // `reason` is empty for a finished map (the receiver words it); the
    // plugin's series_cancelled and match_abandoned events set it, and
    // `completed` is false for a series an admin cancelled with no winner.
    using MatchEnded = std::function<void(const std::string& matchId, const std::string& reason, bool completed)>;

    EloService() = default;
    ~EloService();

    EloService(const EloService&) = delete;
    EloService& operator=(const EloService&) = delete;

    // Loads csgo_project_db.cfg from configDirectory (same file the
    // inventory backend uses — one shared database, single source of truth).
    void configure(const std::filesystem::path& configDirectory);
    void set_logger(Logger logger);
    void set_match_ended_handler(MatchEnded handler);
    /**
     * The team mode's hook: called with every applied map result, outside
     * the Elo lock and BEFORE the match-ended handler releases the lobby.
     */
    void set_match_result_handler(MatchResultHandler handler);
    /** The Weekly Cup's hook: a cup series ended (outside the lock, before the lobby is released). */
    // False when it could not be saved: the game server is then asked to send
    // the series result again (23 Dec 2026), as for a map result.
    using SeriesResultHandler = std::function<bool(const EloSeriesResult& result)>;
    void set_series_result_handler(SeriesResultHandler handler);
    /**
     * 16 Dec 2026: a player left a live match and did not come back (plugin
     * player_abandoned), or the game server took that back (player_unabandoned,
     * `undo` true). Called outside the Elo lock; matchmaking gives or lifts
     * the ban for leaving a match.
     */
    using MatchLeftHandler = std::function<void(const std::string& matchId, const std::string& steamId,
                                                const std::string& name, bool undo)>;
    void set_match_left_handler(MatchLeftHandler handler);

    // Entry point wired into LocalCoordinator (thread-safe).
    // action "event":       body = JSON event payload from the plugin.
    // action "profile":     body = "steamId=<id64>" (query string of the GET).
    // action "matches":     body = "steamId=<id64>[\nlimit=<n>][\nseason=<n>]".
    // action "leaderboard": body = "[season=<n>]".
    // Returns a JSON response body; ok:false + error on failure.
    // peerAddress: who sent it (the game server, for "event"); used to file
    // a finished demo under the server that recorded it.
    std::string handle_request(const std::string& action, const std::string& body,
                               const std::string& peerAddress = std::string());

    /**
     * A player's recent form: one letter per stored map, newest first, at
     * most `limit` of them -- 'W' (won more rounds), 'L' (fewer), 'D' (equal).
     * Empty for a player with no history or when the database is unreachable
     * (a veto page with blank dots beats one that refuses to draw). Thread-safe;
     * matchmaking asks this once per roster when a lobby forms.
     */
    std::string recent_form(unsigned long long steamId, int limit);

    /**
     * A player's display rank tier -- "Star", "A1" ... "E3" -- exactly as the
     * profile API shows it, which means EMPTY while their placements are not
     * done (a rating nobody may see yet is not put next to their name on a
     * game server either), and empty for a player with no row or when the
     * database is unreachable. Thread-safe; matchmaking asks this once per
     * roster when a lobby forms so the game server plugin can tag names.
     */
    std::string rank_tier(unsigned long long steamId, const std::string& mode = std::string());

    /**
     * The skill rating matchmaking balances teams with: the stored rating,
     * placements included (it is never shown, only used to split the ten
     * players fairly), or the starting rating for a player with no row yet.
     * `mode` "wingman" reads the Wingman rating; anything else competitive.
     * rank_tier takes the same `mode`.
     */
    int matchmaking_rating(unsigned long long steamId, const std::string& mode = std::string());

    /**
     * How many placement matches a player has played (it stops counting at
     * the placement total). Matchmaking's newcomer rule reads it: fewer than
     * five means a new player. 0 for a player with no row yet.
     */
    int placement_matches_played(unsigned long long steamId);
    // 5 Dec 2026: how many matches (any mode) this player has ever finished,
    // counted no higher than countUpTo. For the matchmaking newcomer rule;
    // unlike placement_matches_played it does not go back to 0 at a season
    // reset. A database problem answers countUpTo (treated as experienced).
    int matches_played_ever(unsigned long long steamId, int countUpTo);



    /**
     * The name the community knows a player by: their chosen CS:GO Project
     * name, or their Steam name while they have none - the same name the
     * profile API gives the Discord bot. Empty for a player with no row or
     * when the database is unreachable. Thread-safe; matchmaking asks it when
     * a search starts so the game server forces the current name (8 Oct 2026).
     */
    std::string shown_name(unsigned long long steamId);
    // 6 Dec 2026: who queued in a party in a lobby that just formed, so a
    // cheater's ban can take back what their party won (cheat_refunds.hpp).
    // Players who queued alone are left out. Called from a worker thread.
    void record_parties(const std::string& lobbyId,
                        const std::vector<std::pair<unsigned long long, std::string>>& players);

    /**
     * 6 Dec 2026: takes `amount` off a player's skill rating for breaking up
     * a full lobby (matchmaking decides when): the Wingman rating when `mode`
     * is "wingman", otherwise the competitive one. `key`
     * names that one leave ("leave#<lobby>#<player>"); it is saved in
     * elo_leave_penalties, so the same key never takes rating twice. The
     * rating never goes below the minimum. Returns true when it is done (or
     * was already done, or there is nothing to do), false when the database
     * could not be reached and it should be tried again. Thread-safe.
     */
    bool apply_leave_penalty(unsigned long long steamId, int amount, const std::string& key,
                             const std::string& mode = std::string());

    /**
     * 23 Dec 2026: gives back what that same key took, once, when it turns out
     * the player's game had crashed. If it was not taken yet, it never will be.
     * Returns the same as above. Thread-safe.
     */
    bool return_leave_penalty(unsigned long long steamId, const std::string& key, const std::string& mode);

    /**
     * 9 Dec 2026: chat messages kept for abusive chat reports
     * (report_chat.hpp). `source` is "game" (the game server plugin's
     * chat_lines event) or "lobby" (the launcher's veto team chat). Saved in
     * chat_messages for 7 days; a chat report copies the reported player's
     * newest ones. Bad lines (no real Steam id, empty text) are skipped. At
     * most 60 lines per call. Thread-safe; call it with no other lock held.
     */
    struct ChatLine {
        unsigned long long steamId = 0;
        std::string name;
        bool teamOnly = false;
        long long at = 0;  // seconds since 1970; 0 or far off = the host's time now
        std::string text;
    };
    void record_chat(const std::string& source, const std::string& matchId, const std::string& map,
                     const std::string& server, const std::vector<ChatLine>& lines);


private:
    void record_chat_locked(const std::string& source, const std::string& matchId, const std::string& map,
                            const std::string& server, const std::vector<ChatLine>& lines);
    bool chatTableReady_ = false;
    bool ensure_connected_locked(std::string& errorOut);
    // `finishedMatchIdOut` receives the plugin's matchid when the body is a
    // well-formed map_elo_result. Returned by out-param rather than fired from
    // in here, so the notification happens with this service's mutex already
    // released -- it calls into matchmaking, which takes a lock of its own and
    // broadcasts to every connected client from under it.
    // A game server finished a match recording (plugin event demo_finished).
    // The fields come from the event (see handle_event_locked).
    // These three are false when the database did not take it; the game server
    // is then asked to send it again (23 Dec 2026).
    bool record_demo_locked(const std::string& rawFilename, const std::string& matchKey,
                            const std::string& peerAddress);
    void record_leave_locked(unsigned long long steamId, const std::string& kind, const std::string& reason,
                             const std::string& matchKey, long long round);
    bool leavesTableReady_ = false;
    bool leavePenaltiesTableReady_ = false;
    bool record_auto_report_locked(unsigned long long subjectSteamId, const std::string& reason,
                                   const std::string& matchKey);
    // The in-game !report command (plugin event player_report), filed in
    // player_reports like a report made in the launcher.
    bool record_ingame_report_locked(unsigned long long reporterSteamId, unsigned long long subjectSteamId,
                                     const std::string& reason, const std::string& matchId, const std::string& ref);
    bool insert_report_locked(unsigned long long reporterSteamId, unsigned long long subjectSteamId,
                              const std::string& reason, const std::string& matchKey, const std::string& ref = {});
    // `endReasonOut` / `endCompletedOut` go with `finishedMatchIdOut` to the
    // match-ended handler (see MatchEnded).
    std::string handle_event_locked(const std::string& body, const std::string& peerAddress,
                                    std::string& finishedMatchIdOut, std::string& endReasonOut,
                                    bool& endCompletedOut,
                                    EloMatchReport& reportOut, bool& reportValidOut);
    std::string handle_profile_locked(const std::string& body);
    std::string handle_matches_locked(const std::string& body);
    std::string handle_match_locked(const std::string& body);
    std::string handle_leaderboard_locked(const std::string& body);

    // Season numbers that actually have rows, oldest first; steamId 0 asks
    // about the whole table. Both dropdowns are built from this, so a season
    // nobody played never appears as an option that leads to an empty page.
    // `mode` "wingman" or "competitive" narrows it to that mode's maps; empty
    // means every map.
    std::vector<int> seasons_with_history_locked(unsigned long long steamId,
                                                 const std::string& mode = std::string());

    void log(const std::string& line) const;

    EloConfig eloConfig_;
    DatabaseSettings settings_;
    DatabaseManager database_;
    Logger logger_;
    MatchEnded matchEnded_;
    MatchResultHandler matchResult_;
    SeriesResultHandler seriesResult_;
    MatchLeftHandler matchLeft_;
    // player_abandoned / player_unabandoned read under mutex_, handed to
    // matchLeft_ after it (16 Dec 2026).
    struct PendingMatchLeft {
        std::string matchId;
        std::string steamId;
        std::string name;
        bool undo = false;
    };
    std::vector<PendingMatchLeft> pendingMatchLeft_;
    // A cup series_result read under mutex_, handed out after it (25 Oct 2026).
    bool pendingSeriesValid_ = false;
    EloSeriesResult pendingSeries_;
    // Serialises coordinator connection threads over the one DB connection.
    std::mutex mutex_;
    // Event names the plugin has POSTed that are not map_elo_result, each
    // logged once per host run (see handle_event_locked). Under mutex_.
    std::set<std::string> ignoredEventNamesSeen_;
    // 7 Oct 2026: the leaderboard answers and the ladder's "seasons with any
    // matches" lists, kept for a few seconds. Every leaderboard view used to
    // run one large query plus up to 36 small ones under mutex_, which every
    // match report and every matchmaking rating lookup also waits on. Keyed
    // "<season>|<mode>" and "<mode>"; the value is (when it was worked out,
    // the answer). Match results and leave penalties let them run out (19 Dec
    // 2026); only a rating corrected after a cheat ban empties them. Under
    // mutex_.
    std::map<std::string, std::pair<long long, std::string>> leaderboardCache_;
    std::map<std::string, std::pair<long long, std::vector<int>>> ladderSeasonsCache_;
};

}  // namespace cs
