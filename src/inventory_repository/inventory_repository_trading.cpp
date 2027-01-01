// ---------------------------------------------------------------------------
// Trade offers: creating, accepting, cancelling, expiring and listing them.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

namespace cs {

namespace {

// The most offers one player may have open at once (their own, pending).
constexpr long long kMaxOpenOffers = 10;
// After a receiver declines, how long the same sender must wait before
// offering that receiver again. Not applied to a counter offer.
constexpr long long kOfferCooldownSeconds = 60 * 60;
// The most characters an offer's note may carry (the column is VARCHAR(200)).
constexpr std::size_t kTradeNoteMaxChars = 200;
}  // namespace

// ---------------------------------------------------------------------------
// Trades
// ---------------------------------------------------------------------------

// Locks (FOR UPDATE) and validates every item of one trade side inside the
// current transaction.
bool InventoryRepository::item_in_pending_trade(unsigned long long itemId)
{
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT 1 FROM trade_items ti JOIN trade_history th ON th.trade_id = ti.trade_id "
            "WHERE ti.item_id = ? AND " + pending_trade_sql("th", std::time(nullptr)) + " LIMIT 1",
            {itemId}, rows)) {
        // A failed read answers "reserved": the mint that follows a wrong
        // "free" destroys an item somebody was promised, and the mint that
        // follows a wrong "reserved" is retried.
        return true;
    }
    return !rows.empty();
}

bool InventoryRepository::lock_and_validate_trade_items(const std::vector<unsigned long long>& itemIds,
                                                        unsigned long long expectedOwner,
                                                        bool checkPendingTrades,
                                                        unsigned long long ignoreTradeId,
                                                        std::string& errorOut,
                                                        const TradeUnits* unitsInTrade,
                                                        bool itemsAreUnitContents)
{
    // SPEED (7 Oct 2026): the rows are locked and read in ONE statement per
    // 400 items, and the "reserved by another offer" question is asked once
    // for the same 400, where each item used to cost two round trips (a
    // 256-item offer was 500 statements to create and 1,000 to accept, all
    // under the host's one lock). The checks below are the same checks, on
    // the same columns, in the same order, item by item.
    std::unordered_map<unsigned long long, DbRow> lockedRows;
    std::unordered_set<unsigned long long> reservedElsewhere;
    constexpr std::size_t kChunk = 400;
    for (std::size_t from = 0; from < itemIds.size(); from += kChunk) {
        const std::size_t to = std::min(itemIds.size(), from + kChunk);
        std::string in;
        std::vector<DbValue> params;
        params.reserve(to - from + 1);
        for (std::size_t i = from; i < to; ++i) {
            in += i == from ? "?" : ",?";
            params.emplace_back(itemIds[i]);
        }
        std::vector<DbRow> chunkRows;
        if (!database_.query(
                "SELECT ii.owner_steam_id, ii.deleted, ii.trade_lock_until, inv.storage_unit_id, d.collection_name,"
                " ii.item_id "
                "FROM item_instances ii LEFT JOIN inventories inv ON inv.item_id = ii.item_id "
                "JOIN item_definitions d ON d.definition_id = ii.definition_id "
                "WHERE ii.item_id IN (" + in + ") FOR UPDATE",
                params, chunkRows)) {
            errorOut = database_.last_error();
            return false;
        }
        for (DbRow& chunkRow : chunkRows) {
            const unsigned long long lockedId = to_ull(chunkRow.columns[5]);
            lockedRows.emplace(lockedId, std::move(chunkRow));
        }
        if (checkPendingTrades) {
            std::vector<DbRow> reservedRows;
            params.emplace_back(ignoreTradeId);
            if (!database_.query(
                    "SELECT DISTINCT ti.item_id FROM trade_items ti JOIN trade_history th ON th.trade_id = ti.trade_id "
                    "WHERE ti.item_id IN (" + in + ") AND " + pending_trade_sql("th", std::time(nullptr)) +
                    " AND th.trade_id <> ?",
                    params, reservedRows)) {
                errorOut = database_.last_error();
                return false;
            }
            for (const DbRow& reservedRow : reservedRows) {
                reservedElsewhere.insert(to_ull(reservedRow.columns[0]));
            }
        }
    }

    for (const unsigned long long itemId : itemIds) {
        std::vector<DbRow> rows;
        {
            const auto lockedRow = lockedRows.find(itemId);
            if (lockedRow != lockedRows.end()) {
                rows.push_back(lockedRow->second);
            }
        }
        if (rows.empty() || to_int(rows.front().columns[1]) != 0) {
            errorOut = "An item in this trade no longer exists.";
            return false;
        }
        // A base weapon -- a stock gun with a sticker on it -- is the gun
        // everybody has. The launcher never offers one; this is for a client
        // that names the id anyway.
        if (cs::is_base_weapon_collection(rows.front().columns[4].value_or(""))) {
            errorOut = "A stock weapon cannot be traded.";
            return false;
        }
        if (to_ull(rows.front().columns[0]) != expectedOwner) {
            errorOut = "An item in this trade is no longer owned by the offering player.";
            return false;
        }
        const long long lockUntil = to_ll(rows.front().columns[2]);
        if (lockUntil > static_cast<long long>(std::time(nullptr))) {
            errorOut = "An item in this trade is still trade locked.";
            return false;
        }
        if (rows.front().columns[3].has_value()) {
            const unsigned long long storedIn = to_ull(rows.front().columns[3]);
            const auto unit = unitsInTrade ? unitsInTrade->find(storedIn) : TradeUnits::const_iterator{};
            const bool inOfferedUnit = unitsInTrade && unit != unitsInTrade->end();
            if (itemsAreUnitContents && inOfferedUnit) {
                // Carried, not offered: this is one of the unit's contents and
                // the unit is in the trade. Exactly what the snapshot names.
            } else if (inOfferedUnit) {
                // Offered loose AND inside a unit that is also on the table.
                // The unit carries its contents, so the loose copy is a double
                // offer of one item; the message names the unit so the player
                // knows which card to take out of the offer.
                errorOut = "An item in this trade is inside '" + unit->second +
                           "', which is also in the trade. The unit carries its contents, so leave "
                           "the item inside it or take it out of the unit first.";
                return false;
            } else {
                errorOut = "An item in this trade is stored inside a storage unit. Move it to the main inventory first.";
                return false;
            }
        }

        if (checkPendingTrades && reservedElsewhere.count(itemId) != 0) {
            errorOut = "An item in this trade is already reserved by another pending trade.";
            return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Storage units in trades.
//
// A unit is an ordinary item row that happens to have a storage_units row
// behind it (casket_item_id), and the items inside it are ordinary
// inventories rows pointing at that storage_units row. Before this, a unit
// could be offered and accepted like any item, and accept_trade moved ONLY
// the unit's own row: the contents stayed owned by the sender, pointing at a
// unit the receiver now held, and the sender's next rewrite dropped them
// loose onto the sender's floor while the receiver opened an empty box. So
// the cascade below is first a correctness fix and only then a feature.
// ---------------------------------------------------------------------------

// The storage_units row behind an item, when the item IS a storage unit:
// unitIdOut stays 0 for any other item. False only on a database error.
bool InventoryRepository::storage_unit_of_item(unsigned long long casketItemId,
                                               unsigned long long& unitIdOut,
                                               std::string& unitNameOut)
{
    unitIdOut = 0;
    unitNameOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT storage_unit_id, unit_name FROM storage_units WHERE casket_item_id = ?"
                         " ORDER BY storage_unit_id LIMIT 1",
                         {casketItemId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        unitIdOut = to_ull(rows.front().columns[0]);
        unitNameOut = rows.front().columns[1].value_or("Storage Unit");
        if (unitNameOut.empty()) {
            unitNameOut = "Storage Unit";
        }
    }
    return true;
}

// Every live (not deleted) item inside one unit, ascending by item_id.
bool InventoryRepository::storage_unit_contents(unsigned long long storageUnitId,
                                                std::vector<unsigned long long>& itemIdsOut)
{
    itemIdsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT inv.item_id FROM inventories inv"
                         " JOIN item_instances ii ON ii.item_id = inv.item_id"
                         " WHERE inv.storage_unit_id = ? AND ii.deleted = 0 ORDER BY inv.item_id",
                         {storageUnitId}, rows)) {
        return false;
    }
    itemIdsOut.reserve(rows.size());
    for (const auto& row : rows) {
        itemIdsOut.push_back(to_ull(row.columns[0]));
    }
    return true;
}

// Whether trade_history really has cancel_reason. Same scar, same fix as
// trade_cash_supported below.
bool InventoryRepository::trade_reason_supported()
{
    if (tradeReasonColumn_ >= 0) {
        return tradeReasonColumn_ == 1;
    }
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT COLUMN_NAME FROM information_schema.COLUMNS"
            " WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'trade_history'"
            " AND COLUMN_NAME = 'cancel_reason'",
            {}, rows)) {
        tradeReasonColumn_ = 0;
        return false;
    }
    tradeReasonColumn_ = rows.empty() ? 0 : 1;
    return tradeReasonColumn_ == 1;
}

