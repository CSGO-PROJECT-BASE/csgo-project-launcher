#pragma once
// ---------------------------------------------------------------------------
// AuctionService (10 Oct 2026): the host side of the auction house.
//
// Players list a skin with a starting price and a length, others bid with
// wallet money, the highest bid when time runs out wins, or Buy Now ends it. The
// shape is the team service's: one HTTP surface, POST /v1/auction/{action}
// with the same identity envelope ({token, steam, ptoken, p}), served by
// LocalCoordinator through the handler host_runtime.cpp installs, reached
// from the launcher through AuctionClient (direct call on the host machine,
// HTTP everywhere else).
//
// What the money does:
//   * a bid DEBITS the bidder's wallet at once (wallet_ledger reason
//     auction_bid); being outbid refunds it at once (auction_refund). The
//     winning bid is never refunded -- it is split when the auction settles.
//   * at settlement the sale is split: the tax (auction_tax_percent, 15) is
//     taken, of which auction_pool_percent (5) goes to the Major prize pool
//     (prize_pool_ledger) and the rest is divided evenly between the admins
//     (wallet reason auction_admin); the seller gets the remainder
//     (auction_sale). Every split is floored to whole cents; the per-admin
//     remainder joins the pool. Nothing is created or lost.
// What the item does: it leaves the seller for the escrow account
// (kAuctionEscrowSteamId) on listing, so nothing -- the game, trades,
// trade-ups, storage, Clear Inventory -- can touch it, and moves to the
// winner (or back to the seller) at settlement with the trade path's own
// statements.
//
// BUY NOW (4 Nov 2026, the owner's ask): a seller may also set a Buy Now
// price above the start. Until the bidding reaches it, anyone can press Buy
// Now and the auction ends there and then: the buyer pays the Buy Now price
// (the high bidder, if any, is refunded at once, exactly like being outbid)
// and the sale settles straight away through the normal settlement, tax and
// all. A bid at or over the Buy Now price is refused with "press Buy Now",
// so the two can never cross.
//
// The settlement runs on the service's 1 Hz tick and, like the season
// rollover, is also attempted on any request, so a host whose tick thread
// is stopped still settles. A claim on the row's status (open -> settling)
// is what makes two of those harmless.
// ---------------------------------------------------------------------------

#include "csgo_project/auction_repository.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/models.hpp"
#include "csgo_project/prize_pool_display.hpp"
#include "csgo_project/team_service.hpp"

#include <array>
#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace cs {

/**
 * What the auction house needs from the inventory side and cannot do with
 * SQL alone: judging and describing an item the way the inventory service
 * does. Implemented in host_runtime.cpp over InventoryManager; every call
 * takes the inventory's own lock and nothing of this service's.
 */
