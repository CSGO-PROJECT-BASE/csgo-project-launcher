#pragma once
// ---------------------------------------------------------------------------
// AuctionRepository (10 Oct 2026): the auction house's tables and the raw SQL
// a listing, a bid and a settlement need, over the community database.
//
// Built ON TeamRepository rather than beside it: identity (players.auth_token),
// admin flags, bans, shown names and the per-player notification rows are the
// same SQL the team service already has, and the connection, the config
// pattern and the transaction helpers come with them. Everything auction-
// specific is added here. The inventory's own tables (item_instances,
// inventories, player_loadouts, ownership_history, wallet_ledger) are written
// with the SAME statements inventory_repository_trading.cpp's accept_trade uses, in
// the auction's own transaction, so a settlement is all-or-nothing.
// ---------------------------------------------------------------------------

#include "csgo_project/quick_sell.hpp"
#include "csgo_project/team_repository.hpp"

#include <map>
#include <string>
#include <vector>

namespace cs {

/** The account that holds a listed item while its auction runs. Not a real player. */
inline constexpr unsigned long long kAuctionEscrowSteamId = 1;

struct AuctionRow {
    unsigned long long auctionId = 0;
    unsigned long long sellerSteamId = 0;
    unsigned long long itemId = 0;          // item_instances.item_id
    std::string itemLine;                   // the host's "ITEM\t..." encoding, taken at listing
    std::string itemName;
    int rarity = 0;
    int itemType = 0;                       // InventoryItemType as stored (search/filter)
    bool statTrak = false;
    long long startCents = 0;
    long long currentCents = 0;             // 0 = no bid yet
    unsigned long long highBidderSteamId = 0;
    int bidCount = 0;
    long long createdAt = 0;
    long long endsAt = 0;
    long long originalEndsAt = 0;
    int extensions = 0;
    std::string status;                     // open | settling | settled | returned | cancelled | failed
    long long settledAt = 0;
    long long saleCents = 0;
    long long taxCents = 0;
    long long poolCents = 0;
    long long adminCents = 0;
    long long sellerNetCents = 0;
    std::string cancelReason;
    std::string error;
    int settleAttempts = 0;
    // Buy Now (4 Nov 2026): what the seller will take to end it at once.
    // 0 = no Buy Now. Gone (for buyers) once the bidding reaches it.
    long long buyNowCents = 0;
    // Joined for the lists.
    std::string sellerName;
    std::string highBidderName;
};

struct AuctionBidRow {
    unsigned long long bidId = 0;
    unsigned long long auctionId = 0;
    unsigned long long bidderSteamId = 0;
    long long amountCents = 0;
    long long placedAt = 0;
    std::string status;                     // high | outbid | won | refunded
    std::string bidderName;
};

/** One quick sell (10 Oct 2026): a skin sold straight back for wallet money. */
struct QuickSaleRow {
    unsigned long long saleId = 0;
    unsigned long long steamId = 0;
    unsigned long long itemId = 0;          // item_instances.item_id (soft-deleted by the sale)
    std::string itemName;
    long long valueCents = 0;               // the price sheet value at the time
    int rateBp = 0;                         // what was paid, in basis points of the value
    long long paidCents = 0;
    long long weightMilli = 0;              // how much of a whole sale it counted as
    std::string batchRef;                   // shared by every item sold in one press
    long long soldAt = 0;
    std::string playerName;                 // joined for the admin list
};

/**
 * Float rank (12 Oct 2026): where a listed skin's float stands among every
 * live copy of that same skin on the host, lowest first -- the inventory's
 * float medals, for an item that is up for auction. 1, 2 and 3 are the
 * medals; anything past that is still shown in the auction window.
 */
struct AuctionFloatRank {
    int rank = 0;    // 1 = the lowest float of this skin on the host
    int total = 0;   // live copies of the skin, this one included
};

struct AuctionListFilter {
    std::string status;                     // '' = open
    std::string query;                      // name contains
    unsigned long long sellerSteamId = 0;   // 0 = anyone
    unsigned long long bidderSteamId = 0;   // 0 = anyone; else auctions this player has bid on
    unsigned long long winnerSteamId = 0;
    int rarity = -1;                        // -1 = any
    int itemType = -1;                      // -1 = any
    std::string sort;                       // ending | price | newest | priceDesc
    int page = 0;
    int pageSize = 24;
    bool includeSettledForParty = false;    // mine/history: settled, returned and cancelled too
};

class AuctionRepository : public TeamRepository {
public:
    /** Runs the auction tables' CREATE statements once (after ensure_connected). */
    bool ensure_auction_schema(std::string& errorOut);

    // --- config (auction_config, the team_config shape) --------------------
    bool load_auction_config(std::map<std::string, std::string>& valuesOut);
    bool set_auction_config(const std::string& key, const std::string& value, unsigned long long by);

