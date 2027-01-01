#pragma once
// ---------------------------------------------------------------------------
// Rating given back when a cheater is banned (6 Dec 2026).
//
// When a player is banned for cheating, every map they played this season is
// looked at again:
//
//   * Everyone on the OTHER team who lost rating on that map gets exactly
//     what they lost back.
//   * Their own team keeps what it won, EXCEPT the players who were in a
//     party with them (queued together). Those lose what they won on that map.
//   * Each player is told who and why, in the launcher's bell and on their
//     phone.
//
// If the ban is lifted by staff later (a false alarm), every change it made
// is undone and the players are told that too.
//
// Rules worth knowing:
//   * Only Competitive and Wingman maps; League and cup maps never
//     moved rating. Each goes back to the rating it came from.
//   * A map a moderator already gave back by hand is left alone.
//   * Who was in a party with whom is only known for matches from 6 Dec 2026
//     on (match_parties, written when a lobby forms). On older maps the
//     cheater's own team keeps its rating.
//   * A drawn map (equal score) tells nobody which side anyone was on, so on a
//     draw only party members are touched.
// ---------------------------------------------------------------------------

#include "csgo_project/database_manager.hpp"

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace cs {

bool is_cheating_ban_reason(const std::string& reason);

// One pass: gives rating back for cheating bans not looked at yet, and undoes
// it for bans staff have lifted since. Never throws. Writes what it did
// through `log`. False only when the database could not be read at all.
bool cheat_refunds_pass(DatabaseManager& database, const std::function<void(const std::string&)>& log,
                        std::string& errorOut);

// Who was in a party in a lobby that just formed, for the rule above.
// `players` is each player's Steam id with their party id (players who
// queued alone are left out). Safe to call from any thread with its own
// database connection.
bool cheat_refunds_record_parties(DatabaseManager& database, const std::string& lobbyId,
                                  const std::vector<std::pair<unsigned long long, std::string>>& players,
                                  std::string& errorOut);

// The player's own recent rating changes from cheater bans, newest first, as
// JSON for the launcher: {"ok":true,"notices":[{...}]}. At most 20, from the
// last 30 days.
std::string cheat_refunds_notices_json(DatabaseManager& database, unsigned long long steamId);

}  // namespace cs
