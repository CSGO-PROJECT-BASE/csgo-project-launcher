// ---------------------------------------------------------------------------
// Float ranks and recent match drops.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

namespace cs {

bool InventoryRepository::float_ranks(unsigned long long steamId64, std::vector<FloatRank>& ranksOut)
{
    ranksOut.clear();
    // Whether the upkeep's float_medals table is complete. Asked at most once
    // a minute while it is not; once it is, the answer is re-checked every ten
    // minutes in case the upkeep was turned off.
    static std::atomic<long long> readyCheckedAt{0};
    static std::atomic<int> ready{0};
    const long long now = static_cast<long long>(std::time(nullptr));
    const long long recheck = ready.load() == 1 ? 600 : 60;
    if (now - readyCheckedAt.load() >= recheck) {
        std::vector<DbRow> state;
        const bool read = database_.query(
            "SELECT value FROM host_upkeep_state WHERE name = 'float_medals_ready'", {}, state);
        ready.store(read && !state.empty() && !state[0].columns.empty() && to_ll(state[0].columns[0]) == 1 ? 1 : 0);
        readyCheckedAt.store(now);
    }
    if (ready.load() == 1) {
        // The player's live, un-stored items that hold a medal. The owner and
        // storage checks are made here, now, so a medal follows a traded item
        // straight away; only the ranking itself is up to one pass old.
        std::vector<DbRow> rows;
        if (database_.query("SELECT m.item_id, m.rk, m.total, m.hrk FROM item_instances i"
                            " JOIN float_medals m ON m.item_id = i.item_id"
                            " LEFT JOIN inventories inv ON inv.item_id = i.item_id"
                            " WHERE i.owner_steam_id = ? AND i.deleted = 0 AND inv.storage_unit_id IS NULL"
                            " AND (m.rk BETWEEN 1 AND 3 OR m.hrk BETWEEN 1 AND 3)",
                            {steamId64}, rows)) {
            ranksOut.reserve(rows.size());
            for (const DbRow& row : rows) {
                if (row.columns.size() < 4) continue;
                FloatRank rank;
                rank.dbItemId = to_ll(row.columns[0]);
                rank.rank = static_cast<int>(to_ll(row.columns[1]));
                rank.contenders = static_cast<int>(to_ll(row.columns[2]));
                rank.worstRank = rank.rank >= 1 ? 0 : static_cast<int>(to_ll(row.columns[3]));
                if (rank.dbItemId > 0 && (rank.rank >= 1 || rank.worstRank >= 1)) {
                    ranksOut.push_back(rank);
                }
            }
            return true;
        }
        ready.store(0);  // the table is not there after all: ask again in a minute
        readyCheckedAt.store(now);
    }
    // 8 Nov 2026: no medals until the upkeep's list is ready, instead of the
    // old way. The old way ranks every copy of every skin the player owns
    // against the whole host, which takes seconds on a busy host, and it ran
    // with the host lock held: on 8 Nov the list was never ready (its pass
    // kept timing out), so every inventory opened that way and every other
    // request queued behind it. Medals are decoration; nobody should wait for
    // them. float_ranks_live is kept for the upkeep's tests.
    return true;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool InventoryRepository::float_ranks_live(unsigned long long steamId64, std::vector<FloatRank>& ranksOut)
{
    ranksOut.clear();
    // One statement, window functions (MariaDB 10.2+; the host is already
    // relying on ROW_NUMBER() elsewhere). The inner query ranks every live,
    // un-stored copy of every skin THIS player owns at least one of -- not
    // every skin on the host, which is the difference between reading a few
    // hundred rows and reading all of them -- and the outer keeps only this
    // player's medals.
    //
    // A skin is (definition_id, EFFECTIVE paint kit). The effective kit is
    // paint_kit_override when a row carries one and the definition's own
    // paint_kit otherwise -- the same rule load_items_for_mint and every
    // other reader apply. Partitioning on the raw override column split one
    // skin in two: a host-minted copy carries its kit in the override, while
    // a granted copy (a match drop, an admin spawn) is inserted with 0 and
    // inherits the definition's kit. The two never met, so a dropped Safari
    // Mesh with the lowest float on the host ranked only against other
    // drops and the unboxed ones ranked only against each other.
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT ranked.item_id, ranked.rk, ranked.total FROM ("
            "  SELECT i.item_id, i.owner_steam_id,"
            "         ROW_NUMBER() OVER (PARTITION BY i.definition_id,"
            "                                         COALESCE(NULLIF(i.paint_kit_override, 0), d.paint_kit)"
            "                            ORDER BY i.float_value ASC, i.item_id ASC) AS rk,"
            "         COUNT(*) OVER (PARTITION BY i.definition_id,"
            "                                     COALESCE(NULLIF(i.paint_kit_override, 0), d.paint_kit)) AS total"
            "  FROM item_instances i"
            "  JOIN item_definitions d ON d.definition_id = i.definition_id"
            "  LEFT JOIN inventories inv ON inv.item_id = i.item_id"
            "  WHERE i.deleted = 0"
            "    AND inv.storage_unit_id IS NULL"
            "    AND d.item_type = 0"
            "    AND d.collection_name <> 'Base Weapons'"
            "    AND d.display_name LIKE '% | %'"
            "    AND i.float_value > 0"
            "    AND i.definition_id IN ("
            "      SELECT o.definition_id FROM item_instances o"
            "      WHERE o.owner_steam_id = ? AND o.deleted = 0)"
            ") ranked"
            " WHERE ranked.owner_steam_id = ? AND ranked.rk <= 3",
            {steamId64, steamId64}, rows)) {
        return false;
    }
    ranksOut.reserve(rows.size());
    for (const DbRow& row : rows) {
        if (row.columns.size() < 3) continue;
        FloatRank rank;
        rank.dbItemId = to_ll(row.columns[0]);
        rank.rank = static_cast<int>(to_ll(row.columns[1]));
        rank.contenders = static_cast<int>(to_ll(row.columns[2]));
        if (rank.dbItemId > 0 && rank.rank >= 1) {
            ranksOut.push_back(rank);
        }
    }
    return true;
}

// The newest match drops.
bool InventoryRepository::recent_drops(long long sinceEpoch, unsigned long long ownerSteamId, bool skinsOnly,
                                       int limit, std::vector<RecentDrop>& dropsOut,
                                       unsigned long long beforeHistoryId)
{
    dropsOut.clear();
    if (limit < 1) limit = 1;
    if (limit > 5000) limit = 5000;

    // Match drops only: the history row the plugin's spawn call writes with
    // reason 'drop' (INV_ORIGIN_DROP in rewards.sp). Case openings, trades,
    // the shop and admin spawns all write other reasons. Who it dropped to
    // and when come from that row, so a later trade changes neither.
    std::string sql =
        "SELECT ii.item_id, d.display_name, d.rarity, d.item_type, d.collection_name,"
        " ii.float_value, ii.paint_seed, ii.paint_kit_override, ii.souvenir,"
        " ii.tournament_event_id, ii.stattrak_count, ii.nametag, h.changed_at,"
        " h.new_owner, COALESCE(" CS_SHOWN_NAME("p") ", ''), h.history_id "
        "FROM ownership_history h "
        "JOIN item_instances ii ON ii.item_id = h.item_id "
        "JOIN item_definitions d ON d.definition_id = ii.definition_id "
        "LEFT JOIN players p ON p.steam_id = h.new_owner "
        "WHERE h.reason = 'drop' AND ii.deleted = 0 AND h.changed_at >= ?";
    std::vector<DbValue> params{static_cast<long long>(sinceEpoch)};
    if (ownerSteamId != 0) {
        sql += " AND h.new_owner = ?";
        params.push_back(ownerSteamId);
    }
    if (beforeHistoryId != 0) {
        sql += " AND h.history_id < ?";
        params.push_back(beforeHistoryId);
    }
    if (skinsOnly) {
        sql += " AND d.item_type = 0 AND d.display_name LIKE '% | %'";
    }
    sql += " ORDER BY h.history_id DESC LIMIT ?";
    params.push_back(static_cast<long long>(limit));

    std::vector<DbRow> rows;
    if (!database_.query(sql, params, rows)) {
        return false;
    }
    dropsOut.reserve(rows.size());
    for (const DbRow& row : rows) {
        if (row.columns.size() < 16) continue;
        RecentDrop drop;
        InventoryItem& item = drop.item;
        const unsigned long long dbId = to_ull(row.columns[0]);
        item.dbItemId = static_cast<long long>(dbId);
        item.itemId = dbId <= static_cast<unsigned long long>(std::numeric_limits<int>::max())
            ? static_cast<int>(dbId)
            : 0;
        // The same healing load_inventory applies, so a drop reads, prices
        // and draws exactly as it does in its owner's inventory.
        item.itemName = row.columns[1].value_or("");
        heal_definition_name(item.itemName);
        item.rarity = static_cast<RarityTier>(to_int(row.columns[2]));
        item.itemType = static_cast<InventoryItemType>(to_int(row.columns[3]));
        item.collectionName = row.columns[4].value_or("");
        if (const ItemCatalogEntry* catalogEntry = find_catalog_entry(item.itemName)) {
            item.rarity = catalogEntry->rarity;
        }
        if (item.itemType == InventoryItemType::Case &&
            item.itemName.find(" | ") != std::string::npos) {
            item.itemType = InventoryItemType::Skin;
        }
        item.floatValue = static_cast<float>(to_double(row.columns[5]));
        item.paintSeed = to_int(row.columns[6]);
        item.paintKit = to_int(row.columns[7]);
        item.souvenir = to_int(row.columns[8]) != 0;
        item.tournamentEventId = to_int(row.columns[9]);
        item.statTrakCount = row.columns[10] ? to_int(row.columns[10]) : -1;
        item.nameTag = row.columns[11].value_or("");
        item.acquiredAt = static_cast<std::time_t>(to_ll(row.columns[12]));
        item.origin = 1;
        drop.droppedAt = item.acquiredAt;
        drop.ownerSteamId = to_ull(row.columns[13]);
        drop.ownerName = row.columns[14].value_or("");
        drop.historyId = to_ull(row.columns[15]);
        if (dbId != 0 && drop.ownerSteamId != 0) {
            dropsOut.push_back(std::move(drop));
        }
    }
    return true;
}

}  // namespace cs
