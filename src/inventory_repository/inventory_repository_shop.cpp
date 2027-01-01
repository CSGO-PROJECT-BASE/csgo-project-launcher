// ---------------------------------------------------------------------------
// The shop rotation and flash rounds.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

namespace cs {

// The shelf for one season, in display order. An EMPTY result is a real answer
// -- "this season has not been stocked" -- and the caller falls back to the
// built-in shelf rather than showing an empty shop.
bool InventoryRepository::get_shop_rotation(int seasonNumber, std::vector<ShopRotationRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT season_number, kind, slot, item_name, price, price_offset_percent"
            " FROM shop_rotation WHERE season_number=? ORDER BY kind, slot",
            {static_cast<long long>(seasonNumber)}, rows)) {
        return false;
    }
    rowsOut.reserve(rows.size());
    for (const auto& row : rows) {
        ShopRotationRow entry;
        entry.seasonNumber = to_int(row.columns[0]);
        entry.kind = row.columns[1].value_or("");
        entry.slot = to_int(row.columns[2]);
        entry.itemName = row.columns[3].value_or("");
        entry.price = to_int(row.columns[4]);
        entry.priceOffsetPercent = to_int(row.columns[5]);
        rowsOut.push_back(std::move(entry));
    }
    return true;
}

// Replaces the whole shelf for one season in one transaction. All or nothing: a
// half-written rotation would be a shop with two cases in it.
bool InventoryRepository::set_shop_rotation(int seasonNumber, const std::vector<ShopRotationRow>& rows,
                                            std::string& errorOut)
{
    errorOut.clear();
    if (seasonNumber <= 0) {
        errorOut = "That is not a season.";
        return false;
    }
    if (!database_.begin_transaction()) {
        errorOut = database_.last_error();
        return false;
    }
    const auto fail = [this, &errorOut](const std::string& message) {
        if (errorOut.empty()) {
            errorOut = message.empty() ? database_.last_error() : message;
        }
        database_.rollback();
        return false;
    };

    // Replace rather than merge. The panel sends the whole shelf every time,
    // and a merge would leave last week's fifth case on a four-slot shelf.
    if (!database_.execute("DELETE FROM shop_rotation WHERE season_number=?",
                           {static_cast<long long>(seasonNumber)})) {
        return fail("");
    }
    for (const ShopRotationRow& entry : rows) {
        if (entry.itemName.empty()) {
            continue;
        }
        if (!database_.execute(
                "INSERT INTO shop_rotation (season_number, kind, slot, item_name, price,"
                " price_offset_percent) VALUES (?,?,?,?,?,?)",
                {static_cast<long long>(seasonNumber), entry.kind,
                 static_cast<long long>(entry.slot), entry.itemName,
                 static_cast<long long>(entry.price),
                 static_cast<long long>(entry.priceOffsetPercent)})) {
            return fail("");
        }
    }
    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

namespace {

// One SELECT list, read one way, wherever a flash round is fetched.
//
// price_offset_percent is LAST, and read only when it is there. That is not
// tidiness -- it is what lets the legacy SELECT below share this reader: a host
// whose migration could not apply answers eleven columns, and the offset then
// reads as 0, which pairs with the stored `price` fallback to keep an old
// round quoting exactly what it was scheduled at.
FlashRoundRow read_flash_round(const cs::DbRow& row)
{
    FlashRoundRow round;
    round.flashId = to_ull(row.columns[0]);
    round.seasonNumber = to_int(row.columns[1]);
    round.itemName = row.columns[2].value_or("");
    round.price = to_int(row.columns[3]);
    round.stockTotal = to_int(row.columns[4]);
    round.stockSold = to_int(row.columns[5]);
    round.startsAt = static_cast<std::time_t>(to_ll(row.columns[6]));
    round.endsAt = static_cast<std::time_t>(to_ll(row.columns[7]));
    round.createdBy = to_ull(row.columns[8]);
    round.createdAt = static_cast<std::time_t>(to_ll(row.columns[9]));
    round.cancelledAt = static_cast<std::time_t>(to_ll(row.columns[10]));
    round.priceOffsetPercent = row.columns.size() > 11 ? to_int(row.columns[11]) : 0;
    return round;
}

const char* const kFlashColumns =
    "SELECT flash_id, season_number, item_name, price, stock_total, stock_sold,"
    " starts_at, ends_at, created_by, created_at, cancelled_at, price_offset_percent"
    " FROM shop_flash_rounds ";

// The same list without the column the migration adds.
//
// `ADD COLUMN IF NOT EXISTS` is MariaDB syntax that MySQL 8 rejects, and
// kMigrationStatements is deliberately non-fatal and silent -- so there is a
// real host on which price_offset_percent never appears. Without this the
// SELECT would simply error and the shop would show NO flash rounds at all,
// which is a worse answer than showing them at their stored price.
const char* const kFlashColumnsLegacy =
    "SELECT flash_id, season_number, item_name, price, stock_total, stock_sold,"
    " starts_at, ends_at, created_by, created_at, cancelled_at FROM shop_flash_rounds ";
}  // namespace

// Every flash-round read goes through here: the full SELECT, then the pre-offset
// one if the database has never heard of price_offset_percent. `suffix` is
// everything after "FROM shop_flash_rounds ".
bool InventoryRepository::query_flash_rounds(const std::string& suffix,
                                             const std::vector<DbValue>& params,
                                             std::vector<FlashRoundRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(std::string(kFlashColumns) + suffix, params, rows) &&
        !database_.query(std::string(kFlashColumnsLegacy) + suffix, params, rows)) {
        return false;
    }
    rowsOut.reserve(rows.size());
    for (const auto& row : rows) {
        rowsOut.push_back(read_flash_round(row));
    }
    return true;
}

