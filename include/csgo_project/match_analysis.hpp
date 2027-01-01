#pragma once

// Match analysis (4 Oct 2026): the numbers read out of each match recording.
//
// A small program on the game server box (plugin/tools/demo-stats, built on
// the demoinfocs library) reads every finished recording in
// /servers/serverN/csgo/demos and POSTs what it found to
// /v1/stats/analysis. This file stores it and hands it back out:
//
//   match_analysis          one row per played map: the whole analysis as the
//                           reader sent it (rounds, kills, every player's
//                           figures), served to the launcher's match page.
//   match_replay            one row per played map: where everybody was, four
//                           times a second, for the launcher's 2D replay.
//   match_analysis_player   one row per player per map with the headline
//                           figures as plain columns, so a player's recent
//                           average and the community average are one query.
//   match_game_stats        one row per player per map, written the way the
//                           game's own stats screen is sent it.
//
// Routes (all under StatsService, which owns the database connection):
//   POST /v1/stats/analysis                 from a game server only
//   GET  /v1/stats/analysis?matchId=        one map's analysis (public, like
//                                           the scoreboard it sits beside)
//   GET  /v1/stats/analysis_player?steamId= a player's last 20 maps, their
//                                           average and the community's
//
// Every function here is called with StatsService's lock held.

