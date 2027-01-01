// Reads the rankings answer in the launcher. What other files may use from
// here is listed in leaderboard.hpp.

#include "csgo_project/leaderboard.hpp"

#include "csgo_project/match_history.hpp"

#include <cstdlib>

namespace cs {

Leaderboard parse_leaderboard(const std::string& body)
{
    // The prefix guard the original applied at the call site. A body that is
    // not an ok response yields ok=false and no rows, so a caller can tell
    // "the host said no" from "the host has nobody ranked".
    if (body.rfind("{\"ok\":true", 0) != 0) {
        return Leaderboard();
    }

    Leaderboard result;
    result.ok = true;
    // Both sit ahead of the player array, so this reads them off the header
    // without disturbing the row scan below.
    result.season = static_cast<int>(json_ll_field(body, "season", 0));
    result.seasons = json_int_array_field(body, "seasons");
    std::size_t cursor = 0;
    while (true) {
        const std::size_t objAt = body.find("{\"steamId\":\"", cursor);
        if (objAt == std::string::npos) {
            break;
        }
        const std::size_t objEnd = body.find('}', objAt);
        if (objEnd == std::string::npos) {
            break;
        }
        const std::string obj = body.substr(objAt, objEnd - objAt + 1);
        cursor = objEnd + 1;
        const auto textField = [&obj](const char* key) -> std::string {
            const std::string needle = std::string("\"") + key + "\":\"";
            const std::size_t at = obj.find(needle);
            if (at == std::string::npos) {
                return std::string();
            }
            const std::size_t start = at + needle.size();
            const std::size_t end = obj.find('"', start);
            return end == std::string::npos ? std::string() : obj.substr(start, end - start);
        };
        const auto intField = [&obj](const char* key) -> int {
            const std::string needle = std::string("\"") + key + "\":";
            const std::size_t at = obj.find(needle);
            return at == std::string::npos ? 0 : std::atoi(obj.c_str() + at + needle.size());
        };
        LeaderboardRow row;
        row.steamId = textField("steamId");
        row.name = textField("name");
        row.rating = intField("rating");
        row.wins = intField("wins");
        row.losses = intField("losses");
        if (!row.steamId.empty()) {
            result.rows.push_back(std::move(row));
        }
    }
    return result;
}

}  // namespace cs
