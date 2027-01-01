#pragma once

// ---------------------------------------------------------------------------
// A launcher's prices, and the worker that gets them from the host.
//
// Only the host asks CSFloat (HostMarketPrices, csfloat_month_prices.hpp). A
// launcher sends the host the keys of what it shows (set_host_source) and gets
// back CSFloat's price, "our list is the price" or "not known yet". This keeps
// the answers, asks again every hour, and saves them between launches. It never
// calls CSFloat: until 29 Dec 2026 it could, and the website's own copy on the
// host would have done so beside the host's list.
//
// Without a host source (playing offline, the website's copy), the sheet is the
// price.
// ---------------------------------------------------------------------------

#include "csgo_project/inventory_pricing.hpp"
#include "csgo_project/models.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace cs {

class InventoryPriceCache {
public:
    /** `onResolved` fires from the worker thread when a price lands. */
    explicit InventoryPriceCache(InventoryPricing& pricing);
    ~InventoryPriceCache();

    InventoryPriceCache(const InventoryPriceCache&) = delete;
    InventoryPriceCache& operator=(const InventoryPriceCache&) = delete;

    void set_listener(std::function<void()> onResolved);

    /**
     * The price to show, in USD cents, and whether it is settled.
     *
     * `pending` is the state that matters: a price still being looked up is not
     * "no price", and showing 0 for it would tell a player their knife is
     * worthless. Three states, and the caller must be able to tell them apart.
     */
    struct Price {
        long long cents = 0;
        bool known = false;    // a lookup finished
        bool pending = false;  // a lookup is in flight or queued
        // 20 Dec 2026: `cents` is the sheet's, shown while the market price is
        // not known yet (not asked, queued, or the source unreachable). Fine to
        // show, never to judge by: the clear filter treats it as pending.
        bool standIn = false;
    };

    /** One price as the host's "prices" call answers it. */
    struct KeyAnswer {
        std::string key;     // InventoryPricing::price_key
        long long cents = 0; // the market price, when state is 'm'
        char state = 'w';    // 'm' market price, 'n' the market has none (the sheet stands), 'w' not known yet
    };
    /**
     * Asks the host for these keys' prices. Returns 1 when it answered,
     * 0 when it could not be reached (asked again later), -1 when the host is
     * too old to know the call (its sheet is then the price, as before).
     */
    using HostSource = std::function<int(const std::vector<std::string>& keys, std::vector<KeyAnswer>& out)>;

    /** A launcher's source: its prices come from the host, never from CSFloat. */
    void set_host_source(HostSource source);

    /** How many lookups are waiting (tests). */
    std::size_t waiting() const;

    Price lookup(const InventoryItem& item) const;

    /**
     * Ensures every item has a price or a queued lookup. Cheap to call
     * repeatedly: items already known or already queued are skipped.
     */
    void request(const std::vector<InventoryItem>& items);

    /** Total of every settled price, and how many are still outstanding. */
    struct Summary {
        long long totalCents = 0;
        int pending = 0;
        int priced = 0;
    };
    Summary summarise(const std::vector<InventoryItem>& items) const;

    void stop();

    /**
     * Held while a game runs (22 Oct 2026): nothing is fetched until it is
     * released. A lookup in flight finishes; the queue simply waits.
     */
    void set_paused(bool paused);

    /**
     * Prices kept between launches (22 Oct 2026), in a small text file next
     * to the launcher. Loading forgets anything older than a month; saving
     * happens a few seconds after prices land, and on stop().
     */
    void use_disk_cache(const std::filesystem::path& file);

private:
    void start_worker();
    void save_disk_cache_locked();
    bool has_source() const;
    void queue_stale_locked();
    /** Queues one item's own price unless it is known, settled or waiting. False when the queue is full. */
    bool request_one_locked(const InventoryItem& item, bool& anyQueued);
    /** The item's value from its base price: a souvenir's tournament and the applied stickers on top. */
    Price price_locked(const InventoryItem& item, long long baseCents, BasePrice from, bool pending, bool standIn) const;
    void run_host_batch(const std::function<void(std::chrono::milliseconds)>& pause_for);

    InventoryPricing& pricing_;
    std::function<void()> onResolved_;

    mutable std::mutex mutex_;
    std::unordered_map<std::string, long long> cents_;
    std::unordered_set<std::string> queued_;
    std::unordered_set<std::string> failed_;
    std::deque<std::string> queue_;

    std::condition_variable wake_;
    std::thread worker_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> paused_{false};

    // The host could not be reached: everything waits until this, and the wait
    // doubles each time in a row (30 s up to 10 min).
    std::chrono::steady_clock::time_point backoffUntil_{};
    int backoffSeconds_ = 0;

    // When each price was learnt (unix seconds), for the disk cache's age.
    std::unordered_map<std::string, long long> learntAt_;
    std::filesystem::path diskFile_;
    HostSource hostSource_;
    std::chrono::steady_clock::time_point lastStaleScan_{};
    int unsavedPrices_ = 0;
    std::chrono::steady_clock::time_point lastSave_{};
};

}  // namespace cs
