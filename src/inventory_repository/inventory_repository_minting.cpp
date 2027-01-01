// ---------------------------------------------------------------------------
// Minted items: the mint and its batch, mint events, the odds boost, the voucher secret and the
// integrity records.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

namespace cs {

namespace {

// The inverse of origin_reason. load_inventory has always done this inline;
// load_minted_item needs the same answer and one table is what stops the two
// disagreeing about what "case_opening" means.
int origin_code(const std::string& reason)
{
    if (reason == "case_opening") return 8;
    if (reason == "trade_up")     return 4;
    if (reason == "purchased")    return 2;
    if (reason == "trade")        return 3;
    if (reason == "drop")         return 1;
    if (reason == "admin_spawn")  return 25;
    if (reason == "season_reward") return 26;
    if (reason == "referral_reward") return 27;
    if (reason == "base_item")    return 22;
    return 0;  // "launcher", unknown
}

}  // namespace

// ===========================================================================
// Minting
// ===========================================================================

// The rows a contract is about to consume, as the roll needs to see them.
bool InventoryRepository::load_minted_item(unsigned long long ownerSteamId, long long dbItemId,
                                           InventoryItem& itemOut, std::string& errorOut)
{
    itemOut = InventoryItem{};
    errorOut.clear();

    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT d.display_name, d.def_index, d.paint_kit, d.rarity, d.item_type,"
            " d.collection_name, ii.float_value, ii.paint_seed, ii.paint_kit_override,"
            " ii.stattrak_count, ii.souvenir, ii.tournament_event_id, ii.trade_lock_until,"
            " ii.gc_item_id, ii.client_uid, ii.origin, ii.nametag, ii.created_at"
            " FROM item_instances ii"
            " JOIN item_definitions d ON d.definition_id = ii.definition_id"
            " WHERE ii.item_id=? AND ii.owner_steam_id=? AND ii.deleted=0",
            {static_cast<unsigned long long>(dbItemId), ownerSteamId}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (rows.empty()) {
        errorOut = "the minted item is not on the host under that owner";
        return false;
    }

    const DbRow& row = rows.front();
    itemOut.dbItemId = dbItemId;
    itemOut.itemName = row.columns[0].value_or("");
    heal_definition_name(itemOut.itemName);
    itemOut.rarity = static_cast<RarityTier>(to_int(row.columns[3]));
    itemOut.itemType = static_cast<InventoryItemType>(to_int(row.columns[4]));
    itemOut.collectionName = row.columns[5].value_or("");
    itemOut.floatValue = static_cast<float>(std::atof(row.columns[6].value_or("0").c_str()));
    itemOut.paintSeed = to_int(row.columns[7]);
    itemOut.paintKit = to_int(row.columns[8]) != 0 ? to_int(row.columns[8]) : to_int(row.columns[2]);
    itemOut.statTrakCount = to_int(row.columns[9]);
    itemOut.souvenir = to_int(row.columns[10]) != 0;
    itemOut.tournamentEventId = to_int(row.columns[11]);
    itemOut.tradeLockUntil = static_cast<std::time_t>(to_ll(row.columns[12]));
    itemOut.gcItemId = to_ull(row.columns[13]);
    itemOut.clientUid = row.columns[14].value_or("");
    itemOut.origin = origin_code(row.columns[15].value_or("unknown"));
    itemOut.nameTag = row.columns[16].value_or("");
    itemOut.acquiredAt = static_cast<std::time_t>(to_ll(row.columns[17]));

    // Stickers travel in their own table.
    std::vector<DbRow> stickerRows;
    if (database_.query(
            "SELECT slot, sticker_def, wear, rotation, offset_x, offset_y, scale FROM item_stickers WHERE item_id=? ORDER BY slot",
            {static_cast<unsigned long long>(dbItemId)}, stickerRows)) {
        for (const DbRow& sticker : stickerRows) {
            const int slot = to_int(sticker.columns[0]);
            if (slot < 0 || slot >= kGcStickerSlots) {
                continue;
            }
            reserve_sticker_slot(itemOut, slot);
            itemOut.stickerKits[static_cast<std::size_t>(slot)] = to_int(sticker.columns[1]);
            itemOut.stickerWears[static_cast<std::size_t>(slot)] =
                static_cast<float>(std::atof(sticker.columns[2].value_or("0").c_str()));
            itemOut.stickerPlacements[static_cast<std::size_t>(slot)] = sticker_placement_of(sticker, 3);
        }
    }
    return true;
}

// Reads the items for a trade-up or a case, and checks that they can be used.
bool InventoryRepository::load_items_for_mint(unsigned long long steamId64,
                                              const std::vector<long long>& dbItemIds,
                                              std::vector<InventoryItem>& itemsOut,
                                              std::string& errorOut)
{
    itemsOut.clear();
    errorOut.clear();

    // SPEED (7 Oct 2026): every row in one statement and the pending-trade
    // question in one more, where a ten-item contract was twenty round trips.
    // Same columns, same owner and liveness conditions, and the checks below
    // still run item by item in the order the request named them.
    std::unordered_map<long long, DbRow> rowById;
    std::unordered_set<long long> inPendingTrade;
    bool pendingReadFailed = false;
    if (!dbItemIds.empty()) {
        std::string in;
        std::vector<DbValue> params;
        params.reserve(dbItemIds.size() + 1);
        for (long long dbItemId : dbItemIds) {
            in += in.empty() ? "?" : ",?";
            params.emplace_back(static_cast<unsigned long long>(dbItemId));
        }
        std::vector<DbRow> pendingRows;
        if (database_.query(
                "SELECT DISTINCT ti.item_id FROM trade_items ti JOIN trade_history th ON th.trade_id = ti.trade_id "
                "WHERE ti.item_id IN (" + in + ") AND " + pending_trade_sql("th", std::time(nullptr)),
                params, pendingRows)) {
            for (const DbRow& pendingRow : pendingRows) {
                inPendingTrade.insert(static_cast<long long>(to_ull(pendingRow.columns[0])));
            }
        } else {
            // The same direction item_in_pending_trade takes: a read that
            // failed answers "reserved", because the mint that follows a
            // wrong "free" destroys an item somebody was promised.
            pendingReadFailed = true;
        }
        params.emplace_back(steamId64);
        std::vector<DbRow> allRows;
        if (!database_.query(
                "SELECT d.display_name, d.def_index, d.paint_kit, d.rarity, d.item_type,"
                " d.collection_name, ii.float_value, ii.paint_seed, ii.paint_kit_override,"
                " ii.stattrak_count, ii.souvenir, ii.tournament_event_id, ii.trade_lock_until,"
                " ii.gc_item_id, inv.storage_unit_id, ii.item_id"
                " FROM item_instances ii"
                " JOIN item_definitions d ON d.definition_id = ii.definition_id"
                " LEFT JOIN inventories inv ON inv.item_id = ii.item_id"
                " WHERE ii.item_id IN (" + in + ") AND ii.owner_steam_id=? AND ii.deleted=0",
                params, allRows)) {
            errorOut = database_.last_error();
            return false;
        }
        for (DbRow& oneRow : allRows) {
            const long long rowId = static_cast<long long>(to_ull(oneRow.columns[15]));
            rowById.emplace(rowId, std::move(oneRow));
        }
    }

    std::set<long long> seen;
    for (long long dbItemId : dbItemIds) {
        if (!seen.insert(dbItemId).second) {
            errorOut = "an item was listed more than once";
            return false;
        }

        std::vector<DbRow> rows;
        {
            const auto found = rowById.find(dbItemId);
            if (found != rowById.end()) {
                rows.push_back(found->second);
            }
        }
        if (rows.empty()) {
            errorOut = "one of those items is not yours, or no longer exists";
            return false;
        }

        const DbRow& row = rows.front();
        const long long tradeLockUntil = to_ll(row.columns[12]);
        if (tradeLockUntil > static_cast<long long>(std::time(nullptr))) {
            errorOut = "one of those items is trade locked";
            return false;
        }
        if (!row.columns[14].value_or("").empty() && to_ull(row.columns[14]) != 0) {
            // An item sitting inside a storage unit is not in the backpack and
            // cannot be an input; the client cannot see it in the picker
            // either, so this only fires on a crafted request.
            errorOut = "one of those items is inside a storage unit";
            return false;
        }
        // An item on the table in a pending trade is promised to somebody.
        // The game's picker does not know about the launcher's trades, so a
        // player could put a skin in an offer and then feed it to a contract
        // -- and the receiver, accepting a moment later, was handed a skin
        // whose owner had already traded it up. The same reservation the
        // trade path applies to a second offer applies to a mint: cancel the
        // offer first. Checked again under the row lock at consume time.
        if (pendingReadFailed || inPendingTrade.count(dbItemId) != 0) {
            errorOut = "one of those items is in a pending trade offer - cancel the offer first";
            return false;
        }

        InventoryItem item;
        item.dbItemId = dbItemId;
        item.itemName = row.columns[0].value_or("");
        heal_definition_name(item.itemName);
        item.rarity = static_cast<RarityTier>(to_int(row.columns[3]));
        item.itemType = static_cast<InventoryItemType>(to_int(row.columns[4]));
        item.collectionName = row.columns[5].value_or("");
        item.floatValue = static_cast<float>(std::atof(row.columns[6].value_or("0").c_str()));
        item.paintSeed = to_int(row.columns[7]);
        // paint_kit_override wins when set; otherwise the definition's own kit.
        item.paintKit = to_int(row.columns[8]) != 0 ? to_int(row.columns[8]) : to_int(row.columns[2]);
        item.statTrakCount = to_int(row.columns[9]);
        item.souvenir = to_int(row.columns[10]) != 0;
        item.tournamentEventId = to_int(row.columns[11]);
        item.tradeLockUntil = static_cast<std::time_t>(tradeLockUntil);
        item.gcItemId = to_ull(row.columns[13]);
        // The def index rides along in gcSlot's place nowhere; the caller reads
        // it from the definition row via the catalog, so keep the name and let
        // mint_service resolve it.
        itemsOut.push_back(std::move(item));
    }

    return true;
}

// Quick sell (22 Oct 2026): load_items_for_mint's tests and load_minted_item's
// description for a whole selection at once, item by item rather than all-or-
// nothing.
bool InventoryRepository::load_definition_aliases()
{
    std::vector<DbRow> aliasRows;
    definitionAliases_.clear();
    if (!database_.query("SELECT old_name, catalog_name FROM definition_aliases", {}, aliasRows)) {
        return false;
    }
    for (const auto& row : aliasRows) {
        definitionAliases_[row.columns[0].value_or("")] = row.columns[1].value_or("");
    }
    return true;
}

// Reads the items for a sale, and checks that they can be sold.
bool InventoryRepository::load_items_for_listing(unsigned long long ownerSteamId,
                                                 const std::vector<long long>& dbItemIds,
                                                 std::vector<InventoryItem>& itemsOut,
                                                 std::vector<std::string>& errorsOut,
                                                 std::string& errorOut)
{
    itemsOut.assign(dbItemIds.size(), InventoryItem{});
    errorsOut.assign(dbItemIds.size(), std::string());
    errorOut.clear();
    if (dbItemIds.empty()) {
        return true;
    }

    std::unordered_map<long long, DbRow> rowById;
    std::unordered_set<long long> inPendingTrade;
    std::unordered_map<long long, std::vector<DbRow>> stickersById;
    bool pendingReadFailed = false;
    const std::time_t now = std::time(nullptr);
    constexpr std::size_t kChunk = 200;
    for (std::size_t from = 0; from < dbItemIds.size(); from += kChunk) {
        const std::size_t to = std::min(dbItemIds.size(), from + kChunk);
        std::string in;
        std::vector<DbValue> params;
        params.reserve(to - from + 1);
        for (std::size_t index = from; index < to; ++index) {
            in += in.empty() ? "?" : ",?";
            params.emplace_back(static_cast<unsigned long long>(dbItemIds[index]));
        }

        std::vector<DbRow> pendingRows;
        if (database_.query(
                "SELECT DISTINCT ti.item_id FROM trade_items ti JOIN trade_history th ON th.trade_id = ti.trade_id "
                "WHERE ti.item_id IN (" + in + ") AND " + pending_trade_sql("th", now),
                params, pendingRows)) {
            for (const DbRow& pendingRow : pendingRows) {
                inPendingTrade.insert(static_cast<long long>(to_ull(pendingRow.columns[0])));
            }
        } else {
            // As load_items_for_mint: a failed read answers "reserved".
            pendingReadFailed = true;
        }

        std::vector<DbRow> stickerRows;
        if (database_.query("SELECT item_id, slot, sticker_def, wear, rotation, offset_x, offset_y, scale"
                            " FROM item_stickers WHERE item_id IN (" + in + ") ORDER BY item_id, slot",
                            params, stickerRows)) {
            for (DbRow& sticker : stickerRows) {
                const long long itemId = static_cast<long long>(to_ull(sticker.columns[0]));
                stickersById[itemId].push_back(std::move(sticker));
            }
        }

        params.emplace_back(ownerSteamId);
        std::vector<DbRow> rows;
        if (!database_.query(
                "SELECT d.display_name, d.def_index, d.paint_kit, d.rarity, d.item_type,"
                " d.collection_name, ii.float_value, ii.paint_seed, ii.paint_kit_override,"
                " ii.stattrak_count, ii.souvenir, ii.tournament_event_id, ii.trade_lock_until,"
                " ii.gc_item_id, ii.client_uid, ii.origin, ii.nametag, ii.created_at,"
                " inv.storage_unit_id, ii.item_id"
                " FROM item_instances ii"
                " JOIN item_definitions d ON d.definition_id = ii.definition_id"
                " LEFT JOIN inventories inv ON inv.item_id = ii.item_id"
                " WHERE ii.item_id IN (" + in + ") AND ii.owner_steam_id=? AND ii.deleted=0",
                params, rows)) {
            errorOut = database_.last_error();
            return false;
        }
        for (DbRow& row : rows) {
            const long long rowId = static_cast<long long>(to_ull(row.columns[19]));
            rowById.emplace(rowId, std::move(row));
        }
    }

    for (std::size_t index = 0; index < dbItemIds.size(); ++index) {
        const long long dbItemId = dbItemIds[index];
        std::string& error = errorsOut[index];
        const auto found = rowById.find(dbItemId);
        if (found == rowById.end()) {
            error = "one of those items is not yours, or no longer exists";
            continue;
        }
        const DbRow& row = found->second;
        const long long tradeLockUntil = to_ll(row.columns[12]);
        if (tradeLockUntil > static_cast<long long>(now)) {
            error = "one of those items is trade locked";
            continue;
        }
        if (!row.columns[18].value_or("").empty() && to_ull(row.columns[18]) != 0) {
            error = "one of those items is inside a storage unit";
            continue;
        }
        if (pendingReadFailed || inPendingTrade.count(dbItemId) != 0) {
            error = "one of those items is in a pending trade offer - cancel the offer first";
            continue;
        }

        // load_minted_item's description, from the same row.
        InventoryItem& item = itemsOut[index];
        item.dbItemId = dbItemId;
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
        item.tradeLockUntil = static_cast<std::time_t>(tradeLockUntil);
        item.gcItemId = to_ull(row.columns[13]);
        item.clientUid = row.columns[14].value_or("");
        item.origin = origin_code(row.columns[15].value_or("unknown"));
        item.nameTag = row.columns[16].value_or("");
        item.acquiredAt = static_cast<std::time_t>(to_ll(row.columns[17]));
        const auto stickers = stickersById.find(dbItemId);
        if (stickers != stickersById.end()) {
            for (const DbRow& sticker : stickers->second) {
                const int slot = to_int(sticker.columns[1]);
                if (slot < 0 || slot >= kGcStickerSlots) {
                    continue;
                }
                reserve_sticker_slot(item, slot);
                item.stickerKits[static_cast<std::size_t>(slot)] = to_int(sticker.columns[2]);
                item.stickerWears[static_cast<std::size_t>(slot)] =
                    static_cast<float>(std::atof(sticker.columns[3].value_or("0").c_str()));
                item.stickerPlacements[static_cast<std::size_t>(slot)] = sticker_placement_of(sticker, 4);
            }
        }
    }
    return true;
}

// Consumes, rolls-result-in-hand, and commits. `itemsInOut` carries the items
// the caller already rolled (the roll is GcMint's, in the launcher's
// mint_service); on return each has its permanent dbItemId. `replayOut` is set
// when every uid was already present, in which case nothing was consumed and
// nothing was inserted -- report that as SUCCESS, because the caller asked for
// those items to exist once and they do.
bool InventoryRepository::mint_items(const MintRequest& request,
                                     std::vector<MintedRow>& itemsInOut,
                                     bool& replayOut,
                                     int& requesterVersionOut,
                                     long long& walletBalanceAfterOut,
                                     std::string& errorOut)
{
    replayOut = false;
    requesterVersionOut = 0;
    walletBalanceAfterOut = -1;
    errorOut.clear();
    lastMintBusy_ = false;

    if (request.requesterSteamId == 0) {
        errorOut = "No requester.";
        return false;
    }
    for (const auto& minted : itemsInOut) {
        if (minted.item.clientUid.size() != 32) {
            errorOut = "Every minted item needs a 32-character idempotency key.";
            return false;
        }
        if (minted.ownerSteamId == 0) {
            errorOut = "Every minted item needs an owner.";
            return false;
        }
    }

    if (!database_.begin_transaction()) {
        errorOut = database_.last_error();
        return false;
    }
    const auto fail = [this, &errorOut] {
        if (errorOut.empty()) {
            errorOut = database_.last_error();
        }
        // 8 Nov 2026: read before the rollback, which clears the code.
        lastMintBusy_ = database_.last_error_was_busy();
        database_.rollback();
        return false;
    };

    // ---- replay ----------------------------------------------------------
    //
    // The uid is the idempotency key and the unique index is what enforces it.
    // A request whose uids are ALL already present is the lost-response case:
    // the first attempt committed and the answer never made it back. Nothing
    // is consumed, nothing is inserted, and the caller is handed the rows that
    // already exist -- which is exactly what it asked for.
    {
        // 18 Oct 2026: one statement for every uid (a 1,000-unit purchase
        // was 1,000 lookups here).
        size_t alreadyPresent = 0;
        {
            std::vector<std::string> uids;
            uids.reserve(itemsInOut.size());
            for (const auto& minted : itemsInOut) {
                uids.push_back(minted.item.clientUid);
            }
            std::unordered_map<std::string, long long> found;
            if (!find_client_uids(uids, found)) {
                return fail();
            }
            for (auto& minted : itemsInOut) {
                const auto existing = found.find(minted.item.clientUid);
                if (existing != found.end()) {
                    minted.item.dbItemId = existing->second;
                    alreadyPresent++;
                }
            }
        }

        if (alreadyPresent == itemsInOut.size() && !itemsInOut.empty()) {
            database_.rollback();
            replayOut = true;
            get_inventory_version(request.requesterSteamId, requesterVersionOut);
            get_wallet_balance_cents(request.requesterSteamId, walletBalanceAfterOut);
            return true;
        }
        if (alreadyPresent != 0) {
            // A PARTIAL replay is not a replay: the caller reused some uids and
            // minted others, which no honest path does.
            errorOut = "mixed replay: some of those idempotency keys already exist";
            return fail();
        }
    }

    const long long now = static_cast<long long>(std::time(nullptr));

    // ---- a flash round's unit (7 Oct 2026) ---------------------------------
    //
    // A flash purchase has to be holding a unit (claim_flash_stock), and this
    // is where the hold is used up -- in the same transaction as the money
    // and the item, so "one unit, one purchase" is the database's guarantee.
    // The stock check used to be the launcher's claim alone, and nothing
    // here asked whether there had been one. After the replay check above on
    // purpose: a repeated request for a purchase that already went through
    // gets its original answer and needs no unit.
    if (request.flashId != 0 && flash_claim_supported()) {
        std::vector<DbRow> held;
        if (!database_.query(
                "SELECT purchase_id FROM shop_flash_purchases"
                " WHERE flash_id=? AND steam_id=? AND claim_open=1 ORDER BY purchase_id LIMIT 1 FOR UPDATE",
                {request.flashId, request.requesterSteamId}, held)) {
            return fail();
        }
        if (held.empty()) {
            errorOut = "You are not holding a unit of that flash round any more. Nothing was charged - "
                       "try again.";
            return fail();
        }
        if (!database_.execute("UPDATE shop_flash_purchases SET claim_open=0, bought_at=? WHERE purchase_id=?",
                               {now, to_ull(held.front().columns[0])})) {
            return fail();
        }
    }

    // ---- consume ---------------------------------------------------------
    //
    // Locked FOR UPDATE and re-proved inside the transaction. The caller
    // already validated these rows to roll against them, but that read was
    // outside this transaction and a second request could have consumed them
    // in between -- which is precisely how a double-spend of one case would
    // look.
    for (long long dbItemId : request.consumeDbItemIds) {
        std::vector<DbRow> rows;
        if (!database_.query(
                "SELECT item_id FROM item_instances"
                " WHERE item_id=? AND owner_steam_id=? AND deleted=0 FOR UPDATE",
                {static_cast<unsigned long long>(dbItemId), request.requesterSteamId}, rows)) {
            return fail();
        }
        if (!rows.empty() && item_in_pending_trade(static_cast<unsigned long long>(dbItemId))) {
            // The pre-check in load_items_for_mint ran outside this
            // transaction; an offer created in between is caught here, under
            // the lock, before anything is consumed.
            errorOut = "one of those items is in a pending trade offer - cancel the offer first";
            return fail();
        }
        if (rows.empty()) {
            // Used -- but by WHOM? If a retry of this very request raced its
            // original, the replay check above ran before the original had
            // committed and saw no uid; then this FOR UPDATE blocked on the
            // original's row lock, and when it released the crate was gone.
            // That is not a double-spend, it is our own first attempt. The
            // uid says which: if it exists NOW, hand back the original result
            // exactly as the replay path would have. (The GC retries a sent-
            // but-unanswered mint with the same uid, so this race is real.)
            //
            // The locking read above is what makes this second look reliable:
            // by the time it returns, the transaction that consumed the crate
            // has committed, so its uid row is visible to a fresh SELECT.
            size_t nowPresent = 0;
            for (auto& minted : itemsInOut) {
                std::vector<DbRow> uidRows;
                if (database_.query(
                        "SELECT item_id FROM item_instances WHERE client_uid=?",
                        {minted.item.clientUid}, uidRows) && !uidRows.empty()) {
                    minted.item.dbItemId = static_cast<long long>(to_ull(uidRows.front().columns[0]));
                    nowPresent++;
                }
            }
            if (nowPresent == itemsInOut.size() && !itemsInOut.empty()) {
                database_.rollback();
                replayOut = true;
                get_inventory_version(request.requesterSteamId, requesterVersionOut);
                get_wallet_balance_cents(request.requesterSteamId, walletBalanceAfterOut);
                return true;
            }
            errorOut = "one of those items was already used";
            return fail();
        }

        // The same tombstone semantics the sync repair uses everywhere else:
        // soft-delete, ids stay permanent, and a re-push cannot resurrect it.
        if (!database_.execute("DELETE FROM inventories WHERE item_id=?",
                               {static_cast<unsigned long long>(dbItemId)}) ||
            !database_.execute("DELETE FROM item_stickers WHERE item_id=?",
                               {static_cast<unsigned long long>(dbItemId)}) ||
            !database_.execute("DELETE FROM player_loadouts WHERE item_id=?",
                               {static_cast<unsigned long long>(dbItemId)}) ||
            !database_.execute("UPDATE item_instances SET deleted=1 WHERE item_id=?",
                               {static_cast<unsigned long long>(dbItemId)})) {
            return fail();
        }
        // A CONSUME IS NOT A TRANSFER, and this row says so with `reason`
        // rather than with a null owner.
        //
        // The first version wrote `new_owner = NULL`, reasoning by symmetry
        // with `previous_owner` (NULL there means "created from nothing", so
        // NULL here should mean "destroyed into nothing"). The column is
        // `NOT NULL`, so every mint failed with `Column 'new_owner' cannot be
        // null` -- the transaction rolled back, nothing was consumed and
        // nothing was created, which is at least the safe direction, but no
        // case could be opened at all.
        //
        // The fix is not a schema change and deliberately not a 0 sentinel.
        // Ownership never moved: the player owned the crate right up to the
        // moment it stopped existing, and `item_instances.deleted` is what
        // records that it stopped. So the row is owner -> same owner, and
        // `reason` carries the fact ("consumed_unbox", "consumed_tradeup").
        // That keeps every join to `players` resolving -- a 0 would not, and a
        // NULL would need a MODIFY on a live host mid-cutover to say something
        // the reason column already says.
        const std::string consumeReason = "consumed_" + request.kind;
        if (!database_.execute(
                "INSERT INTO ownership_history (item_id, previous_owner, new_owner, changed_at, reason)"
                " VALUES (?,?,?,?,?)",
                {static_cast<unsigned long long>(dbItemId), request.requesterSteamId,
                 request.requesterSteamId, now,
                 cut_utf8_bytes(consumeReason, 32)})) {
            return fail();
        }
    }

    // ---- the wallet ------------------------------------------------------
    //
    // The price is the HOST's, read here, and the debit happens in this same
    // transaction. `balanceCents` on a save is ignored entirely now (D4), so
    // this and the admin credit are the only two ways money moves.
    if (request.priceCents > 0) {
        std::vector<DbRow> rows;
        if (!database_.query("SELECT wallet_balance_cents FROM players WHERE steam_id=? FOR UPDATE",
                             {request.requesterSteamId}, rows)) {
            return fail();
        }
        if (rows.empty()) {
            errorOut = "That player is not registered on this backend.";
            return fail();
        }
        const long long before = to_ll(rows.front().columns[0]);
        if (before < request.priceCents) {
            errorOut = "not enough funds";
            return fail();
        }
        const long long after = before - request.priceCents;
        if (!database_.execute("UPDATE players SET wallet_balance_cents=? WHERE steam_id=?",
                               {after, request.requesterSteamId})) {
            return fail();
        }
        if (!database_.execute(
                "INSERT INTO wallet_ledger"
                " (steam_id, delta_cents, balance_after, reason, ref_key, actor_steam_id, note, created_at)"
                " VALUES (?,?,?,?,?,?,?,?)",
                {request.requesterSteamId, -request.priceCents, after, std::string("store_purchase"),
                 std::string("mint:") + itemsInOut.front().item.clientUid,
                 request.requesterSteamId, cut_utf8_bytes(request.detail, 255), now})) {
            return fail();
        }
        walletBalanceAfterOut = after;
    }

    // ---- insert ----------------------------------------------------------
    //
    // 18 Oct 2026: every row in a handful of multi-row statements
    // (insert_minted_rows) where each unit used to cost five or six -- a
    // 64-unit purchase was ~380 statements under the host's lock.
    std::set<unsigned long long> touchedOwners;
    int topRarity = 0;
    {
        std::vector<MintedRow*> rows;
        std::vector<std::string> kinds;
        for (auto& minted : itemsInOut) {
            touchedOwners.insert(minted.ownerSteamId);
            topRarity = std::max(topRarity, static_cast<int>(minted.item.rarity));
            rows.push_back(&minted);
            kinds.push_back(request.kind);
        }
        if (!insert_minted_rows(rows, kinds, now, errorOut)) {
            return fail();
        }
    }

    // ---- the ledger row --------------------------------------------------
    //
    // Written INSIDE the transaction, like wallet_ledger: an item that exists
    // without a mint_events row, or a row without the item, would both be
    // lies the integrity panel could not resolve.
    if (!database_.execute(
            "INSERT INTO mint_events (steam_id, kind, odds_profile, consumed_count, produced_count,"
            " top_rarity, client_uid, price_cents, detail, created_at) VALUES (?,?,?,?,?,?,?,?,?,?)",
            {request.requesterSteamId,
             cut_utf8_bytes(request.kind, 24),
             cut_utf8_bytes(request.oddsProfile, 16),
             static_cast<long long>(request.consumeDbItemIds.size()),
             static_cast<long long>(itemsInOut.size()),
             static_cast<long long>(topRarity),
             itemsInOut.empty() ? DbValue(nullptr) : DbValue(itemsInOut.front().item.clientUid),
             request.priceCents,
             cut_utf8_bytes(request.detail, 255),
             now})) {
        return fail();
    }

    // ---- versions --------------------------------------------------------
    touchedOwners.insert(request.requesterSteamId);
    for (unsigned long long owner : touchedOwners) {
        if (!database_.execute(
                "UPDATE players SET inventory_version = inventory_version + 1 WHERE steam_id=?",
                {owner})) {
            return fail();
        }
    }

    if (!database_.commit()) {
        errorOut = database_.last_error();
        lastMintBusy_ = database_.last_error_was_busy();
        return false;
    }

    get_inventory_version(request.requesterSteamId, requesterVersionOut);
    if (walletBalanceAfterOut < 0) {
        get_wallet_balance_cents(request.requesterSteamId, walletBalanceAfterOut);
    }
    return true;
}

namespace {

// ===========================================================================
// 18 Oct 2026: many mints, one transaction (quick open, auto trade-up).
//
// A 1,818-case quick open was 1,818 requests, each a transaction of ~15
// statements under the host's one lock. Here a batch of 100 is ~20 statements
// in all: every per-row statement of mint_items becomes one multi-row
// statement (an IN list, or a multi-row VALUES), in the same order and with
// the same conditions. What a unit leaves behind is identical to a single
// mint's: its consumed rows tombstoned with an ownership_history row each,
// its new item with an inventories row and an ownership_history row, and its
// own mint_events row.
// ===========================================================================

std::string placeholder_list(std::size_t count)
{
    std::string list;
    list.reserve(count * 2);
    for (std::size_t i = 0; i < count; ++i) {
        list += i == 0 ? "?" : ",?";
    }
    return list;
}

}  // namespace

bool InventoryRepository::insert_minted_rows(const std::vector<MintedRow*>& rows,
                                             const std::vector<std::string>& kinds, long long now,
                                             std::string& errorOut)
{
    static constexpr std::size_t kChunk = 400;              // values per IN list
    // 8 Nov 2026: 20, down from 100. Every new item row is a look-up in the
    // client_uid index of a 55-million-row table, and with the database busy
    // a 100-row INSERT went past the 3.5 second statement time limit, so a
    // 100-case purchase failed every time. The transaction is the same; only
    // each statement inside it is smaller.
    static constexpr std::size_t kRowsPerStatement = 20;    // rows per multi-row INSERT
    if (rows.empty()) {
        return true;
    }
    if (kinds.size() != rows.size()) {
        errorOut = "internal error: every minted row needs its kind";
        return false;
    }

    // Multi-row INSERT: `values` is rows x `columns`, flattened.
    const auto insert_rows = [this](const std::string& head, const std::string& rowPlaceholder,
                                    std::size_t columns, const std::vector<DbValue>& values) {
        const std::size_t count = columns == 0 ? 0 : values.size() / columns;
        for (std::size_t start = 0; start < count; start += kRowsPerStatement) {
            const std::size_t end = std::min(count, start + kRowsPerStatement);
            std::string sql = head;
            for (std::size_t r = start; r < end; ++r) {
                sql += r == start ? " " : ",";
                sql += rowPlaceholder;
            }
            std::vector<DbValue> params(values.begin() + static_cast<std::ptrdiff_t>(start * columns),
                                        values.begin() + static_cast<std::ptrdiff_t>(end * columns));
            if (!database_.execute(sql, params)) {
                return false;
            }
        }
        return true;
    };
    const auto origin_of = [](const std::string& kind) {
        return "mint_" + (cut_utf8_bytes(kind, 26));
    };

    // ---- definitions -------------------------------------------------------
    //
    // A single mint used to upsert the definition of every item it inserted
    // (allowUpdate: the refresh heals a definition stored with a wrong type
    // or a zero def_index). The distinct definitions are read in one
    // statement here, and only a missing one -- or one whose stored
    // attributes differ from what the upsert would write -- goes through
    // upsert_definition, so the healing is the same and the common case
    // costs one read.
    std::unordered_map<std::string, unsigned long long> definitionIds;  // healed display name -> id
    {
        std::map<std::string, const InventoryItem*> distinct;
        for (const MintedRow* row : rows) {
            std::string name = row->item.itemName;
            heal_definition_name(name);
            distinct.emplace(name, &row->item);
        }
        std::vector<std::string> names;
        for (const auto& entry : distinct) {
            names.push_back(entry.first);
        }
        for (std::size_t start = 0; start < names.size(); start += kChunk) {
            const std::size_t end = std::min(names.size(), start + kChunk);
            std::vector<DbValue> params(names.begin() + static_cast<std::ptrdiff_t>(start),
                                        names.begin() + static_cast<std::ptrdiff_t>(end));
            std::vector<DbRow> found;
            if (!database_.query("SELECT definition_id, display_name, def_index, paint_kit, rarity, item_type,"
                                 " collection_name FROM item_definitions WHERE display_name IN (" +
                                     placeholder_list(end - start) + ")",
                                 params, found)) {
                return false;
            }
            for (const DbRow& row : found) {
                const std::string stored = row.columns[1].value_or("");
                const auto match = distinct.find(stored);
                if (match == distinct.end()) {
                    continue;  // a collation-only match; the upsert below settles it
                }
                const InventoryItem& item = *match->second;
                int defIndex = 0;
                int paintKit = 0;
                if (const ItemCatalogEntry* entry = find_catalog_entry(stored)) {
                    defIndex = entry->defIndex;
                    paintKit = entry->paintKitId;
                }
                const bool upToDate = (defIndex == 0 || to_int(row.columns[2]) == defIndex) &&
                                      (paintKit == 0 || to_int(row.columns[3]) == paintKit) &&
                                      to_int(row.columns[4]) == static_cast<int>(item.rarity) &&
                                      to_int(row.columns[5]) == static_cast<int>(item.itemType) &&
                                      row.columns[6].value_or("") == item.collectionName;
                if (upToDate) {
                    definitionIds[stored] = to_ull(row.columns[0]);
                }
            }
        }
        for (const auto& [name, item] : distinct) {
            if (definitionIds.count(name) != 0) {
                continue;
            }
            unsigned long long definitionId = 0;
            if (!upsert_definition(*item, definitionId, /*allowUpdate=*/true)) {
                return false;
            }
            definitionIds[name] = definitionId;
        }
    }

    // ---- positions: the next free one per owner, read once per owner -------
    std::map<unsigned long long, long long> nextPosition;
    for (const MintedRow* row : rows) {
        if (nextPosition.count(row->ownerSteamId) != 0) {
            continue;
        }
        std::vector<DbRow> positionRows;
        if (!database_.query("SELECT COALESCE(MAX(position), -1) FROM inventories WHERE steam_id=?",
                             {row->ownerSteamId}, positionRows)) {
            return false;
        }
        nextPosition[row->ownerSteamId] =
            positionRows.empty() ? 0LL : to_ll(positionRows.front().columns[0]) + 1;
    }

    // ---- the instances -----------------------------------------------------
    {
        std::vector<DbValue> instances;
        instances.reserve(rows.size() * 14);
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const InventoryItem& item = rows[i]->item;
            std::string name = item.itemName;
            heal_definition_name(name);
            instances.emplace_back(definitionIds.at(name));
            instances.emplace_back(rows[i]->ownerSteamId);
            instances.emplace_back(static_cast<double>(item.floatValue));
            instances.emplace_back(static_cast<long long>(item.paintSeed));
            instances.emplace_back(static_cast<long long>(item.paintKit));
            instances.emplace_back(static_cast<long long>(item.statTrakCount));
            instances.push_back(item.nameTag.empty() ? DbValue(nullptr) : DbValue(item.nameTag));
            instances.emplace_back(static_cast<long long>(item.souvenir ? 1 : 0));
            instances.emplace_back(static_cast<long long>(item.tournamentEventId));
            instances.emplace_back(static_cast<long long>(item.acquiredAt != 0 ? item.acquiredAt : now));
            instances.emplace_back(static_cast<long long>(item.tradeLockUntil));
            instances.emplace_back(origin_of(kinds[i]));
            instances.emplace_back(item.clientUid);
            instances.emplace_back(item.gcItemId);
        }
        if (!insert_rows("INSERT INTO item_instances (definition_id, owner_steam_id, float_value, paint_seed,"
                         " paint_kit_override, stattrak_count, nametag, souvenir, tournament_event_id, created_at,"
                         " trade_lock_until, origin, client_uid, gc_item_id) VALUES",
                         "(?,?,?,?,?,?,?,?,?,?,?,?,?,?)", 14, instances)) {
            return false;
        }
    }
    // The new ids, by uid: a multi-row INSERT's ids are not safe to infer
    // from last_insert_id() under every auto-increment lock mode.
    {
        std::vector<std::string> uids;
        uids.reserve(rows.size());
        for (const MintedRow* row : rows) {
            uids.push_back(row->item.clientUid);
        }
        std::unordered_map<std::string, long long> found;
        if (!find_client_uids(uids, found)) {
            return false;
        }
        for (MintedRow* row : rows) {
            const auto id = found.find(row->item.clientUid);
            if (id == found.end() || id->second <= 0) {
                errorOut = "the database did not assign an item id";
                return false;
            }
            row->item.dbItemId = id->second;
        }
    }