// 7 Oct 2026. A unit somebody held and never paid for goes back on sale after
// fifteen minutes. claim_flash_stock does the same for the round being
// claimed; this is for a round that LOOKS sold out only because of such
// holds -- nobody can claim from it (the shop does not list a sold-out
// round), so nothing would ever let them go. Run from the shop's own read of
// the live rounds, at most once a minute, and one cheap read when there is
// nothing to do.
void InventoryRepository::release_stale_flash_holds(std::time_t now)
{
    const long long nowSeconds = static_cast<long long>(now);
    if (nowSeconds - staleFlashHoldsSweptAt_ < 60 || !flash_claim_supported()) {
        return;
    }
    staleFlashHoldsSweptAt_ = nowSeconds;
    constexpr long long kFlashHoldSeconds = 15 * 60;
    std::vector<DbRow> stale;
    if (!database_.query(
            "SELECT DISTINCT flash_id FROM shop_flash_purchases WHERE claim_open=1 AND bought_at<?",
            {nowSeconds - kFlashHoldSeconds}, stale)) {
        return;
    }
    for (const DbRow& row : stale) {
        const unsigned long long flashId = to_ull(row.columns[0]);
        if (!database_.begin_transaction()) {
            return;
        }
        // The round's row first, the same lock order claim_flash_stock takes.
        std::vector<DbRow> locked;
        if (!database_.query("SELECT flash_id FROM shop_flash_rounds WHERE flash_id=? FOR UPDATE",
                             {flashId}, locked) ||
            !database_.execute(
                "DELETE FROM shop_flash_purchases WHERE flash_id=? AND claim_open=1 AND bought_at<?",
                {flashId, nowSeconds - kFlashHoldSeconds})) {
            database_.rollback();
            return;
        }
        const long long letGo = static_cast<long long>(database_.affected_rows());
        if (letGo > 0 &&
            !database_.execute(
                "UPDATE shop_flash_rounds SET stock_sold=GREATEST(stock_sold-?,0) WHERE flash_id=?",
                {letGo, flashId})) {
            database_.rollback();
            return;
        }
        if (!database_.commit()) {
            return;
        }
    }
}

