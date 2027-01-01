// ---------------------------------------------------------------------------
// Changing items one at a time: giving, deleting, restoring, sticker crafting, ownership history.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

namespace cs {

namespace {

// D7: server-minted idempotency uid for rows the host itself originates
// (admin spawns) — the recipient's launcher adopts it on the next load.
std::string generate_server_uid()
{
    static std::mt19937_64 rng{ std::random_device{}() };
    char buffer[33];
    std::snprintf(buffer, sizeof(buffer), "%016llx%016llx",
        static_cast<unsigned long long>(rng()), static_cast<unsigned long long>(rng()));
    return std::string(buffer, 32);
}

}  // namespace

// Removes items, many in one go, and writes down why.
bool InventoryRepository::delete_items(unsigned long long ownerSteamId64,
                                       const std::vector<long long>& dbItemIds,
                                       const std::string& reason,
                                       int& deletedCountOut,
                                       int& inventoryVersionOut,
                                       std::string& errorOut)
{
    deletedCountOut = 0;
    inventoryVersionOut = 0;
    errorOut.clear();

    std::vector<unsigned long long> ids;
    {
        std::set<unsigned long long> seen;
        for (long long dbItemId : dbItemIds) {
            if (dbItemId > 0 && seen.insert(static_cast<unsigned long long>(dbItemId)).second) {
                ids.push_back(static_cast<unsigned long long>(dbItemId));
            }
        }
    }
    if (ids.empty()) {
        errorOut = "Nothing to delete.";
        return false;
    }

    // BATCHED (M22, 2026-09-06). The first version ran seven statements per
    // item; a Clear Inventory of a thousand items was seven thousand round
    // trips, took 15 s, and the launcher's 8 s call timed out -- so the
    // launcher reported "the response was incomplete" for a clear the host
    // had in fact committed, kept its local copies, and refused the player's
    // second press with "already gone". Everything below is one statement
    // per chunk of ids.
    constexpr std::size_t kChunk = 400;
    const auto placeholders = [](std::size_t count) {
        std::string list;
        list.reserve(count * 2);
        for (std::size_t i = 0; i < count; ++i) {
            list += i == 0 ? "?" : ",?";
        }
        return list;
    };
    const auto chunk_params = [](const std::vector<unsigned long long>& all, std::size_t from,
                                 std::size_t to) {
        std::vector<DbValue> params;
        params.reserve(to - from);
        for (std::size_t i = from; i < to; ++i) {
            params.emplace_back(all[i]);
        }
        return params;
    };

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

    // Ownership and liveness, under FOR UPDATE so a trade or a mint that is
    // consuming the same row at this moment serialises against us.
    //
    // Three outcomes per id. Live and this player's: deleted below. This
    // player's but ALREADY deleted: skipped and counted -- the launcher's
    // plan came from its own list, which can be a few seconds stale (the
    // very case above: a clear whose answer was lost), and refusing the whole
    // batch for a row that is already in the state the caller asked for
    // helps nobody. Somebody else's, or unknown: the whole batch is refused,
    // because a launcher naming rows it does not own is the one thing this
    // must never act on.
    std::vector<unsigned long long> live;
    std::vector<unsigned long long> unitIds;
    int alreadyGone = 0;
    for (std::size_t from = 0; from < ids.size(); from += kChunk) {
        const std::size_t to = std::min(ids.size(), from + kChunk);
        std::vector<DbRow> rows;
        if (!database_.query(
                "SELECT ii.item_id, ii.owner_steam_id, ii.deleted, inv.storage_unit_id, ii.locked, d.item_type"
                " FROM item_instances ii"
                " LEFT JOIN inventories inv ON inv.item_id = ii.item_id"
                " LEFT JOIN item_definitions d ON d.definition_id = ii.definition_id"
                " WHERE ii.item_id IN (" + placeholders(to - from) + ") FOR UPDATE",
                chunk_params(ids, from, to), rows)) {
            return fail("");
        }
        if (rows.size() != to - from) {
            return fail("One of those items is not yours, or is already gone.");
        }
        for (const DbRow& row : rows) {
            if (row.columns.size() < 4 || to_ull(row.columns[1]) != ownerSteamId64) {
                return fail("One of those items is not yours, or is already gone.");
            }
            if (to_ll(row.columns[2]) != 0) {
                ++alreadyGone;
                continue;
            }
            // M23: a Clear never takes a locked row, whatever the launcher's
            // plan said -- the padlock is on the row now, and this is the
            // host's own reading of it. The padlock's promise is "Clear
            // Inventory will spare this", nothing wider: an explicit Delete
            // of a locked item is a deliberate act and goes through.
            if ((reason == "player_clear" || reason == "player_clear_under") && row.columns.size() > 4 && to_ll(row.columns[4]) != 0) {
                ++alreadyGone;
                continue;
            }
            // A Clear never takes a CASE either (item_type 4): a case is an
            // unopened drop, not clutter, and the launcher's plan spares them
            // as well -- this is the host's own reading of the same rule. An
            // explicit Delete of a selected case still goes through.
            if ((reason == "player_clear" || reason == "player_clear_under") && row.columns.size() > 5 &&
                row.columns[5].has_value() && to_ll(row.columns[5]) == 4) {
                ++alreadyGone;
                continue;
            }
            live.push_back(to_ull(row.columns[0]));
            const unsigned long long unitId =
                row.columns[3].has_value() && !row.columns[3]->empty() ? to_ull(row.columns[3]) : 0;
            if (unitId != 0) {
                unitIds.push_back(unitId);
            }
        }
    }

    // A STORAGE UNIT GOES WITH ITS CONTENTS, AND ITS CONTENTS GO WITH IT.
    //
    // The launcher's plan lists a unit and, when it knows them, the items
    // inside it. When it does not know them all -- rows it never held a db
    // id for, or a unit whose contents the game moved after the last import
    // -- the unit was deleted here and its contents were not, leaving them
    // linked to a unit that no longer exists. The next save then set their
    // storage_unit_id to NULL (the casket no longer resolves) and the player
    // watched a Clear Inventory "pull items out of" a storage unit. So the
    // expansion happens HERE, from the host's own links: every live content
    // of a unit being deleted is deleted with it.
    //
    // And the other way round, for a Clear: a padlocked item inside a unit
    // keeps the unit. The padlock's promise is that Clear spares the item,
    // and an item whose home was deleted is not spared -- it was found loose
    // on the floor afterwards. The whole unit is kept as it is, contents and
    // all, which is the one outcome nobody has to think about.
    {
        std::unordered_set<unsigned long long> liveSet(live.begin(), live.end());
        std::vector<unsigned long long> spared;
        for (std::size_t from = 0; from < live.size(); from += kChunk) {
            const std::size_t to = std::min(live.size(), from + kChunk);
            std::vector<DbRow> unitRows;
            if (!database_.query(
                    "SELECT storage_unit_id, casket_item_id FROM storage_units"
                    " WHERE casket_item_id IN (" + placeholders(to - from) + ")",
                    chunk_params(live, from, to), unitRows)) {
                return fail("");
            }
            for (const DbRow& unitRow : unitRows) {
                const unsigned long long storageUnitId = to_ull(unitRow.columns[0]);
                const unsigned long long casketItemId = to_ull(unitRow.columns[1]);
                std::vector<DbRow> contentRows;
                if (!database_.query(
                        "SELECT ii.item_id, ii.locked FROM inventories inv"
                        " JOIN item_instances ii ON ii.item_id = inv.item_id"
                        " WHERE inv.storage_unit_id = ? AND ii.owner_steam_id = ? AND ii.deleted = 0"
                        " FOR UPDATE",
                        {storageUnitId, ownerSteamId64}, contentRows)) {
                    return fail("");
                }
                bool holdsLocked = false;
                if (reason == "player_clear" || reason == "player_clear_under") {
                    for (const DbRow& contentRow : contentRows) {
                        if (to_ll(contentRow.columns[1]) != 0) {
                            holdsLocked = true;
                            break;
                        }
                    }
                }
                if (holdsLocked) {
                    // The unit and everything in it stay. Anything of its
                    // contents the plan named comes back out of `live` too.
                    spared.push_back(casketItemId);
                    for (const DbRow& contentRow : contentRows) {
                        spared.push_back(to_ull(contentRow.columns[0]));
                    }
                    continue;
                }
                for (const DbRow& contentRow : contentRows) {
                    const unsigned long long contentId = to_ull(contentRow.columns[0]);
                    if (liveSet.insert(contentId).second) {
                        live.push_back(contentId);
                    }
                }
            }
        }
        if (!spared.empty()) {
            const std::unordered_set<unsigned long long> sparedSet(spared.begin(), spared.end());
            live.erase(std::remove_if(live.begin(), live.end(),
                                      [&sparedSet](unsigned long long id) { return sparedSet.count(id) != 0; }),
                       live.end());
            alreadyGone += static_cast<int>(spared.size());
        }
    }

    if (live.empty()) {
        // Everything named is already gone, and it was this player's: the
        // state the caller asked for already holds. Not an error -- the
        // launcher drops its stale copies on this answer.
        std::vector<DbRow> versionRows;
        if (!database_.query("SELECT inventory_version FROM players WHERE steam_id=?",
                             {ownerSteamId64}, versionRows) || versionRows.empty()) {
            return fail("");
        }
        inventoryVersionOut = to_int(versionRows.front().columns[0]);
        database_.rollback();
        return true;
    }

    // Reserved by a pending trade -- the item itself, or the unit it sits in
    // (a unit trade carries its contents).
    for (std::size_t from = 0; from < live.size(); from += kChunk) {
        const std::size_t to = std::min(live.size(), from + kChunk);
        std::vector<DbRow> rows;
        if (!database_.query(
                "SELECT 1 FROM trade_items ti JOIN trade_history th ON th.trade_id = ti.trade_id"
                " WHERE " + pending_trade_sql("th", std::time(nullptr)) +
                " AND ti.item_id IN (" + placeholders(to - from) + ") LIMIT 1",
                chunk_params(live, from, to), rows)) {
            return fail("");
        }
        if (!rows.empty()) {
            return fail("One of those items is part of a pending trade offer. Cancel the offer first.");
        }
    }
    for (std::size_t from = 0; from < unitIds.size(); from += kChunk) {
        const std::size_t to = std::min(unitIds.size(), from + kChunk);
        std::vector<DbRow> rows;
        if (!database_.query(
                "SELECT 1 FROM trade_items ti JOIN trade_history th ON th.trade_id = ti.trade_id"
                " WHERE " + pending_trade_sql("th", std::time(nullptr)) + " AND ti.item_id IN ("
                "   SELECT casket_item_id FROM storage_units WHERE storage_unit_id IN (" +
                    placeholders(to - from) + ")) LIMIT 1",
                chunk_params(unitIds, from, to), rows)) {
            return fail("");
        }
        if (!rows.empty()) {
            return fail("One of those items is inside a storage unit that is part of a pending trade offer. "
                        "Cancel the offer first.");
        }
    }

    const long long now = static_cast<long long>(std::time(nullptr));
    for (std::size_t from = 0; from < live.size(); from += kChunk) {
        const std::size_t to = std::min(live.size(), from + kChunk);
        const std::string in = placeholders(to - from);
        if (!database_.execute("DELETE FROM inventories WHERE item_id IN (" + in + ")", chunk_params(live, from, to)) ||
            !database_.execute("DELETE FROM item_stickers WHERE item_id IN (" + in + ")", chunk_params(live, from, to)) ||
            !database_.execute("DELETE FROM player_loadouts WHERE item_id IN (" + in + ")", chunk_params(live, from, to)) ||
            !database_.execute("UPDATE item_instances SET deleted=1 WHERE item_id IN (" + in + ")",
                               chunk_params(live, from, to))) {
            return fail("");
        }
        // Owner -> same owner, the reason carrying the fact -- the same shape
        // a mint's consume writes, so every join to players keeps resolving
        // and the audit can tell a delete from a consume from a lost row.
        std::string insert = "INSERT INTO ownership_history (item_id, previous_owner, new_owner, changed_at, reason) VALUES ";
        std::vector<DbValue> params;
        params.reserve((to - from) * 5);
        const std::string storedReason = cut_utf8_bytes(reason, 32);
        for (std::size_t i = from; i < to; ++i) {
            insert += i == from ? "(?,?,?,?,?)" : ",(?,?,?,?,?)";
            params.emplace_back(live[i]);
            params.emplace_back(ownerSteamId64);
            params.emplace_back(ownerSteamId64);
            params.emplace_back(now);
            params.emplace_back(storedReason);
        }
        if (!database_.execute(insert, params)) {
            return fail("");
        }
    }
    deletedCountOut = static_cast<int>(live.size());
    (void)alreadyGone;

    if (!database_.execute("UPDATE players SET inventory_version = inventory_version + 1 WHERE steam_id=?",
                           {ownerSteamId64})) {
        return fail("");
    }
    std::vector<DbRow> versionRows;
    if (!database_.query("SELECT inventory_version FROM players WHERE steam_id=?",
                         {ownerSteamId64}, versionRows) || versionRows.empty()) {
        return fail("");
    }
    inventoryVersionOut = to_int(versionRows.front().columns[0]);

    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Puts stickers on a gun and uses them up, in one go.
bool InventoryRepository::craft_stickers(unsigned long long ownerSteamId64,
                                         long long weaponItemId,
                                         const std::vector<CraftSticker>& stickers,
                                         const std::vector<int>& scrapeSlots,
                                         CraftResult& resultOut,
                                         std::string& errorOut)
{
    resultOut = CraftResult{};
    errorOut.clear();

    if (ownerSteamId64 == 0 || weaponItemId <= 0) {
        errorOut = "Nothing to craft.";
        return false;
    }
    if (stickers.empty() && scrapeSlots.empty()) {
        errorOut = "Nothing to craft: no sticker was placed or scraped.";
        return false;
    }
    if (stickers.size() > static_cast<std::size_t>(kGcStickerSlots)) {
        errorOut = "A gun holds at most ten stickers.";
        return false;
    }
    std::set<int> scrape;
    for (int slot : scrapeSlots) {
        if (slot < 0 || slot >= kGcStickerSlots || !scrape.insert(slot).second) {
            errorOut = "That sticker slot does not exist.";
            return false;
        }
    }

    // The shape of the request, before any lock is taken: slots in range and
    // distinct, sticker items distinct and never the gun itself, placements
    // inside the ranges the game stores (models.hpp, parse_sticker_placement_values).
    std::vector<CraftSticker> wanted = stickers;
    {
        std::set<int> slots;
        std::set<long long> stickerIds;
        for (CraftSticker& sticker : wanted) {
            if (sticker.slot < 0 || sticker.slot >= kGcStickerSlots) {
                errorOut = "That sticker slot does not exist.";
                return false;
            }
            if (!slots.insert(sticker.slot).second) {
                errorOut = "Two stickers were placed in the same slot.";
                return false;
            }
            if (sticker.stickerItemId <= 0 || sticker.stickerItemId == weaponItemId
                || !stickerIds.insert(sticker.stickerItemId).second) {
                errorOut = "The same sticker was placed twice.";
                return false;
            }
            if (sticker.placement.set) {
                StickerPlacement& p = sticker.placement;
                if (!std::isfinite(p.across) || !std::isfinite(p.up) || !std::isfinite(p.rotate)
                    || !std::isfinite(p.size)) {
                    errorOut = "A sticker placement is not a number.";
                    return false;
                }
                p.across = std::clamp(p.across, -32.0F, 32.0F);
                p.up = std::clamp(p.up, -16.0F, 16.0F);
                p.rotate = std::fmod(p.rotate, 360.0F);
                if (p.rotate < 0.0F) {
                    p.rotate += 360.0F;
                }
                p.size = std::clamp(p.size, 0.5F, 2.0F);
            }
        }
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

    // A row's kit or weapon number: the definition's def_index, or the
    // catalog's when the definition was stored before the catalog knew the
    // item (def_index 0 -- see upsert_definition's COALESCE).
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

    // ---- the gun, locked ---------------------------------------------------
    {
        std::vector<DbRow> rows;
        if (!database_.query(
                "SELECT ii.owner_steam_id, ii.deleted, inv.storage_unit_id, d.item_type, d.def_index, d.display_name"
                " FROM item_instances ii"
                " LEFT JOIN inventories inv ON inv.item_id = ii.item_id"
                " LEFT JOIN item_definitions d ON d.definition_id = ii.definition_id"
                " WHERE ii.item_id = ? FOR UPDATE",
                {static_cast<unsigned long long>(weaponItemId)}, rows)) {
            return fail("");
        }
        if (rows.empty() || rows.front().columns.size() < 6 || to_ull(rows.front().columns[0]) != ownerSteamId64
            || to_ll(rows.front().columns[1]) != 0) {
            return fail("That weapon is not yours, or is already gone.");
        }
        const DbRow& row = rows.front();
        if (in_storage_unit(row, 2)) {
            return fail("Take the weapon out of its storage unit first.");
        }
        const int itemType = row.columns[3].has_value() ? to_int(row.columns[3]) : 0;
        const int defIndex = definition_index(row, 4, 5);
        // Stickers go on guns. Knives are definitions 500 and up, gloves
        // 5000 and up, and nothing else of the type takes a sticker.
        if (itemType != static_cast<int>(InventoryItemType::Skin) || defIndex <= 0 || defIndex >= 500) {
            return fail("Stickers only go on guns.");
        }
    }

    // ---- the gun's stickers as they are -------------------------------------
    resultOut.stickerKits.assign(static_cast<std::size_t>(kGcStickerSlots), 0);
    resultOut.stickerWears.assign(static_cast<std::size_t>(kGcStickerSlots), 0.0F);
    resultOut.stickerPlacements.assign(static_cast<std::size_t>(kGcStickerSlots), StickerPlacement{});
    {
        std::vector<DbRow> rows;
        if (!database_.query(
                "SELECT slot, sticker_def, wear, rotation, offset_x, offset_y, scale FROM item_stickers"
                " WHERE item_id = ? ORDER BY slot",
                {static_cast<unsigned long long>(weaponItemId)}, rows)) {
            return fail("");
        }
        for (const DbRow& row : rows) {
            const int slot = to_int(row.columns[0]);
            if (slot < 0 || slot >= kGcStickerSlots) {
                continue;
            }
            const auto index = static_cast<std::size_t>(slot);
            resultOut.stickerKits[index] = to_int(row.columns[1]);
            resultOut.stickerWears[index] = static_cast<float>(to_double(row.columns[2]));
            resultOut.stickerPlacements[index] = sticker_placement_of(row, 3);
        }
        // What comes off: each named slot must hold a sticker now -- a
        // launcher whose list is stale would otherwise scrape what it never
        // showed. Off first, so a new sticker may take the freed slot.
        for (int slot : scrape) {
            if (resultOut.stickerKits[static_cast<std::size_t>(slot)] == 0) {
                return fail("There is no sticker in slot " + std::to_string(slot + 1) + " to scrape off. Reload and try again.");
            }
            resultOut.stickerKits[static_cast<std::size_t>(slot)] = 0;
            resultOut.stickerWears[static_cast<std::size_t>(slot)] = 0.0F;
            resultOut.stickerPlacements[static_cast<std::size_t>(slot)] = StickerPlacement{};
        }
        for (const CraftSticker& sticker : wanted) {
            if (resultOut.stickerKits[static_cast<std::size_t>(sticker.slot)] != 0) {
                return fail("One of those slots already has a sticker on it.");
            }
        }
    }

    // ---- the sticker items, locked ------------------------------------------
    std::vector<unsigned long long> consume;  // parallel to `wanted`
    std::vector<int> kits;                    // parallel to `wanted`: the host's reading
    consume.reserve(wanted.size());
    kits.reserve(wanted.size());
    if (!wanted.empty()) {
        std::string in;
        std::vector<DbValue> params;
        for (const CraftSticker& sticker : wanted) {
            in += in.empty() ? "?" : ",?";
            params.emplace_back(static_cast<unsigned long long>(sticker.stickerItemId));
        }
        std::vector<DbRow> rows;
        if (!database_.query(
                "SELECT ii.item_id, ii.owner_steam_id, ii.deleted, inv.storage_unit_id, d.item_type, d.def_index,"
                " d.display_name"
                " FROM item_instances ii"
                " LEFT JOIN inventories inv ON inv.item_id = ii.item_id"
                " LEFT JOIN item_definitions d ON d.definition_id = ii.definition_id"
                " WHERE ii.item_id IN (" + in + ") FOR UPDATE",
                params, rows)) {
            return fail("");
        }
        std::unordered_map<unsigned long long, const DbRow*> byId;
        for (const DbRow& row : rows) {
            if (row.columns.size() >= 7) {
                byId.emplace(to_ull(row.columns[0]), &row);
            }
        }
        for (const CraftSticker& sticker : wanted) {
            const auto found = byId.find(static_cast<unsigned long long>(sticker.stickerItemId));
            if (found == byId.end() || to_ull(found->second->columns[1]) != ownerSteamId64
                || to_ll(found->second->columns[2]) != 0) {
                return fail("One of those stickers is not yours, or is already gone.");
            }
            const DbRow& row = *found->second;
            if (in_storage_unit(row, 3)) {
                return fail("Take the stickers out of their storage unit first.");
            }
            const int itemType = row.columns[4].has_value() ? to_int(row.columns[4]) : 0;
            const std::string name = row.columns[6].value_or("");
            if (itemType != static_cast<int>(InventoryItemType::Sticker)
                && inventory_item_type_from_name(name) != InventoryItemType::Sticker) {
                return fail("One of those items is not a sticker.");
            }
            // The kit is the host's reading of the row, and it has to be the
            // one the launcher placed: a stale launcher list could name a row
            // that has since become something else.
            const int kit = definition_index(row, 5, 6);
            if (kit <= 0) {
                return fail("The host does not know that sticker's kit.");
            }
            if (sticker.kit != 0 && sticker.kit != kit) {
                return fail("One of those stickers is not the sticker that was placed. Reload and try again.");
            }
            consume.push_back(static_cast<unsigned long long>(sticker.stickerItemId));
            kits.push_back(kit);
        }
    }

    // ---- nothing here may be promised to a trade ----------------------------
    {
        std::string in = "?";
        std::vector<DbValue> params{static_cast<unsigned long long>(weaponItemId)};
        for (unsigned long long id : consume) {
            in += ",?";
            params.emplace_back(id);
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
            return fail("One of those items is part of a pending trade offer. Cancel the offer first.");
        }
    }

    // ---- the scraped stickers come off -------------------------------------
    for (int slot : scrape) {
        if (!database_.execute("DELETE FROM item_stickers WHERE item_id = ? AND slot = ?",
                               {static_cast<unsigned long long>(weaponItemId), static_cast<long long>(slot)})) {
            return fail("");
        }
    }

    // ---- the stickers go on ---------------------------------------------------
    for (std::size_t i = 0; i < wanted.size(); ++i) {
        const CraftSticker& sticker = wanted[i];
        const auto index = static_cast<std::size_t>(sticker.slot);
        const int kit = kits[i];  // the row's kit, as read under the lock
        const StickerPlacement& p = sticker.placement;
        if (!database_.execute(
                std::string("INSERT INTO item_stickers ") + kStickerInsertColumns + " VALUES " + kStickerInsertValues,
                {static_cast<unsigned long long>(weaponItemId),
                 static_cast<long long>(sticker.slot),
                 static_cast<long long>(kit),
                 0.0,
                 p.set ? static_cast<double>(p.rotate) : 0.0,
                 p.set ? static_cast<double>(p.across) : 0.0,
                 p.set ? static_cast<double>(p.up) : 0.0,
                 p.set ? static_cast<double>(p.size) : 0.0})) {
            return fail("");
        }
        resultOut.stickerKits[index] = kit;
        resultOut.stickerWears[index] = 0.0F;
        resultOut.stickerPlacements[index] = p;
    }

    // ---- the sticker items are used up ------------------------------------------
    //
    // The same four statements a delete and a mint's consume run, and the
    // same ownership_history shape (owner -> same owner, the reason carrying
    // the fact).
    if (!consume.empty()) {
        std::string in;
        std::vector<DbValue> params;
        for (unsigned long long id : consume) {
            in += in.empty() ? "?" : ",?";
            params.emplace_back(id);
        }
        if (!database_.execute("DELETE FROM inventories WHERE item_id IN (" + in + ")", params) ||
            !database_.execute("DELETE FROM item_stickers WHERE item_id IN (" + in + ")", params) ||
            !database_.execute("DELETE FROM player_loadouts WHERE item_id IN (" + in + ")", params) ||
            !database_.execute("UPDATE item_instances SET deleted=1 WHERE item_id IN (" + in + ")", params)) {
            return fail("");
        }
        std::string insert = "INSERT INTO ownership_history (item_id, previous_owner, new_owner, changed_at, reason) VALUES ";
        std::vector<DbValue> history;
        history.reserve(consume.size() * 5);
        for (std::size_t i = 0; i < consume.size(); ++i) {
            insert += i == 0 ? "(?,?,?,?,?)" : ",(?,?,?,?,?)";
            history.emplace_back(consume[i]);
            history.emplace_back(ownerSteamId64);
            history.emplace_back(ownerSteamId64);
            history.emplace_back(now);
            history.emplace_back(std::string("consumed_craft"));
        }
        if (!database_.execute(insert, history)) {
            return fail("");
        }
        for (unsigned long long id : consume) {
            resultOut.consumedItemIds.push_back(static_cast<long long>(id));
        }
    }

    if (!database_.execute("UPDATE players SET inventory_version = inventory_version + 1 WHERE steam_id=?",
                           {ownerSteamId64})) {
        return fail("");
    }
    std::vector<DbRow> versionRows;
    if (!database_.query("SELECT inventory_version FROM players WHERE steam_id=?",
                         {ownerSteamId64}, versionRows) || versionRows.empty()) {
        return fail("");
    }
    resultOut.inventoryVersion = to_int(versionRows.front().columns[0]);

    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Brings back items that were removed by mistake.
bool InventoryRepository::restore_removed_items(unsigned long long owner, const std::string& reason,
                                                long long fromEpoch, long long toEpoch, bool dryRun,
                                                RestoreResult& resultOut, std::string& errorOut)
{
    resultOut = RestoreResult{};
    errorOut.clear();
    if (owner == 0 || toEpoch < fromEpoch) {
        errorOut = "a player and a time window are required";
        return false;
    }
    // The selection: the owner's soft-deleted rows whose delete was recorded
    // in the window with the reason asked for, and that nothing has brought
    // back since (no live inventories link). DISTINCT because a row deleted,
    // restored and deleted again has two history rows.
    std::string sql =
        "SELECT DISTINCT ii.item_id, d.display_name"
        " FROM ownership_history h"
        " JOIN item_instances ii ON ii.item_id = h.item_id"
        " JOIN item_definitions d ON d.definition_id = ii.definition_id"
        " WHERE h.new_owner = ? AND ii.owner_steam_id = ? AND ii.deleted = 1"
        " AND h.changed_at BETWEEN ? AND ?"
        " AND NOT EXISTS (SELECT 1 FROM inventories inv WHERE inv.item_id = ii.item_id)";
    // 7 Oct 2026: THE ROW IN THE WINDOW MUST BE HOW THE ITEM ENDED. The
    // selection matched ANY history row of the item inside the window -- so
    // an item the player was merely GIVEN in the window (minted, traded to
    // them) and that was removed at some other time, for some other reason,
    // came back as well. Only the item's last history row says how it was
    // removed, so that is the row that has to sit in the window.
    sql += " AND h.history_id = (SELECT MAX(h2.history_id) FROM ownership_history h2"
           " WHERE h2.item_id = h.item_id)";
    std::vector<DbValue> params{owner, owner, fromEpoch, toEpoch};
    if (!reason.empty()) {
        sql += " AND h.reason = ?";
        params.emplace_back(reason);
    } else {
        // "Any delete in the window" means any DELETE. With no reason given
        // this used to match every kind of row, including the ones a mint
        // writes when it uses an item up (consumed_unbox, consumed_tradeup,
        // consumed_sticker...). Restoring those hands back a case that was
        // opened or the ten skins that went into a contract, while the player
        // keeps what they got for them. An admin who really means one of
        // those can still name the reason.
        sql += " AND h.reason NOT LIKE 'consumed%' AND h.reason <> 'restored'";
    }
    sql += " ORDER BY ii.item_id";
    std::vector<DbRow> rows;
    if (!database_.query(sql, params, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    std::vector<unsigned long long> ids;
    std::map<std::string, int> counts;
    for (const auto& row : rows) {
        ids.push_back(to_ull(row.columns[0]));
        ++counts[row.columns[1].value_or("")];
    }
    resultOut.matched = static_cast<int>(ids.size());
    std::vector<std::pair<std::string, int>> ordered(counts.begin(), counts.end());
    std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
        return a.second != b.second ? a.second > b.second : a.first < b.first;
    });
    if (ordered.size() > 60) {
        ordered.resize(60);
    }
    resultOut.namesByCount = std::move(ordered);
    if (dryRun || ids.empty()) {
        return true;
    }

    if (!database_.begin_transaction()) {
        errorOut = database_.last_error();
        return false;
    }
    const auto fail = [&]() {
        errorOut = database_.last_error();
        database_.rollback();
        return false;
    };
    std::vector<DbRow> positionRows;
    long long nextPosition = 0;
    if (!database_.query("SELECT COALESCE(MAX(position), -1) FROM inventories WHERE steam_id=?", {owner},
                         positionRows)) {
        return fail();
    }
    nextPosition = positionRows.empty() ? 0 : to_ll(positionRows.front().columns[0]) + 1;
    const long long now = static_cast<long long>(std::time(nullptr));
    const auto placeholders = [](std::size_t count) {
        std::string text;
        for (std::size_t i = 0; i < count; ++i) {
            text += i == 0 ? "?" : ",?";
        }
        return text;
    };
    for (std::size_t from = 0; from < ids.size(); from += 400) {
        const std::size_t to = std::min(ids.size(), from + 400);
        std::vector<DbValue> chunk;
        for (std::size_t i = from; i < to; ++i) {
            chunk.emplace_back(ids[i]);
        }
        // deleted = 0 and gc_item_id = 0: the row is live again and the game
        // re-adopts it under a key of its own (M24 binds by uid).
        if (!database_.execute("UPDATE item_instances SET deleted = 0, gc_item_id = 0 WHERE item_id IN (" +
                                   placeholders(to - from) + ")",
                               chunk)) {
            return fail();
        }
        std::string link = "INSERT INTO inventories (steam_id, item_id, position) VALUES ";
        std::string history =
            "INSERT INTO ownership_history (item_id, previous_owner, new_owner, changed_at, reason) VALUES ";
        std::vector<DbValue> linkParams;
        std::vector<DbValue> historyParams;
        for (std::size_t i = from; i < to; ++i) {
            link += i == from ? "(?,?,?)" : ",(?,?,?)";
            linkParams.emplace_back(owner);
            linkParams.emplace_back(ids[i]);
            linkParams.emplace_back(nextPosition++);
            history += i == from ? "(?,?,?,?,?)" : ",(?,?,?,?,?)";
            historyParams.emplace_back(ids[i]);
            historyParams.emplace_back(owner);
            historyParams.emplace_back(owner);
            historyParams.emplace_back(now);
            historyParams.emplace_back(std::string("restored"));
        }
        if (!database_.execute(link, linkParams) || !database_.execute(history, historyParams)) {
            return fail();
        }
    }
    if (!database_.execute("UPDATE players SET inventory_version = inventory_version + 1 WHERE steam_id = ?",
                           {owner})) {
        return fail();
    }
    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }
    resultOut.restored = static_cast<int>(ids.size());
    return true;
}

// Append-only admin grant: inserts the given items into the player's inventory
// (origin 'admin_spawn') in one transaction and bumps inventory_version.
bool InventoryRepository::spawn_items(unsigned long long steamId64, std::vector<InventoryItem>& items, int& inventoryVersionOut,
                                      const std::function<bool()>& beforeCommit)
{
    if (items.empty()) {
        return get_inventory_version(steamId64, inventoryVersionOut);
    }

    if (!database_.begin_transaction()) {
        return false;
    }
    const auto fail = [this] {
        database_.rollback();
        return false;
    };

    // Append after the player's current highest position.
    std::vector<DbRow> positionRows;
    if (!database_.query("SELECT COALESCE(MAX(position), -1) FROM inventories WHERE steam_id=?", {steamId64}, positionRows)) {
        return fail();
    }
    long long nextPosition = positionRows.empty() ? 0 : to_ll(positionRows.front().columns[0]) + 1;

    const long long now = static_cast<long long>(std::time(nullptr));
    std::unordered_map<std::string, unsigned long long> definitionCache;

    for (auto& item : items) {
        // Keys are derived per case at write time and never owned; an admin
        // grant must not be able to create one.
        if (item.itemType == InventoryItemType::Key) {
            continue;
        }
        if (item.origin == 0) {
            item.origin = 25; // provenance: distinguish spawns from hand-edits
        }
        unsigned long long definitionId = 0;
        const auto cached = definitionCache.find(item.itemName);
        if (cached != definitionCache.end()) {
            definitionId = cached->second;
        } else {
            if (!upsert_definition(item, definitionId, /*allowUpdate=*/true)) {
                return fail();
            }
            definitionCache[item.itemName] = definitionId;
        }

        const DbValue nametagValue = item.nameTag.empty() ? DbValue(nullptr) : DbValue(item.nameTag);
        // D7: spawned rows carry a server-minted uid so they participate in
        // idempotency from birth; the recipient adopts it on the next load.
        const std::string spawnUid = !item.clientUid.empty() ? item.clientUid : generate_server_uid();
        item.clientUid = spawnUid;
        if (!database_.execute(
                "INSERT INTO item_instances (definition_id, owner_steam_id, float_value, paint_seed,"
                " paint_kit_override, stattrak_count, nametag, souvenir, tournament_event_id, created_at,"
                " trade_lock_until, origin, client_uid) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?)",
                {definitionId,
                 steamId64,
                 static_cast<double>(item.floatValue),
                 static_cast<long long>(item.paintSeed),
                 static_cast<long long>(item.paintKit),
                 static_cast<long long>(item.statTrakCount),
                 nametagValue,
                 static_cast<long long>(item.souvenir ? 1 : 0),
                 static_cast<long long>(item.tournamentEventId),
                 static_cast<long long>(item.acquiredAt != 0 ? item.acquiredAt : now),
                 static_cast<long long>(item.tradeLockUntil),
                 origin_reason(item.origin),
                 spawnUid})) {
            return fail();
        }
        const unsigned long long newId = database_.last_insert_id();
        if (newId == 0) {
            return fail();
        }
        if (!database_.execute("INSERT INTO inventories (steam_id, item_id, position) VALUES (?,?,?)",
                               {steamId64, newId, nextPosition++})) {
            return fail();
        }
        if (!database_.execute(
                "INSERT INTO ownership_history (item_id, previous_owner, new_owner, changed_at, reason) "
                "VALUES (?,NULL,?,?,?)",
                {newId, steamId64, now, origin_reason(item.origin)})) {
            return fail();
        }
        item.dbItemId = static_cast<long long>(newId);
        for (std::size_t slot = 0; slot < item.stickerKits.size(); ++slot) {
            if (item.stickerKits[slot] == 0) {
                continue;
            }
            std::vector<DbValue> params{newId, static_cast<long long>(slot),
                                        static_cast<long long>(item.stickerKits[slot])};
            append_sticker_params(params, item, slot);
            if (!database_.execute(std::string("INSERT INTO item_stickers ") + kStickerInsertColumns + " VALUES "
                                       + kStickerInsertValues,
                                   params)) {
                return fail();
            }
        }
    }

    if (!database_.execute("UPDATE players SET inventory_version = inventory_version + 1 WHERE steam_id=?",
                           {steamId64})) {
        return fail();
    }
    std::vector<DbRow> versionRows;
    if (!database_.query("SELECT inventory_version FROM players WHERE steam_id=?", {steamId64}, versionRows) ||
        versionRows.empty()) {
        return fail();
    }
    inventoryVersionOut = to_int(versionRows.front().columns[0]);
    if (beforeCommit && !beforeCommit()) {
        return fail();
    }

    return database_.commit();
}

// Who owns an item.
bool InventoryRepository::load_item_ownership(unsigned long long itemId, ItemOwnership& out)
{
    out = ItemOwnership{};
    if (itemId == 0) {
        return false;
    }
    std::vector<DbRow> rows;
    // The holder of record, named the way the launcher names players
    // everywhere else (chosen display name, else the Steam persona).
    if (!database_.query("SELECT ii.owner_steam_id, ii.deleted, COALESCE(" CS_SHOWN_NAME("p") ", '')"
                         " FROM item_instances ii"
                         " LEFT JOIN players p ON p.steam_id = ii.owner_steam_id"
                         " WHERE ii.item_id = ?",
                         {itemId}, rows)) {
        return false;
    }
    if (rows.empty() || rows[0].columns.size() < 3) {
        return false;  // no such item
    }
    out.currentOwner = to_ull(rows[0].columns[0]);
    out.deleted = to_int(rows[0].columns[1]) != 0;
    out.currentOwnerName = rows[0].columns[2].value_or("");

    // Every hand it passed through, newest first. Capped: an item cannot
    // plausibly change hands more than this, and a strip of avatars is the
    // reader.
    rows.clear();
    if (!database_.query("SELECT h.history_id, h.previous_owner, h.new_owner, h.changed_at, h.reason,"
                         " COALESCE(" CS_SHOWN_NAME("p") ", '')"
                         " FROM ownership_history h"
                         " LEFT JOIN players p ON p.steam_id = h.new_owner"
                         " WHERE h.item_id = ?"
                         " ORDER BY h.history_id DESC LIMIT 200",
                         {itemId}, rows)) {
        return false;
    }
    out.history.reserve(rows.size());
    for (const DbRow& row : rows) {
        if (row.columns.size() < 6) continue;
        OwnershipRecord record;
        record.historyId = to_ull(row.columns[0]);
        record.previousOwner = row.columns[1].has_value() ? to_ull(row.columns[1]) : 0;
        record.newOwner = to_ull(row.columns[2]);
        record.changedAt = static_cast<std::time_t>(to_ll(row.columns[3]));
        record.reason = row.columns[4].value_or("");
        record.newOwnerName = row.columns[5].value_or("");
        out.history.push_back(std::move(record));
    }
    return true;
}

}  // namespace cs