    // ---- inventories, history, stickers ------------------------------------
    std::vector<DbValue> inventories;
    std::vector<DbValue> history;
    std::vector<DbValue> stickers;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const InventoryItem& item = rows[i]->item;
        const unsigned long long owner = rows[i]->ownerSteamId;
        const unsigned long long newId = static_cast<unsigned long long>(item.dbItemId);
        inventories.emplace_back(owner);
        inventories.emplace_back(newId);
        inventories.emplace_back(nextPosition[owner]++);

        history.emplace_back(newId);
        history.emplace_back(owner);
        history.emplace_back(now);
        history.emplace_back(origin_of(kinds[i]));

        for (std::size_t slot = 0; slot < item.stickerKits.size(); ++slot) {
            if (item.stickerKits[slot] == 0) {
                continue;
            }
            stickers.emplace_back(newId);
            stickers.emplace_back(static_cast<long long>(slot));
            stickers.emplace_back(static_cast<long long>(item.stickerKits[slot]));
            append_sticker_params(stickers, item, slot);
        }
    }
    return insert_rows("INSERT INTO inventories (steam_id, item_id, position) VALUES", "(?,?,?)", 3, inventories) &&
           insert_rows("INSERT INTO ownership_history (item_id, previous_owner, new_owner, changed_at, reason)"
                       " VALUES",
                       "(?,NULL,?,?,?)", 4, history) &&
           insert_rows(std::string("INSERT INTO item_stickers ") + kStickerInsertColumns + " VALUES",
                       kStickerInsertValues, 8, stickers);
}

