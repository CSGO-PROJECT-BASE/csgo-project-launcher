#pragma once
// ---------------------------------------------------------------------------
// The shop's weekly prices (20 Dec 2026).
//
// the owner: shop and flash sale prices come from CSFloat too, "but only update
// prices say once per week when the host is quiet". So the host keeps ONE
// table of shop prices (every case, capsule and souvenir package the shop
// sells): each item's market value (CSFloat through the host's price list,
// else the sheet) taken once a week, in the clear-outs' quiet hours
// (quiet_from_hour to quiet_to_hour in csgo_project_upkeep.cfg, midnight
// to 9am UK by default), and held fixed until the next week. Until the first
// table is taken, and for an item the table does not have, the shop sells at
// the sheet, exactly as before.
//
// A flash round's price is worked out once, the first time anyone asks, and
// then never changes for that round, even if a new week starts mid-round.
//
// Quick sell pays from a daily market price. So nothing can be bought and
// quick sold for a profit, an item the shop sells is never valued for quick
// sell (or the item limit) above the lowest price the shop sells it for right
// now: cap_house_value. A quick sell pays at most 100 percent of that value.
//
// Saved to host_shop_prices.tsv next to the host, so a restart changes
// nothing. Not configured (not the host, or no CSFloat key): nothing here is
// used and the shop sells at the sheet.
// ---------------------------------------------------------------------------
#include "csgo_project/inventory_repository.hpp"

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cs {

class HostShopPrices {
public:
    // An item's market value now, in cents (0: unknown); pendingOut is true
    // while CSFloat has not answered yet and the value is the sheet's stand-in.
    using MarketValue = std::function<long long(const std::string& name, bool& pendingOut)>;
    // The sheet's price for an item, in cents (0: not on the sheet).
    using SheetValue = std::function<long long(const std::string& name)>;
    // 0: not the quiet hours. 1: the quiet hours. 2: the last hour of them.
    using QuietNow = std::function<int(long long utcNow)>;

    static HostShopPrices& instance();

    /**
     * Called once by the host when its price list is up. `names` is every
     * item the shop sells. Loads the saved table and starts the weekly clock
     * (checked once a minute). checkEvery is shorter in tests.
     */
    void configure(const std::filesystem::path& diskFile, std::vector<std::string> names, MarketValue market,
                   SheetValue sheet, QuietNow quiet, std::chrono::milliseconds checkEvery = std::chrono::seconds(60));
    bool configured() const;

    /** This week's shop price, in cents; 0 when the week has no price for it (the sheet is the price). */
    long long week_cents(const std::string& name) const;
    /** The shop's price: this week's, else the sheet's. 0 when neither knows it. */
    long long shop_cents(const std::string& name) const;
    /** A flash round's price, fixed the first time it is asked. 0 when nothing can price it. */
    long long flash_cents(const FlashRoundRow& round);

    /**
     * 20 Dec 2026 (the owner, "24 - b"; review fixes): the sticker studio's
     * weekly price, for a sticker being BOUGHT. Only bought stickers join the
     * week, so CSFloat is never asked about the whole sticker catalog. A
     * sticker new to the week joins at its CSFloat price. While CSFloat has
     * not answered yet it returns kBeingPriced (the buy is refused, "try
     * again shortly") after asking; a waiting price never goes into the week.
     * A sticker CSFloat has no price for joins at the sheet's, else the flat
     * $5. One nobody has bought for kStickerUnusedSeconds leaves the week.
     */
    long long sticker_buy_cents(const std::string& name, long long utcNow);
    static constexpr long long kBeingPriced = -1;
    /** Quick sell / item limit for a loose sticker: never above what the studio sells it for now. Adds nothing. */
    long long cap_sticker_value(const std::string& name, long long value) const;
    /** Saves the table if a buy changed it (once per purchase, and once a minute). */
    void save_if_changed();
    static constexpr std::size_t kMaxStickers = 12000;               // more than there are stickers
    static constexpr long long kStickerUnusedSeconds = 28LL * 24 * 3600;  // four weeks

    /**
     * the owner, "25 ye": a shop or studio buy must carry the price shown
     * ("expect=" lines, `needed` of them). The refusal for one that does not
     * (a launcher from before this change), or empty when it is fine.
     */
    static std::string missing_price_refusal(const std::vector<std::string>& expects, std::size_t needed);
    static constexpr const char* kUpdateToBuy = "Update CS:GO Project to buy from the shop.";

    /** Whether the shop sells this item. */
    bool sells(const std::string& name) const;
    /**
     * The value quick sell and the item limit may use for an item: `value`,
     * but never more than the lowest price the shop sells it for right now
     * (its weekly price, or a running flash round's). Items the shop does not
     * sell are returned as they are.
     */
    long long cap_house_value(const std::string& name, long long value, long long utcNow) const;

    /** When this week's table was taken (0: none yet), and the table itself. */
    long long week_taken_at() const;
    std::vector<std::pair<std::string, long long>> week_table() const;

    /** Whether a new week is due: in the quiet hours, and none taken in the last 6.5 days. */
    static bool week_due(long long utcNow, long long takenAt, int quiet);
    static constexpr long long kWeekSeconds = 7LL * 24 * 3600;
    static constexpr long long kEarlySeconds = 12LL * 3600;

    /** One check of the weekly clock, as the background thread does it (tests call it directly). */
    bool tick(long long utcNow);

    /** Stops the clock and saves (host shutdown, tests). */
    void stop();

    /** Forgets everything (tests only). */
    void reset_for_tests();

private:
    HostShopPrices() = default;
    struct Flash {
        std::string name;
        long long cents = 0;
        long long startsAt = 0;
        long long endsAt = 0;
    };
    bool live_locked() const;
    void load_locked();
    void save_locked() const;
    void run();

    mutable std::mutex mutex_;
    bool configured_ = false;
    std::filesystem::path diskFile_;
    std::vector<std::string> names_;
    std::unordered_set<std::string> nameSet_;
    MarketValue market_;
    SheetValue sheet_;
    QuietNow quiet_;
    long long takenAt_ = 0;
    std::unordered_map<std::string, long long> week_;
    std::unordered_map<unsigned long long, Flash> flash_;
    long long lastWarmAt_ = 0;
    std::size_t stickerCount_ = 0;
    std::unordered_map<std::string, long long> stickerBoughtAt_;  // last time each sticker was bought
    bool dirty_ = false;
    long long sticker_buy_cents_locked(const std::string& name, long long utcNow);

    std::chrono::milliseconds checkEvery_{60000};
    std::condition_variable wake_;
    bool stopping_ = false;
    std::thread worker_;
};

}  // namespace cs
