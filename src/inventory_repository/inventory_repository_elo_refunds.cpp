// ---------------------------------------------------------------------------
// Rating a moderator gives back after a cheater is banned.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

namespace cs {

namespace {

// ---------------------------------------------------------------------------
// Rating given back by a moderator (6 Dec 2026)
// ---------------------------------------------------------------------------

constexpr long long kEloRefundMaxAgeSeconds = 14LL * 24 * 3600;

// Why a map's loss cannot be given back, in plain words, or "" when it can.
// One place, so the list and the give-back can never disagree.
std::string elo_refund_refusal(const std::string& mode, long long delta, long long playedAt, long long now,
                               bool alreadyGiven)
{
    if (alreadyGiven) {
        return "Already given back.";
    }
    if (mode == "league" || mode == "cup" || mode == "cup_wingman") {
        return "League and cup maps do not change rating.";
    }
    if (delta >= 0) {
        return "No rating was lost on this map.";
    }
    if (season_for(static_cast<std::time_t>(playedAt)).number != season_for(static_cast<std::time_t>(now)).number) {
        return "This map was played in an earlier season.";
    }
    if (now - playedAt > kEloRefundMaxAgeSeconds) {
        return "Older than 14 days.";
    }
    return std::string();
}

std::string elo_refund_mode(const std::optional<std::string>& stored)
{
    const std::string mode = stored.value_or("");
    if (mode == "cup_wingman") {
        return "cup";  // the 2v2 cup (24 Dec 2026): unrated, like the 5v5 cup
    }
    if (mode == "wingman" || mode == "league" || mode == "cup") {
        return mode;
    }
    return "competitive";
}

}  // namespace

// Rating given back by a moderator (6 Dec 2026).
bool InventoryRepository::elo_refund_list(unsigned long long target, std::string& jsonOut, std::string& errorOut)
{
    jsonOut.clear();
    errorOut.clear();
    if (target == 0) {
        errorOut = "No player was given.";
        return false;
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    const SeasonWindow season = season_for(static_cast<std::time_t>(now));
    const long long since = std::max<long long>(static_cast<long long>(season.startsAt), now - kEloRefundMaxAgeSeconds);

    std::vector<DbRow> rows;
    if (!database_.query("SELECT " CS_SHOWN_NAME("p") " FROM players p WHERE p.steam_id = ?", {target}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (rows.empty()) {
        errorOut = "That player has never signed in to CS:GO Project.";
        return false;
    }
    json::Value document = json::Value::object();
    document.set("steamId", std::to_string(target));
    document.set("name", rows.front().columns.empty() ? std::string() : rows.front().columns[0].value_or(""));
    document.set("season", season.number);

    // Both ratings as they stand now, so the moderator sees what changes.
    const auto rating = [&](const char* table, const char* key) {
        std::vector<DbRow> ratingRows;
        if (database_.query(std::string("SELECT skill_rating FROM ") + table + " WHERE steam_id = ?", {target},
                            ratingRows) &&
            !ratingRows.empty() && !ratingRows.front().columns.empty() && ratingRows.front().columns[0]) {
            document.set(key, to_ll(ratingRows.front().columns[0]));
        } else {
            document.set(key, json::Value());
        }
    };
    rating("player_elo", "rating");
    rating("player_elo_wingman", "wingmanRating");

    // What was already given back, read on its own rather than joined on
    // match_id, so a database whose elo_history was made with a different
    // text collation (an old copy restored from a dump) still works.
    struct Given {
        long long amount = 0;
        unsigned long long by = 0;
        std::string byName;
        std::string reason;
        long long at = 0;
    };
    std::map<std::string, Given> given;
    rows.clear();
    if (!database_.query("SELECT r.match_id, r.amount, r.given_by, r.reason, r.created_at,"
                         " COALESCE(" CS_SHOWN_NAME("g") ", '')"
                         " FROM elo_refunds r LEFT JOIN players g ON g.steam_id = r.given_by"
                         " WHERE r.steam_id = ? AND r.created_at >= ?",
                         {target, since}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() < 6 || !row.columns[0]) {
            continue;
        }
        Given entry;
        entry.amount = to_ll(row.columns[1]);
        entry.by = to_ull(row.columns[2]);
        entry.reason = row.columns[3].value_or("");
        entry.at = to_ll(row.columns[4]);
        entry.byName = row.columns[5].value_or("");
        given[*row.columns[0]] = std::move(entry);
    }

    rows.clear();
    if (!database_.query(
            "SELECT match_id, map_name, mode, elo_before, elo_after, elo_delta, kills, deaths,"
            " rounds_won, rounds_lost, disconnected, was_placement_match, timestamp"
            " FROM elo_history WHERE steam_id = ? AND timestamp >= ?"
            " ORDER BY timestamp DESC, match_id DESC LIMIT 40",
            {target, since}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    json::Value matches = json::Value::array();
    for (const DbRow& row : rows) {
        if (row.columns.size() < 13 || !row.columns[0]) {
            continue;
        }
        const std::string mode = elo_refund_mode(row.columns[2]);
        const long long delta = to_ll(row.columns[5]);
        const long long playedAt = to_ll(row.columns[12]);
        const auto done = given.find(*row.columns[0]);
        const bool wasGiven = done != given.end();
        const std::string refusal = elo_refund_refusal(mode, delta, playedAt, now, wasGiven);
        json::Value match = json::Value::object();
        match.set("matchId", *row.columns[0]);
        match.set("map", row.columns[1].value_or(""));
        match.set("mode", mode);
        match.set("eloBefore", to_ll(row.columns[3]));
        match.set("eloAfter", to_ll(row.columns[4]));
        match.set("eloDelta", delta);
        match.set("kills", to_ll(row.columns[6]));
        match.set("deaths", to_ll(row.columns[7]));
        match.set("roundsWon", to_ll(row.columns[8]));
        match.set("roundsLost", to_ll(row.columns[9]));
        match.set("disconnected", to_ll(row.columns[10]) != 0);
        match.set("placement", to_ll(row.columns[11]) != 0);
        match.set("timestamp", playedAt);
        match.set("canGive", refusal.empty());
        match.set("whyNot", refusal);
        if (wasGiven) {
            match.set("givenBack", done->second.amount);
            match.set("givenBy", std::to_string(done->second.by));
            match.set("givenByName", done->second.byName);
            match.set("givenReason", done->second.reason);
            match.set("givenAt", done->second.at);
        } else {
            match.set("givenBack", 0);
        }
        matches.push_back(std::move(match));
    }
    document.set("matches", std::move(matches));
    jsonOut = document.serialize();
    return true;
}

// Gives a player their rating points back for one match.
bool InventoryRepository::elo_refund_give(unsigned long long actor, unsigned long long target,
                                          const std::string& matchId, const std::string& reasonIn,
                                          EloRefundDone& doneOut, std::string& errorOut)
{
    doneOut = EloRefundDone{};
    errorOut.clear();
    if (target == 0 || matchId.empty() || matchId.size() > 190) {
        errorOut = "Choose the player and the map first.";
        return false;
    }
    if (actor != 0 && actor == target) {
        errorOut = "You cannot give rating back to your own account. Ask another moderator to do it.";
        return false;
    }
    std::string reason;
    for (const char c : reasonIn) {
        if (c != '\r' && c != '\n' && c != '\t') {
            reason.push_back(c);
        }
    }
    while (!reason.empty() && reason.back() == ' ') {
        reason.pop_back();
    }
    while (!reason.empty() && reason.front() == ' ') {
        reason.erase(reason.begin());
    }
    if (reason.size() < 3) {
        errorOut = "Write a short reason, for example: crashed in the final round.";
        return false;
    }
    reason = cut_utf8_bytes(reason, 255);
    const long long now = static_cast<long long>(std::time(nullptr));

    if (!database_.begin_transaction()) {
        errorOut = database_.last_error();
        return false;
    }
    const auto fail = [&](const std::string& why) {
        errorOut = why.empty() ? database_.last_error() : why;
        database_.rollback();
        return false;
    };

    std::vector<DbRow> rows;
    if (!database_.query("SELECT mode, elo_delta, timestamp, map_name FROM elo_history"
                         " WHERE match_id = ? AND steam_id = ? FOR UPDATE",
                         {matchId, target}, rows)) {
        return fail("");
    }
    if (rows.empty() || rows.front().columns.size() < 4) {
        return fail("That map is not in this player's match history.");
    }
    const std::string mode = elo_refund_mode(rows.front().columns[0]);
    const long long delta = to_ll(rows.front().columns[1]);
    const long long playedAt = to_ll(rows.front().columns[2]);
    const std::string mapName = rows.front().columns[3].value_or("");

    rows.clear();
    if (!database_.query("SELECT amount FROM elo_refunds WHERE match_id = ? AND steam_id = ? FOR UPDATE",
                         {matchId, target}, rows)) {
        return fail("");
    }
    const std::string refusal = elo_refund_refusal(mode, delta, playedAt, now, !rows.empty());
    if (!refusal.empty()) {
        return fail(refusal);
    }

    // Always one of these two fixed names, never anything a request sent.
    const std::string table = mode == "wingman" ? "player_elo_wingman" : "player_elo";
    rows.clear();
    if (!database_.query("SELECT skill_rating FROM " + table + " WHERE steam_id = ? FOR UPDATE", {target}, rows)) {
        return fail("");
    }
    if (rows.empty() || rows.front().columns.empty() || !rows.front().columns[0]) {
        return fail("This player has no rating to give back to.");
    }
    const long long amount = -delta;
    const long long before = to_ll(rows.front().columns[0]);
    const long long after = before + amount;

    // Added to what the rating is NOW (not set to a number worked out
    // earlier), so a map scored a moment ago is never undone by this.
    if (!database_.execute("UPDATE " + table + " SET skill_rating = skill_rating + ?, last_updated = ?"
                           " WHERE steam_id = ?",
                           {amount, now, target})) {
        return fail("");
    }
    if (!database_.execute("INSERT INTO elo_refunds (match_id, steam_id, amount, mode, given_by, reason,"
                           " rating_before, rating_after, created_at) VALUES (?,?,?,?,?,?,?,?,?)",
                           {matchId, target, amount, mode, actor, reason, before, after, now})) {
        return fail("");
    }
    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }

    rows.clear();
    if (database_.query("SELECT " CS_SHOWN_NAME("p") " FROM players p WHERE p.steam_id = ?", {target}, rows) &&
        !rows.empty() && !rows.front().columns.empty()) {
        doneOut.playerName = rows.front().columns[0].value_or("");
    }
    doneOut.amount = static_cast<int>(amount);
    doneOut.ratingBefore = static_cast<int>(before);
    doneOut.ratingAfter = static_cast<int>(after);
    doneOut.mode = mode;
    doneOut.mapName = mapName;
    return true;
}

}  // namespace cs
