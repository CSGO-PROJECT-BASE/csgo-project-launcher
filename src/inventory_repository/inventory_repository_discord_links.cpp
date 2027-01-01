// ---------------------------------------------------------------------------
// Which Discord account belongs to which player.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

namespace cs {

// ---------------------------------------------------------------------------
// Discord links (player_discord, 11 Nov 2026)
// ---------------------------------------------------------------------------

// Saves a link the Discord bot confirmed: id, name, last confirmed now, and
// clears any unlinked mark. linked_at is kept while the same Discord account
// stays linked and starts again when it changes or comes back.
bool InventoryRepository::upsert_player_discord(unsigned long long steamId, unsigned long long discordUserId,
                                                const std::string& discordUsername, std::time_t now)
{
    if (steamId == 0 || discordUserId == 0) {
        return false;
    }
    // linked_at is worked out FIRST, while discord_user_id and unlinked_at
    // still hold the old row's values (MariaDB applies these left to right).
    return database_.execute(
        "INSERT INTO player_discord (steam_id, discord_user_id, discord_username, linked_at,"
        " last_confirmed_at, unlinked_at) VALUES (?,?,?,?,?,0)"
        " ON DUPLICATE KEY UPDATE"
        " linked_at = IF(unlinked_at <> 0 OR discord_user_id <> VALUES(discord_user_id),"
        " VALUES(linked_at), linked_at),"
        " discord_user_id = VALUES(discord_user_id),"
        " discord_username = VALUES(discord_username),"
        " last_confirmed_at = VALUES(last_confirmed_at),"
        " unlinked_at = 0",
        {steamId, discordUserId, discordUsername, static_cast<long long>(now), static_cast<long long>(now)});
}

bool InventoryRepository::mark_player_discord_unlinked(unsigned long long steamId, std::time_t now)
{
    return database_.execute(
        "UPDATE player_discord SET unlinked_at = ? WHERE steam_id = ? AND unlinked_at = 0",
        {static_cast<long long>(now), steamId});
}

// A player's saved Discord link.
bool InventoryRepository::get_player_discord(unsigned long long steamId, PlayerDiscordRow& rowOut, bool& foundOut)
{
    rowOut = PlayerDiscordRow();
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT steam_id, discord_user_id, discord_username, linked_at, last_confirmed_at, unlinked_at"
            " FROM player_discord WHERE steam_id = ?",
            {steamId}, rows)) {
        return false;
    }
    if (rows.empty()) {
        return true;
    }
    const DbRow& row = rows.front();
    rowOut.steamId = to_ull(row.columns[0]);
    const unsigned long long discordId = to_ull(row.columns[1]);
    rowOut.discordUserId = discordId == 0 ? std::string() : std::to_string(discordId);
    rowOut.discordUsername = row.columns[2].value_or("");
    rowOut.linkedAt = static_cast<std::time_t>(to_ll(row.columns[3]));
    rowOut.lastConfirmedAt = static_cast<std::time_t>(to_ll(row.columns[4]));
    rowOut.unlinkedAt = static_cast<std::time_t>(to_ll(row.columns[5]));
    foundOut = true;
    return true;
}

// Steam ids whose saved link is not marked unlinked.
bool InventoryRepository::list_linked_player_discord(std::vector<unsigned long long>& steamIdsOut)
{
    steamIdsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT steam_id FROM player_discord WHERE unlinked_at = 0", {}, rows)) {
        return false;
    }
    steamIdsOut.reserve(rows.size());
    for (const auto& row : rows) {
        steamIdsOut.push_back(to_ull(row.columns[0]));
    }
    return true;
}

}  // namespace cs