    // --- reads ----------------------------------------------------------
    bool get_auction(unsigned long long auctionId, AuctionRow& rowOut, bool& foundOut, bool forUpdate = false);
    bool list_auctions(const AuctionListFilter& filter, std::vector<AuctionRow>& rowsOut, int& totalOut);
    bool list_bids(unsigned long long auctionId, std::vector<AuctionBidRow>& rowsOut);
    bool high_bid(unsigned long long auctionId, AuctionBidRow& rowOut, bool& foundOut);
    bool count_open_for_seller(unsigned long long steamId, int& countOut);
    /** Every open auction past its end, oldest first. */
    bool list_due(long long now, int limit, std::vector<AuctionRow>& rowsOut);
    bool get_wallet_balance(unsigned long long steamId, long long& centsOut);
    bool admin_steam_ids(std::vector<unsigned long long>& idsOut);
    /** Open auctions where `steamId` holds a bid that is not the high one. */
    bool outbid_auction_ids(unsigned long long steamId, std::vector<unsigned long long>& idsOut);
    /**
     * Float rank of each item in `itemIds`, by the same rule as
     * InventoryRepository::float_ranks (a skin is definition + effective
     * paint kit; StatTrak and Souvenir compete with plain copies; storage
     * units, base weapons, vanilla knives and a stored float of 0 are left
     * out; ties go to the older item). An item with no rank -- not a skin,
     * gone, or no float -- is simply missing from `ranksOut`.
     */
    bool float_ranks_for_items(const std::vector<unsigned long long>& itemIds,
                               std::map<unsigned long long, AuctionFloatRank>& ranksOut);

    // --- writes (each caller wraps them in begin/commit on database()) ----
    bool ensure_escrow_player(long long now);
    bool insert_auction(AuctionRow& rowInOut);
    bool insert_bid(AuctionBidRow& rowInOut);
    bool update_bid(const AuctionBidRow& row);
    bool update_auction_bidding(const AuctionRow& row);
    /** status `from` -> `to` on one row; false (and `claimedOut` false) when somebody else got there first. */
    bool claim_status(unsigned long long auctionId, const std::string& from, const std::string& to,
                      bool& claimedOut);
    bool update_auction_settled(const AuctionRow& row);
    bool update_auction_status(unsigned long long auctionId, const std::string& status,
                               const std::string& cancelReason, const std::string& error);
    bool bump_settle_attempts(unsigned long long auctionId, const std::string& error);
    /**
     * Moves an item between owners exactly as accept_trade does: owner,
     * acquisition time, fresh client uid, cleared gc key, inventory slot at
     * the end of the new owner's list, out of any storage unit, unequipped,
     * and an ownership_history line with `reason`.
     */
    bool move_item(unsigned long long itemId, unsigned long long fromOwner, unsigned long long toOwner,
                   const std::string& reason, long long tradeLockUntil, long long now);
    /** Debit with a balance check (FOR UPDATE). `refKey` is UNIQUE in wallet_ledger. */
    bool wallet_debit(unsigned long long steamId, long long cents, const std::string& reason,
                      const std::string& refKey, unsigned long long actor, const std::string& note,
                      long long now, long long& balanceAfterOut, std::string& errorOut);
    /** Credit; a repeat `refKey` is a no-op success (`alreadyOut`). */
    bool wallet_credit(unsigned long long steamId, long long cents, const std::string& reason,
                       const std::string& refKey, unsigned long long actor, const std::string& note,
                       long long now, bool& alreadyOut, std::string& errorOut);
    /** prize_pool_ledger: one row per `ref`; a repeat is a no-op. */
    bool prize_pool_add(long long deltaCents, const std::string& source, const std::string& ref,
                        unsigned long long actor, const std::string& note, long long now, bool& alreadyOut);
    /** What the pool holds, adding up every row. The only figure to pay from or check against. */
    bool prize_pool_balance(long long& centsOut);
    /** The three reads behind the figure shown on pages (prize_pool_display.hpp). */
    bool prize_pool_settled_entry(long long createdUpTo, unsigned long long& entryOut);
    bool prize_pool_sum_up_to(unsigned long long entry, long long& centsOut);
    bool prize_pool_sum_after(unsigned long long entry, long long& centsOut);

    // --- quick sell (10 Oct 2026) -----------------------------------------
    /**
     * How worn down the player's rate is at `now` (quick_sell_wear.hpp). The
     * database adds it up and answers with one row.
     */
    bool quick_sell_wear(unsigned long long steamId, const quick_sell::Rules& rules, long long now,
                         quick_sell::Wear& wearOut);
    /**
     * Takes one item out of play for a quick sell, inside the caller's
     * transaction: the same statements a delete uses (inventories,
     * stickers and loadouts rows gone, item_instances.deleted = 1, an
     * ownership_history line "quick_sell"). The owner and liveness
     * conditions make it refuse an item that moved or went in the meantime:
     * `goneOut` true and nothing changed.
     */
    bool remove_item_for_quick_sell(unsigned long long itemId, unsigned long long owner, long long now,
                                    bool& goneOut);
    bool insert_quick_sale(QuickSaleRow& rowInOut);
    /**
     * remove_item_for_quick_sell for a whole batch (22 Oct 2026): the same
     * statements, each run once per 200 items instead of once per item.
     * Inside the caller's transaction; the rows are locked first, and any
     * item that is no longer the owner's and live lands in `goneOut` with
     * nothing changed -- the caller rolls back.
     */
    bool remove_items_for_quick_sell(const std::vector<unsigned long long>& itemIds, unsigned long long owner,
                                     long long now, std::vector<unsigned long long>& goneOut);
    /** insert_quick_sale for a batch, as multi-row inserts (sale ids are not read back). */
    bool insert_quick_sales(const std::vector<QuickSaleRow>& rows);
    /** players.inventory_version + 1, so the player's launcher re-reads its inventory and wallet. */
    bool bump_inventory_version(unsigned long long steamId);
    /** The newest quick sells, everyone's (steamId 0) or one player's, with names. */
    bool list_quick_sales(unsigned long long steamId, int limit, std::vector<QuickSaleRow>& rowsOut);
    /** Count, money paid and items' value of every quick sell since `since`. */
    bool quick_sale_totals(long long since, long long& countOut, long long& paidOut, long long& valueOut);

private:
    bool auctionSchemaReady_ = false;
};

}  // namespace cs