bool InventoryRepository::find_client_uids(const std::vector<std::string>& uids,
                                           std::unordered_map<std::string, long long>& foundOut)
{
    foundOut.clear();
    // 8 Nov 2026: 50, down from 400 -- each uid is a look-up in a very large
    // index, and one statement must stay well inside the time limit.
    constexpr std::size_t kChunk = 50;
    for (std::size_t start = 0; start < uids.size(); start += kChunk) {
        const std::size_t end = std::min(uids.size(), start + kChunk);
        std::vector<DbValue> params(uids.begin() + static_cast<std::ptrdiff_t>(start),
                                    uids.begin() + static_cast<std::ptrdiff_t>(end));
        std::vector<DbRow> rows;
        if (!database_.query("SELECT client_uid, item_id FROM item_instances WHERE client_uid IN (" +
                                 placeholder_list(end - start) + ")",
                             params, rows)) {
            return false;
        }
        for (const DbRow& row : rows) {
            foundOut[row.columns[0].value_or("")] = to_ll(row.columns[1]);
        }
    }
    return true;
}

// Many mints for one requester in ONE transaction (quick open and auto trade-
// up).
bool InventoryRepository::mint_batch(unsigned long long requesterSteamId,
                                     const std::string& oddsProfile,
                                     std::vector<MintUnit>& unitsInOut,
                                     bool& replayOut,
                                     int& requesterVersionOut,
                                     std::string& errorOut)
{
    replayOut = false;
    requesterVersionOut = 0;
    errorOut.clear();

    if (requesterSteamId == 0) {
        errorOut = "No requester.";
        return false;
    }
    if (unitsInOut.empty()) {
        errorOut = "Nothing to mint.";
        return false;
    }

    std::vector<std::string> uids;
    std::vector<long long> consumeIds;
    {
        std::unordered_set<std::string> uidSeen;
        std::unordered_set<long long> consumeSeen;
        for (MintUnit& unit : unitsInOut) {
            if (unit.minted.item.clientUid.size() != 32) {
                errorOut = "Every minted item needs a 32-character idempotency key.";
                return false;
            }
            if (!uidSeen.insert(unit.minted.item.clientUid).second) {
                errorOut = "an idempotency key was used twice in one request";
                return false;
            }
            // A batch mints for the requester only (no gifts here).
            unit.minted.ownerSteamId = requesterSteamId;
            uids.push_back(unit.minted.item.clientUid);
            for (long long dbItemId : unit.consumeDbItemIds) {
                if (dbItemId <= 0 || !consumeSeen.insert(dbItemId).second) {
                    errorOut = "an item was listed more than once";
                    return false;
                }
                consumeIds.push_back(dbItemId);
            }
        }
    }

    if (!database_.begin_transaction()) {
        errorOut = database_.last_error();
        return false;
    }
    const auto fail = [this, &errorOut] {
        if (errorOut.empty()) {
            errorOut = database_.last_error();
        }
        database_.rollback();
        return false;
    };
    // The lost-answer case, as in mint_items: every uid already stored means
    // this batch committed before and nothing is to be done but describe it.
    const auto take_replay = [&](const std::unordered_map<std::string, long long>& found) {
        for (MintUnit& unit : unitsInOut) {
            unit.minted.item.dbItemId = found.at(unit.minted.item.clientUid);
        }
        database_.rollback();
        replayOut = true;
        get_inventory_version(requesterSteamId, requesterVersionOut);
        return true;
    };

    // ---- replay ------------------------------------------------------------
    {
        std::unordered_map<std::string, long long> found;
        if (!find_client_uids(uids, found)) {
            return fail();
        }
        if (found.size() == uids.size()) {
            return take_replay(found);
        }
        if (!found.empty()) {
            errorOut = "mixed replay: some of those idempotency keys already exist";
            return fail();
        }
    }

    const long long now = static_cast<long long>(std::time(nullptr));
    static constexpr std::size_t kChunk = 400;      // ids per IN list
    static constexpr std::size_t kRowsPerStatement = 100;  // rows per multi-row INSERT

    // Multi-row INSERT: `values` is rows x `columns`, flattened.
    const auto insert_rows = [this](const std::string& head, const std::string& rowPlaceholder,
                                    std::size_t columns, const std::vector<DbValue>& values) {
        const std::size_t rows = columns == 0 ? 0 : values.size() / columns;
        for (std::size_t start = 0; start < rows; start += kRowsPerStatement) {
            const std::size_t end = std::min(rows, start + kRowsPerStatement);
            std::string sql = head;
            for (std::size_t r = start; r < end; ++r) {
                sql += r == start ? " " : ",";
                sql += rowPlaceholder;
            }
            std::vector<DbValue> params(values.begin() + static_cast<std::ptrdiff_t>(start * columns),
                                        values.begin() + static_cast<std::ptrdiff_t>(end * columns));
            if (!database_.execute(sql, params)) {
                return false;
            }
        }
        return true;
    };
    // One statement per chunk of ids: `sqlHead` ends just before the IN list.
    const auto execute_in = [this](const std::string& sqlHead, const std::vector<long long>& ids,
                                   const std::string& sqlTail) {
        for (std::size_t start = 0; start < ids.size(); start += kChunk) {
            const std::size_t end = std::min(ids.size(), start + kChunk);
            std::vector<DbValue> params;
            params.reserve(end - start);
            for (std::size_t i = start; i < end; ++i) {
                params.emplace_back(static_cast<unsigned long long>(ids[i]));
            }
            if (!database_.execute(sqlHead + "(" + placeholder_list(end - start) + ")" + sqlTail, params)) {
                return false;
            }
        }
        return true;
    };

    // ---- consume -----------------------------------------------------------
    //
    // Locked FOR UPDATE and re-proved inside the transaction, exactly as
    // mint_items does row by row: the caller's read was outside it.
    if (!consumeIds.empty()) {
        std::unordered_set<long long> live;
        for (std::size_t start = 0; start < consumeIds.size(); start += kChunk) {
            const std::size_t end = std::min(consumeIds.size(), start + kChunk);
            std::vector<DbValue> params;
            for (std::size_t i = start; i < end; ++i) {
                params.emplace_back(static_cast<unsigned long long>(consumeIds[i]));
            }
            params.emplace_back(requesterSteamId);
            std::vector<DbRow> rows;
            if (!database_.query("SELECT item_id FROM item_instances WHERE item_id IN (" +
                                     placeholder_list(end - start) +
                                     ") AND owner_steam_id=? AND deleted=0 FOR UPDATE",
                                 params, rows)) {
                return fail();
            }
            for (const DbRow& row : rows) {
                live.insert(to_ll(row.columns[0]));
            }
        }
        if (live.size() != consumeIds.size()) {
            // Our own earlier attempt racing this one (see mint_items): if the
            // uids exist NOW, that attempt committed and this is its replay.
            std::unordered_map<std::string, long long> found;
            if (find_client_uids(uids, found) && found.size() == uids.size()) {
                return take_replay(found);
            }
            errorOut = "one of those items was already used";
            return fail();
        }

        // Pending trades, under the row locks. A failed read answers
        // "reserved", as item_in_pending_trade does.
        for (std::size_t start = 0; start < consumeIds.size(); start += kChunk) {
            const std::size_t end = std::min(consumeIds.size(), start + kChunk);
            std::vector<DbValue> params;
            for (std::size_t i = start; i < end; ++i) {
                params.emplace_back(static_cast<unsigned long long>(consumeIds[i]));
            }
            std::vector<DbRow> rows;
            const bool read = database_.query(
                "SELECT DISTINCT ti.item_id FROM trade_items ti JOIN trade_history th ON th.trade_id = ti.trade_id"
                " WHERE ti.item_id IN (" + placeholder_list(end - start) + ") AND " +
                    pending_trade_sql("th", static_cast<std::time_t>(now)),
                params, rows);
            if (!read || !rows.empty()) {
                errorOut = "one of those items is in a pending trade offer - cancel the offer first";
                return fail();
            }
        }

        if (!execute_in("DELETE FROM inventories WHERE item_id IN ", consumeIds, "") ||
            !execute_in("DELETE FROM item_stickers WHERE item_id IN ", consumeIds, "") ||
            !execute_in("DELETE FROM player_loadouts WHERE item_id IN ", consumeIds, "") ||
            !execute_in("UPDATE item_instances SET deleted=1 WHERE item_id IN ", consumeIds, "")) {
            return fail();
        }

        // owner -> same owner, `reason` says consumed (see mint_items).
        std::vector<DbValue> history;
        for (const MintUnit& unit : unitsInOut) {
            const std::string reason = "consumed_" + unit.kind;
            for (long long dbItemId : unit.consumeDbItemIds) {
                history.emplace_back(static_cast<unsigned long long>(dbItemId));
                history.emplace_back(requesterSteamId);
                history.emplace_back(requesterSteamId);
                history.emplace_back(now);
                history.emplace_back(cut_utf8_bytes(reason, 32));
            }
        }
        if (!insert_rows("INSERT INTO ownership_history (item_id, previous_owner, new_owner, changed_at, reason)"
                         " VALUES",
                         "(?,?,?,?,?)", 5, history)) {
            return fail();
        }
    }

    // ---- insert: definitions, items, inventories, history, stickers --------
    {
        std::vector<MintedRow*> rows;
        std::vector<std::string> kinds;
        for (MintUnit& unit : unitsInOut) {
            rows.push_back(&unit.minted);
            kinds.push_back(unit.kind);
        }
        if (!insert_minted_rows(rows, kinds, now, errorOut)) {
            return fail();
        }
    }

    // ---- the ledger rows: one per unit, as single mints write them -----------
    {
        const std::string profile = cut_utf8_bytes(oddsProfile, 16);
        std::vector<DbValue> events;
        for (const MintUnit& unit : unitsInOut) {
            events.emplace_back(requesterSteamId);
            events.emplace_back(cut_utf8_bytes(unit.kind, 24));
            events.emplace_back(profile);
            events.emplace_back(static_cast<long long>(unit.consumeDbItemIds.size()));
            events.emplace_back(1LL);
            events.emplace_back(static_cast<long long>(unit.minted.item.rarity));
            events.emplace_back(unit.minted.item.clientUid);
            events.emplace_back(0LL);
            events.emplace_back(cut_utf8_bytes(unit.detail, 255));
            events.emplace_back(now);
        }
        if (!insert_rows("INSERT INTO mint_events (steam_id, kind, odds_profile, consumed_count, produced_count,"
                         " top_rarity, client_uid, price_cents, detail, created_at) VALUES",
                         "(?,?,?,?,?,?,?,?,?,?)", 10, events)) {
            return fail();
        }
    }

    // ---- version: one bump for the batch -----------------------------------
    if (!database_.execute("UPDATE players SET inventory_version = inventory_version + 1 WHERE steam_id=?",
                           {requesterSteamId})) {
        return fail();
    }
    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }
    get_inventory_version(requesterSteamId, requesterVersionOut);
    return true;
}

