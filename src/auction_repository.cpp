// The auction house's tables. What other files may use from here is listed in
// auction_repository.hpp.

#include "csgo_project/auction_repository.hpp"
#include "csgo_project/quick_sell_wear.hpp"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <unordered_set>

namespace cs {

namespace {

long long cell_ll(const std::optional<std::string>& cell)
{
    return cell ? std::strtoll(cell->c_str(), nullptr, 10) : 0LL;
}

unsigned long long cell_ull(const std::optional<std::string>& cell)
{
    return cell ? std::strtoull(cell->c_str(), nullptr, 10) : 0ULL;
}

int cell_int(const std::optional<std::string>& cell)
{
    return cell ? std::atoi(cell->c_str()) : 0;
}

std::string cell_str(const std::optional<std::string>& cell)
{
    return cell.value_or(std::string());
}

std::string clip(const std::string& text, std::size_t most)
{
    return text.size() > most ? text.substr(0, most) : text;
}

// Same shape as the team mode's schema list: run at connect, in order,
// CREATE IF NOT EXISTS throughout. sql/csgo_project_schema.sql carries
// the same tables under "-- 41. auction house"; edit both.
const char* const kAuctionSchema[] = {
    "CREATE TABLE IF NOT EXISTS auction_config ("
    " config_key VARCHAR(64) NOT NULL,"
    " config_value VARCHAR(255) NOT NULL DEFAULT '',"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " updated_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " PRIMARY KEY (config_key)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // One listing. item_line is the host's own encoding of the item at the
    // moment it was listed (what the launcher draws); the row itself sits
    // with the escrow account (kAuctionEscrowSteamId) until it is sold or
    // returned, so nothing else can touch it.
    "CREATE TABLE IF NOT EXISTS auctions ("
    " auction_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " seller_steam_id BIGINT UNSIGNED NOT NULL,"
    " item_id BIGINT UNSIGNED NOT NULL,"
    " item_line TEXT NOT NULL,"
    " item_name VARCHAR(160) NOT NULL DEFAULT '',"
    " rarity INT NOT NULL DEFAULT 0,"
    " item_type INT NOT NULL DEFAULT 0,"
    " stattrak TINYINT(1) NOT NULL DEFAULT 0,"
    " start_cents BIGINT NOT NULL DEFAULT 0,"
    " current_cents BIGINT NOT NULL DEFAULT 0,"
    " high_bidder_steam_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " bid_count INT NOT NULL DEFAULT 0,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " ends_at BIGINT NOT NULL DEFAULT 0,"
    " original_ends_at BIGINT NOT NULL DEFAULT 0,"
    " extensions INT NOT NULL DEFAULT 0,"
    " status VARCHAR(10) NOT NULL DEFAULT 'open',"
    " settled_at BIGINT NOT NULL DEFAULT 0,"
    " sale_cents BIGINT NOT NULL DEFAULT 0,"
    " tax_cents BIGINT NOT NULL DEFAULT 0,"
    " pool_cents BIGINT NOT NULL DEFAULT 0,"
    " admin_cents BIGINT NOT NULL DEFAULT 0,"
    " seller_net_cents BIGINT NOT NULL DEFAULT 0,"
    " cancel_reason VARCHAR(255) NOT NULL DEFAULT '',"
    " error VARCHAR(255) NOT NULL DEFAULT '',"
    " settle_attempts INT NOT NULL DEFAULT 0,"
    " buy_now_cents BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (auction_id),"
    " KEY ix_auctions_status_end (status, ends_at),"
    " KEY ix_auctions_seller (seller_steam_id, status),"
    " KEY ix_auctions_bidder (high_bidder_steam_id, status),"
    " KEY ix_auctions_item (item_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Every bid ever placed. The money moved with it (debited on placing,
    // refunded on outbid) is in wallet_ledger under auction:<id>:bid:<bid>
    // and auction:<id>:refund:<bid>.
    "CREATE TABLE IF NOT EXISTS auction_bids ("
    " bid_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " auction_id BIGINT UNSIGNED NOT NULL,"
    " bidder_steam_id BIGINT UNSIGNED NOT NULL,"
    " amount_cents BIGINT NOT NULL DEFAULT 0,"
    " placed_at BIGINT NOT NULL DEFAULT 0,"
    " status VARCHAR(10) NOT NULL DEFAULT 'high',"
    " PRIMARY KEY (bid_id),"
    " KEY ix_auction_bids_auction (auction_id, amount_cents),"
    " KEY ix_auction_bids_bidder (bidder_steam_id, status)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // The Major prize pool: a ledger whose sum is the balance. One row per
    // ref (UNIQUE), so a settlement or a payout replayed cannot count twice.
    "CREATE TABLE IF NOT EXISTS prize_pool_ledger ("
    " entry_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " delta_cents BIGINT NOT NULL DEFAULT 0,"
    " source VARCHAR(16) NOT NULL DEFAULT '',"
    " ref_key VARCHAR(64) NOT NULL,"
    " actor_steam_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " note VARCHAR(255) NOT NULL DEFAULT '',"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (entry_id),"
    " UNIQUE KEY uq_prize_pool_ref (ref_key),"
    " KEY ix_prize_pool_created (created_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Quick sell (10 Oct 2026): one row per skin sold straight back for
    // wallet money. The rows inside the recovery time are what wear a
    // player's rate down (quick_sell.hpp). The money is in wallet_ledger
    // under quicksell:<batch> and the pool's share in prize_pool_ledger
    // under the same ref. UNIQUE item_id: an item can only be sold once.
    "CREATE TABLE IF NOT EXISTS quick_sales ("
    " sale_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " item_id BIGINT UNSIGNED NOT NULL,"
    " item_name VARCHAR(160) NOT NULL DEFAULT '',"
    " value_cents BIGINT NOT NULL DEFAULT 0,"
    " rate_bp INT NOT NULL DEFAULT 0,"
    " paid_cents BIGINT NOT NULL DEFAULT 0,"
    " weight_milli INT NOT NULL DEFAULT 0,"
    " batch_ref VARCHAR(64) NOT NULL DEFAULT '',"
    " sold_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (sale_id),"
    " UNIQUE KEY uq_quick_sales_item (item_id),"
    " KEY ix_quick_sales_player (steam_id, sold_at),"
    " KEY ix_quick_sales_time (sold_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
};

const char* const kAuctionColumns =
    "a.auction_id, a.seller_steam_id, a.item_id, a.item_line, a.item_name, a.rarity, a.item_type, a.stattrak,"
    " a.start_cents, a.current_cents, a.high_bidder_steam_id, a.bid_count, a.created_at, a.ends_at,"
    " a.original_ends_at, a.extensions, a.status, a.settled_at, a.sale_cents, a.tax_cents, a.pool_cents,"
    " a.admin_cents, a.seller_net_cents, a.cancel_reason, a.error, a.settle_attempts,"
    " COALESCE(NULLIF(s.display_name, ''), s.persona_name, ''), COALESCE(NULLIF(b.display_name, ''), b.persona_name, ''),"
    " a.buy_now_cents";

const char* const kAuctionJoins =
    " FROM auctions a LEFT JOIN players s ON s.steam_id = a.seller_steam_id"
    " LEFT JOIN players b ON b.steam_id = a.high_bidder_steam_id";

// Reads one auction from the database.
AuctionRow auction_from_row(const DbRow& row)
{
    AuctionRow a;
    if (row.columns.size() < 28) {
        return a;
    }
    a.auctionId = cell_ull(row.columns[0]);
    a.sellerSteamId = cell_ull(row.columns[1]);
    a.itemId = cell_ull(row.columns[2]);
    a.itemLine = cell_str(row.columns[3]);
    a.itemName = cell_str(row.columns[4]);
    a.rarity = cell_int(row.columns[5]);
    a.itemType = cell_int(row.columns[6]);
    a.statTrak = cell_int(row.columns[7]) != 0;
    a.startCents = cell_ll(row.columns[8]);
    a.currentCents = cell_ll(row.columns[9]);
    a.highBidderSteamId = cell_ull(row.columns[10]);
    a.bidCount = cell_int(row.columns[11]);
    a.createdAt = cell_ll(row.columns[12]);
    a.endsAt = cell_ll(row.columns[13]);
    a.originalEndsAt = cell_ll(row.columns[14]);
    a.extensions = cell_int(row.columns[15]);
    a.status = cell_str(row.columns[16]);
    a.settledAt = cell_ll(row.columns[17]);
    a.saleCents = cell_ll(row.columns[18]);
    a.taxCents = cell_ll(row.columns[19]);
    a.poolCents = cell_ll(row.columns[20]);
    a.adminCents = cell_ll(row.columns[21]);
    a.sellerNetCents = cell_ll(row.columns[22]);
    a.cancelReason = cell_str(row.columns[23]);
    a.error = cell_str(row.columns[24]);
    a.settleAttempts = cell_int(row.columns[25]);
    a.sellerName = cell_str(row.columns[26]);
    a.highBidderName = cell_str(row.columns[27]);
    if (row.columns.size() >= 29) {
        a.buyNowCents = cell_ll(row.columns[28]);
    }
    return a;
}

const char* const kBidColumns =
    "bd.bid_id, bd.auction_id, bd.bidder_steam_id, bd.amount_cents, bd.placed_at, bd.status,"
    " COALESCE(NULLIF(p.display_name, ''), p.persona_name, '')";

AuctionBidRow bid_from_row(const DbRow& row)
{
    AuctionBidRow b;
    if (row.columns.size() < 7) {
        return b;
    }
    b.bidId = cell_ull(row.columns[0]);
    b.auctionId = cell_ull(row.columns[1]);
    b.bidderSteamId = cell_ull(row.columns[2]);
    b.amountCents = cell_ll(row.columns[3]);
    b.placedAt = cell_ll(row.columns[4]);
    b.status = cell_str(row.columns[5]);
    b.bidderName = cell_str(row.columns[6]);
    return b;
}

}  // namespace

// Runs the auction tables' CREATE statements once (after ensure_connected).
bool AuctionRepository::ensure_auction_schema(std::string& errorOut)
{
    errorOut.clear();
    if (auctionSchemaReady_) {
        return true;
    }
    for (const char* statement : kAuctionSchema) {
        if (!database().execute(statement)) {
            errorOut = "auction schema: " + database().last_error();
            return false;
        }
    }
    // Buy Now (4 Nov 2026): a table made before it has no buy_now_cents.
    // Asked of information_schema first so the ALTER works on MySQL as well
    // as MariaDB (no ADD COLUMN IF NOT EXISTS needed).
    {
        std::vector<DbRow> rows;
        if (!database().query("SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE()"
                              " AND TABLE_NAME = 'auctions' AND COLUMN_NAME = 'buy_now_cents'",
                              {}, rows)) {
            errorOut = "auction schema: " + database().last_error();
            return false;
        }
        const bool present = !rows.empty() && !rows.front().columns.empty() && cell_ll(rows.front().columns[0]) > 0;
        if (!present &&
            !database().execute("ALTER TABLE auctions ADD COLUMN buy_now_cents BIGINT NOT NULL DEFAULT 0")) {
            errorOut = "auction schema: " + database().last_error();
            return false;
        }
    }
    auctionSchemaReady_ = true;
    return true;
}

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------

bool AuctionRepository::load_auction_config(std::map<std::string, std::string>& valuesOut)
{
    valuesOut.clear();
    std::vector<DbRow> rows;
    if (!database().query("SELECT config_key, config_value FROM auction_config", {}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() >= 2) {
            valuesOut[cell_str(row.columns[0])] = cell_str(row.columns[1]);
        }
    }
    return true;
}

bool AuctionRepository::set_auction_config(const std::string& key, const std::string& value, unsigned long long by)
{
    const long long now = static_cast<long long>(std::time(nullptr));
    return database().execute(
        "INSERT INTO auction_config (config_key, config_value, updated_at, updated_by) VALUES (?,?,?,?)"
        " ON DUPLICATE KEY UPDATE config_value=VALUES(config_value), updated_at=VALUES(updated_at),"
        " updated_by=VALUES(updated_by)",
        {key, value, now, by});
}

// ---------------------------------------------------------------------------
// Reads
// ---------------------------------------------------------------------------

bool AuctionRepository::get_auction(unsigned long long auctionId, AuctionRow& rowOut, bool& foundOut, bool forUpdate)
{
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database().query(std::string("SELECT ") + kAuctionColumns + kAuctionJoins + " WHERE a.auction_id=?" +
                              (forUpdate ? " FOR UPDATE" : ""),
                          {auctionId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        rowOut = auction_from_row(rows.front());
        foundOut = true;
    }
    return true;
}

// The list of auctions, with the filters.
bool AuctionRepository::list_auctions(const AuctionListFilter& filter, std::vector<AuctionRow>& rowsOut, int& totalOut)
{
    rowsOut.clear();
    totalOut = 0;
    std::string where = " WHERE 1=1";
    std::vector<DbValue> params;
    if (!filter.status.empty()) {
        if (filter.status == "closed") {
            where += " AND a.status IN ('settled','returned','cancelled','failed')";
        } else {
            where += " AND a.status=?";
            params.emplace_back(filter.status);
        }
    } else if (!filter.includeSettledForParty) {
        where += " AND a.status='open'";
    }
    if (!filter.query.empty()) {
        where += " AND a.item_name LIKE ?";
        params.emplace_back("%" + filter.query + "%");
    }
    if (filter.sellerSteamId != 0) {
        where += " AND a.seller_steam_id=?";
        params.emplace_back(filter.sellerSteamId);
    }
    if (filter.bidderSteamId != 0) {
        where += " AND EXISTS (SELECT 1 FROM auction_bids x WHERE x.auction_id=a.auction_id AND x.bidder_steam_id=?)";
        params.emplace_back(filter.bidderSteamId);
    }
    if (filter.winnerSteamId != 0) {
        where += " AND a.status='settled' AND a.high_bidder_steam_id=?";
        params.emplace_back(filter.winnerSteamId);
    }
    if (filter.rarity >= 0) {
        where += " AND a.rarity=?";
        params.emplace_back(static_cast<long long>(filter.rarity));
    }
    if (filter.itemType >= 0) {
        where += " AND a.item_type=?";
        params.emplace_back(static_cast<long long>(filter.itemType));
    }
    std::vector<DbRow> countRows;
    if (!database().query("SELECT COUNT(*) FROM auctions a" + where, params, countRows)) {
        return false;
    }
    if (!countRows.empty()) {
        totalOut = cell_int(countRows.front().columns[0]);
    }
    std::string order = " ORDER BY a.ends_at ASC, a.auction_id ASC";
    if (filter.sort == "price") {
        order = " ORDER BY GREATEST(a.current_cents, a.start_cents) ASC, a.ends_at ASC";
    } else if (filter.sort == "priceDesc") {
        order = " ORDER BY GREATEST(a.current_cents, a.start_cents) DESC, a.ends_at ASC";
    } else if (filter.sort == "newest") {
        order = " ORDER BY a.created_at DESC, a.auction_id DESC";
    } else if (filter.sort == "recent") {
        order = " ORDER BY GREATEST(a.settled_at, a.ends_at) DESC, a.auction_id DESC";
    }
    const int pageSize = filter.pageSize < 1 ? 1 : (filter.pageSize > 100 ? 100 : filter.pageSize);
    const int page = filter.page < 0 ? 0 : filter.page;
    std::vector<DbRow> rows;
    if (!database().query(std::string("SELECT ") + kAuctionColumns + kAuctionJoins + where + order + " LIMIT " +
                              std::to_string(pageSize) + " OFFSET " + std::to_string(page * pageSize),
                          params, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        rowsOut.push_back(auction_from_row(row));
    }
    return true;
}

bool AuctionRepository::list_bids(unsigned long long auctionId, std::vector<AuctionBidRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database().query(std::string("SELECT ") + kBidColumns +
                              " FROM auction_bids bd LEFT JOIN players p ON p.steam_id = bd.bidder_steam_id"
                              " WHERE bd.auction_id=? ORDER BY bd.amount_cents DESC, bd.bid_id DESC",
                          {auctionId}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        rowsOut.push_back(bid_from_row(row));
    }
    return true;
}

bool AuctionRepository::high_bid(unsigned long long auctionId, AuctionBidRow& rowOut, bool& foundOut)
{
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database().query(std::string("SELECT ") + kBidColumns +
                              " FROM auction_bids bd LEFT JOIN players p ON p.steam_id = bd.bidder_steam_id"
                              " WHERE bd.auction_id=? AND bd.status='high' ORDER BY bd.bid_id DESC LIMIT 1",
                          {auctionId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        rowOut = bid_from_row(rows.front());
        foundOut = true;
    }
    return true;
}

bool AuctionRepository::count_open_for_seller(unsigned long long steamId, int& countOut)
{
    countOut = 0;
    std::vector<DbRow> rows;
    if (!database().query("SELECT COUNT(*) FROM auctions WHERE seller_steam_id=? AND status IN ('open','settling')",
                          {steamId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        countOut = cell_int(rows.front().columns[0]);
    }
    return true;
}

// Every open auction past its end, oldest first.
bool AuctionRepository::list_due(long long now, int limit, std::vector<AuctionRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database().query(std::string("SELECT ") + kAuctionColumns + kAuctionJoins +
                              " WHERE a.status='open' AND a.ends_at<=? ORDER BY a.ends_at ASC LIMIT " +
                              std::to_string(limit < 1 ? 1 : limit),
                          {now}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        rowsOut.push_back(auction_from_row(row));
    }
    return true;
}

bool AuctionRepository::get_wallet_balance(unsigned long long steamId, long long& centsOut)
{
    centsOut = 0;
    std::vector<DbRow> rows;
    if (!database().query("SELECT wallet_balance_cents FROM players WHERE steam_id=?", {steamId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        centsOut = cell_ll(rows.front().columns[0]);
    }
    return true;
}

bool AuctionRepository::admin_steam_ids(std::vector<unsigned long long>& idsOut)
{
    idsOut.clear();
    std::vector<DbRow> rows;
    // Only admins who are also registered players can hold a wallet.
    if (!database().query("SELECT w.steam_id FROM admin_whitelist w JOIN players p ON p.steam_id = w.steam_id"
                          " ORDER BY w.steam_id",
                          {}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        idsOut.push_back(cell_ull(row.columns[0]));
    }
    return true;
}

// Open auctions where `steamId` holds a bid that is not the high one.
bool AuctionRepository::outbid_auction_ids(unsigned long long steamId, std::vector<unsigned long long>& idsOut)
{
    idsOut.clear();
    std::vector<DbRow> rows;
    if (!database().query("SELECT DISTINCT a.auction_id FROM auctions a JOIN auction_bids bd ON bd.auction_id = a.auction_id"
                          " WHERE a.status='open' AND bd.bidder_steam_id=? AND a.high_bidder_steam_id<>?",
                          {steamId, steamId}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        idsOut.push_back(cell_ull(row.columns[0]));
    }
    return true;
}

// ---------------------------------------------------------------------------
// Writes
// ---------------------------------------------------------------------------

bool AuctionRepository::ensure_escrow_player(long long now)
{
    return database().execute(
        "INSERT IGNORE INTO players (steam_id, persona_name, created_at, wallet_credits, wallet_balance_cents)"
        " VALUES (?, 'Auction escrow', ?, 0, 0)",
        {kAuctionEscrowSteamId, now});
}

bool AuctionRepository::insert_auction(AuctionRow& row)
{
    if (!database().execute(
            "INSERT INTO auctions (seller_steam_id, item_id, item_line, item_name, rarity, item_type, stattrak,"
            " start_cents, current_cents, high_bidder_steam_id, bid_count, created_at, ends_at, original_ends_at,"
            " extensions, status, buy_now_cents) VALUES (?,?,?,?,?,?,?,?,0,0,0,?,?,?,0,'open',?)",
            {row.sellerSteamId, row.itemId, row.itemLine, clip(row.itemName, 160), static_cast<long long>(row.rarity),
             static_cast<long long>(row.itemType), static_cast<long long>(row.statTrak ? 1 : 0), row.startCents,
             row.createdAt, row.endsAt, row.endsAt, row.buyNowCents})) {
        return false;
    }
    row.auctionId = database().last_insert_id();
    row.status = "open";
    row.originalEndsAt = row.endsAt;
    return true;
}

bool AuctionRepository::insert_bid(AuctionBidRow& row)
{
    if (!database().execute(
            "INSERT INTO auction_bids (auction_id, bidder_steam_id, amount_cents, placed_at, status) VALUES (?,?,?,?,?)",
            {row.auctionId, row.bidderSteamId, row.amountCents, row.placedAt, row.status})) {
        return false;
    }
    row.bidId = database().last_insert_id();
    return true;
}

bool AuctionRepository::update_bid(const AuctionBidRow& row)
{
    return database().execute("UPDATE auction_bids SET amount_cents=?, status=?, placed_at=? WHERE bid_id=?",
                              {row.amountCents, row.status, row.placedAt, row.bidId});
}

bool AuctionRepository::update_auction_bidding(const AuctionRow& row)
{
    return database().execute(
        "UPDATE auctions SET current_cents=?, high_bidder_steam_id=?, bid_count=?, ends_at=?, extensions=?"
        " WHERE auction_id=?",
        {row.currentCents, row.highBidderSteamId, static_cast<long long>(row.bidCount), row.endsAt,
         static_cast<long long>(row.extensions), row.auctionId});
}

bool AuctionRepository::claim_status(unsigned long long auctionId, const std::string& from, const std::string& to,
                                     bool& claimedOut)
{
    claimedOut = false;
    if (!database().execute("UPDATE auctions SET status=? WHERE auction_id=? AND status=?", {to, auctionId, from})) {
        return false;
    }
    claimedOut = database().affected_rows() > 0;
    return true;
}

bool AuctionRepository::update_auction_settled(const AuctionRow& row)
{
    return database().execute(
        "UPDATE auctions SET status=?, settled_at=?, sale_cents=?, tax_cents=?, pool_cents=?, admin_cents=?,"
        " seller_net_cents=?, error='' WHERE auction_id=?",
        {row.status, row.settledAt, row.saleCents, row.taxCents, row.poolCents, row.adminCents, row.sellerNetCents,
         row.auctionId});
}

bool AuctionRepository::update_auction_status(unsigned long long auctionId, const std::string& status,
                                              const std::string& cancelReason, const std::string& error)
{
    return database().execute("UPDATE auctions SET status=?, cancel_reason=?, error=? WHERE auction_id=?",
                              {status, clip(cancelReason, 255), clip(error, 255), auctionId});
}

bool AuctionRepository::bump_settle_attempts(unsigned long long auctionId, const std::string& error)
{
    return database().execute("UPDATE auctions SET settle_attempts=settle_attempts+1, error=? WHERE auction_id=?",
                              {clip(error, 255), auctionId});
}

bool AuctionRepository::move_item(unsigned long long itemId, unsigned long long fromOwner, unsigned long long toOwner,
                                  const std::string& reason, long long tradeLockUntil, long long now)
{
    // The receiver's next slot, as accept_trade computes it.
    std::vector<DbRow> positionRows;
    if (!database().query("SELECT COALESCE(MAX(position), -1) FROM inventories WHERE steam_id = ?", {toOwner},
                          positionRows)) {
        return false;
    }
    const long long nextPosition = positionRows.empty() ? 0 : cell_ll(positionRows.front().columns[0]) + 1;
    // Same statement as the trade path: the item changes key space with its
    // owner (gc_item_id cleared, fresh client uid) so the new owner's game
    // allocates its own key. The owner condition makes a stale retry a no-op.
    if (!database().execute("UPDATE item_instances SET owner_steam_id = ?, created_at = ?, trade_lock_until = ?,"
                            " gc_item_id = 0, client_uid = LOWER(MD5(CONCAT(UUID(), RAND(), item_id)))"
                            " WHERE item_id = ? AND owner_steam_id = ? AND deleted = 0",
                            {toOwner, now, tradeLockUntil, itemId, fromOwner})) {
        return false;
    }
    if (database().affected_rows() == 0) {
        return false;
    }
    if (!database().execute(
            "UPDATE inventories SET steam_id = ?, position = ?, storage_unit_id = NULL WHERE item_id = ?",
            {toOwner, nextPosition, itemId})) {
        return false;
    }
    if (!database().execute("DELETE FROM player_loadouts WHERE item_id = ?", {itemId})) {
        return false;
    }
    return database().execute(
        "INSERT INTO ownership_history (item_id, previous_owner, new_owner, changed_at, reason) VALUES (?,?,?,?,?)",
        {itemId, fromOwner, toOwner, now, clip(reason, 32)});
}

// Debit with a balance check (FOR UPDATE). `refKey` is UNIQUE in wallet_ledger.
bool AuctionRepository::wallet_debit(unsigned long long steamId, long long cents, const std::string& reason,
                                     const std::string& refKey, unsigned long long actor, const std::string& note,
                                     long long now, long long& balanceAfterOut, std::string& errorOut)
{
    balanceAfterOut = -1;
    errorOut.clear();
    std::vector<DbRow> rows;
    if (!database().query("SELECT wallet_balance_cents FROM players WHERE steam_id = ? FOR UPDATE", {steamId}, rows)) {
        errorOut = database().last_error();
        return false;
    }
    if (rows.empty()) {
        errorOut = "That player is not registered with this community.";
        return false;
    }
    const long long balance = cell_ll(rows.front().columns[0]);
    if (cents <= 0) {
        balanceAfterOut = balance;
        return true;
    }
    if (balance < cents) {
        errorOut = "Your wallet does not hold enough for this bid.";
        return false;
    }
    const long long after = balance - cents;
    if (!database().execute("UPDATE players SET wallet_balance_cents = ? WHERE steam_id = ?", {after, steamId})) {
        errorOut = database().last_error();
        return false;
    }
    if (!database().execute(
            "INSERT INTO wallet_ledger (steam_id, delta_cents, balance_after, reason, ref_key, actor_steam_id, note,"
            " created_at) VALUES (?,?,?,?,?,?,?,?)",
            {steamId, -cents, after, clip(reason, 32), clip(refKey, 64), actor, clip(note, 255), now})) {
        errorOut = database().last_error();
        return false;
    }
    balanceAfterOut = after;
    return true;
}

// Credit; a repeat `refKey` is a no-op success (`alreadyOut`).
bool AuctionRepository::wallet_credit(unsigned long long steamId, long long cents, const std::string& reason,
                                      const std::string& refKey, unsigned long long actor, const std::string& note,
                                      long long now, bool& alreadyOut, std::string& errorOut)
{
    alreadyOut = false;
    errorOut.clear();
    if (cents <= 0) {
        return true;
    }
    std::vector<DbRow> seen;
    if (!database().query("SELECT 1 FROM wallet_ledger WHERE ref_key = ?", {clip(refKey, 64)}, seen)) {
        errorOut = database().last_error();
        return false;
    }
    if (!seen.empty()) {
        alreadyOut = true;
        return true;
    }
    std::vector<DbRow> rows;
    if (!database().query("SELECT wallet_balance_cents FROM players WHERE steam_id = ? FOR UPDATE", {steamId}, rows)) {
        errorOut = database().last_error();
        return false;
    }
    if (rows.empty()) {
        errorOut = "That player is not registered with this community.";
        return false;
    }
    const long long after = cell_ll(rows.front().columns[0]) + cents;
    if (!database().execute("UPDATE players SET wallet_balance_cents = ? WHERE steam_id = ?", {after, steamId})) {
        errorOut = database().last_error();
        return false;
    }
    if (!database().execute(
            "INSERT INTO wallet_ledger (steam_id, delta_cents, balance_after, reason, ref_key, actor_steam_id, note,"
            " created_at) VALUES (?,?,?,?,?,?,?,?)",
            {steamId, cents, after, clip(reason, 32), clip(refKey, 64), actor, clip(note, 255), now})) {
        errorOut = database().last_error();
        return false;
    }
    return true;
}

// prize_pool_ledger: one row per `ref`; a repeat is a no-op.
bool AuctionRepository::prize_pool_add(long long deltaCents, const std::string& source, const std::string& ref,
                                       unsigned long long actor, const std::string& note, long long now,
                                       bool& alreadyOut)
{
    alreadyOut = false;
    if (!database().execute(
            "INSERT IGNORE INTO prize_pool_ledger (delta_cents, source, ref_key, actor_steam_id, note, created_at)"
            " VALUES (?,?,?,?,?,?)",
            {deltaCents, clip(source, 16), clip(ref, 64), actor, clip(note, 255), now})) {
        return false;
    }
    alreadyOut = database().affected_rows() == 0;
    return true;
}

// What the pool holds, adding up every row. The only figure to pay from or check
// against.
bool AuctionRepository::prize_pool_balance(long long& centsOut)
{
    centsOut = 0;
    std::vector<DbRow> rows;
    if (!database().query("SELECT COALESCE(SUM(delta_cents), 0) FROM prize_pool_ledger", {}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        centsOut = cell_ll(rows.front().columns[0]);
    }
    return true;
}

// The three reads behind the figure shown on pages (prize_pool_display.hpp).
bool AuctionRepository::prize_pool_settled_entry(long long createdUpTo, unsigned long long& entryOut)
{
    entryOut = 0;
    std::vector<DbRow> rows;
    if (!database().query("SELECT entry_id FROM prize_pool_ledger WHERE created_at <= ?"
                          " ORDER BY created_at DESC, entry_id DESC LIMIT 1",
                          {createdUpTo}, rows)) {
        return false;
    }
    if (!rows.empty() && !rows.front().columns.empty()) {
        entryOut = cell_ull(rows.front().columns[0]);
    }
    return true;
}

bool AuctionRepository::prize_pool_sum_up_to(unsigned long long entry, long long& centsOut)
{
    centsOut = 0;
    std::vector<DbRow> rows;
    if (!database().query("SELECT COALESCE(SUM(delta_cents), 0) FROM prize_pool_ledger WHERE entry_id <= ?", {entry},
                          rows)) {
        return false;
    }
    if (!rows.empty() && !rows.front().columns.empty()) {
        centsOut = cell_ll(rows.front().columns[0]);
    }
    return true;
}

bool AuctionRepository::prize_pool_sum_after(unsigned long long entry, long long& centsOut)
{
    centsOut = 0;
    std::vector<DbRow> rows;
    if (!database().query("SELECT COALESCE(SUM(delta_cents), 0) FROM prize_pool_ledger WHERE entry_id > ?", {entry},
                          rows)) {
        return false;
    }
    if (!rows.empty() && !rows.front().columns.empty()) {
        centsOut = cell_ll(rows.front().columns[0]);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Quick sell (10 Oct 2026)
// ---------------------------------------------------------------------------

namespace {

const char* const kQuickSaleColumns =
    "q.sale_id, q.steam_id, q.item_id, q.item_name, q.value_cents, q.rate_bp, q.paid_cents, q.weight_milli,"
    " q.batch_ref, q.sold_at, COALESCE(NULLIF(p.display_name, ''), p.persona_name, '')";

QuickSaleRow quick_sale_from_row(const DbRow& row)
{
    QuickSaleRow q;
    if (row.columns.size() < 11) {
        return q;
    }
    q.saleId = cell_ull(row.columns[0]);
    q.steamId = cell_ull(row.columns[1]);
    q.itemId = cell_ull(row.columns[2]);
    q.itemName = cell_str(row.columns[3]);
    q.valueCents = cell_ll(row.columns[4]);
    q.rateBp = cell_int(row.columns[5]);
    q.paidCents = cell_ll(row.columns[6]);
    q.weightMilli = cell_ll(row.columns[7]);
    q.batchRef = cell_str(row.columns[8]);
    q.soldAt = cell_ll(row.columns[9]);
    q.playerName = cell_str(row.columns[10]);
    return q;
}

}  // namespace

bool AuctionRepository::quick_sell_wear(unsigned long long steamId, const quick_sell::Rules& rules, long long now,
                                        quick_sell::Wear& wearOut)
{
    // 8 Nov 2026: grouped by moment, not item by item. A batch of a hundred
    // skins is sold at one instant, and the rate maths (quick_sell.hpp
    // fatigue_milli) only needs each moment's total weight: the fading is
    // the same for every item of that moment. Read from the index
    // ix_quick_sales_weight alone, which the host upkeep adds.
    // 19 Dec 2026: added up by the database, newest moments first. Fetching
    // every moment was 7,140 reads of 374 ms each in one evening.
    const long long window = static_cast<long long>(rules.recoveryDays) * 86400;
    const auto ask = [&](int limit, quick_sell::WearAnswer& answerOut) {
        std::string moments = "SELECT SUM(weight_milli) AS w, sold_at FROM quick_sales"
                              " WHERE steam_id = ? AND sold_at > ? GROUP BY sold_at";
        if (limit > 0) {
            moments += " ORDER BY sold_at DESC LIMIT " + std::to_string(limit);
        }
        std::vector<DbRow> rows;
        // fatigue_milli, word for word: weight * (window - age) / window,
        // rounded down, where a sale from the future has an age of 0.
        if (!database().query("SELECT COALESCE(SUM(m.w * (? - GREATEST(0, ? - m.sold_at)) DIV ?), 0),"
                              " COALESCE(MAX(m.sold_at), 0), COUNT(*) FROM (" + moments + ") m",
                              {window, now, window, steamId, now - window}, rows)) {
            return false;
        }
        if (rows.empty() || rows.front().columns.size() < 3) {
            return false;
        }
        answerOut.wornMilli = cell_ll(rows.front().columns[0]);
        answerOut.newestSoldAt = cell_ll(rows.front().columns[1]);
        answerOut.moments = cell_ll(rows.front().columns[2]);
        return true;
    };
    if (!quick_sell::read_wear(rules, ask, wearOut)) {
        wearOut = quick_sell::Wear{};  // never a rate from half a history
        return false;
    }
    return true;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool AuctionRepository::remove_item_for_quick_sell(unsigned long long itemId, unsigned long long owner, long long now,
                                                   bool& goneOut)
{
    goneOut = false;
    // The owner and liveness conditions are the lock: a trade, a listing or
    // a delete that got there first leaves nothing to update.
    if (!database().execute("UPDATE item_instances SET deleted = 1 WHERE item_id = ? AND owner_steam_id = ? AND deleted = 0",
                            {itemId, owner})) {
        return false;
    }
    if (database().affected_rows() == 0) {
        goneOut = true;
        return true;
    }
    // The rest is what InventoryRepository::delete_items does for one row.
    return database().execute("DELETE FROM inventories WHERE item_id = ?", {itemId}) &&
           database().execute("DELETE FROM item_stickers WHERE item_id = ?", {itemId}) &&
           database().execute("DELETE FROM player_loadouts WHERE item_id = ?", {itemId}) &&
           database().execute(
               "INSERT INTO ownership_history (item_id, previous_owner, new_owner, changed_at, reason) VALUES (?,?,?,?,?)",
               {itemId, owner, owner, now, std::string("quick_sell")});
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool AuctionRepository::insert_quick_sale(QuickSaleRow& rowInOut)
{
    if (!database().execute(
            "INSERT INTO quick_sales (steam_id, item_id, item_name, value_cents, rate_bp, paid_cents, weight_milli,"
            " batch_ref, sold_at) VALUES (?,?,?,?,?,?,?,?,?)",
            {rowInOut.steamId, rowInOut.itemId, clip(rowInOut.itemName, 160), rowInOut.valueCents,
             static_cast<long long>(rowInOut.rateBp), rowInOut.paidCents, rowInOut.weightMilli,
             clip(rowInOut.batchRef, 64), rowInOut.soldAt})) {
        return false;
    }
    rowInOut.saleId = database().last_insert_id();
    return true;
}

// remove_item_for_quick_sell for a whole batch (22 Oct 2026): the same
// statements, each run once per 200 items instead of once per item.
bool AuctionRepository::remove_items_for_quick_sell(const std::vector<unsigned long long>& itemIds,
                                                    unsigned long long owner, long long now,
                                                    std::vector<unsigned long long>& goneOut)
{
    goneOut.clear();
    constexpr std::size_t kChunk = 200;
    for (std::size_t from = 0; from < itemIds.size(); from += kChunk) {
        const std::size_t to = std::min(itemIds.size(), from + kChunk);
        std::string in;
        std::vector<DbValue> ids;
        ids.reserve(to - from + 1);
        for (std::size_t index = from; index < to; ++index) {
            in += in.empty() ? "?" : ",?";
            ids.emplace_back(itemIds[index]);
        }
        // The lock: rows still the owner's and live, held until the caller
        // commits, so a trade or a listing cannot take one in between.
        std::vector<DbValue> withOwner = ids;
        withOwner.emplace_back(owner);
        std::vector<DbRow> live;
        if (!database().query("SELECT item_id FROM item_instances WHERE item_id IN (" + in +
                                  ") AND owner_steam_id = ? AND deleted = 0 FOR UPDATE",
                              withOwner, live)) {
            return false;
        }
        std::unordered_set<unsigned long long> present;
        for (const DbRow& row : live) {
            if (!row.columns.empty()) {
                present.insert(cell_ull(row.columns[0]));
            }
        }
        for (std::size_t index = from; index < to; ++index) {
            if (present.count(itemIds[index]) == 0) {
                goneOut.push_back(itemIds[index]);
            }
        }
        if (!goneOut.empty()) {
            return true;
        }
        if (!database().execute("UPDATE item_instances SET deleted = 1 WHERE item_id IN (" + in +
                                    ") AND owner_steam_id = ? AND deleted = 0",
                                withOwner)) {
            return false;
        }
        if (database().affected_rows() != static_cast<unsigned long long>(to - from)) {
            // Cannot happen under the lock above; refuse rather than half-sell.
            goneOut.push_back(itemIds[from]);
            return true;
        }
        // The rest is what InventoryRepository::delete_items does for its rows.
        if (!database().execute("DELETE FROM inventories WHERE item_id IN (" + in + ")", ids) ||
            !database().execute("DELETE FROM item_stickers WHERE item_id IN (" + in + ")", ids) ||
            !database().execute("DELETE FROM player_loadouts WHERE item_id IN (" + in + ")", ids)) {
            return false;
        }
        std::string values;
        std::vector<DbValue> history;
        history.reserve((to - from) * 5);
        for (std::size_t index = from; index < to; ++index) {
            values += values.empty() ? "(?,?,?,?,?)" : ",(?,?,?,?,?)";
            history.emplace_back(itemIds[index]);
            history.emplace_back(owner);
            history.emplace_back(owner);
            history.emplace_back(now);
            history.emplace_back(std::string("quick_sell"));
        }
        if (!database().execute(
                "INSERT INTO ownership_history (item_id, previous_owner, new_owner, changed_at, reason) VALUES " + values,
                history)) {
            return false;
        }
    }
    return true;
}

// insert_quick_sale for a batch, as multi-row inserts (sale ids are not read
// back).
bool AuctionRepository::insert_quick_sales(const std::vector<QuickSaleRow>& rows)
{
    constexpr std::size_t kChunk = 200;
    for (std::size_t from = 0; from < rows.size(); from += kChunk) {
        const std::size_t to = std::min(rows.size(), from + kChunk);
        std::string values;
        std::vector<DbValue> params;
        params.reserve((to - from) * 9);
        for (std::size_t index = from; index < to; ++index) {
            const QuickSaleRow& row = rows[index];
            values += values.empty() ? "(?,?,?,?,?,?,?,?,?)" : ",(?,?,?,?,?,?,?,?,?)";
            params.emplace_back(row.steamId);
            params.emplace_back(row.itemId);
            params.emplace_back(clip(row.itemName, 160));
            params.emplace_back(row.valueCents);
            params.emplace_back(static_cast<long long>(row.rateBp));
            params.emplace_back(row.paidCents);
            params.emplace_back(row.weightMilli);
            params.emplace_back(clip(row.batchRef, 64));
            params.emplace_back(row.soldAt);
        }
        if (!database().execute(
                "INSERT INTO quick_sales (steam_id, item_id, item_name, value_cents, rate_bp, paid_cents, weight_milli,"
                " batch_ref, sold_at) VALUES " + values,
                params)) {
            return false;
        }
    }
    return true;
}

bool AuctionRepository::bump_inventory_version(unsigned long long steamId)
{
    return database().execute("UPDATE players SET inventory_version = inventory_version + 1 WHERE steam_id = ?",
                              {steamId});
}

// The newest quick sells, everyone's (steamId 0) or one player's, with names.
bool AuctionRepository::list_quick_sales(unsigned long long steamId, int limit, std::vector<QuickSaleRow>& rowsOut)
{
    rowsOut.clear();
    const long long most = std::max(1, std::min(500, limit));
    std::vector<DbRow> rows;
    std::string sql = std::string("SELECT ") + kQuickSaleColumns +
                      " FROM quick_sales q LEFT JOIN players p ON p.steam_id = q.steam_id";
    std::vector<DbValue> params;
    if (steamId != 0) {
        sql += " WHERE q.steam_id = ?";
        params.emplace_back(steamId);
    }
    sql += " ORDER BY q.sale_id DESC LIMIT ?";
    params.emplace_back(most);
    if (!database().query(sql, params, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        rowsOut.push_back(quick_sale_from_row(row));
    }
    return true;
}

// Count, money paid and items' value of every quick sell since `since`.
bool AuctionRepository::quick_sale_totals(long long since, long long& countOut, long long& paidOut, long long& valueOut)
{
    countOut = 0;
    paidOut = 0;
    valueOut = 0;
    std::vector<DbRow> rows;
    // 16 Dec 2026: the host's upkeep merges cheap records of one sale into one
    // row with item_count saying how many (host_upkeep.cpp). Counted by that,
    // with a plain count as the fallback on a host whose table has no
    // item_count yet.
    if (!database().query("SELECT COALESCE(SUM(item_count), 0), COALESCE(SUM(paid_cents), 0), COALESCE(SUM(value_cents), 0)"
                          " FROM quick_sales WHERE sold_at > ?",
                          {since}, rows) &&
        !database().query("SELECT COUNT(*), COALESCE(SUM(paid_cents), 0), COALESCE(SUM(value_cents), 0)"
                          " FROM quick_sales WHERE sold_at > ?",
                          {since}, rows)) {
        return false;
    }
    if (!rows.empty() && rows.front().columns.size() >= 3) {
        countOut = cell_ll(rows.front().columns[0]);
        paidOut = cell_ll(rows.front().columns[1]);
        valueOut = cell_ll(rows.front().columns[2]);
    }
    return true;
}

// Float rank of each item in `itemIds`, by the same rule as
// InventoryRepository::float_ranks (a skin is definition + effective paint kit;
// StatTrak and Souvenir compete with plain copies; storage units, base weapons,
// vanilla knives and a stored float of 0 are left out; ties go to the older
// item).
bool AuctionRepository::float_ranks_for_items(const std::vector<unsigned long long>& itemIds,
                                              std::map<unsigned long long, AuctionFloatRank>& ranksOut)
{
    ranksOut.clear();
    if (itemIds.empty()) {
        return true;
    }
    // The inventory's float medal statement (InventoryRepository::float_ranks)
    // with the "whose items" part swapped for "these items". The inner query
    // only ranks copies of the skins on this page, not every skin on the
    // host, and the outer keeps only the items asked about. The rank is not
    // cut at 3: the auction window shows "No.7 of 40" as well.
    std::string marks;
    std::vector<DbValue> params;
    params.reserve(itemIds.size() * 2);
    for (std::size_t index = 0; index < itemIds.size(); ++index) {
        marks += index == 0 ? "?" : ",?";
    }
    for (unsigned long long id : itemIds) {
        params.emplace_back(id);
    }
    for (unsigned long long id : itemIds) {
        params.emplace_back(id);
    }
    std::vector<DbRow> rows;
    if (!database().query(
            "SELECT ranked.item_id, ranked.rk, ranked.total FROM ("
            "  SELECT i.item_id,"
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
            "      WHERE o.item_id IN (" + marks + "))"
            ") ranked"
            " WHERE ranked.item_id IN (" + marks + ")",
            params, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() < 3) continue;
        const unsigned long long itemId = cell_ull(row.columns[0]);
        AuctionFloatRank rank;
        rank.rank = cell_int(row.columns[1]);
        rank.total = cell_int(row.columns[2]);
        if (itemId != 0 && rank.rank >= 1) {
            ranksOut[itemId] = rank;
        }
    }
    return true;
}

}  // namespace cs
