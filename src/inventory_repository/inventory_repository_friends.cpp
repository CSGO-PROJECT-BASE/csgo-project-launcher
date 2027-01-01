// ---------------------------------------------------------------------------
// Friend requests and friend lists.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

namespace cs {

// ---------------------------------------------------------------------------
// Friends
// ---------------------------------------------------------------------------

// Creates a pending request from -> to. When the reverse request is already
// pending it is accepted instead (both wanted the link).
bool InventoryRepository::send_friend_request(unsigned long long fromSteamId, unsigned long long toSteamId,
                                              std::string& errorOut)
{
    errorOut.clear();
    if (fromSteamId == 0 || toSteamId == 0 || fromSteamId == toSteamId) {
        errorOut = "You cannot send a friend request to yourself.";
        return false;
    }

    std::vector<DbRow> rows;
    if (!database_.query("SELECT 1 FROM players WHERE steam_id = ?", {toSteamId}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (rows.empty()) {
        errorOut = "That player has not registered with the community yet.";
        return false;
    }
    // A block runs both ways for requests too. One message for either
    // direction, on purpose (see create_trade).
    if (blocked_either_way(fromSteamId, toSteamId)) {
        errorOut = "You cannot send a friend request to that player.";
        return false;
    }

    // Existing relationship from our side?
    rows.clear();
    if (!database_.query("SELECT status FROM friends WHERE steam_id = ? AND friend_steam_id = ?",
                         {fromSteamId, toSteamId}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (!rows.empty()) {
        errorOut = to_int(rows.front().columns[0]) == 1
            ? "You are already friends with that player."
            : "A friend request is already pending for that player.";
        return false;
    }

    // Reverse request already pending? Accept it — both players want the link.
    rows.clear();
    if (!database_.query("SELECT status FROM friends WHERE steam_id = ? AND friend_steam_id = ? AND status = 0",
                         {toSteamId, fromSteamId}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (!rows.empty()) {
        return accept_friend_request(fromSteamId, toSteamId, errorOut);
    }

    if (!database_.execute("INSERT INTO friends (steam_id, friend_steam_id, status, added_at) VALUES (?,?,0,?)",
                           {fromSteamId, toSteamId, static_cast<long long>(std::time(nullptr))})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Accepts the pending request fromSteamId -> ownerSteamId (reciprocal accepted
// rows are written for both players).
bool InventoryRepository::accept_friend_request(unsigned long long ownerSteamId, unsigned long long fromSteamId,
                                                std::string& errorOut)
{
    errorOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT 1 FROM friends WHERE steam_id = ? AND friend_steam_id = ? AND status = 0",
                         {fromSteamId, ownerSteamId}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (rows.empty()) {
        errorOut = "That friend request is no longer available.";
        return false;
    }

    const long long now = static_cast<long long>(std::time(nullptr));
    if (!database_.begin_transaction()) {
        errorOut = database_.last_error();
        return false;
    }
    if (!database_.execute("UPDATE friends SET status = 1, added_at = ? WHERE steam_id = ? AND friend_steam_id = ?",
                           {now, fromSteamId, ownerSteamId}) ||
        !database_.execute(
            "INSERT INTO friends (steam_id, friend_steam_id, status, added_at) VALUES (?,?,1,?) "
            "ON DUPLICATE KEY UPDATE status = 1, added_at = VALUES(added_at)",
            {ownerSteamId, fromSteamId, now})) {
        errorOut = database_.last_error();
        database_.rollback();
        return false;
    }
    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Deletes the relationship in both directions: declines an incoming request,
// cancels an outgoing one, or removes an accepted friend.
bool InventoryRepository::remove_friend_link(unsigned long long ownerSteamId, unsigned long long otherSteamId,
                                             std::string& errorOut)
{
    errorOut.clear();
    if (!database_.execute(
            "DELETE FROM friends WHERE (steam_id = ? AND friend_steam_id = ?) OR (steam_id = ? AND friend_steam_id = ?)",
            {ownerSteamId, otherSteamId, otherSteamId, ownerSteamId})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Everything the friends tab needs for one player: accepted friends plus pending
// requests in both directions.
bool InventoryRepository::list_friend_links(unsigned long long steamId64, std::vector<FriendLinkRow>& linksOut)
{
    linksOut.clear();

    // Rows we own: accepted friends (state 1) and outgoing requests (state 3).
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT f.friend_steam_id, " CS_SHOWN_NAME("p") ", f.status, f.added_at, p.last_seen_at "
            "FROM friends f JOIN players p ON p.steam_id = f.friend_steam_id "
            "WHERE f.steam_id = ? ORDER BY " CS_SHOWN_NAME("p"),
            {steamId64}, rows)) {
        return false;
    }
    for (const auto& row : rows) {
        FriendLinkRow link;
        link.steamId = to_ull(row.columns[0]);
        link.persona = row.columns[1].value_or("");
        link.state = to_int(row.columns[2]) == 1 ? 1 : 3;
        link.addedAt = static_cast<std::time_t>(to_ll(row.columns[3]));
        link.lastSeenAt = static_cast<std::time_t>(to_ll(row.columns[4]));
        linksOut.push_back(std::move(link));
    }

    // Incoming pending requests (state 2). Accepted reciprocal rows are
    // already covered above, so only status 0 is fetched here.
    rows.clear();
    if (!database_.query(
            "SELECT f.steam_id, " CS_SHOWN_NAME("p") ", f.added_at, p.last_seen_at "
            "FROM friends f JOIN players p ON p.steam_id = f.steam_id "
            "WHERE f.friend_steam_id = ? AND f.status = 0 ORDER BY f.added_at DESC",
            {steamId64}, rows)) {
        return false;
    }
    for (const auto& row : rows) {
        FriendLinkRow link;
        link.steamId = to_ull(row.columns[0]);
        link.persona = row.columns[1].value_or("");
        link.state = 2;
        link.addedAt = static_cast<std::time_t>(to_ll(row.columns[2]));
        link.lastSeenAt = static_cast<std::time_t>(to_ll(row.columns[3]));
        linksOut.push_back(std::move(link));
    }
    return true;
}

// Public friends list: ACCEPTED links only, in both directions. Deliberately
// narrower than list_friend_links() — pending requests (incoming or outgoing)
// are private to the two players involved and must never leak onto somebody
// else's profile page. Every returned row therefore has state == 1.
bool InventoryRepository::list_public_friends(unsigned long long steamId64,
                                              std::vector<FriendLinkRow>& linksOut)
{
    linksOut.clear();

    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT f.friend_steam_id, " CS_SHOWN_NAME("p") ", f.added_at, p.last_seen_at "
            "FROM friends f JOIN players p ON p.steam_id = f.friend_steam_id "
            "WHERE f.steam_id = ? AND f.status = 1 ORDER BY " CS_SHOWN_NAME("p"),
            {steamId64}, rows)) {
        return false;
    }
    for (const auto& row : rows) {
        FriendLinkRow link;
        link.steamId = to_ull(row.columns[0]);
        link.persona = row.columns[1].value_or("");
        link.state = 1;
        link.addedAt = static_cast<std::time_t>(to_ll(row.columns[2]));
        link.lastSeenAt = static_cast<std::time_t>(to_ll(row.columns[3]));
        linksOut.push_back(std::move(link));
    }
    return true;
}

}  // namespace cs