// Newest first. `limit` is clamped to something a panel can render. `player`
// narrows to one person: a substring of their in-game name, or an exact
// SteamID64.
bool InventoryRepository::list_mint_events(int limit, const std::string& player,
                                           std::vector<MintEventRow>& rowsOut)
{
    rowsOut.clear();
    if (limit <= 0 || limit > 500) {
        limit = 100;
    }

    // The search, when there is one. Matched the same way the player search
    // box everywhere else in the admin panel is: a substring of either name
    // the players table holds, or an exact SteamID64.
    //
    // Both name columns, not just the shown one. A player who set a CS:GO
    // Project username still unboxed under their Steam name last month, and an
    // operator looking into somebody will type whichever they were given --
    // matching only the current display name makes the older half of that
    // person's history unfindable.
    //
    // Bound parameters. This string comes from a text field.
    std::string filter;
    std::vector<DbValue> params;
    // Trimmed here rather than trusted: a name pasted out of a chat log
    // arrives with a space on the end more often than not, and " foxie " must
    // find the same rows "foxie" does.
    std::string query = player;
    while (!query.empty() && std::isspace(static_cast<unsigned char>(query.front()))) {
        query.erase(query.begin());
    }
    while (!query.empty() && std::isspace(static_cast<unsigned char>(query.back()))) {
        query.pop_back();
    }
    if (!query.empty()) {
        const unsigned long long numericId =
            query.find_first_not_of("0123456789") == std::string::npos
                ? std::strtoull(query.c_str(), nullptr, 10)
                : 0ULL;
        filter =
            " WHERE (p.persona_name LIKE CONCAT('%', ?, '%')"
            " OR p.display_name LIKE CONCAT('%', ?, '%')"
            " OR m.steam_id = ?)";
        params.push_back(query);
        params.push_back(query);
        params.push_back(numericId);
    }

    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT m.mint_id, m.steam_id, COALESCE(" CS_SHOWN_NAME("p") ", ''), m.kind, m.odds_profile,"
            " m.consumed_count, m.produced_count, m.top_rarity, COALESCE(m.client_uid, ''),"
            " m.price_cents, m.detail, m.created_at"
            " FROM mint_events m"
            " LEFT JOIN players p ON p.steam_id = m.steam_id"
            + filter +
            " ORDER BY m.mint_id DESC LIMIT " + std::to_string(limit),
            params, rows)) {
        return false;
    }

    rowsOut.reserve(rows.size());
    for (const auto& row : rows) {
        MintEventRow event;
        event.mintId = to_ull(row.columns[0]);
        event.steamId = to_ull(row.columns[1]);
        event.persona = row.columns[2].value_or("");
        event.kind = row.columns[3].value_or("");
        event.oddsProfile = row.columns[4].value_or("base");
        event.consumedCount = to_int(row.columns[5]);
        event.producedCount = to_int(row.columns[6]);
        event.topRarity = to_int(row.columns[7]);
        event.clientUid = row.columns[8].value_or("");
        event.priceCents = to_ll(row.columns[9]);
        event.detail = row.columns[10].value_or("");
        event.createdAt = static_cast<std::time_t>(to_ll(row.columns[11]));
        rowsOut.push_back(std::move(event));
    }
    return true;
}

