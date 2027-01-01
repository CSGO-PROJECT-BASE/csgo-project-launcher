// ---------------------------------------------------------------------------
// The numbers anyone can see, the staff list and when players last played.
//
// Split out of stats_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "stats_service_internal.hpp"

namespace cs {

std::string StatsService::build_public()
{
    // Public figures, no token: for the launcher's news panel and the
    // website. Accounts banned in the last 30 days and in total, counted once
    // each however many bans they have. A ban an admin lifted (a mistake or
    // an appeal) is not counted; one that simply ran out still is.
    // Worked out at most every 10 minutes.
    const long long now = now_seconds();
    std::lock_guard<std::mutex> lock(mutex_);
    if (!publicCache_.empty() && now - publicCachedAt_ < 600) {
        return publicCache_;
    }
    std::string error;
    if (!ensure_ready_locked(error)) {
        return "{\"ok\":false,\"error\":\"not ready\"}";
    }
    json::Value root = json::Value::object();
    root.set("ok", true);
    std::vector<DbRow> rows;
    if (database_.query("SELECT COUNT(DISTINCT CASE WHEN created_at >= ? THEN steam_id END), COUNT(DISTINCT steam_id)"
                        " FROM player_bans WHERE lifted_at = 0 OR (expires_at > 0 AND lifted_at >= expires_at)",
                        {now - 30 * kDay}, rows) &&
        !rows.empty()) {
        root.set("bannedLast30Days", to_ll(rows.front().columns[0]));
        root.set("bannedTotal", to_ll(rows.front().columns[1]));
    } else {
        return "{\"ok\":false,\"error\":\"not available\"}";
    }
    root.set("generatedAt", now);
    publicCache_ = root.serialize();
    publicCachedAt_ = now;
    return publicCache_;
}

std::string StatsService::build_staff_list_locked()
{
    // Everybody on the admin list (admin_whitelist, the same table every
    // admin power is checked against), oldest first. The game server plugin
    // keeps its own two lists of moderators in files; the build on the
    // owner's PC reads this and adds anybody new to them, so a new admin
    // does not have to be typed in by hand (6 Oct 2026). Behind the
    // dashboard's token like everything else here. Ends with a line saying
    // how many there are, so a cut-off answer is not mistaken for a whole one.
    std::vector<DbRow> rows;
    if (!database_.query("SELECT steam_id FROM admin_whitelist ORDER BY added_at, steam_id", {}, rows)) {
        return "error not available\n";
    }
    std::string out;
    long long count = 0;
    for (const DbRow& row : rows) {
        const std::string id = text_of(row.columns[0]);
        if (id.size() == 17 && std::all_of(id.begin(), id.end(), [](char d) {
                return std::isdigit(static_cast<unsigned char>(d)) != 0;
            })) {
            out += id + "\n";
            ++count;
        }
    }
    out += "end " + std::to_string(count) + "\n";
    return out;
}

std::string StatsService::build_last_played_locked(const std::string& idList)
{
    // For the bot's "come back" messages: when each of these players last
    // finished a match, and how many they have finished. At most 100 ids a
    // request; anything that is not a Steam id is skipped.
    std::vector<DbValue> ids;
    std::string placeholders;
    std::string item;
    // Any character that is not a digit separates two ids, so a comma sent
    // as %2C works as well as a plain one.
    for (const char c : idList + ",") {
        if (std::isdigit(static_cast<unsigned char>(c))) {
            item.push_back(c);
            continue;
        }
        if (item.size() >= 15 && item.size() <= 20 &&
            std::all_of(item.begin(), item.end(), [](char d) { return std::isdigit(static_cast<unsigned char>(d)) != 0; }) &&
            ids.size() < 100) {
            ids.emplace_back(std::strtoull(item.c_str(), nullptr, 10));
            placeholders += placeholders.empty() ? "?" : ",?";
        }
        item.clear();
    }
    json::Value root = json::Value::object();
    root.set("ok", true);
    json::Value players = json::Value::array();
    if (!ids.empty()) {
        std::vector<DbRow> rows;
        if (!database_.query("SELECT steam_id, MAX(timestamp), COUNT(*) FROM elo_history"
                             " WHERE disconnected = 0 AND steam_id IN (" + placeholders + ") GROUP BY steam_id",
                             ids, rows)) {
            // Said as a failure, not an empty list: the bot treats an empty
            // list as "nobody played" and would skip everyone for the day.
            return "{\"ok\":false,\"error\":\"not available\"}";
        }
        std::map<std::string, std::pair<long long, long long>> played;  // last match, matches
        for (const DbRow& row : rows) {
            played[text_of(row.columns[0])] = {to_ll(row.columns[1]), to_ll(row.columns[2])};
        }
        // The last match of any kind, left early or not (20 Dec 2026): the
        // welcome back reward counts the days away from that one.
        rows.clear();
        if (!database_.query("SELECT steam_id, MAX(timestamp) FROM elo_history"
                             " WHERE steam_id IN (" + placeholders + ") GROUP BY steam_id", ids, rows)) {
            return "{\"ok\":false,\"error\":\"not available\"}";
        }
        std::map<std::string, long long> anyMatch;
        for (const DbRow& row : rows) {
            anyMatch[text_of(row.columns[0])] = to_ll(row.columns[1]);
        }
        // Who is banned right now, timed bans too (20 Dec 2026): the bot never
        // sends a come-back message to a banned player.
        rows.clear();
        std::vector<DbValue> banIds = ids;
        banIds.emplace_back(now_seconds());
        if (!database_.query("SELECT DISTINCT steam_id FROM player_bans WHERE steam_id IN (" + placeholders + ")"
                             " AND lifted_at = 0 AND (expires_at = 0 OR expires_at > ?)",
                             banIds, rows)) {
            return "{\"ok\":false,\"error\":\"not available\"}";
        }
        std::set<std::string> banned;
        for (const DbRow& row : rows) {
            banned.insert(text_of(row.columns[0]));
        }
        // Every account asked about, with when it was made and last seen
        // (27 Sep 2026): the bot also asks players who signed up but never
        // finished a match. lastMatchAt and matches are 0 for them.
        rows.clear();
        std::set<std::string> listed;
        if (database_.query("SELECT steam_id, created_at, last_seen_at FROM players WHERE steam_id IN (" + placeholders + ")",
                            ids, rows)) {
            for (const DbRow& row : rows) {
                const std::string id = text_of(row.columns[0]);
                const auto found = played.find(id);
                json::Value p = json::Value::object();
                p.set("steamId", id);
                p.set("lastMatchAt", found == played.end() ? 0LL : found->second.first);
                p.set("matches", found == played.end() ? 0LL : found->second.second);
                p.set("banned", banned.count(id) != 0);
                p.set("lastAnyMatchAt", anyMatch[id]);
                p.set("createdAt", to_ll(row.columns[1]));
                p.set("lastSeenAt", to_ll(row.columns[2]));
                players.push_back(p);
                listed.insert(id);
            }
        }
        for (const auto& [id, match] : played) {
            if (listed.count(id) != 0) {
                continue;
            }
            json::Value p = json::Value::object();
            p.set("steamId", id);
            p.set("lastMatchAt", match.first);
            p.set("matches", match.second);
            p.set("banned", banned.count(id) != 0);
            p.set("lastAnyMatchAt", anyMatch[id]);
            players.push_back(p);
        }
    }
    root.set("players", players);
    root.set("now", now_seconds());
    return root.serialize();
}

}  // namespace cs