class AuctionInventory {
public:
    virtual ~AuctionInventory() = default;
    /**
     * The item as `owner` holds it now, if it may be listed: theirs, live,
     * not trade-locked, not in a storage unit, not in a pending trade, not
     * a key, not a storage unit. `errorOut` is the sentence for the seller.
     */
    virtual bool check_listable(unsigned long long owner, long long dbItemId, InventoryItem& itemOut,
                                std::string& errorOut) = 0;
    /**
     * check_listable for a whole selection (quick sell, 22 Oct 2026).
     * `itemsOut` and `errorsOut` line up with `dbItemIds`; an empty error is
     * an item that passed. The host's version reads them all in a few
     * statements; this default asks one at a time.
     */
    virtual void check_listable_many(unsigned long long owner, const std::vector<long long>& dbItemIds,
                                     std::vector<InventoryItem>& itemsOut, std::vector<std::string>& errorsOut)
    {
        itemsOut.assign(dbItemIds.size(), InventoryItem{});
        errorsOut.assign(dbItemIds.size(), std::string());
        for (std::size_t index = 0; index < dbItemIds.size(); ++index) {
            std::string error;
            if (!check_listable(owner, dbItemIds[index], itemsOut[index], error)) {
                errorsOut[index] = error.empty() ? std::string("This item cannot be quick sold.") : error;
            }
        }
    }
    /** The host's "ITEM\t..." line for `item`, as the inventory service sends it. */
    virtual std::string encode_item(const InventoryItem& item) = 0;
    /** "inv.update" for `steamId`: their launcher re-reads the inventory and wallet. */
    virtual void inventory_changed(unsigned long long steamId) = 0;
    /**
     * Quick sell (10 Oct 2026): what the host's price sheet says `item` is
     * worth, in US cents, the same figure the inventory grid shows for a
     * sheet-priced item (stickers, StatTrak and souvenir included). 0 when
     * the sheet has no price for it, which means it cannot be quick sold.
     */
    virtual long long quick_sell_value_cents(const InventoryItem& item) = 0;
    /** 29 Dec 2026: its real price is still being asked for, so nothing is paid on the guess (price_wait.hpp). */
    virtual bool quick_sell_being_priced(const InventoryItem& item)
    {
        (void)item;
        return false;
    }
    /**
     * Whether `item` is a skin a quick sell takes: a painted weapon, knife or
     * gloves -- the launcher's own reading of the type (database rows can
     * carry the old default "Skin" type for stickers, cases and the rest),
     * and not a vanilla knife or stock gun with no finish.
     */
    virtual bool quick_sell_is_skin(const InventoryItem& item) = 0;
    /**
     * Whether `item` is a sticker a quick sell takes (12 Oct 2026): a sticker
     * on its own in the inventory, not one stuck on a skin -- again the
     * launcher's own reading of the type. Whether stickers are taken at all
     * is the admin's quicksell_stickers_enabled switch.
     */
    virtual bool quick_sell_is_sticker(const InventoryItem& item) = 0;
    /**
     * Whether `item` is a case a quick sell takes (6 Dec 2026, the owner's
     * choice: cases can be quick sold everywhere): a case or capsule on its
     * own. Whether cases are taken at all is quicksell_cases_enabled.
     */
    virtual bool quick_sell_is_case(const InventoryItem& item)
    {
        (void)item;
        return false;
    }
    /**
     * The inventory limit (6 Dec 2026, item_limits.hpp): how many items the
     * player's main inventory holds, exactly. False when it cannot be counted.
     */
    virtual bool main_inventory_count(unsigned long long steamId, long long& countOut, std::string& errorOut)
    {
        (void)steamId;
        countOut = 0;
        errorOut = "This host cannot count inventories.";
        return false;
    }
    /**
     * For "quick sell the cheapest items down to the limit": every item in
     * the player's main inventory a quick sell could take (no stickers on
     * it, not trade locked, not in a storage unit), with its value and kind
     * ('s' skin, 't' sticker, 'c' case). Values of 0 are left out.
     */
    using QuickSellCandidateFn = std::function<void(long long dbItemId, long long valueCents, char kind)>;
    virtual bool for_each_quick_sell_candidate(unsigned long long steamId, const QuickSellCandidateFn& each,
                                               std::string& errorOut)
    {
        (void)steamId;
        (void)each;
        errorOut = "This host cannot list items to quick sell.";
        return false;
    }
};

class AuctionService {
public:
    using Logger = std::function<void(const std::string&)>;
    using Broadcaster = std::function<void(const std::string& eventName, const std::string& payloadJson)>;
    // 25 Oct 2026: what a seller's membership saves them. tier 0 none,
    // 1 Supporter, 2 Supporter+; auctionTaxPercent -1 = the house tax.
    struct MemberSaleTerms {
        int tier = 0;
        int auctionTaxPercent = -1;
        int quickSellBonusPercent = 0;
    };
    // Asked with the house tax so the answer can be capped by it. May block on
    // the website for a few seconds the first time a player is asked (the
    // host remembers answers for ten minutes). Optional: without one nobody
    // gets a member rate.
    using MemberSaleTermsLookup = std::function<MemberSaleTerms(unsigned long long steamId, int houseTaxPercent)>;

    AuctionService() = default;
    ~AuctionService();
    AuctionService(const AuctionService&) = delete;
    AuctionService& operator=(const AuctionService&) = delete;

    void configure(const std::filesystem::path& configDirectory);
    void set_logger(Logger logger);
    void set_broadcaster(Broadcaster broadcaster);
    /** 22 Dec 2026: this account's sign-in ended, so what is kept about it goes now. */
    void forget_caller(unsigned long long steamId)
    {
        std::lock_guard<std::mutex> cache(cacheMutex_);
        callerCache_.erase(steamId);
    }
    void set_inventory(std::shared_ptr<AuctionInventory> inventory);
    void set_member_sale_terms(MemberSaleTermsLookup lookup);

    void start();
    void stop();

    /** The whole HTTP surface. Never throws; a malformed body is a 400. */
    TeamHttpReply handle(const std::string& action, const std::string& body);

    bool running() const { return running_.load(); }

    /**
     * The Major prize pool (prize_pool_ledger), as the team service's reward
     * granter reads and debits it. Both take this service's lock for the
     * database work and nothing else.
     */
    bool pool_balance(long long& centsOut, std::string& errorOut);
    /** One row per `ref` (a repeat is `alreadyOut`); negative `deltaCents` pays out. */
    bool pool_add(long long deltaCents, const std::string& source, const std::string& ref, unsigned long long actor,
                  const std::string& note, bool& alreadyOut, std::string& errorOut);