// ===========================================================================
// Integrity events
// ===========================================================================

bool InventoryRepository::record_integrity_event(unsigned long long steamId64,
                                                 const std::string& kind,
                                                 const std::string& detail)
{
    // Never transactional, never fatal. A refusal that could not be WRITTEN
    // DOWN is still a refusal; making the alert load-bearing would mean a full
    // disk turns "we blocked a forged item" into "we accepted it".
    if (!database_.execute(
            "INSERT INTO integrity_events (steam_id, kind, detail, created_at) VALUES (?,?,?,?)",
            {steamId64,
             cut_utf8_bytes(kind, 32),
             cut_utf8_bytes(detail, 4000),
             static_cast<long long>(std::time(nullptr))})) {
        log_error("integrity", "could not record a " + kind + " event for " +
                                   std::to_string(steamId64) + ": " + database_.last_error());
        return false;
    }
    return true;
}

// The list of things that looked wrong with items.
bool InventoryRepository::list_integrity_events(int limit, bool unresolvedOnly,
                                                std::vector<IntegrityEventRow>& rowsOut)
{
    rowsOut.clear();
    if (limit <= 0 || limit > 500) {
        limit = 200;
    }

    std::string sql =
        "SELECT e.event_id, e.steam_id, COALESCE(" CS_SHOWN_NAME("p") ", ''), e.kind, e.detail,"
        " e.created_at, e.resolved_by, e.resolved_at"
        " FROM integrity_events e"
        " LEFT JOIN players p ON p.steam_id = e.steam_id";
    if (unresolvedOnly) {
        sql += " WHERE e.resolved_at = 0";
    }
    sql += " ORDER BY e.event_id DESC LIMIT " + std::to_string(limit);

    std::vector<DbRow> rows;
    if (!database_.query(sql, {}, rows)) {
        return false;
    }

    rowsOut.reserve(rows.size());
    for (const auto& row : rows) {
        IntegrityEventRow event;
        event.eventId = to_ull(row.columns[0]);
        event.steamId = to_ull(row.columns[1]);
        event.persona = row.columns[2].value_or("");
        event.kind = row.columns[3].value_or("");
        event.detail = row.columns[4].value_or("");
        event.createdAt = static_cast<std::time_t>(to_ll(row.columns[5]));
        event.resolvedBy = to_ull(row.columns[6]);
        event.resolvedAt = static_cast<std::time_t>(to_ll(row.columns[7]));
        rowsOut.push_back(std::move(event));
    }
    return true;
}

