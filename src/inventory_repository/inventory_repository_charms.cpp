// ---------------------------------------------------------------------------
// Charms and sticker slabs on guns.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

namespace cs {

namespace {

// ---------------------------------------------------------------------------
// Charms and sticker slabs on guns (6 Dec 2026, weapon_charms.hpp)
// ---------------------------------------------------------------------------

const char* const kItemCharmsTable =
    "CREATE TABLE IF NOT EXISTS item_charms ("
    " item_id BIGINT UNSIGNED NOT NULL PRIMARY KEY,"
    " charm_id INT NOT NULL,"
    " sticker_kit INT NOT NULL DEFAULT 0,"
    " placement INT UNSIGNED NOT NULL DEFAULT 0,"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " pattern INT NOT NULL DEFAULT 0"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4";

std::atomic<bool> g_itemCharmsTableReady{false};
}  // namespace

// The table, and (8 Dec 2026) its pattern column on a table made before patterns.
bool InventoryRepository::ensure_item_charms_table(std::string& errorOut)
{
    if (g_itemCharmsTableReady.load()) {
        return true;
    }
    if (!database_.execute(kItemCharmsTable, {})) {
        errorOut = database_.last_error();
        return false;
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE()"
                         " AND TABLE_NAME = 'item_charms' AND COLUMN_NAME = 'pattern'",
                         {}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (rows.empty() || rows.front().columns.empty() || to_ll(rows.front().columns[0]) == 0) {
        if (!database_.execute("ALTER TABLE item_charms ADD COLUMN pattern INT NOT NULL DEFAULT 0", {})) {
            errorOut = database_.last_error();
            return false;
        }
    }
    g_itemCharmsTableReady.store(true);
    return true;
}

// Every charm on a player's guns.
bool InventoryRepository::list_weapon_charms(unsigned long long ownerSteamId64, std::vector<WeaponCharm>& out,
                                             std::string& errorOut)
{
    out.clear();
    errorOut.clear();
    if (ownerSteamId64 == 0) {
        errorOut = "No player was named.";
        return false;
    }
    if (!ensure_item_charms_table(errorOut)) {
        return false;
    }
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT c.item_id, c.charm_id, c.sticker_kit, c.placement, c.pattern FROM item_charms c"
            " JOIN item_instances ii ON ii.item_id = c.item_id"
            " WHERE ii.owner_steam_id = ? AND ii.deleted = 0",
            {ownerSteamId64}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() < 4) {
            continue;
        }
        WeaponCharm charm;
        charm.itemId = to_ll(row.columns[0]);
        charm.charmId = to_int(row.columns[1]);
        charm.stickerKit = to_int(row.columns[2]);
        charm.placement = static_cast<std::uint32_t>(to_ull(row.columns[3]) & 0xFFFFFFFFULL);
        charm.pattern = row.columns.size() >= 5 ? to_int(row.columns[4]) : 0;
        if (charm.itemId > 0 && weapon_charm_known(charm.charmId)) {
            out.push_back(charm);
        }
    }
    return true;
}

// The charms on these items.
bool InventoryRepository::list_item_charms(const std::vector<long long>& itemIds, std::vector<WeaponCharm>& out,
                                           std::string& errorOut)
{
    out.clear();
    errorOut.clear();
    std::string in;
    std::vector<DbValue> params;
    for (const long long itemId : itemIds) {
        if (itemId <= 0) {
            continue;
        }
        if (params.size() >= kItemCharmsMost) {
            break;
        }
        in += in.empty() ? "?" : ",?";
        params.emplace_back(static_cast<unsigned long long>(itemId));
    }
    if (params.empty()) {
        return true;
    }
    if (!ensure_item_charms_table(errorOut)) {
        return false;
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT c.item_id, c.charm_id, c.sticker_kit, c.placement, c.pattern FROM item_charms c"
                         " WHERE c.item_id IN (" + in + ")",
                         params, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() < 4) {
            continue;
        }
        WeaponCharm charm;
        charm.itemId = to_ll(row.columns[0]);
        charm.charmId = to_int(row.columns[1]);
        charm.stickerKit = to_int(row.columns[2]);
        charm.placement = static_cast<std::uint32_t>(to_ull(row.columns[3]) & 0xFFFFFFFFULL);
        charm.pattern = row.columns.size() >= 5 ? to_int(row.columns[4]) : 0;
        if (charm.itemId > 0 && weapon_charm_known(charm.charmId)) {
            out.push_back(charm);
        }
    }
    return true;
}