    struct Config {
        std::map<std::string, std::string> values;
        bool b(const std::string& key) const;
        long long i(const std::string& key) const;
        std::string s(const std::string& key) const;
        std::vector<long long> durations() const;
    };

private:
    struct Caller {
        unsigned long long steamId = 0;
        TeamAdminFlags admin;
        bool banned = false;
        long long now = 0;
        Config config;
        json::Value params;
    };

    bool authorise(const json::Value& root, bool needAdmin, Caller& callerOut, TeamHttpReply& replyOut);
    bool load_config_locked(Config& configOut);

    /**
     * Read lanes (22 Oct 2026, evening). The auction house used to run every
     * request -- every player's page loads, badge counts and quick-sell
     * quotes -- one at a time behind mutex_ on one database connection, so
     * one slow request (a quick sell waiting on the inventory, a settlement,
     * a float-rank lookup) held up the whole house for everybody. Requests
     * that only read now take one of kReadLanes connections of their own and
     * never touch mutex_; everything that writes (list, bid, cancel, quick
     * sell, settle, admin changes) still goes through mutex_ and repository_
     * exactly as before.
     *
     * repo() is the repository the current thread should use: the lane's
     * while a read is being served (set by handle() for that request only),
     * repository_ otherwise.
     */
    struct ReadLane {
        std::mutex mutex;
        AuctionRepository repository;
    };
    static constexpr int kReadLanes = 4;
    static bool is_read_action(const std::string& action);
    AuctionRepository& repo();

    TeamHttpReply act_features(const Caller& caller);
    TeamHttpReply act_list(const Caller& caller);
    TeamHttpReply act_get(const Caller& caller);
    TeamHttpReply act_create(const Caller& caller);
    TeamHttpReply act_bid(const Caller& caller);
    TeamHttpReply act_buy_now(const Caller& caller);
    TeamHttpReply act_cancel(const Caller& caller);
    TeamHttpReply act_mine(const Caller& caller);
    // 22 Oct 2026: just the outbid ids, for the sidebar badge every launcher
    // keeps. act_mine builds both lists of a player's auctions with their
    // items for it; this is one query.
    TeamHttpReply act_outbid(const Caller& caller);
    TeamHttpReply act_admin_config(const Caller& caller);
    TeamHttpReply act_admin_config_set(const Caller& caller);
    TeamHttpReply act_admin_list(const Caller& caller);
    TeamHttpReply act_admin_cancel(const Caller& caller);
    TeamHttpReply act_admin_pool_adjust(const Caller& caller);

    // Quick sell (10 Oct 2026): a skin sold straight back for wallet money.
    // quicksell_quote prices a selection without changing anything;
    // quicksell_sell prices it again and, if the offer has not dropped
    // below what the player was shown, sells it in one transaction.
    struct QuickSellPlan;
    // The sale itself, for a plan whose entries are all sellable (shared by
    // quicksell_sell and quicksell_limit_sell).
    TeamHttpReply run_quick_sell_locked(const Caller& caller, const QuickSellPlan& plan);
    // The inventory limit (6 Dec 2026): "quick sell the cheapest items until
    // I am at 10,000". The quote picks the items and keeps the list; each
    // sell sells the next part of it, so the launcher can show progress.
    TeamHttpReply act_quicksell_limit_quote(const Caller& caller);
    TeamHttpReply act_quicksell_limit_sell(const Caller& caller);
    struct LimitSellList {
        std::vector<long long> ids;   // cheapest first
        std::size_t next = 0;
        long long builtAt = 0;
    };
    std::map<unsigned long long, LimitSellList> limitSellLists_;
    bool build_limit_sell_list_locked(const Caller& caller, long long need, LimitSellList& listOut,
                                      std::vector<long long>& valuesOut, std::string& errorOut);
    // "" when `steamId` has room for one more item; the refusal otherwise.
    std::string full_inventory_refusal(unsigned long long steamId);
    bool plan_quick_sell_locked(const Caller& caller, const json::Value& ids, QuickSellPlan& planOut,
                                std::string& errorOut, int& statusOut, bool ignoreMaxItems = false);
    TeamHttpReply act_quicksell_quote(const Caller& caller);
    TeamHttpReply act_quicksell_sell(const Caller& caller);
    TeamHttpReply act_admin_quicksell_list(const Caller& caller);