bool InventoryRepository::resolve_integrity_event(unsigned long long eventId,
                                                  unsigned long long resolvedBy,
                                                  std::string& errorOut)
{
    errorOut.clear();
    if (!database_.execute(
            "UPDATE integrity_events SET resolved_by=?, resolved_at=? WHERE event_id=? AND resolved_at=0",
            {resolvedBy, static_cast<long long>(std::time(nullptr)), eventId})) {
        errorOut = database_.last_error();
        return false;
    }
    if (database_.affected_rows() == 0) {
        errorOut = "That integrity event does not exist, or is already resolved.";
        return false;
    }
    return true;
}

// Recent mint counts for one player: how many, and how many were gold or Covert.
// DETECTION ONLY -- nothing acts on this; it decides whether a row appears in
// the integrity panel for a human to look at.
bool InventoryRepository::mint_streak_stats(unsigned long long steamId64, int lastN,
                                            int& mintsOut, int& goldOut, int& redOut,
                                            std::string& oddsProfileOut)
{
    mintsOut = 0;
    goldOut = 0;
    redOut = 0;
    oddsProfileOut = "base";

    if (lastN <= 0 || lastN > 1000) {
        lastN = 50;
    }

    // 10 Nov 2026: ordered by created_at, mint_id (the player index's own
    // order) instead of mint_id alone. Ordered by mint_id, the database
    // walked the whole 39 million row table backwards looking for this
    // player's unboxes, hit the 3.5 second limit and failed -- after every
    // case opening, while the host's main lock was held, so every player
    // waited. Now it reads only this player's rows, newest first. Same
    // results: created_at only ever goes up with mint_id.
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT top_rarity, odds_profile FROM mint_events"
            " WHERE steam_id=? AND kind='unbox' ORDER BY created_at DESC, mint_id DESC LIMIT " + std::to_string(lastN),
            {steamId64}, rows)) {
        return false;
    }

    for (const auto& row : rows) {
        mintsOut++;
        const int rarity = to_int(row.columns[0]);
        // The gold bucket is quality, not rarity: a rare special is stored
        // clamped to 6 like a Covert, so the roll records 99 in top_rarity for
        // it. See the register's note on RarityUnusual being a sentinel.
        if (rarity >= 99) {
            goldOut++;
        } else if (rarity == 6) {
            redOut++;
        }
        if (mintsOut == 1) {
            oddsProfileOut = row.columns[1].value_or("base");
        }
    }

    return true;
}