// Puts a charm on a gun and pays for it, in one go.
bool InventoryRepository::apply_weapon_charm(unsigned long long ownerSteamId64, const CharmApply& request,
                                             CharmApplyResult& resultOut, std::string& errorOut)
{
    resultOut = CharmApplyResult{};
    errorOut.clear();
    if (ownerSteamId64 == 0 || request.weaponItemId <= 0) {
        errorOut = "No gun was named.";
        return false;
    }
    if (request.charmId != 0 && !weapon_charm_known(request.charmId)) {
        errorOut = "There is no such charm.";
        return false;
    }
    // The placement through its own packing: only a spot the studio could
    // make is stored, whatever a launcher sends.
    std::uint32_t placement = 0;
    if (request.placement != 0) {
        CharmPlacement::Value where;
        CharmPlacement::Decode(request.placement, where);
        placement = CharmPlacement::Encode(where);
    }
    // a CS2 charm's pattern (8 Dec 2026): 0 to 100000; nothing else has one
    const int pattern = weapon_charm_has_pattern(request.charmId)
        ? static_cast<int>((std::max)(0, (std::min)(request.pattern, 100000))) : 0;
    if (!ensure_item_charms_table(errorOut)) {
        return false;
    }

    if (!database_.begin_transaction()) {
        errorOut = database_.last_error();
        return false;
    }
    const auto fail = [this, &errorOut](const std::string& why) {
        database_.rollback();
        if (errorOut.empty()) {
            errorOut = why.empty() ? database_.last_error() : why;
        }
        return false;
    };
    const long long now = static_cast<long long>(std::time(nullptr));
    const auto definition_index = [](const DbRow& row, std::size_t defColumn, std::size_t nameColumn) {
        int defIndex = row.columns.size() > defColumn && row.columns[defColumn].has_value()
            ? to_int(row.columns[defColumn]) : 0;
        if (defIndex == 0 && row.columns.size() > nameColumn) {
            if (const ItemCatalogEntry* entry = find_catalog_entry(row.columns[nameColumn].value_or(""))) {
                defIndex = entry->defIndex;
            }
        }
        return defIndex;
    };
    const auto in_storage_unit = [](const DbRow& row, std::size_t column) {
        return row.columns.size() > column && row.columns[column].has_value() && !row.columns[column]->empty()
            && to_ull(row.columns[column]) != 0;
    };
    const unsigned long long weaponId = static_cast<unsigned long long>(request.weaponItemId);

    // ---- the gun, locked ------------------------------------------------------
    {
        std::vector<DbRow> rows;
        if (!database_.query(
                "SELECT ii.owner_steam_id, ii.deleted, inv.storage_unit_id, d.item_type, d.def_index, d.display_name"
                " FROM item_instances ii"
                " LEFT JOIN inventories inv ON inv.item_id = ii.item_id"
                " LEFT JOIN item_definitions d ON d.definition_id = ii.definition_id"
                " WHERE ii.item_id = ? FOR UPDATE",
                {weaponId}, rows)) {
            return fail("");
        }
        if (rows.empty() || rows.front().columns.size() < 6 || to_ull(rows.front().columns[0]) != ownerSteamId64
            || to_ll(rows.front().columns[1]) != 0) {
            return fail("That gun is not yours, or is already gone.");
        }
        const DbRow& row = rows.front();
        if (in_storage_unit(row, 2)) {
            return fail("Take the gun out of its storage unit first.");
        }
        const int itemType = row.columns[3].has_value() ? to_int(row.columns[3]) : 0;
        const int defIndex = definition_index(row, 4, 5);
        if (itemType != static_cast<int>(InventoryItemType::Skin) || defIndex <= 0 || defIndex >= 500) {
            return fail("Charms only go on guns.");
        }
    }

    // ---- what it has now ----------------------------------------------------------
    WeaponCharm existing;
    bool have = false;
    {
        std::vector<DbRow> rows;
        if (!database_.query("SELECT charm_id, sticker_kit, placement, pattern FROM item_charms WHERE item_id = ? FOR UPDATE",
                             {weaponId}, rows)) {
            return fail("");
        }
        if (!rows.empty() && rows.front().columns.size() >= 3) {
            existing.itemId = request.weaponItemId;
            existing.charmId = to_int(rows.front().columns[0]);
            existing.stickerKit = to_int(rows.front().columns[1]);
            existing.placement = static_cast<std::uint32_t>(to_ull(rows.front().columns[2]) & 0xFFFFFFFFULL);
            existing.pattern = rows.front().columns.size() >= 4 ? to_int(rows.front().columns[3]) : 0;
            have = weapon_charm_known(existing.charmId);
        }
    }

    unsigned long long consume = 0;
    int kit = 0;
    long long price = 0;
    if (request.charmId == 0) {
        if (!have) {
            return fail("That gun has no charm on it.");
        }
        if (!database_.execute("DELETE FROM item_charms WHERE item_id = ?", {weaponId})) {
            return fail("");
        }
        resultOut.charm.itemId = request.weaponItemId;
    } else {
        // the same charm moved (no new sticker, the same pattern): free
        const bool move = have && existing.charmId == request.charmId && request.stickerItemId <= 0
            && (request.charmId != CharmPlacement::StickerSlab || request.stickerKit == 0
                || request.stickerKit == existing.stickerKit)
            && (!weapon_charm_has_pattern(request.charmId) || pattern == existing.pattern);
        if (move) {
            kit = existing.stickerKit;
        } else if (!weapon_charm_sold(request.charmId)) {
            return fail("That charm is not sold any more.");
        } else if (request.charmId != CharmPlacement::StickerSlab) {
            // a CS2 charm: the host's price for that pattern (8 Dec 2026), else its list price
            price = request.priceCents > 0 ? request.priceCents : weapon_charm_price_cents(request.charmId);
        } else {
            if (request.stickerItemId <= 0) {
                return fail("Pick the sticker that goes in the slab.");
            }
            std::vector<DbRow> rows;
            if (!database_.query(
                    "SELECT ii.owner_steam_id, ii.deleted, inv.storage_unit_id, d.item_type, d.def_index, d.display_name,"
                    " ii.origin"
                    " FROM item_instances ii"
                    " LEFT JOIN inventories inv ON inv.item_id = ii.item_id"
                    " LEFT JOIN item_definitions d ON d.definition_id = ii.definition_id"
                    " WHERE ii.item_id = ? FOR UPDATE",
                    {static_cast<unsigned long long>(request.stickerItemId)}, rows)) {
                return fail("");
            }
            if (rows.empty() || rows.front().columns.size() < 6 || to_ull(rows.front().columns[0]) != ownerSteamId64
                || to_ll(rows.front().columns[1]) != 0) {
                return fail("That sticker is not yours, or is already gone.");
            }
            const DbRow& row = rows.front();
            if (in_storage_unit(row, 2)) {
                return fail("Take the sticker out of its storage unit first.");
            }
            const int itemType = row.columns[3].has_value() ? to_int(row.columns[3]) : 0;
            const std::string name = row.columns[5].value_or("");
            if (itemType != static_cast<int>(InventoryItemType::Sticker)
                && inventory_item_type_from_name(name) != InventoryItemType::Sticker) {
                return fail("Only a sticker goes in a sticker slab.");
            }
            kit = definition_index(row, 4, 5);
            if (kit <= 0) {
                return fail("The host does not know that sticker's kit.");
            }
            if (request.stickerKit != 0 && request.stickerKit != kit) {
                return fail("That is not the sticker that was picked. Reload and try again.");
            }
            // (7 Dec 2026) a slab is only made from a sticker the player opened or traded for: one bought
            // from the shop counts only once it has come to them from someone else
            if (row.columns.size() >= 7 && row.columns[6].value_or("") == "purchased") {
                std::vector<DbRow> handed;
                if (!database_.query(
                        "SELECT 1 FROM ownership_history WHERE item_id = ? AND new_owner = ? AND previous_owner <> new_owner"
                        " LIMIT 1",
                        {static_cast<unsigned long long>(request.stickerItemId), ownerSteamId64}, handed)) {
                    return fail("");
                }
                if (handed.empty()) {
                    return fail("Stickers bought from the shop cannot go in a slab. Use one you opened or traded for.");
                }
            }
            // (7 Dec 2026) the slab costs a flat 5 pounds and the sticker is used up in it
            consume = static_cast<unsigned long long>(request.stickerItemId);
            price = kCharmSlabFeeCents;
        }

        // ---- nothing here may be promised to a trade -------------------------------
        {
            std::string in = "?";
            std::vector<DbValue> params{weaponId};
            if (consume != 0) {
                in += ",?";
                params.emplace_back(consume);
            }
            std::vector<DbRow> rows;
            if (!database_.query(
                    "SELECT 1 FROM trade_items ti JOIN trade_history th ON th.trade_id = ti.trade_id"
                    " WHERE " + pending_trade_sql("th", static_cast<std::time_t>(now)) +
                    " AND ti.item_id IN (" + in + ") LIMIT 1",
                    params, rows)) {
                return fail("");
            }
            if (!rows.empty()) {
                return fail("That gun or sticker is part of a pending trade offer. Cancel the offer first.");
            }
        }

        // ---- the wallet: the host's price, once per request key ------------------
        if (price > 0) {
            if (request.requestKey.empty() || request.requestKey.size() > 48) {
                return fail("The request had no key. Close the studio and try again.");
            }
            const std::string note = std::string(weapon_charm_name(request.charmId)) + " on item "
                + std::to_string(request.weaponItemId);
            if (!database_.execute(
                    "INSERT IGNORE INTO wallet_ledger"
                    " (steam_id, delta_cents, balance_after, reason, ref_key, actor_steam_id, note, created_at)"
                    " VALUES (?,?,?,?,?,?,?,?)",
                    {ownerSteamId64, -price, 0LL, std::string("charm_purchase"),
                     std::string("charm:") + request.requestKey, ownerSteamId64, cut_utf8_bytes(note, 255), now})) {
                return fail("");
            }
            if (database_.affected_rows() == 0) {
                // Already done by an earlier send of this very request: the
                // charm is on and paid for once. Answer with what the gun has.
                database_.rollback();
                resultOut.alreadyApplied = true;
                resultOut.charm = have ? existing : WeaponCharm{};
                std::vector<DbRow> rows;
                if (database_.query("SELECT charm_id, sticker_kit, placement, pattern FROM item_charms WHERE item_id = ?",
                                    {weaponId}, rows) && !rows.empty() && rows.front().columns.size() >= 3) {
                    resultOut.charm.itemId = request.weaponItemId;
                    resultOut.charm.charmId = to_int(rows.front().columns[0]);
                    resultOut.charm.stickerKit = to_int(rows.front().columns[1]);
                    resultOut.charm.placement = static_cast<std::uint32_t>(to_ull(rows.front().columns[2]) & 0xFFFFFFFFULL);
                    resultOut.charm.pattern = rows.front().columns.size() >= 4 ? to_int(rows.front().columns[3]) : 0;
                }
                return true;
            }
            const unsigned long long entryId = database_.last_insert_id();
            std::vector<DbRow> rows;
            if (!database_.query("SELECT wallet_balance_cents FROM players WHERE steam_id=? FOR UPDATE",
                                 {ownerSteamId64}, rows)) {
                return fail("");
            }
            if (rows.empty()) {
                return fail("That player is not registered on this backend.");
            }
            const long long before = to_ll(rows.front().columns[0]);
            if (before < price) {
                return fail("Your Wallet does not hold enough for that.");
            }
            const long long after = before - price;
            if (!database_.execute("UPDATE players SET wallet_balance_cents=? WHERE steam_id=?", {after, ownerSteamId64})
                || !database_.execute("UPDATE wallet_ledger SET balance_after=? WHERE entry_id=?", {after, entryId})) {
                return fail("");
            }
            resultOut.walletAfterCents = after;
            resultOut.chargedCents = price;
        }

        // ---- the sticker is used up ---------------------------------------------------
        if (consume != 0) {
            const std::vector<DbValue> one{consume};
            if (!database_.execute("DELETE FROM inventories WHERE item_id = ?", one) ||
                !database_.execute("DELETE FROM item_stickers WHERE item_id = ?", one) ||
                !database_.execute("DELETE FROM player_loadouts WHERE item_id = ?", one) ||
                !database_.execute("UPDATE item_instances SET deleted=1 WHERE item_id = ?", one) ||
                !database_.execute(
                    "INSERT INTO ownership_history (item_id, previous_owner, new_owner, changed_at, reason)"
                    " VALUES (?,?,?,?,?)",
                    {consume, ownerSteamId64, ownerSteamId64, now, std::string("consumed_slab")})) {
                return fail("");
            }
            resultOut.consumedItemId = static_cast<long long>(consume);
        }

        // ---- the charm goes on ------------------------------------------------------
        if (!database_.execute(
                "INSERT INTO item_charms (item_id, charm_id, sticker_kit, placement, updated_at, pattern) VALUES (?,?,?,?,?,?)"
                " ON DUPLICATE KEY UPDATE charm_id = VALUES(charm_id), sticker_kit = VALUES(sticker_kit),"
                " placement = VALUES(placement), updated_at = VALUES(updated_at), pattern = VALUES(pattern)",
                {weaponId, static_cast<long long>(request.charmId), static_cast<long long>(kit),
                 static_cast<unsigned long long>(placement), now, static_cast<long long>(pattern)})) {
            return fail("");
        }
        resultOut.charm.itemId = request.weaponItemId;
        resultOut.charm.charmId = request.charmId;
        resultOut.charm.stickerKit = kit;
        resultOut.charm.placement = placement;
        resultOut.charm.pattern = pattern;
    }

    if (!database_.execute("UPDATE players SET inventory_version = inventory_version + 1 WHERE steam_id=?",
                           {ownerSteamId64})) {
        return fail("");
    }
    std::vector<DbRow> versionRows;
    if (!database_.query("SELECT inventory_version FROM players WHERE steam_id=?", {ownerSteamId64}, versionRows)
        || versionRows.empty()) {
        return fail("");
    }
    resultOut.inventoryVersion = to_int(versionRows.front().columns[0]);
    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

}  // namespace cs
