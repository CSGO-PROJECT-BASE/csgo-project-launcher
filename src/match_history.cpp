// Reads the match history answer in the launcher. What other files may use
// from here is listed in match_history.hpp.

#include "csgo_project/match_history.hpp"

#include <cstdlib>

namespace cs {

// First integer field named `key`, or `fallback`. Exposed for the tests.
long long json_ll_field(const std::string& text, const char* key, long long fallback)
{
    const std::string needle = std::string("\"") + key + "\":";
    const std::size_t at = text.find(needle);
    if (at == std::string::npos) {
        return fallback;
    }
    const char* start = text.c_str() + at + needle.size();
    char* end = nullptr;
    const long long value = std::strtoll(start, &end, 10);
    return end == start ? fallback : value;
}

// The integers of a `"<key>":[1,2,3]` array, in order; empty when absent. Same
// hand-rolled scanning as the rest of this file.
std::vector<int> json_int_array_field(const std::string& text, const char* key)
{
    std::vector<int> values;
    const std::string needle = std::string("\"") + key + "\":[";
    const std::size_t at = text.find(needle);
    if (at == std::string::npos) {
        return values;
    }
    const std::size_t end = text.find(']', at);
    if (end == std::string::npos) {
        return values;
    }
    const char* cursor = text.c_str() + at + needle.size();
    const char* stop = text.c_str() + end;
    while (cursor < stop) {
        char* after = nullptr;
        const long value = std::strtol(cursor, &after, 10);
        if (after == cursor) {
            ++cursor;  // a comma or a space; step over it
            continue;
        }
        values.push_back(static_cast<int>(value));
        cursor = after;
    }
    return values;
}

// The host's own words out of an {"ok":false,"error":"..."} refusal, or "".
std::string parse_service_error(const std::string& body)
{
    const std::string needle = "\"error\":\"";
    const std::size_t at = body.find(needle);
    if (at == std::string::npos) {
        return std::string();
    }
    std::string message;
    for (std::size_t index = at + needle.size(); index < body.size(); ++index) {
        const char c = body[index];
        if (c == '\\' && index + 1 < body.size()) {
            // Minimal unescaping: enough that a quoted table or column name in
            // a database error survives, without pretending to be a parser.
            const char next = body[index + 1];
            message.push_back(next == 'n' ? ' ' : next);
            ++index;
            continue;
        }
        if (c == '"') {
            break;
        }
        message.push_back(c);
    }
    return message;
}

// Reads a /v1/elo/matches body. A malformed body yields `known` with no rows.
MatchHistory parse_match_history(const std::string& body)
{
    MatchHistory history;
    history.known = true;
    // Read before `stats`, which is where the season these totals describe is
    // decided; both sit above the match array in the response.
    history.season = static_cast<int>(json_ll_field(body, "season", 0));
    history.seasons = json_int_array_field(body, "seasons");

    const std::size_t statsAt = body.find("\"stats\":{");
    if (statsAt != std::string::npos) {
        const std::size_t statsEnd = body.find('}', statsAt);
        if (statsEnd != std::string::npos) {
            const std::string stats = body.substr(statsAt, statsEnd - statsAt + 1);
            history.stats.matches = json_ll_field(stats, "matches", 0);
            history.stats.wins = json_ll_field(stats, "wins", 0);
            history.stats.losses = json_ll_field(stats, "losses", 0);
            history.stats.ties = json_ll_field(stats, "ties", 0);
            history.stats.kills = json_ll_field(stats, "kills", 0);
            history.stats.deaths = json_ll_field(stats, "deaths", 0);
            history.stats.damage = json_ll_field(stats, "damage", 0);
            history.stats.rounds = json_ll_field(stats, "rounds", 0);
            history.stats.headshots = json_ll_field(stats, "headshots", 0);
            history.stats.headshotMatches = json_ll_field(stats, "headshotMatches", 0);
        }
    }

    // Per map (28 Sep 2026). Objects keyed "mapName", which a match object
    // never is, so neither scanner can pick up the other's rows.
    const std::size_t mapsAt = body.find("\"maps\":[");
    if (mapsAt != std::string::npos) {
        const std::size_t mapsEnd = body.find(']', mapsAt);
        std::size_t mapCursor = mapsAt;
        while (mapsEnd != std::string::npos) {
            const std::size_t objAt = body.find("{\"mapName\":\"", mapCursor);
            if (objAt == std::string::npos || objAt > mapsEnd) {
                break;
            }
            const std::size_t objEnd = body.find('}', objAt);
            if (objEnd == std::string::npos) {
                break;
            }
            const std::string obj = body.substr(objAt, objEnd - objAt + 1);
            mapCursor = objEnd + 1;
            MapTotals totals;
            const std::string nameNeedle = "\"mapName\":\"";
            const std::size_t start = obj.find(nameNeedle) + nameNeedle.size();
            const std::size_t end = obj.find('"', start);
            if (end == std::string::npos) {
                continue;
            }
            totals.mapName = obj.substr(start, end - start);
            totals.games = json_ll_field(obj, "games", 0);
            totals.wins = json_ll_field(obj, "wins", 0);
            totals.losses = json_ll_field(obj, "losses", 0);
            totals.kills = json_ll_field(obj, "kills", 0);
            totals.deaths = json_ll_field(obj, "deaths", 0);
            totals.damage = json_ll_field(obj, "damage", 0);
            totals.rounds = json_ll_field(obj, "rounds", 0);
            if (!totals.mapName.empty() && totals.games > 0) {
                history.maps.push_back(std::move(totals));
            }
        }
    }

    std::size_t cursor = body.find("\"matches\":[");
    if (cursor == std::string::npos) {
        return history;
    }
    while (true) {
        const std::size_t objAt = body.find("{\"matchId\":\"", cursor);
        if (objAt == std::string::npos) {
            break;
        }
        const std::size_t objEnd = body.find('}', objAt);
        if (objEnd == std::string::npos) {
            break;
        }
        const std::string obj = body.substr(objAt, objEnd - objAt + 1);
        cursor = objEnd + 1;

        MatchRow row;
        const std::string idNeedle = "\"matchId\":\"";
        const std::size_t idAt = obj.find(idNeedle);
        if (idAt != std::string::npos) {
            const std::size_t start = idAt + idNeedle.size();
            const std::size_t end = obj.find('"', start);
            if (end != std::string::npos) {
                row.matchId = obj.substr(start, end - start);
            }
        }
        const std::string mapNeedle = "\"map\":\"";
        const std::size_t mapAt = obj.find(mapNeedle);
        if (mapAt != std::string::npos) {
            const std::size_t start = mapAt + mapNeedle.size();
            const std::size_t end = obj.find('"', start);
            if (end != std::string::npos) {
                row.mapName = obj.substr(start, end - start);
            }
        }
        row.mode = obj.find("\"mode\":\"wingman\"") != std::string::npos  ? "wingman"
                   : obj.find("\"mode\":\"league\"") != std::string::npos ? "league"
                   // 25 Oct 2026: a Weekly Cup map, unrated like a league map.
                   : obj.find("\"mode\":\"cup\"") != std::string::npos ? "cup"
                                                                           : "competitive";
        row.ratingKnown = obj.find("\"eloDelta\":null") == std::string::npos;
        if (row.ratingKnown) {
            row.eloBefore = static_cast<int>(json_ll_field(obj, "eloBefore", 0));
            row.eloAfter = static_cast<int>(json_ll_field(obj, "eloAfter", 0));
            row.eloDelta = static_cast<int>(json_ll_field(obj, "eloDelta", 0));
            row.givenBack = static_cast<int>(json_ll_field(obj, "givenBack", 0));
        }
        row.kills = static_cast<int>(json_ll_field(obj, "kills", 0));
        row.deaths = static_cast<int>(json_ll_field(obj, "deaths", 0));
        row.headshots = static_cast<int>(json_ll_field(obj, "headshots", 0));
        row.mvps = static_cast<int>(json_ll_field(obj, "mvps", -1));
        row.damage = static_cast<int>(json_ll_field(obj, "damage", 0));
        row.roundsWon = static_cast<int>(json_ll_field(obj, "roundsWon", 0));
        row.roundsLost = static_cast<int>(json_ll_field(obj, "roundsLost", 0));
        row.disconnected = obj.find("\"disconnected\":true") != std::string::npos;
        row.placement = obj.find("\"placement\":true") != std::string::npos;
        row.timestamp = static_cast<std::time_t>(json_ll_field(obj, "timestamp", 0));
        if (!row.matchId.empty()) {
            history.matches.push_back(std::move(row));
        }
    }
    return history;
}

}  // namespace cs