    /** The next bid the rules accept on `row`. */
    long long min_next_bid(const Config& config, const AuctionRow& row) const;
    json::Value auction_json(const AuctionRow& row, const Config& config, unsigned long long viewer) const;
    /**
     * Float ranks (12 Oct 2026): looks up, for every skin in `rows` that has
     * no fresh answer yet, where its float stands among every copy of that
     * skin on the host, and keeps the answers for kFloatRankTtlSeconds.
     * auction_json then adds floatRank / floatRankOf from what is kept. Call
     * before building a list; a row it never saw simply goes without.
     */
    void prime_float_ranks_locked(const std::vector<AuctionRow>& rows, long long now);
    // 22 Oct 2026: 60 -> 600. A listed skin's rank barely moves, and the
    // lookup ranks every copy of the skin on the host -- under the service
    // lock, for every page of listings, once a minute.
    static constexpr long long kFloatRankTtlSeconds = 600;
    json::Value bid_json(const AuctionBidRow& bid) const;
    /** The pool for a page (prize_pool_display.hpp); never for a payout. */
    json::Value pool_json_locked();

    // Settlement.
    void settle_due_locked(long long now);
    bool settle_one_locked(const AuctionRow& due, const Config& config, long long now);
    /** Returns the item to the seller and refunds the high bidder; open or failed rows only. */
    bool cancel_locked(const AuctionRow& row, unsigned long long actor, const std::string& reason,
                       bool refundBidder, long long now, std::string& errorOut);

    // Maintenance.
    void tick_loop();

    // Helpers.
    TeamHttpReply ok(json::Value result) const;
    TeamHttpReply fail(int status, const std::string& message) const;
    void broadcast_locked(const std::string& event, const json::Value& payload);
    void notify_locked(unsigned long long steamId, const std::string& kind, const std::string& title,
                       const std::string& detail, unsigned long long auctionId, long long now);
    void log(const std::string& line) const;

    mutable std::mutex mutex_;
    std::vector<std::pair<std::string, std::string>> pendingBroadcasts_;
    std::vector<unsigned long long> pendingInventoryPokes_;
    struct Flush {
        AuctionService& owner;
        explicit Flush(AuctionService& service);
        ~Flush();
        Flush(const Flush&) = delete;
        Flush& operator=(const Flush&) = delete;
    };
    AuctionRepository repository_;
    Logger logger_;
    Broadcaster broadcaster_;
    std::string apiToken_;
    mutable std::mutex providerMutex_;
    std::shared_ptr<AuctionInventory> inventory_;
    MemberSaleTermsLookup memberTerms_;  // guarded by providerMutex_
    MemberSaleTerms member_terms(unsigned long long steamId, int houseTaxPercent) const;
    std::atomic<bool> running_{false};
    std::thread tickThread_;
    std::condition_variable tickWake_;
    long long lastSettleAt_ = 0;
    // 22 Oct 2026 -- the per-request reads every caller paid under the lock,
    // kept briefly (guarded by cacheMutex_): the config table, and each player's
    // identity token, admin flags and ban state.
    static constexpr long long kConfigTtlSeconds = 5;
    static constexpr long long kCallerTtlSeconds = 15;
    Config cachedConfig_;
    long long cachedConfigAt_ = 0;
    struct CallerKept {
        std::string authToken;
        TeamAdminFlags admin;
        bool banned = false;
        long long at = 0;
    };
    std::map<unsigned long long, CallerKept> callerCache_;
    // The prize pool's "it moved" broadcast, at most every kPoolBroadcastSeconds:
    // every quick sell anywhere moved it, and every launcher answered each one
    // by re-reading the whole auction house.
    static constexpr long long kPoolBroadcastSeconds = 5;
    long long lastPoolBroadcastAt_ = 0;
    bool poolBroadcastOwed_ = false;
    struct FloatRankKept {
        AuctionFloatRank rank;  // rank 0 = looked up, no rank (not a skin, no float)
        long long at = 0;
    };
    // Guarded by cacheMutex_. Bounded crudely: emptied when it passes 5000 items.
    std::map<unsigned long long, FloatRankKept> floatRanks_;

    // 22 Oct 2026 (evening): the caches above (cachedConfig_, callerCache_,
    // floatRanks_) are shared by the write path (under mutex_) and the read
    // lanes (not under it), so they have their own lock. It is only ever held
    // for a copy in or out -- never across a database call or another lock.
    mutable std::mutex cacheMutex_;
    // Bumped by an admin's config change, so a lane that read the old config
    // just before it cannot store it over the reset.
    long long configGeneration_ = 0;
    PrizePoolDisplay poolDisplay_;  // has its own lock; shared by the write path and the read lanes
    std::array<ReadLane, kReadLanes> readLanes_;
    std::atomic<unsigned> nextReadLane_{0};
};

}  // namespace cs