// ---------------------------------------------------------------------------
// The economy epoch.
// ---------------------------------------------------------------------------

// Reads the epoch without establishing one. Empty struct if there is none.
bool InventoryRepository::economy_epoch(EconomyEpoch& epochOut)
{
    epochOut = EconomyEpoch{};

    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT established_at, retired_items, retired_players, note"
            " FROM economy_epoch WHERE epoch_id = 1",
            {}, rows)) {
        return false;
    }
    if (rows.empty()) {
        return true;  // no epoch yet is not an error; it is a state
    }

    epochOut.establishedAt = static_cast<std::time_t>(to_ll(rows[0].columns[0]));
    epochOut.retiredItems = to_ll(rows[0].columns[1]);
    epochOut.retiredPlayers = to_ll(rows[0].columns[2]);
    epochOut.note = rows[0].columns[3].value_or(std::string());
    return true;
}

// The host-wide master switch for the admin unbox profile. What it is NOT: a way
// to set odds.
bool InventoryRepository::admin_odds_enabled(bool& enabledOut)
{
    enabledOut = false;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT admin_odds_enabled FROM host_settings WHERE settings_id = 1",
                         {}, rows)) {
        return false;
    }
    if (rows.empty()) {
        return true;  // no row yet is not an error; it is "off", the default
    }
    enabledOut = to_ll(rows[0].columns[0]) != 0;
    return true;
}