// Flash rounds, newest first. `liveOnly` drops cancelled rounds and rounds whose
// window has closed -- what a player may see.
bool InventoryRepository::list_flash_rounds(bool liveOnly, std::time_t now,
                                            std::vector<FlashRoundRow>& rowsOut)
{
    const long long nowSeconds = static_cast<long long>(now);
    if (liveOnly) {
        release_stale_flash_holds(now);
        // Live means: not cancelled, started, not finished, and something left.
        // A sold-out round is not shown to players -- a shelf of "0 left" is a
        // list of things nobody can buy.
        return query_flash_rounds(
            "WHERE cancelled_at=0 AND starts_at<=? AND ends_at>? AND stock_sold<stock_total"
            " ORDER BY ends_at ASC LIMIT 20",
            {nowSeconds, nowSeconds}, rowsOut);
    }
    return query_flash_rounds("ORDER BY flash_id DESC LIMIT 100", {}, rowsOut);
}

// One round by id, whatever its state -- sold out, ended, pulled -- so a caller
// that has already CLAIMED a unit can price it.
bool InventoryRepository::get_flash_round(unsigned long long flashId, FlashRoundRow& roundOut)
{
    roundOut = FlashRoundRow{};
    std::vector<FlashRoundRow> rows;
    if (!query_flash_rounds("WHERE flash_id=?", {flashId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        roundOut = rows.front();
    }
    return true;
}

// Schedules one. flashIdOut is the new row's id.
bool InventoryRepository::create_flash_round(const FlashRoundRow& round, unsigned long long& flashIdOut,
                                             std::string& errorOut)
{
    flashIdOut = 0;
    errorOut.clear();
    if (round.itemName.empty()) {
        errorOut = "Pick an item for the flash round.";
        return false;
    }
    if (round.stockTotal < 1) {
        errorOut = "A flash round needs at least one unit of stock.";
        return false;
    }
    if (round.endsAt <= round.startsAt) {
        errorOut = "A flash round has to last longer than nothing.";
        return false;
    }
    // The offset is what decides the price from here on; `price` is written
    // alongside it as the fallback for a container the sheet cannot value, and
    // is the caller's computation of what the round costs right now.
    if (!database_.execute(
            "INSERT INTO shop_flash_rounds"
            " (season_number, item_name, price, price_offset_percent, stock_total, stock_sold,"
            "  starts_at, ends_at, created_by, created_at)"
            " VALUES (?,?,?,?,?,0,?,?,?,?)",
            {static_cast<long long>(round.seasonNumber), round.itemName,
             static_cast<long long>(round.price),
             static_cast<long long>(round.priceOffsetPercent),
             static_cast<long long>(round.stockTotal),
             static_cast<long long>(round.startsAt), static_cast<long long>(round.endsAt),
             round.createdBy, static_cast<long long>(std::time(nullptr))}) &&
        // Same fallback as the read: a host without the column still schedules
        // rounds, at the absolute price it computed.
        !database_.execute(
            "INSERT INTO shop_flash_rounds"
            " (season_number, item_name, price, stock_total, stock_sold, starts_at, ends_at,"
            "  created_by, created_at)"
            " VALUES (?,?,?,?,0,?,?,?,?)",
            {static_cast<long long>(round.seasonNumber), round.itemName,
             static_cast<long long>(round.price), static_cast<long long>(round.stockTotal),
             static_cast<long long>(round.startsAt), static_cast<long long>(round.endsAt),
             round.createdBy, static_cast<long long>(std::time(nullptr))})) {
        errorOut = database_.last_error();
        return false;
    }
    flashIdOut = database_.last_insert_id();
    return true;
}

// Ends one early. Stock already claimed stays claimed -- those players have
// their items -- so this closes the round rather than undoing it.
bool InventoryRepository::cancel_flash_round(unsigned long long flashId, std::string& errorOut)
{
    errorOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT cancelled_at FROM shop_flash_rounds WHERE flash_id=?", {flashId}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (rows.empty()) {
        errorOut = "That flash round does not exist.";
        return false;
    }
    if (to_ll(rows.front().columns[0]) != 0) {
        errorOut = "That flash round is already cancelled.";
        return false;
    }
    if (!database_.execute("UPDATE shop_flash_rounds SET cancelled_at=? WHERE flash_id=?",
                           {static_cast<long long>(std::time(nullptr)), flashId})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Takes ONE unit of a flash round's global stock, atomically.
bool InventoryRepository::client_uid_exists(const std::string& clientUid, bool& existsOut)
{
    existsOut = false;
    if (clientUid.empty()) {
        return true;
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT 1 FROM item_instances WHERE client_uid=? LIMIT 1", {clientUid}, rows)) {
        return false;
    }
    existsOut = !rows.empty();
    return true;
}

// Takes one item of a limited sale for a player, if there is still one.
bool InventoryRepository::claim_flash_stock(unsigned long long flashId, unsigned long long steamId64,
                                            std::time_t now, FlashRoundRow& roundOut, int& remainingOut,
                                            std::string& errorOut)
{
    remainingOut = 0;
    errorOut.clear();
    if (!database_.begin_transaction()) {
        errorOut = database_.last_error();
        return false;
    }
    const auto fail = [this, &errorOut](const std::string& message) {
        if (errorOut.empty()) {
            errorOut = message.empty() ? database_.last_error() : message;
        }
        database_.rollback();
        return false;
    };

    std::vector<FlashRoundRow> claimed;
    if (!query_flash_rounds("WHERE flash_id=? FOR UPDATE", {flashId}, claimed)) {
        return fail("");
    }
    if (claimed.empty()) {
        return fail("That flash round does not exist.");
    }
    FlashRoundRow round = claimed.front();

    // Every one of these was true when the page drew the card. None of them is
    // trusted from the page, and all of them are re-read under the lock,
    // because the interesting case is the click that arrives one second late.
    if (round.cancelledAt != 0) {
        return fail("That flash round has been pulled.");
    }
    if (now < round.startsAt) {
        return fail("That flash round has not started yet.");
    }
    if (now >= round.endsAt) {
        return fail("That flash round has ended.");
    }

    // ---- held units (7 Oct 2026) ------------------------------------------
    //
    // A claim is a HOLD on one unit until the purchase that follows uses it
    // (mint_items) or the launcher gives it back (release_flash_stock). It
    // used to be only a counter going up, with nothing tying it to the
    // purchase: a purchase could be sent with no claim, and a "release" could
    // be sent with nothing to release, each as often as somebody liked.
    //
    // Two things happen here, both under the round's row lock:
    //
    //   * A hold nobody used for kFlashHoldSeconds is let go. A purchase is a
    //     few seconds from claim to answer, so a hold that old belongs to a
    //     launcher that closed or crashed in between -- or to somebody taking
    //     units off the shelf with no intention of paying. Either way the
    //     unit goes back on sale, where before it was gone for good.
    //   * A player who is already holding a unit of this round is handed that
    //     same hold again, not a second one. One player can therefore keep
    //     one unsold unit off the shelf at a time, not the whole round.
    const bool holdsTracked = flash_claim_supported();
    if (holdsTracked) {
        constexpr long long kFlashHoldSeconds = 15 * 60;
        if (!database_.execute(
                "DELETE FROM shop_flash_purchases WHERE flash_id=? AND claim_open=1 AND bought_at<?",
                {flashId, static_cast<long long>(now) - kFlashHoldSeconds})) {
            return fail("");
        }
        const long long letGo = static_cast<long long>(database_.affected_rows());
        if (letGo > 0) {
            if (!database_.execute(
                    "UPDATE shop_flash_rounds SET stock_sold=GREATEST(stock_sold-?,0) WHERE flash_id=?",
                    {letGo, flashId})) {
                return fail("");
            }
            round.stockSold = round.stockSold > letGo ? round.stockSold - static_cast<int>(letGo) : 0;
        }

        std::vector<DbRow> held;
        if (!database_.query(
                "SELECT purchase_id FROM shop_flash_purchases"
                " WHERE flash_id=? AND steam_id=? AND claim_open=1 ORDER BY purchase_id LIMIT 1 FOR UPDATE",
                {flashId, steamId64}, held)) {
            return fail("");
        }
        if (!held.empty()) {
            // Already holding one: the same unit, with its clock started again.
            if (!database_.execute("UPDATE shop_flash_purchases SET bought_at=? WHERE purchase_id=?",
                                   {static_cast<long long>(now), to_ull(held.front().columns[0])})) {
                return fail("");
            }
            if (!database_.commit()) {
                errorOut = database_.last_error();
                return false;
            }
            roundOut = round;
            remainingOut = roundOut.stockTotal - roundOut.stockSold;
            return true;
        }
    }

    if (round.stockSold >= round.stockTotal) {
        return fail("That flash round is sold out.");
    }

    if (!database_.execute("UPDATE shop_flash_rounds SET stock_sold=stock_sold+1 WHERE flash_id=?",
                           {flashId})) {
        return fail("");
    }
    if (!database_.execute(
            holdsTracked
                ? "INSERT INTO shop_flash_purchases (flash_id, steam_id, bought_at, claim_open) VALUES (?,?,?,1)"
                : "INSERT INTO shop_flash_purchases (flash_id, steam_id, bought_at) VALUES (?,?,?)",
            {flashId, steamId64, static_cast<long long>(now)})) {
        return fail("");
    }
    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }

    roundOut = round;
    roundOut.stockSold = round.stockSold + 1;
    remainingOut = roundOut.stockTotal - roundOut.stockSold;
    return true;
}

bool InventoryRepository::release_flash_stock(unsigned long long flashId, unsigned long long steamId64)
{
    // 7 Oct 2026: ONLY A HELD UNIT CAN BE GIVEN BACK. This used to lower the
    // counter whether or not the caller had claimed anything, and it still
    // worked after the purchase had gone through -- so a hand-made request
    // could put a bought unit back on the shelf, or wind a sold-out round
    // back to full. Now the held row is removed first, and the counter moves
    // only when a row really was removed. A unit that has been paid for is
    // not "held" any more (mint_items marks it), so it cannot be given back.
    if (flash_claim_supported()) {
        if (!database_.begin_transaction()) {
            return false;
        }
        if (!database_.execute(
                "DELETE FROM shop_flash_purchases WHERE flash_id=? AND steam_id=? AND claim_open=1"
                " ORDER BY purchase_id DESC LIMIT 1",
                {flashId, steamId64})) {
            database_.rollback();
            return false;
        }
        if (database_.affected_rows() == 0) {
            database_.rollback();
            return true;  // nothing was being held: nothing to give back
        }
        if (!database_.execute(
                "UPDATE shop_flash_rounds SET stock_sold=GREATEST(stock_sold-1,0) WHERE flash_id=?", {flashId})) {
            database_.rollback();
            return false;
        }
        return database_.commit();
    }
    // A host whose database has no claim_open column: as it always was.
    //
    // GREATEST(...) rather than a bare -1: a release that ran twice must not
    // invent stock. The purchase row goes with it, newest first, so the ledger
    // and the counter say the same thing.
    if (!database_.execute(
            "UPDATE shop_flash_rounds SET stock_sold=GREATEST(stock_sold-1,0) WHERE flash_id=?", {flashId})) {
        return false;
    }
    return database_.execute(
        "DELETE FROM shop_flash_purchases WHERE flash_id=? AND steam_id=? ORDER BY purchase_id DESC LIMIT 1",
        {flashId, steamId64});
}

}  // namespace cs
