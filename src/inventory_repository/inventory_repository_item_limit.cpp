// ---------------------------------------------------------------------------
// Counting a main inventory, and the items quick sell can take.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

namespace cs {

namespace {

// ---------------------------------------------------------------------------
// The inventory limit (6 Dec 2026, item_limits.hpp)
// ---------------------------------------------------------------------------

// Keys never count. A key is item_type 5, or (for older rows that were never
// typed) a name ending " Key", the same test the auction house uses.
static const char* const kMainInventoryCountSql =
    "SELECT COUNT(*) FROM (SELECT 1 FROM item_instances ii"
    " JOIN item_definitions d ON d.definition_id = ii.definition_id"
    " LEFT JOIN inventories inv ON inv.item_id = ii.item_id"
    " WHERE ii.owner_steam_id = ? AND ii.deleted = 0 AND inv.storage_unit_id IS NULL"
    " AND d.item_type <> 5 AND d.display_name NOT LIKE '% Key'";
}  // namespace

// How many items the player's MAIN inventory holds: live, not inside a storage
// unit, and not a key (keys never count). `cap` > 0 stops counting there, so a
// check against the limit never walks a 200,000-item inventory; 0 counts them
// all.
bool InventoryRepository::count_main_inventory(unsigned long long steamId64, long long cap, long long& countOut)
{
    countOut = 0;
    std::vector<DbRow> rows;
    std::string sql = kMainInventoryCountSql;
    std::vector<DbValue> params{steamId64};
    if (cap > 0) {
        sql += " LIMIT ?";
        params.push_back(cap);
    }
    sql += ") AS main_items";
    if (!database_.query(sql, params, rows)) {
        return false;
    }
    if (!rows.empty() && !rows.front().columns.empty()) {
        countOut = to_ll(rows.front().columns[0]);
    }
    return true;
}

// How many storage units the player owns (live).
bool InventoryRepository::count_storage_units(unsigned long long steamId64, long long& countOut)
{
    countOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT COUNT(*) FROM item_instances ii"
                         " JOIN item_definitions d ON d.definition_id = ii.definition_id"
                         " WHERE ii.owner_steam_id = ? AND ii.deleted = 0 AND d.display_name = 'Storage Unit'",
                         {steamId64}, rows)) {
        return false;
    }
    if (!rows.empty() && !rows.front().columns.empty()) {
        countOut = to_ll(rows.front().columns[0]);
    }
    return true;
}

void InventoryRepository::load_quick_sell_config(std::map<std::string, std::string>& configOut)
{
    configOut.clear();
    // The table can be missing on a host whose auction house never started;
    // the defaults are then the right answer.
    std::vector<DbRow> rows;
    if (database_.query("SELECT config_key, config_value FROM auction_config", {}, rows)) {
        for (const DbRow& row : rows) {
            if (row.columns.size() >= 2) {
                configOut[row.columns[0].value_or("")] = row.columns[1].value_or("");
            }
        }
    }
}

quick_sell::Wear InventoryRepository::quick_sell_wear_by_record(unsigned long long steamId64,
                                                                const quick_sell::Rules& rules, long long now)
{
    // 19 Dec 2026: the database does the sum fatigue_milli did and sends back
    // one row. It used to send every record, up to 300,000 of them, while
    // backendMutex_ was held. Each record is still rounded down on its own.
    const long long window = static_cast<long long>(rules.recoveryDays) * 86400;
    // Sixty days back is as far as this has ever looked.
    const long long since = std::max(now - window + 1, now - 60LL * 86400);
    quick_sell::Wear wear;
    quick_sell::read_wear(
        rules,
        [&](int limit, quick_sell::WearAnswer& answerOut) {
            std::string records = "SELECT weight_milli, sold_at FROM quick_sales WHERE steam_id = ? AND sold_at >= ?";
            if (limit > 0) {
                records += " ORDER BY sold_at DESC LIMIT " + std::to_string(limit);
            }
            std::vector<DbRow> rows;
            if (!database_.query("SELECT COALESCE(SUM(r.weight_milli * (? - GREATEST(0, ? - r.sold_at)) DIV ?), 0),"
                                 " COALESCE(MAX(r.sold_at), 0), COUNT(*) FROM (" + records + ") r",
                                 {window, now, window, steamId64, since}, rows) ||
                rows.empty() || rows.front().columns.size() < 3) {
                return false;
            }
            answerOut.wornMilli = to_ll(rows.front().columns[0]);
            answerOut.newestSoldAt = to_ll(rows.front().columns[1]);
            answerOut.moments = to_ll(rows.front().columns[2]);
            return true;
        },
        wear, quick_sell::kNewestRecords);
    // When the first read failed there is nothing in it, as if the player had
    // no recent sales. When only the second did, it holds the newest records.
    return wear;
}

// Goes through a player's items from cheap to dear.
bool InventoryRepository::for_each_quick_sell_candidate(unsigned long long ownerSteamId,
                                                        const std::function<void(const InventoryItem&)>& each)
{
    constexpr long long kPage = 20000;
    const long long now = static_cast<long long>(std::time(nullptr));
    long long after = 0;
    for (;;) {
        std::vector<DbRow> rows;
        if (!database_.query(
                "SELECT d.display_name, d.def_index, d.paint_kit, d.rarity, d.item_type, d.collection_name,"
                " ii.float_value, ii.paint_seed, ii.paint_kit_override, ii.stattrak_count, ii.souvenir,"
                " ii.tournament_event_id, ii.item_id"
                " FROM item_instances ii"
                " JOIN item_definitions d ON d.definition_id = ii.definition_id"
                " LEFT JOIN inventories inv ON inv.item_id = ii.item_id"
                " WHERE ii.owner_steam_id = ? AND ii.deleted = 0 AND ii.item_id > ?"
                " AND inv.storage_unit_id IS NULL AND ii.trade_lock_until <= ?"
                " AND d.item_type <> 5 AND d.display_name NOT LIKE '% Key' AND d.display_name <> 'Storage Unit'"
                " AND NOT EXISTS (SELECT 1 FROM item_stickers s WHERE s.item_id = ii.item_id)"
                " ORDER BY ii.item_id LIMIT ?",
                {ownerSteamId, after, now, kPage}, rows)) {
            return false;
        }
        for (const DbRow& row : rows) {
            InventoryItem item;
            item.itemName = row.columns[0].value_or("");
            heal_definition_name(item.itemName);
            item.rarity = static_cast<RarityTier>(to_int(row.columns[3]));
            item.itemType = static_cast<InventoryItemType>(to_int(row.columns[4]));
            item.collectionName = row.columns[5].value_or("");
            item.floatValue = static_cast<float>(std::atof(row.columns[6].value_or("0").c_str()));
            item.paintSeed = to_int(row.columns[7]);
            item.paintKit = to_int(row.columns[8]) != 0 ? to_int(row.columns[8]) : to_int(row.columns[2]);
            item.statTrakCount = to_int(row.columns[9]);
            item.souvenir = to_int(row.columns[10]) != 0;
            item.tournamentEventId = to_int(row.columns[11]);
            item.dbItemId = static_cast<long long>(to_ull(row.columns[12]));
            after = item.dbItemId;
            each(item);
        }
        if (static_cast<long long>(rows.size()) < kPage) {
            return true;
        }
    }
}

}  // namespace cs