// This admin's OWN toggle (admin_whitelist.odds_boost). True for a whitelisted
// admin who has never turned it off; false for one who has, and false for anyone
// not on the whitelist.
bool InventoryRepository::admin_odds_preference(unsigned long long steamId64, bool& enabledOut)
{
    enabledOut = false;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT odds_boost FROM admin_whitelist WHERE steam_id=?", {steamId64}, rows)) {
        // No column: the migration is MariaDB-only. Whitelisted means on.
        rows.clear();
        if (!database_.query("SELECT 1 FROM admin_whitelist WHERE steam_id=?", {steamId64}, rows)) {
            return false;
        }
        enabledOut = !rows.empty();
        return true;
    }
    enabledOut = !rows.empty() && to_ll(rows[0].columns[0]) != 0;
    return true;
}

bool InventoryRepository::set_admin_odds_preference(unsigned long long steamId64, bool enabled)
{
    if (!database_.execute("UPDATE admin_whitelist SET odds_boost=? WHERE steam_id=?",
                           {static_cast<long long>(enabled ? 1 : 0), steamId64})) {
        return false;
    }
    // Their own odds, their own audit line: the integrity panel's streak rows
    // name the profile an unbox rolled, and this is how "why was this admin
    // on base odds that hour" gets answered.
    audit_admin_action(steamId64, "admin_odds_self", steamId64,
                       enabled ? "own admin unbox odds ENABLED" : "own admin unbox odds DISABLED");
    return true;
}

bool InventoryRepository::set_admin_odds_enabled(bool enabled, unsigned long long adminSteamId)
{
    const long long now = static_cast<long long>(std::time(nullptr));
    // Upsert on the one row. ON DUPLICATE KEY rather than a SELECT-then-branch
    // so two admins pressing the button at the same moment cannot race into
    // two rows or into none.
    if (!database_.execute(
            "INSERT INTO host_settings (settings_id, admin_odds_enabled, updated_at, updated_by)"
            " VALUES (1,?,?,?)"
            " ON DUPLICATE KEY UPDATE admin_odds_enabled = VALUES(admin_odds_enabled),"
            " updated_at = VALUES(updated_at), updated_by = VALUES(updated_by)",
            {static_cast<long long>(enabled ? 1 : 0), now,
             static_cast<unsigned long long>(adminSteamId)})) {
        return false;
    }
    // Logged like every other admin action. Turning your own drop odds up is
    // precisely the thing an audit log is for, and a switch that left no trace
    // would make the integrity panel's own rows impossible to interpret later.
    audit_admin_action(adminSteamId, "admin_odds", adminSteamId,
                       enabled ? "admin unbox odds ENABLED" : "admin unbox odds DISABLED");
    return true;
}

// The inventory voucher secret (host_settings.voucher_secret).
bool InventoryRepository::get_voucher_secret(std::string& secretOut)
{
    secretOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT voucher_secret FROM host_settings WHERE settings_id = 1", {}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        secretOut = rows[0].columns[0].value_or(std::string());
    }
    return true;
}

bool InventoryRepository::set_voucher_secret_if_empty(const std::string& secret, std::string& storedOut)
{
    const long long now = static_cast<long long>(std::time(nullptr));
    // Make sure the one settings row exists, then fill the slot only if it
    // is still empty -- the second host to start keeps the first one's key.
    if (!database_.execute(
            "INSERT IGNORE INTO host_settings (settings_id, admin_odds_enabled, updated_at, updated_by)"
            " VALUES (1, 0, ?, 0)",
            {now})) {
        return false;
    }
    if (!database_.execute(
            "UPDATE host_settings SET voucher_secret = ? WHERE settings_id = 1 AND voucher_secret = ''",
            {secret})) {
        return false;
    }
    return get_voucher_secret(storedOut);
}

// Establishes the epoch if it does not exist, and reports it either way.
bool InventoryRepository::establish_economy_epoch(EconomyEpoch& epochOut)
{
    if (!economy_epoch(epochOut)) {
        return false;
    }
    if (epochOut.establishedAt != 0) {
        return true;  // already established; nothing to retire, ever again
    }

    // Count BEFORE retiring, because the counts are the record of what this
    // cost and the rows are about to stop matching `deleted = 0`.
    long long items = 0;
    long long players = 0;
    {
        std::vector<DbRow> rows;
        if (database_.query(
                "SELECT COUNT(*), COUNT(DISTINCT owner_steam_id)"
                " FROM item_instances WHERE deleted = 0",
                {}, rows) && !rows.empty()) {
            items = to_ll(rows[0].columns[0]);
            players = to_ll(rows[0].columns[1]);
        }
    }

    // Loadout and inventory rows first. They point at item ids, and an equipped
    // item that has been retired underneath its loadout row is a weapon the
    // game asks the GC for and never receives -- which the client renders as an
    // empty hand rather than as an error. The key retirement above this file
    // learned the same lesson; this is the same two-step.
    static_cast<void>(database_.execute(
        "DELETE FROM player_loadouts WHERE item_id IN"
        " (SELECT item_id FROM item_instances WHERE deleted = 0)"));
    static_cast<void>(database_.execute(
        "DELETE FROM inventories WHERE item_id IN"
        " (SELECT item_id FROM item_instances WHERE deleted = 0)"));

    // The retirement itself. `origin` is stamped so the set stays identifiable
    // after the fact: `WHERE origin = 'pre_mint_retired'` is how an operator
    // finds exactly what the cutover took, and how they would give it back.
    if (!database_.execute(
            "UPDATE item_instances SET deleted = 1, origin = 'pre_mint_retired'"
            " WHERE deleted = 0")) {
        return false;
    }

    // Every launcher holding a stale copy has to be told. The version poll is
    // the only thing that makes a client re-read its inventory, so without this
    // bump the players who were online through the cutover keep showing items
    // the host no longer has -- and keep being refused when they try to use
    // them, with no explanation.
    static_cast<void>(database_.execute(
        "UPDATE players SET inventory_version = inventory_version + 1"));

    const std::time_t now = std::time(nullptr);
    if (!database_.execute(
            "INSERT INTO economy_epoch (epoch_id, established_at, retired_items,"
            " retired_players, note) VALUES (1,?,?,?,?)",
            {static_cast<long long>(now), items, players,
             std::string("Host minting cutover: every item created before this "
                         "moment was client-authoritative and has been retired.")})) {
        return false;
    }

    epochOut.establishedAt = now;
    epochOut.retiredItems = items;
    epochOut.retiredPlayers = players;
    epochOut.note = "Host minting cutover: every item created before this moment "
                    "was client-authoritative and has been retired.";
    return true;
}

}  // namespace cs