// Resolves a pending trade as cancelled BY NOBODY: status 2, resolved now, and
// the reason stored for the page. Runs inside whatever transaction the caller
// holds. No-op on a trade that is not pending.
bool InventoryRepository::cancel_trade_with_reason(unsigned long long tradeId, const std::string& reason)
{
    const long long now = static_cast<long long>(std::time(nullptr));
    if (trade_reason_supported()) {
        return database_.execute(
            "UPDATE trade_history SET status = 2, resolved_at = ?, cancel_reason = ?"
            " WHERE trade_id = ? AND status = 0",
            {now, reason, tradeId});
    }
    // Without the column the trade still ends; only the sentence is lost.
    return database_.execute(
        "UPDATE trade_history SET status = 2, resolved_at = ? WHERE trade_id = ? AND status = 0",
        {now, tradeId});
}

namespace {

// The one sentence a self-cancelled trade shows. Shared by the accept-time
// comparison and the proactive path so both sides read the same words.
constexpr const char* kUnitContentsChangedReason = "cancelled: the storage unit's contents changed";
}  // namespace

bool InventoryRepository::cancel_trades_touching_units(const std::vector<unsigned long long>& storageUnitIds)
{
    for (const unsigned long long storageUnitId : storageUnitIds) {
        // Pending trades that carry this unit. Through trade_items rather than
        // the snapshot table on purpose: a unit that was EMPTY when offered
        // has no snapshot rows, and adding something to it is still a change.
        // Indexed on trade_items.item_id and storage_units.casket_item_id, so
        // the cost is one small read per unit whose link actually moved --
        // and this is only called for those.
        std::vector<DbRow> rows;
        if (!database_.query(
                "SELECT DISTINCT ti.trade_id FROM storage_units su"
                " JOIN trade_items ti ON ti.item_id = su.casket_item_id"
                " JOIN trade_history th ON th.trade_id = ti.trade_id"
                " WHERE su.storage_unit_id = ? AND " + pending_trade_sql("th", std::time(nullptr)),
                {storageUnitId}, rows)) {
            return false;
        }
        for (const auto& row : rows) {
            if (!cancel_trade_with_reason(to_ull(row.columns[0]), kUnitContentsChangedReason)) {
                return false;
            }
        }
    }
    return true;
}

// Generic column probe behind the *_supported() readers: -1 unknown, then 0/1
// remembered in `cache`. A probe that could not run answers "absent".
bool InventoryRepository::column_supported(int& cache, const char* table, const char* column)
{
    if (cache >= 0) {
        return cache == 1;
    }
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT COLUMN_NAME FROM information_schema.COLUMNS"
            " WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = ? AND COLUMN_NAME = ?",
            {std::string(table), std::string(column)}, rows)) {
        // Same direction as trade_cash_supported: a probe that could not run
        // answers "absent", and the feature that needs the column is refused
        // out loud rather than written into a column that is not there.
        cache = 0;
        return false;
    }
    cache = rows.empty() ? 0 : 1;
    return cache == 1;
}

bool InventoryRepository::trade_expiry_supported()
{
    return column_supported(tradeExpiryColumn_, "trade_history", "expires_at");
}

bool InventoryRepository::trade_note_supported()
{
    return column_supported(tradeNoteColumn_, "trade_history", "note");
}

bool InventoryRepository::trade_counter_supported()
{
    return column_supported(tradeCounterColumn_, "trade_history", "counter_of_trade_id");
}

bool InventoryRepository::player_offers_from_supported()
{
    return column_supported(playerOffersFromColumn_, "players", "offers_from");
}

bool InventoryRepository::flash_claim_supported()
{
    return column_supported(flashClaimColumn_, "shop_flash_purchases", "claim_open");
}

std::string InventoryRepository::pending_trade_sql(const char* alias, std::time_t now)
{
    const std::string prefix = (alias != nullptr && *alias != '\0') ? std::string(alias) + "." : std::string();
    std::string sql = prefix + "status = 0";
    if (trade_expiry_supported()) {
        sql += " AND (" + prefix + "expires_at = 0 OR " + prefix + "expires_at > " +
               std::to_string(static_cast<long long>(now)) + ")";
    }
    return sql;
}

namespace {

// The most one side may put into a single offer, in US cents. The same ceiling
// the wallet itself clamps to: an offer that could never be paid is not an
// offer, and letting one be composed only moves the refusal to the accept.
constexpr long long kMaxTradeCents = 100000000LL;  // $1,000,000.00
}  // namespace