#include "csgo_project/database_manager.hpp"  // DbValue
#include "csgo_project/match_coach.hpp"

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace cs {

namespace match_analysis {

using Logger = std::function<void(const std::string&)>;

// CREATE TABLE IF NOT EXISTS statements, run with the stats schema.
const std::vector<const char*>& schema();

// Stores one analysis. Returns the JSON answer for the reader:
// {"ok":true} when stored, {"ok":false,"retry":true,...} when the host does
// not know the recording's match yet, {"ok":false,...} when it never will.
std::string store(DatabaseManager& database, const std::string& body, const Logger& log);

// {"ok":true,"analysis":{...},"community":{...}} or {"ok":false,"state":"pending"|"none"}.
std::string read_match(DatabaseManager& database, const std::string& rawMatchId, long long now);

// 22 Dec 2026, the personal coach (Supporter and above). Only for the host's
// signed-in coach route, which has checked the player's token and membership:
// that player's own coach for a map ("" = their newest map; answer "" when
// there is none, mapOut gets the map), and their own role object for the
// Stats page. Nothing public carries either.
std::string coach_for_player(DatabaseManager& database, unsigned long long steamId, const std::string& rawMatchId,
                             long long now, std::string& mapOut);
std::string coach_role_for(DatabaseManager& database, unsigned long long steamId, long long now, int mode);
// The Sunday session (23 Dec 2026): the group bars over players' last 15 maps,
// and a player's rank letter ("" before 10 placement matches).
match_coach::HabitSpread coach_window_spread(DatabaseManager& database, long long now, int mode);
std::string coach_tier_for(DatabaseManager& database, unsigned long long steamId, int mode);

// The coach's counts for maps stored before its table existed (review, 23 Dec
// 2026). They are never counted on the spot any more: the coach uses the maps
// that are ready, and the stats worker counts the rest a few at a time.
// take() reads a few queued maps' analyses (with the caller's database lock held),
// work() counts them with no database at all, so the caller can let its lock
// go, and save() writes each map's rows in one statement.
struct CoachCountJob {
    std::string matchKey;
    long long createdAt = 0;
    std::string body;
};
struct CoachCountRows {
    std::string matchKey;
    std::string sql;  // empty: nothing to save (no real players, or a broken analysis)
    std::vector<DbValue> params;
};
// Once per host start, on a link of its own with no lock held: every map
// still without coach counts goes in the queue. Returns how many.
std::size_t coach_count_sweep(DatabaseManager& database);
bool coach_count_sweep_done();
std::vector<CoachCountJob> coach_count_take(DatabaseManager& database, std::size_t maxMaps);
std::vector<CoachCountRows> coach_count_work(const std::vector<CoachCountJob>& jobs);
void coach_count_save(DatabaseManager& database, const std::vector<CoachCountRows>& rows);
/** Maps waiting to be counted, for tests and the log. */
std::size_t coach_count_waiting();

// Your 2026 (23 Dec 2026): count one map's play-style rows again from its saved
// analysis, the same way a Stats page does a few at a time. A player still
// without a row afterwards gets a "nothing to count" row (version 0), so the
// map is never gone through again. False when the map has no saved analysis.
bool fill_style_for(DatabaseManager& database, const std::string& matchKey, unsigned long long steamId);

// {"ok":true,"maps":n,"you":{...},"community":{...},"recent":[...]}.
// With `from` and `to` (unix seconds, a season's window) it answers for the
// maps played in that time instead of the last 20; 0 for both means the last 20.
//
// When the player has a rank (their placements are done) the answer also
// holds "rank":{"tier":"A",...} and "rankStyle":{...}: the same figures as
// "community" and "communityStyle" for the players of their own rank letter
// only. `placementMatches` is how many placement matches a rank takes.
//
// `mode` (14 Nov 2026) keeps 5v5 and Wingman apart: 1 is 5v5 maps only
// (competitive, the League and the cups), 2 is Wingman maps only,
// 0 is every map together (what older launchers ask for). Everything in the
// answer follows it: the player's maps, the community's averages and the
// rank, which for Wingman is the Wingman rank. The answer says which it is
// ("mode":"5v5", "wingman" or "all").
std::string read_player(DatabaseManager& database, const std::string& steamIdText, long long now,
                        long long from = 0, long long to = 0, int placementMatches = 10, int mode = 0);

// Marks the rows stored before 14 Nov 2026 as 5v5 or Wingman. Cheap once they
// are all marked; run when the stats tables are set up. `noteOut` is a line
// for the host log when it did something or failed.
bool fill_in_modes(DatabaseManager& database, std::string& noteOut);

// The 2D replay of one map (match_replay). The reader sends it straight after
// the analysis; the launcher reads it when somebody opens the replay.
//   POST /v1/stats/analysis_replay           from a game server only
//   GET  /v1/stats/analysis_replay?matchId=  {"ok":true,"replay":{...}} (public)
std::string store_replay(DatabaseManager& database, const std::string& body, const Logger& log);
std::string read_replay(DatabaseManager& database, const std::string& rawMatchId);

// The starting values from the game server's own recording of one map (11 Oct
// 2026, match_baselines; see clips::fill_missing_baselines in the launcher).
// The reader sends them after the analysis; a player's launcher asks for them
// only when the player's own recording was saved without some.
//   POST /v1/stats/analysis_baselines   {"file":..,"baselines":[{"name","data"}],"players":[{"name","data"}]},
//        game servers only. 26 Oct 2026: "players" is each slot's first player list entry
//        (name = slot number); they are stored in the same list as "u<slot>" and the
//        answer says {"ok":true,"players":N}.
//   GET  /v1/stats/analysis_baselines?steamId=&map=&endedAt=
//        {"ok":true,"matches":[{"matchId":..,"baselines":[...]}]}: up to three of that
//        player's maps on that map, nearest the time first
std::string store_baselines(DatabaseManager& database, const std::string& body, const Logger& log);
std::string read_baselines(DatabaseManager& database, const std::string& steamIdText, const std::string& rawMap,
                           long long endedAt);

// The player's maps as the game's own stats screen wants them (the in-game
// CS:GO Project Stats screen). Plain lines of text, not JSON, because the
// game coordinator inside the game reads them: "ok=1", then P lines (the
// community's spread), then for each map an M line, an H line and E lines.
// match_analysis.cpp explains each.
//   GET /v1/stats/game_stats?steamId=   (public, like the analysis)
std::string read_game_stats(DatabaseManager& database, const std::string& steamIdText, long long now);

// A player's usual role for matchmaking and the lobby screen (2 Nov 2026):
// "awper", "entry", "lurker", "anchor", "support", "allround" (enough maps
// but no clear role) or "" (not enough maps yet). Worked out from their last
// 20 analysed maps with the same rule as the launcher's Playstyle panel
// (player_role.hpp).
std::string player_role(DatabaseManager& database, const std::string& steamIdText, long long now);


// "%23" -> "#" and friends; the match id travels in a query string.
std::string url_decode(const std::string& text);

}  // namespace match_analysis
}  // namespace cs
