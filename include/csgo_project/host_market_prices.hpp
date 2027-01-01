#pragma once
// ---------------------------------------------------------------------------
// The host's one shared price list (20 Dec 2026; once a month since 29 Dec 2026).
//
// The price of an item is, in this order:
//  1. our own price for its pattern, if it has one;
//  2. CSFloat's, read once a month with the rest of its skin
//     (csfloat_month_prices.hpp), unless it is crazy (crazy_price_check.hpp);
//  3. our own list's (price_sheet.tsv).
// So an item on our list always has a settled price, and nothing waits for one.
//
// Not configured (no key, switched off, or not the host): value_cents is the
// list's price. The switch is month_price_switch.hpp, and it works at once.
// ---------------------------------------------------------------------------
#include "csgo_project/csfloat_month_prices.hpp"
#include "csgo_project/inventory_price_cache.hpp"
#include "csgo_project/inventory_pricing.hpp"
#include "csgo_project/models.hpp"

#include <chrono>
#include <filesystem>
#include <unordered_map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace cs {

class HostMarketPrices {
public:
    static HostMarketPrices& instance();

    /**
     * Called once by the host when its database is up. Loads its own copy of
     * the tables from assetDir and the saved list from diskFile. An empty key
     * leaves it off (the sheet answers, as before). askInBackground is off in
     * tests, which turn the clock themselves (step).
     */
    void configure(const std::filesystem::path& assetDir, const std::filesystem::path& diskFile,
                   const std::string& apiKey, bool thinMarketRule = true, bool askInBackground = true);
    bool configured() const;

    /**
     * What the host shows or pays for one item, in cents, stickers and
     * souvenir as display_value_cents adds them. `fallback` (the caller's own
     * tables) answers when the list is not configured.
     */
    long long value_cents(const InventoryPricing& fallback, const InventoryItem& item);

    /**
     * The "prices" call: 'm' and CSFloat's price, 'n' when our list is the
     * price (also for a key that is no item of ours), 'w' when nobody has a
     * price yet. `requester` (a player's Steam id, 0 for the host itself) is
     * held to kCallsPerMinute calls and kNewKeysPerHour items that join the
     * monthly round or are asked for sooner.
     */
    std::vector<InventoryPriceCache::KeyAnswer> answer(const std::vector<std::string>& keys,
                                                       unsigned long long requester = 0);
    static constexpr int kCallsPerMinute = 30;
    static constexpr std::size_t kNewKeysPerHour = 300;

    /**
     * What the shop and the sticker studio sell one plain item for, by name
     * (CsfloatMonthPrices::house_cents). pendingOut is true for a sticker that
     * CSFloat was never asked about: it is asked now, and not sold until the
     * answer is there. 0 when not configured.
     */
    long long name_value_cents(const std::string& name, bool& pendingOut);

    /** True while nobody has a price for this item yet; it is being asked for. Never without a key. */
    bool being_priced(const InventoryItem& item);
    /** The host's own sheet price for a name; 0 when not configured or not on the sheet. */
    long long sheet_cents(const std::string& name) const;

    /** The price with its state, for tests. */
    InventoryPriceCache::Price lookup(const InventoryItem& item);
    /** The monthly list itself, for tests; null when not configured. */
    CsfloatMonthPrices* month() { return month_.get(); }

    /** Stops asking and saves (host shutdown, tests). */
    void stop();

private:
    HostMarketPrices() = default;
    mutable std::mutex mutex_;
    std::unique_ptr<InventoryPricing> pricing_;
    std::unique_ptr<CsfloatMonthPrices> month_;
    bool live_locked() const;
    InventoryPriceCache::Price price_locked(const InventoryItem& item);
    struct Allowance {
        std::chrono::steady_clock::time_point minuteStart{};
        int calls = 0;
        std::chrono::steady_clock::time_point hourStart{};
        std::size_t newKeys = 0;
    };
    std::unordered_map<unsigned long long, Allowance> allowances_;
};

}  // namespace cs