// Creates a pending trade offer in one transaction.
bool InventoryRepository::create_trade(unsigned long long senderSteamId, unsigned long long receiverSteamId,
                                       const std::vector<unsigned long long>& senderItemIds,
                                       const std::vector<unsigned long long>& receiverItemIds,
                                       long long senderCents, long long receiverCents,
                                       unsigned long long& tradeIdOut, std::string& errorOut,
                                       const std::string& note,
                                       unsigned long long counterOfTradeId)
{
    tradeIdOut = 0;
    errorOut.clear();
    if (senderSteamId == 0 || receiverSteamId == 0 || senderSteamId == receiverSteamId) {
        errorOut = "You cannot trade with yourself.";
        return false;
    }
    // Characters, not bytes: the column is VARCHAR(200) in utf8mb4, and the
    // launcher counts what the player typed. Count UTF-8 lead bytes.
    {
        std::size_t characters = 0;
        for (const unsigned char byte : note) {
            if ((byte & 0xC0) != 0x80) {
                ++characters;
            }
        }
        if (characters > kTradeNoteMaxChars) {
            errorOut = "That note is too long (200 characters at most).";
            return false;
        }
        if (!note.empty() && !trade_note_supported()) {
            errorOut = "This community host cannot carry a note on a trade yet. Send the offer without one.";
            return false;
        }
    }
    if (counterOfTradeId != 0 && !trade_counter_supported()) {
        errorOut = "This community host cannot take counter offers yet. Decline and send a new offer instead.";
        return false;
    }
    // A negative amount is not "the other side pays" -- that is what the other
    // side's own field is for. Accepting one here would let a single number
    // mean two different trades depending on its sign.
    if (senderCents < 0 || receiverCents < 0) {
        errorOut = "A trade cannot include a negative amount of money.";
        return false;
    }
    if (senderCents > kMaxTradeCents || receiverCents > kMaxTradeCents) {
        errorOut = "That is more money than a single trade can carry.";
        return false;
    }
    if (senderItemIds.empty() && receiverItemIds.empty() && senderCents == 0 && receiverCents == 0) {
        errorOut = "Put at least one item or some money on either side of the trade.";
        return false;
    }
    if (senderItemIds.size() + receiverItemIds.size() > 256) {
        errorOut = "Too many items in one trade.";
        return false;
    }

    std::vector<DbRow> rows;
    if (!database_.query("SELECT 1 FROM players WHERE steam_id = ?", {receiverSteamId}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (rows.empty()) {
        errorOut = "That player has not registered with the community yet.";
        return false;
    }

    const long long now = static_cast<long long>(std::time(nullptr));

    // ---- the door: who may offer whom, and how often -----------------------
    //
    // All of it here, before anything is locked, and all of it host-side.
    // The launcher hides what it can (a partner's not-for-trade items are
    // not even listed), but the refusal has to live where a client that
    // ignores the launcher still meets it. One message for "blocked" in both
    // directions on purpose: a player never learns which way the block runs.
    if (blocked_either_way(senderSteamId, receiverSteamId)) {
        errorOut = "You cannot trade with that player.";
        return false;
    }
    {
        int offersFrom = 0;
        if (!get_offers_from(receiverSteamId, offersFrom)) {
            errorOut = database_.last_error();
            return false;
        }
        if (offersFrom == 2) {
            errorOut = "That player is not accepting trade offers.";
            return false;
        }
        if (offersFrom == 1) {
            rows.clear();
            if (!database_.query(
                    "SELECT 1 FROM friends WHERE status = 1 AND"
                    " ((steam_id = ? AND friend_steam_id = ?) OR (steam_id = ? AND friend_steam_id = ?)) LIMIT 1",
                    {senderSteamId, receiverSteamId, receiverSteamId, senderSteamId}, rows)) {
                errorOut = database_.last_error();
                return false;
            }
            if (rows.empty()) {
                errorOut = "That player only accepts trade offers from friends.";
                return false;
            }
        }
    }
    // The receiver's not-for-trade list. The sender's own list is not
    // consulted for the sender's items: offering something you marked is
    // your choice to make.
    // SPEED (7 Oct 2026): one statement for all of them, where it was one per
    // item asked for (the list is capped at 256 just above).
    if (!receiverItemIds.empty()) {
        std::string in;
        std::vector<DbValue> params;
        params.reserve(receiverItemIds.size() + 1);
        params.emplace_back(receiverSteamId);
        for (const unsigned long long itemId : receiverItemIds) {
            in += in.empty() ? "?" : ",?";
            params.emplace_back(itemId);
        }
        rows.clear();
        if (!database_.query("SELECT 1 FROM trade_no_offers WHERE steam_id = ? AND item_id IN (" + in + ") LIMIT 1",
                             params, rows)) {
            errorOut = database_.last_error();
            return false;
        }
        if (!rows.empty()) {
            errorOut = "An item you asked for is not up for trade.";
            return false;
        }
    }
    {
        // Open offers this sender already has out. Counted with the same
        // predicate that reserves items, so an expired-but-unswept offer
        // does not count against anybody.
        rows.clear();
        if (!database_.query(
                "SELECT COUNT(*), COALESCE(SUM(player_b = ?), 0) FROM trade_history th"
                " WHERE th.player_a = ? AND " + pending_trade_sql("th", now),
                {receiverSteamId, senderSteamId}, rows) ||
            rows.empty()) {
            errorOut = database_.last_error();
            return false;
        }
        const long long open = to_ll(rows.front().columns[0]);
        const long long openToReceiver = to_ll(rows.front().columns[1]);
        if (open >= kMaxOpenOffers) {
            errorOut = "You already have " + std::to_string(kMaxOpenOffers) +
                       " offers waiting. Cancel one before sending another.";
            return false;
        }
        // A counter replaces the offer it answers, so the per-pair and
        // cooldown rules would only ever refuse the reply the other side
        // asked for.
        if (counterOfTradeId == 0) {
            if (openToReceiver > 0) {
                errorOut = "You already have an offer waiting with that player. Cancel it to send a new one.";
                return false;
            }
            rows.clear();
            if (!database_.query(
                    "SELECT 1 FROM trade_history WHERE player_a = ? AND player_b = ? AND status = 3"
                    " AND resolved_at > ? LIMIT 1",
                    {senderSteamId, receiverSteamId, now - kOfferCooldownSeconds}, rows)) {
                errorOut = database_.last_error();
                return false;
            }
            if (!rows.empty()) {
                errorOut = "That player declined your last offer. Wait an hour before offering them again.";
                return false;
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

    // ---- a counter offer replaces the offer it answers ---------------------
    //
    // Locked and resolved FIRST, inside this transaction, so the items the
    // original reserved are free by the time the new offer's items are
    // validated -- the same items usually appear on the other side of the
    // counter. Status 5 is "countered": History shows it as such, and the
    // new row points back at it.
    if (counterOfTradeId != 0) {
        rows.clear();
        if (!database_.query(
                "SELECT player_a, player_b, status, expires_at FROM trade_history WHERE trade_id = ? FOR UPDATE",
                {counterOfTradeId}, rows)) {
            return fail();
        }
        if (rows.empty()) {
            errorOut = "The offer you are answering could not be found.";
            return fail();
        }
        const unsigned long long originalSender = to_ull(rows.front().columns[0]);
        const unsigned long long originalReceiver = to_ull(rows.front().columns[1]);
        const int originalStatus = to_int(rows.front().columns[2]);
        const long long originalExpiry = to_ll(rows.front().columns[3]);
        if (originalStatus != 0 || (originalExpiry != 0 && originalExpiry <= now)) {
            errorOut = "The offer you are answering is no longer open.";
            return fail();
        }
        if (originalReceiver != senderSteamId || originalSender != receiverSteamId) {
            errorOut = "Only the player who received an offer can counter it.";
            return fail();
        }
        if (!database_.execute("UPDATE trade_history SET status = 5, resolved_at = ? WHERE trade_id = ? AND status = 0",
                               {now, counterOfTradeId})) {
            return fail();
        }
    }

    // ---- storage units travel with their contents ------------------------
    //
    // For each side: which offered items are units, and what is inside each
    // right now. The loose items are validated against those units (a loose
    // item inside an offered unit is refused by name); the contents are
    // validated as contents (owned, live, not reserved elsewhere -- but
    // allowed to be stored, because that is what they are); and the contents
    // are written down, per unit, as the snapshot the accept compares against.
    struct OfferedUnit {
        unsigned long long unitItemId = 0;
        unsigned long long storageUnitId = 0;
        std::vector<unsigned long long> contents;
    };
    struct OfferSide {
        unsigned long long owner = 0;
        const std::vector<unsigned long long>* items = nullptr;
        TradeUnits units;
        std::vector<OfferedUnit> offeredUnits;
        std::vector<unsigned long long> contents;
    };
    OfferSide sides[2];
    sides[0].owner = senderSteamId;
    sides[0].items = &senderItemIds;
    sides[1].owner = receiverSteamId;
    sides[1].items = &receiverItemIds;
    for (OfferSide& side : sides) {
        for (const unsigned long long itemId : *side.items) {
            unsigned long long storageUnitId = 0;
            std::string unitName;
            if (!storage_unit_of_item(itemId, storageUnitId, unitName)) {
                return fail();
            }
            if (storageUnitId == 0) {
                continue;
            }
            OfferedUnit unit;
            unit.unitItemId = itemId;
            unit.storageUnitId = storageUnitId;
            if (!storage_unit_contents(storageUnitId, unit.contents)) {
                return fail();
            }
            side.units.emplace(storageUnitId, unitName);
            side.contents.insert(side.contents.end(), unit.contents.begin(), unit.contents.end());
            side.offeredUnits.push_back(std::move(unit));
        }
    }
    if (senderItemIds.size() + receiverItemIds.size() + sides[0].contents.size() + sides[1].contents.size() > 512) {
        errorOut = "Too many items in one trade once the storage units' contents are counted.";
        return fail();
    }

    for (const OfferSide& side : sides) {
        if (!lock_and_validate_trade_items(*side.items, side.owner, true, 0, errorOut, &side.units, false) ||
            !lock_and_validate_trade_items(side.contents, side.owner, true, 0, errorOut, &side.units, true)) {
            return fail();
        }
    }

    // A host whose migration never ran has nowhere to put the amount. Refused
    // out loud rather than dropped: an offer that silently loses its cash is
    // an offer somebody accepts expecting to be paid.
    if ((senderCents != 0 || receiverCents != 0) && !trade_cash_supported()) {
        errorOut = "This community host cannot carry money in a trade yet. Trade the items on their own.";
        return fail();
    }

    // Only the NET can ever move, so only the net is worth asking about: a
    // $5-for-$2 offer is a $3 payment, and refusing it because somebody holds
    // $4 would be refusing a trade that was going to succeed.
    //
    // ADVISORY, and read without FOR UPDATE on purpose: this is composing an
    // offer, not executing one. Locking a wallet here would hold it for as long
    // as it takes to write the manifest, and it would still prove nothing --
    // the balance may move a dozen times before anybody accepts. accept_trade
    // re-reads both wallets under a lock and is the only check that decides.
    const long long netFromSender = senderCents - receiverCents;
    if (netFromSender != 0) {
        const unsigned long long payer = netFromSender > 0 ? senderSteamId : receiverSteamId;
        const long long owed = netFromSender > 0 ? netFromSender : -netFromSender;
        std::vector<DbRow> walletRows;
        if (!database_.query("SELECT wallet_balance_cents FROM players WHERE steam_id = ?",
                             {payer}, walletRows)) {
            return fail();
        }
        if (walletRows.empty()) {
            errorOut = "That player is not registered on this backend.";
            return fail();
        }
        if (to_ll(walletRows.front().columns[0]) < owed) {
            errorOut = payer == senderSteamId
                ? "Your wallet does not hold that much."
                : "That player's wallet does not hold that much.";
            return fail();
        }
    }

    // The INSERT names only the columns this host has -- the same shape as
    // list_trades' SELECT, assembled from the probes rather than written out
    // once per combination.
    {
        std::string columns = "player_a, player_b, created_at, status";
        std::string values = "?,?,?,0";
        std::vector<DbValue> params{senderSteamId, receiverSteamId, now};
        if (trade_cash_supported()) {
            columns += ", player_a_cents, player_b_cents";
            values += ",?,?";
            params.push_back(senderCents);
            params.push_back(receiverCents);
        }
        if (trade_expiry_supported()) {
            columns += ", expires_at";
            values += ",?";
            params.push_back(now + kTradeOfferTtlSeconds);
        }
        if (trade_note_supported()) {
            columns += ", note";
            values += ",?";
            params.push_back(note);
        }
        if (trade_counter_supported()) {
            columns += ", counter_of_trade_id";
            values += ",?";
            params.push_back(counterOfTradeId);
        }
        if (!database_.execute("INSERT INTO trade_history (" + columns + ") VALUES (" + values + ")", params)) {
            return fail();
        }
    }
    const unsigned long long tradeId = database_.last_insert_id();
    if (tradeId == 0) {
        return fail();
    }
    for (const unsigned long long itemId : senderItemIds) {
        if (!database_.execute(
                "INSERT INTO trade_items (trade_id, item_id, original_owner, new_owner) VALUES (?,?,?,?)",
                {tradeId, itemId, senderSteamId, receiverSteamId})) {
            return fail();
        }
    }
    for (const unsigned long long itemId : receiverItemIds) {
        if (!database_.execute(
                "INSERT INTO trade_items (trade_id, item_id, original_owner, new_owner) VALUES (?,?,?,?)",
                {tradeId, itemId, receiverSteamId, senderSteamId})) {
            return fail();
        }
    }
    // The snapshot: what each offered unit held at this instant. The receiver
    // is shown these rows and accepts these rows; accept_trade compares the
    // live contents against them and cancels the trade on any difference.
    for (const OfferSide& side : sides) {
        for (const OfferedUnit& unit : side.offeredUnits) {
            for (const unsigned long long itemId : unit.contents) {
                if (!database_.execute(
                        "INSERT INTO trade_unit_contents (trade_id, unit_item_id, item_id) VALUES (?,?,?)",
                        {tradeId, unit.unitItemId, itemId})) {
                    return fail();
                }
            }
        }
    }
    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }
    tradeIdOut = tradeId;
    return true;
}

// Atomically executes a pending trade: re-validates ownership of every item
// under row locks, moves all items (or none on any failure), writes
// ownership_history and bumps both players' inventory_version so online
// launchers pick the change up.
bool InventoryRepository::accept_trade(unsigned long long tradeId, unsigned long long acceptorSteamId,
                                       std::string& errorOut)
{
    errorOut.clear();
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

    // Lock the trade row so two concurrent accepts cannot both execute.
    const bool cashColumns = trade_cash_supported();
    const bool expiryColumn = trade_expiry_supported();
    std::vector<DbRow> rows;
    {
        std::string sql = "SELECT player_a, player_b, status";
        if (cashColumns) {
            sql += ", player_a_cents, player_b_cents";
        }
        if (expiryColumn) {
            sql += ", expires_at";
        }
        sql += " FROM trade_history WHERE trade_id = ? FOR UPDATE";
        if (!database_.query(sql, {tradeId}, rows)) {
            return fail();
        }
    }
    if (rows.empty()) {
        errorOut = "That trade could not be found.";
        return fail();
    }
    const unsigned long long sender = to_ull(rows.front().columns[0]);
    const unsigned long long receiver = to_ull(rows.front().columns[1]);
    const int status = to_int(rows.front().columns[2]);
    if (status == 4) {
        errorOut = "That offer expired before it was accepted.";
        return fail();
    }
    if (status != 0) {
        errorOut = "That trade has already been resolved.";
        return fail();
    }
    if (acceptorSteamId != receiver) {
        errorOut = "Only the player who received this offer can accept it.";
        return fail();
    }
    std::size_t nextColumn = 3;
    const long long senderCents = cashColumns ? to_ll(rows.front().columns[nextColumn]) : 0;
    const long long receiverCents = cashColumns ? to_ll(rows.front().columns[nextColumn + 1]) : 0;
    if (cashColumns) {
        nextColumn += 2;
    }
    const long long expiresAt = expiryColumn ? to_ll(rows.front().columns[nextColumn]) : 0;
    if (expiresAt != 0 && expiresAt <= static_cast<long long>(std::time(nullptr))) {
        // The flip is the truth, so it is COMMITTED, not rolled back with the
        // refusal: the sweep would write the same row a minute later, and
        // the launcher's list signature moves now rather than then.
        if (!database_.execute("UPDATE trade_history SET status = 4, resolved_at = ? WHERE trade_id = ? AND status = 0",
                               {static_cast<long long>(std::time(nullptr)), tradeId}) ||
            !database_.commit()) {
            return fail();
        }
        errorOut = "That offer expired before it was accepted.";
        return false;
    }

    // Re-read the item manifest and re-validate every item under row locks:
    // both players must still own everything they offered.
    rows.clear();
    if (!database_.query("SELECT item_id, original_owner, new_owner FROM trade_items WHERE trade_id = ?",
                         {tradeId}, rows)) {
        return fail();
    }
    if (rows.empty() && senderCents == 0 && receiverCents == 0) {
        errorOut = "That trade has no items.";
        return fail();
    }
    std::vector<unsigned long long> senderItems;
    std::vector<unsigned long long> receiverItems;
    for (const auto& row : rows) {
        const unsigned long long owner = to_ull(row.columns[1]);
        (owner == sender ? senderItems : receiverItems).push_back(to_ull(row.columns[0]));
    }

    // ---- the inventory limit (6 Dec 2026, item_limits.hpp) -----------------
    //
    // Neither player may end up past the main inventory limit by gaining
    // items, or past the storage unit limit by gaining units. A player who
    // is already over can still trade, as long as they give at least as many
    // items as they get. Keys never count; a storage unit's contents travel
    // inside it and do not count either (only the unit itself does).
    {
        std::vector<unsigned long long> all(senderItems);
        all.insert(all.end(), receiverItems.begin(), receiverItems.end());
        std::unordered_set<unsigned long long> counted;
        std::unordered_set<unsigned long long> units;
        if (!all.empty()) {
            std::vector<DbValue> params(all.begin(), all.end());
            std::string marks;
            for (std::size_t i = 0; i < all.size(); ++i) {
                marks += i == 0 ? "?" : ",?";
            }
            std::vector<DbRow> kinds;
            if (!database_.query("SELECT ii.item_id, d.display_name = 'Storage Unit' FROM item_instances ii"
                                 " JOIN item_definitions d ON d.definition_id = ii.definition_id"
                                 " WHERE ii.item_id IN (" + marks + ")"
                                 " AND d.item_type <> 5 AND d.display_name NOT LIKE '% Key'",
                                 params, kinds)) {
                return fail();
            }
            for (const DbRow& kind : kinds) {
                counted.insert(to_ull(kind.columns[0]));
                if (to_ll(kind.columns[1]) != 0) {
                    units.insert(to_ull(kind.columns[0]));
                }
            }
        }
        const auto tally = [&](const std::vector<unsigned long long>& ids, std::unordered_set<unsigned long long>& set) {
            long long n = 0;
            for (unsigned long long id : ids) {
                n += set.count(id) != 0 ? 1 : 0;
            }
            return n;
        };
        struct Side {
            unsigned long long steamId;
            long long gets;
            long long gives;
            long long unitsGet;
            long long unitsGive;
            const char* who;
        };
        const Side sides[2] = {
            {receiver, tally(senderItems, counted), tally(receiverItems, counted), tally(senderItems, units),
             tally(receiverItems, units), "Your"},
            {sender, tally(receiverItems, counted), tally(senderItems, counted), tally(receiverItems, units),
             tally(senderItems, units), "The other player's"},
        };
        for (const Side& side : sides) {
            if (side.gets > side.gives) {
                long long held = 0;
                if (!count_main_inventory(side.steamId, kMainInventoryLimit + 1, held)) {
                    return fail();
                }
                if (held + side.gets - side.gives > kMainInventoryLimit) {
                    errorOut = std::string(side.who) + " inventory would go past " + std::to_string(kMainInventoryLimit) +
                               " items with this trade. Make room first, then try again.";
                    return fail();
                }
            }
            if (side.unitsGet > side.unitsGive) {
                long long owned = 0;
                if (!count_storage_units(side.steamId, owned)) {
                    return fail();
                }
                if (owned + side.unitsGet - side.unitsGive > kStorageUnitLimit) {
                    errorOut = std::string(side.who) + " storage units would go past " +
                               std::to_string(kStorageUnitLimit) + " with this trade.";
                    return fail();
                }
            }
        }
    }

    // ---- storage units: the snapshot must still be true ---------------------
    //
    // For every unit in the manifest, its live contents against what the offer
    // recorded (set equality on item_id). A difference does not refuse the
    // accept -- it CANCELS the trade, commits that, and reports why. The
    // owner's decision: an offer whose contents changed is gone, not stuck
    // waiting for somebody to decline it. The comparison happens inside this
    // transaction, under the trade row's lock, so a concurrent accept sees
    // the cancellation rather than racing it.
    struct CarriedUnit {
        unsigned long long unitItemId = 0;
        unsigned long long storageUnitId = 0;
        unsigned long long fromOwner = 0;
        unsigned long long toOwner = 0;
        std::vector<unsigned long long> contents;
    };
    std::vector<CarriedUnit> carried;
    TradeUnits senderUnits;
    TradeUnits receiverUnits;
    std::vector<unsigned long long> senderContents;
    std::vector<unsigned long long> receiverContents;
    for (const auto& row : rows) {
        const unsigned long long itemId = to_ull(row.columns[0]);
        const unsigned long long owner = to_ull(row.columns[1]);
        unsigned long long storageUnitId = 0;
        std::string unitName;
        if (!storage_unit_of_item(itemId, storageUnitId, unitName)) {
            return fail();
        }
        if (storageUnitId == 0) {
            continue;
        }
        CarriedUnit unit;
        unit.unitItemId = itemId;
        unit.storageUnitId = storageUnitId;
        unit.fromOwner = owner;
        unit.toOwner = owner == sender ? receiver : sender;
        if (!storage_unit_contents(storageUnitId, unit.contents)) {
            return fail();
        }
        std::vector<DbRow> snapshotRows;
        if (!database_.query("SELECT item_id FROM trade_unit_contents WHERE trade_id = ? AND unit_item_id = ?"
                             " ORDER BY item_id",
                             {tradeId, itemId}, snapshotRows)) {
            return fail();
        }
        std::vector<unsigned long long> snapshot;
        snapshot.reserve(snapshotRows.size());
        for (const auto& snapshotRow : snapshotRows) {
            snapshot.push_back(to_ull(snapshotRow.columns[0]));
        }
        // Both ascending by item_id, so equality is a plain compare.
        if (snapshot != unit.contents) {
            if (!cancel_trade_with_reason(tradeId, kUnitContentsChangedReason) || !database_.commit()) {
                return fail();
            }
            errorOut = std::string("This trade was ") + kUnitContentsChangedReason +
                       " after it was offered. Offer it again to trade what the unit holds now.";
            return false;
        }
        (owner == sender ? senderUnits : receiverUnits).emplace(storageUnitId, unitName);
        std::vector<unsigned long long>& contents = owner == sender ? senderContents : receiverContents;
        contents.insert(contents.end(), unit.contents.begin(), unit.contents.end());
        carried.push_back(std::move(unit));
    }

    if (!lock_and_validate_trade_items(senderItems, sender, true, tradeId, errorOut, &senderUnits, false) ||
        !lock_and_validate_trade_items(receiverItems, receiver, true, tradeId, errorOut, &receiverUnits, false) ||
        !lock_and_validate_trade_items(senderContents, sender, true, tradeId, errorOut, &senderUnits, true) ||
        !lock_and_validate_trade_items(receiverContents, receiver, true, tradeId, errorOut, &receiverUnits, true)) {
        return fail();
    }

    const long long now = static_cast<long long>(std::time(nullptr));
    // keepStorage: the contents of a carried unit change owner and position
    // like any traded item but KEEP their storage link -- that link is the
    // whole point, and it survives the owner change with no remapping because
    // storage_unit_id is global rather than per player.
    const auto moveItems = [&](const std::vector<unsigned long long>& itemIds,
                               unsigned long long fromOwner, unsigned long long toOwner,
                               bool keepStorage) {
        if (itemIds.empty()) {
            return true;
        }
        std::vector<DbRow> positionRows;
        if (!database_.query("SELECT COALESCE(MAX(position), -1) FROM inventories WHERE steam_id = ?",
                             {toOwner}, positionRows)) {
            return false;
        }
        long long nextPosition = positionRows.empty() ? 0 : to_ll(positionRows.front().columns[0]) + 1;
        for (const unsigned long long itemId : itemIds) {
            // created_at doubles as the acquisition time, so refresh it: the new
            // owner just acquired this item and "Most Recent" sorts on it.
            //
            // M24: the item changes KEY SPACE with its owner. gc_item_id is
            // the giver's game's file key, and both games allocate keys from
            // the same clock floor, so it frequently collided with a key the
            // receiver's game already held -- one of the two items was then
            // never written to the game, and a `consume` could name the
            // wrong row. Cleared, it is the receiver's launcher and game that
            // allocate a key, bound by uid on the first tick like a fresh
            // mint. The uid is fresh too: the giver's launcher still holds
            // the old one in its state until its next load, and two launchers
            // must never claim one uid.
            if (!database_.execute("UPDATE item_instances SET owner_steam_id = ?, created_at = ?,"
                                   " gc_item_id = 0, client_uid = LOWER(MD5(CONCAT(UUID(), RAND(), item_id)))"
                                   " WHERE item_id = ?",
                                   {toOwner, now, itemId})) {
                return false;
            }
            if (keepStorage) {
                if (!database_.execute("UPDATE inventories SET steam_id = ?, position = ? WHERE item_id = ?",
                                       {toOwner, nextPosition++, itemId})) {
                    return false;
                }
            } else if (!database_.execute(
                           "UPDATE inventories SET steam_id = ?, position = ?, storage_unit_id = NULL WHERE item_id = ?",
                           {toOwner, nextPosition++, itemId})) {
                return false;
            }
            // Symmetric with the loose path: a stored item cannot be equipped,
            // so for contents this deletes nothing, and that is fine.
            if (!database_.execute("DELETE FROM player_loadouts WHERE item_id = ?", {itemId}) ||
                !database_.execute(
                    "INSERT INTO ownership_history (item_id, previous_owner, new_owner, changed_at, reason) "
                    "VALUES (?,?,?,?,'trade')",
                    {itemId, fromOwner, toOwner, now})) {
                return false;
            }
        }
        return true;
    };

    if (!moveItems(senderItems, sender, receiver, false) || !moveItems(receiverItems, receiver, sender, false)) {
        return fail();
    }
    // The cascade: the unit's storage_units row follows its item, and the
    // contents follow the unit, link intact.
    for (const CarriedUnit& unit : carried) {
        if (!database_.execute("UPDATE storage_units SET owner_steam_id = ? WHERE storage_unit_id = ?",
                               {unit.toOwner, unit.storageUnitId}) ||
            !moveItems(unit.contents, unit.fromOwner, unit.toOwner, true)) {
            return fail();
        }
    }

    // -- the money ---------------------------------------------------------
    //
    // Same transaction as the items, so the trade is still all-or-nothing with
    // money in it. Only the NET moves: a $5-for-$2 offer is a $3 payment, and
    // paying both gross amounts across would be two transfers where the
    // players agreed to one.
    //
    // The two wallets are locked in ASCENDING STEAM ID ORDER rather than
    // payer-then-payee. Two people accepting each other's offers at the same
    // instant would otherwise take the same two rows in opposite orders, which
    // is a deadlock; a fixed order makes one of them wait instead.
    const long long netFromSender = senderCents - receiverCents;
    if (netFromSender != 0) {
        const unsigned long long payer = netFromSender > 0 ? sender : receiver;
        const unsigned long long payee = netFromSender > 0 ? receiver : sender;
        const long long amount = netFromSender > 0 ? netFromSender : -netFromSender;

        const unsigned long long firstLock = payer < payee ? payer : payee;
        const unsigned long long secondLock = payer < payee ? payee : payer;
        long long firstBalance = 0;
        long long secondBalance = 0;
        const auto lockWallet = [&](unsigned long long steamId, long long& balanceOut) {
            std::vector<DbRow> walletRows;
            if (!database_.query("SELECT wallet_balance_cents FROM players WHERE steam_id = ? FOR UPDATE",
                                 {steamId}, walletRows)) {
                return false;
            }
            if (walletRows.empty()) {
                errorOut = "A player in this trade is no longer registered.";
                return false;
            }
            balanceOut = to_ll(walletRows.front().columns[0]);
            return true;
        };
        if (!lockWallet(firstLock, firstBalance) || !lockWallet(secondLock, secondBalance)) {
            return fail();
        }
        const long long payerBalance = payer == firstLock ? firstBalance : secondBalance;
        const long long payeeBalance = payer == firstLock ? secondBalance : firstBalance;

        if (payerBalance < amount) {
            // The whole reason nothing was escrowed: the offer was a promise,
            // and this is where the promise is tested. Named plainly, because
            // "the trade failed" would send both players looking at their items.
            errorOut = payer == acceptorSteamId
                ? "Your wallet no longer holds the money this trade needs."
                : "The player who sent this offer no longer has the money for it.";
            return fail();
        }
        // Clamping the credit would silently destroy the difference, so the
        // ceiling is a refusal instead. It is the same limit a wallet top-up
        // stops at, applied to the RESULT rather than to the amount.
        if (payeeBalance > kMaxWalletCents - amount) {
            errorOut = "This trade would take a wallet past its limit.";
            return fail();
        }

        const long long payerAfter = payerBalance - amount;
        const long long payeeAfter = payeeBalance + amount;
        const auto ledger = [&](unsigned long long steamId, long long delta, long long balanceAfter) {
            // ref_key is UNIQUE, and (trade, player) is unique by construction:
            // one trade pays each side at most once, and a trade executes at
            // most once. So the ledger's own key is what stops a double credit,
            // exactly as it does for a season rollover.
            const std::string refKey = "trade:" + std::to_string(tradeId) + ":" + std::to_string(steamId);
            return database_.execute(
                "INSERT INTO wallet_ledger"
                " (steam_id, delta_cents, balance_after, reason, ref_key, actor_steam_id, note, created_at)"
                " VALUES (?,?,?,'trade',?,?,?,?)",
                {steamId, delta, balanceAfter, refKey, acceptorSteamId,
                 std::string("Trade #") + std::to_string(tradeId), now});
        };
        if (!database_.execute("UPDATE players SET wallet_balance_cents = ? WHERE steam_id = ?",
                               {payerAfter, payer}) ||
            !database_.execute("UPDATE players SET wallet_balance_cents = ? WHERE steam_id = ?",
                               {payeeAfter, payee}) ||
            !ledger(payer, -amount, payerAfter) ||
            !ledger(payee, amount, payeeAfter)) {
            return fail();
        }
    }

    if (!database_.execute("UPDATE trade_history SET status = 1, resolved_at = ? WHERE trade_id = ?",
                           {now, tradeId}) ||
        !bump_inventory_version(sender) || !bump_inventory_version(receiver)) {
        return fail();
    }
    // An item that changed hands leaves its old owner's not-for-trade list.
    // The rows are keyed by owner and every reader joins them to the live
    // owner, so a leftover would be inert anyway; this keeps the table honest.
    if (!database_.execute(
            "DELETE nf FROM trade_no_offers nf JOIN trade_items ti ON ti.item_id = nf.item_id"
            " WHERE ti.trade_id = ? AND nf.steam_id = ti.original_owner",
            {tradeId}) ||
        !database_.execute(
            "DELETE nf FROM trade_no_offers nf JOIN trade_unit_contents tuc ON tuc.item_id = nf.item_id"
            " WHERE tuc.trade_id = ?",
            {tradeId})) {
        return fail();
    }
    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Resolves a pending trade without executing it: the sender cancels (status 2),
// the receiver declines (status 3).
bool InventoryRepository::cancel_trade(unsigned long long tradeId, unsigned long long actorSteamId,
                                       std::string& errorOut)
{
    errorOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT player_a, player_b, status FROM trade_history WHERE trade_id = ?",
                         {tradeId}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (rows.empty()) {
        errorOut = "That trade could not be found.";
        return false;
    }
    if (to_int(rows.front().columns[2]) == 4) {
        errorOut = "That offer has already expired.";
        return false;
    }
    if (to_int(rows.front().columns[2]) == 5) {
        errorOut = "That offer was already answered with a counter offer.";
        return false;
    }
    if (to_int(rows.front().columns[2]) != 0) {
        errorOut = "That trade has already been resolved.";
        return false;
    }
    const unsigned long long sender = to_ull(rows.front().columns[0]);
    const unsigned long long receiver = to_ull(rows.front().columns[1]);
    int newStatus = 0;
    if (actorSteamId == sender) {
        newStatus = 2;  // cancelled by the sender
    } else if (actorSteamId == receiver) {
        newStatus = 3;  // declined by the receiver
    } else {
        errorOut = "You are not part of that trade.";
        return false;
    }
    if (!database_.execute(
            "UPDATE trade_history SET status = ?, resolved_at = ? WHERE trade_id = ? AND status = 0",
            {static_cast<long long>(newStatus), static_cast<long long>(std::time(nullptr)), tradeId})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Flips every pending offer whose expires_at has passed to status 4.
bool InventoryRepository::expire_due_trades(std::time_t now, int& flippedOut)
{
    flippedOut = 0;
    if (!trade_expiry_supported()) {
        return true;
    }
    if (!database_.execute(
            "UPDATE trade_history SET status = 4, resolved_at = ?"
            " WHERE status = 0 AND expires_at <> 0 AND expires_at <= ?",
            {static_cast<long long>(now), static_cast<long long>(now)})) {
        return false;
    }
    flippedOut = static_cast<int>(database_.affected_rows());
    return true;
}

bool InventoryRepository::trade_list_signature(unsigned long long steamId64, std::string& signatureOut)
{
    // M28: one indexed aggregate that changes whenever the player's trade
    // list would: a new trade (max id, count), a resolution (max resolved_at),
    // a status change (the status sum moves on accept/cancel/block). The
    // full list for a busy trader is 230 KB and every launcher asked for it
    // every ten seconds; with this the host answers "unchanged" in one
    // statement and the launcher keeps its copy.
    signatureOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT COUNT(*), COALESCE(MAX(trade_id), 0), COALESCE(MAX(resolved_at), 0), COALESCE(SUM(status), 0)"
            " FROM trade_history WHERE player_a = ? OR player_b = ?",
            {steamId64, steamId64}, rows) ||
        rows.empty()) {
        return false;
    }
    signatureOut = rows.front().columns[0].value_or("0") + "-" + rows.front().columns[1].value_or("0") + "-" +
                   rows.front().columns[2].value_or("0") + "-" + rows.front().columns[3].value_or("0");
    return true;
}

// Pending offers plus recent history (newest first, pending first, capped at 100
// trades) for one player, with the attached item rows.
bool InventoryRepository::list_trades(unsigned long long steamId64,
                                      std::vector<TradeRow>& tradesOut,
                                      std::vector<TradeItemRow>& itemsOut)
{
    tradesOut.clear();
    itemsOut.clear();

    // The money columns, then the read without them. Same reason as
    // get_admin_permissions: the ALTER that adds them is non-fatal, so a host
    // exists where they are absent, and a trade list that errored there would
    // take the whole Trade Center down over a feature nobody on that host is
    // using. Absent reads as zero, which is what those trades genuinely carry.
    const bool cashColumns = trade_cash_supported();
    // cancel_reason is a third optional column, added the same way and for
    // the same reason, so the SELECT is assembled from the columns this host
    // actually has rather than written out once per combination.
    const bool reasonColumn = trade_reason_supported();
    std::string headerSql =
        "SELECT th.trade_id, th.player_a, th.player_b, " CS_SHOWN_NAME("pa") ", " CS_SHOWN_NAME("pb") ","
        " th.status, th.created_at, th.resolved_at";
    if (cashColumns) {
        headerSql += ", th.player_a_cents, th.player_b_cents";
    }
    if (reasonColumn) {
        headerSql += ", th.cancel_reason";
    }
    // The trades-overhaul columns, the same way. Each is read when present
    // and defaults when not, so the row shape below never depends on which
    // ALTERs reached this host.
    const bool expiryColumn = trade_expiry_supported();
    const bool noteColumn = trade_note_supported();
    const bool counterColumn = trade_counter_supported();
    if (expiryColumn) {
        headerSql += ", th.expires_at";
    }
    if (noteColumn) {
        headerSql += ", th.note";
    }
    if (counterColumn) {
        headerSql += ", th.counter_of_trade_id";
    }
    headerSql +=
        " FROM trade_history th "
        "JOIN players pa ON pa.steam_id = th.player_a "
        "JOIN players pb ON pb.steam_id = th.player_b "
        "WHERE th.player_a = ? OR th.player_b = ? "
        "ORDER BY (th.status = 0) DESC, th.created_at DESC, th.trade_id DESC LIMIT 100";
    std::vector<DbRow> rows;
    if (!database_.query(headerSql, {steamId64, steamId64}, rows)) {
        return false;
    }
    tradesOut.reserve(rows.size());
    for (const auto& row : rows) {
        TradeRow trade;
        trade.tradeId = to_ull(row.columns[0]);
        trade.senderSteamId = to_ull(row.columns[1]);
        trade.receiverSteamId = to_ull(row.columns[2]);
        trade.senderPersona = row.columns[3].value_or("");
        trade.receiverPersona = row.columns[4].value_or("");
        trade.status = to_int(row.columns[5]);
        trade.createdAt = static_cast<std::time_t>(to_ll(row.columns[6]));
        trade.resolvedAt = static_cast<std::time_t>(to_ll(row.columns[7]));
        std::size_t next = 8;
        if (cashColumns && row.columns.size() > next + 1) {
            trade.senderCents = to_ll(row.columns[next]);
            trade.receiverCents = to_ll(row.columns[next + 1]);
            next += 2;
        }
        if (reasonColumn && row.columns.size() > next) {
            trade.cancelReason = row.columns[next].value_or("");
            ++next;
        }
        if (expiryColumn && row.columns.size() > next) {
            trade.expiresAt = static_cast<std::time_t>(to_ll(row.columns[next]));
            ++next;
        }
        if (noteColumn && row.columns.size() > next) {
            trade.note = row.columns[next].value_or("");
            ++next;
        }
        if (counterColumn && row.columns.size() > next) {
            trade.counterOfTradeId = to_ull(row.columns[next]);
            ++next;
        }
        tradesOut.push_back(std::move(trade));
    }

    // One row shape for an offered item and for a carried one: the columns
    // are identical except for the leading unit_item_id (0 when offered),
    // so both queries select it and the same mapping reads both.
    const auto read_item_row = [this](const DbRow& row) {
        TradeItemRow entry;
        entry.insideUnitItemId = to_ull(row.columns[0]);
        entry.tradeId = to_ull(row.columns[1]);
        entry.originalOwner = to_ull(row.columns[2]);
        entry.newOwner = to_ull(row.columns[3]);
        InventoryItem& item = entry.item;
        item.dbItemId = to_ll(row.columns[4]);
        item.itemName = row.columns[5].value_or("");
        heal_definition_name(item.itemName);
        item.rarity = static_cast<RarityTier>(to_int(row.columns[6]));
        item.itemType = static_cast<InventoryItemType>(to_int(row.columns[7]));
        item.collectionName = row.columns[8].value_or("");
        if (item.itemType == InventoryItemType::Case && item.itemName.find(" | ") != std::string::npos) {
            item.itemType = InventoryItemType::Skin;  // heal stale Case rows (see load_inventory)
        }
        item.floatValue = static_cast<float>(to_double(row.columns[9]));
        item.paintSeed = to_int(row.columns[10]);
        item.paintKit = to_int(row.columns[11]);
        item.statTrakCount = row.columns[12] ? to_int(row.columns[12]) : -1;
        item.nameTag = row.columns[13].value_or("");
        item.souvenir = to_int(row.columns[14]) != 0;
        item.tournamentEventId = to_int(row.columns[15]);
        return entry;
    };
    constexpr const char* kItemColumns =
        " d.display_name, d.rarity, d.item_type, d.collection_name,"
        " ii.float_value, ii.paint_seed, ii.paint_kit_override, ii.stattrak_count,"
        " ii.nametag, ii.souvenir, ii.tournament_event_id ";

    rows.clear();
    if (!database_.query(
            std::string("SELECT 0, ti.trade_id, ti.original_owner, ti.new_owner, ti.item_id,") + kItemColumns +
            "FROM trade_items ti "
            "JOIN trade_history th ON th.trade_id = ti.trade_id "
            "JOIN item_instances ii ON ii.item_id = ti.item_id "
            "JOIN item_definitions d ON d.definition_id = ii.definition_id "
            "WHERE th.player_a = ? OR th.player_b = ? "
            "ORDER BY ti.trade_id, ti.item_id",
            {steamId64, steamId64}, rows)) {
        return false;
    }
    itemsOut.reserve(rows.size());
    for (const auto& row : rows) {
        itemsOut.push_back(read_item_row(row));
    }

    // What each offered unit HELD when it was offered -- the snapshot, not
    // the live contents. The receiver is shown what was offered; if that has
    // since changed, the trade is already cancelling. The owners are the
    // unit's own, joined from its trade_items row.
    rows.clear();
    if (!database_.query(
            std::string("SELECT tuc.unit_item_id, tuc.trade_id, ti.original_owner, ti.new_owner, tuc.item_id,") +
            kItemColumns +
            "FROM trade_unit_contents tuc "
            "JOIN trade_history th ON th.trade_id = tuc.trade_id "
            "JOIN trade_items ti ON ti.trade_id = tuc.trade_id AND ti.item_id = tuc.unit_item_id "
            "JOIN item_instances ii ON ii.item_id = tuc.item_id "
            "JOIN item_definitions d ON d.definition_id = ii.definition_id "
            "WHERE th.player_a = ? OR th.player_b = ? "
            "ORDER BY tuc.trade_id, tuc.unit_item_id, tuc.item_id",
            {steamId64, steamId64}, rows)) {
        return false;
    }
    for (const auto& row : rows) {
        itemsOut.push_back(read_item_row(row));
    }

    // Attach applied stickers so launchers can render the previews and price
    // the sticker uplift for trade-center rows. Carried items too, through
    // the snapshot table, so a stickered skin inside a unit shows its
    // stickers in the offer exactly as a loose one would.
    rows.clear();
    if (!database_.query(
            "SELECT ti.item_id, s.slot, s.sticker_def "
            "FROM trade_items ti "
            "JOIN trade_history th ON th.trade_id = ti.trade_id "
            "JOIN item_stickers s ON s.item_id = ti.item_id "
            "WHERE th.player_a = ? OR th.player_b = ? "
            "UNION ALL "
            "SELECT tuc.item_id, s.slot, s.sticker_def "
            "FROM trade_unit_contents tuc "
            "JOIN trade_history th ON th.trade_id = tuc.trade_id "
            "JOIN item_stickers s ON s.item_id = tuc.item_id "
            "WHERE th.player_a = ? OR th.player_b = ? "
            "ORDER BY 1, 2",
            {steamId64, steamId64, steamId64, steamId64}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        std::unordered_map<long long, std::vector<int>> kitsByItem;
        for (const auto& row : rows) {
            const long long itemId = to_ll(row.columns[0]);
            const int slot = to_int(row.columns[1]);
            if (slot < 0 || slot > 15) {
                continue;
            }
            std::vector<int>& kits = kitsByItem[itemId];
            if (static_cast<int>(kits.size()) <= slot) {
                kits.resize(static_cast<std::size_t>(slot) + 1, 0);
            }
            kits[static_cast<std::size_t>(slot)] = to_int(row.columns[2]);
        }
        for (auto& entry : itemsOut) {
            const auto found = kitsByItem.find(entry.item.dbItemId);
            if (found != kitsByItem.end()) {
                entry.item.stickerKits = found->second;
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Trades overhaul (2026-09-14): admin view, blocks, who-may-offer, the
// Looking-for board and the not-for-trade list.
// ---------------------------------------------------------------------------

bool InventoryRepository::list_trades_for_admin(unsigned long long steamId64,
                                                std::vector<TradeRow>& tradesOut,
                                                std::vector<TradeItemRow>& itemsOut)
{
    // The player's own list, then trimmed: every pending offer plus the last
    // 20 resolved. One read path for both views means an admin sees exactly
    // the rows the player sees, which is the point of looking.
    std::vector<TradeRow> all;
    std::vector<TradeItemRow> allItems;
    if (!list_trades(steamId64, all, allItems)) {
        return false;
    }
    tradesOut.clear();
    itemsOut.clear();
    std::unordered_set<unsigned long long> kept;
    int resolved = 0;
    for (const TradeRow& trade : all) {
        if (trade.status != 0) {
            if (resolved >= 20) {
                continue;
            }
            ++resolved;
        }
        kept.insert(trade.tradeId);
        tradesOut.push_back(trade);
    }
    for (TradeItemRow& item : allItems) {
        if (kept.count(item.tradeId)) {
            itemsOut.push_back(std::move(item));
        }
    }
    return true;
}

// Admin cancel of a pending offer: status 2 with cancel_reason set so both
// players see it was not the sender's decision. Audit is the caller's job.
bool InventoryRepository::cancel_trade_as_admin(unsigned long long tradeId, std::string& errorOut)
{
    errorOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT status FROM trade_history WHERE trade_id = ?", {tradeId}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (rows.empty()) {
        errorOut = "That trade could not be found.";
        return false;
    }
    if (to_int(rows.front().columns[0]) != 0) {
        errorOut = "That trade has already been resolved.";
        return false;
    }
    if (!cancel_trade_with_reason(tradeId, "Cancelled by an admin")) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

}  // namespace cs
