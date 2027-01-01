// Keeps found prices and fetches missing ones in the background. What other
// files may use from here is listed in inventory_price_cache.hpp.

#include "csgo_project/inventory_price_cache.hpp"

#include "csgo_project/studio_sticker_prices.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <fstream>
#include <utility>

namespace cs {

namespace {
// A price older than this is not trusted to be anything (an old disk file).
constexpr long long kDiskCacheMaxAgeSeconds = 30LL * 24 * 60 * 60;
// A launcher asks the host again after this: the host's own list moves.
constexpr long long kHostStaleAfterSeconds = 60LL * 60;
// How many keys one "prices" call carries.
constexpr std::size_t kHostBatch = 200;
// Stale prices queued per look, so a big list is refreshed bit by bit.
constexpr std::size_t kStalePerScan = 500;
// Never more waiting than this; what is asked meanwhile shows the sheet.
constexpr std::size_t kMaxQueue = 20000;
}  // namespace

InventoryPriceCache::InventoryPriceCache(InventoryPricing& pricing)
    : pricing_(pricing)
{
}

InventoryPriceCache::~InventoryPriceCache()
{
    stop();
}

void InventoryPriceCache::set_listener(std::function<void()> onResolved)
{
    std::lock_guard<std::mutex> lock(mutex_);
    onResolved_ = std::move(onResolved);
}

void InventoryPriceCache::set_host_source(HostSource source)
{
    std::lock_guard<std::mutex> lock(mutex_);
    hostSource_ = std::move(source);
}

// Somewhere to ask: the host. Without it the sheet is the price.
bool InventoryPriceCache::has_source() const
{
    return static_cast<bool>(hostSource_);
}

namespace {
InventoryItem loose_sticker(const std::string& name)
{
    InventoryItem sticker;
    sticker.itemName = name;
    sticker.itemType = InventoryItemType::Sticker;
    return sticker;
}
}  // namespace

// 29 Dec 2026: an applied sticker is priced by the same list the studio and a
// loose sticker are, never by the sheet while the market has a price for it.
InventoryPriceCache::Price InventoryPriceCache::price_locked(const InventoryItem& item, long long baseCents,
                                                             BasePrice from, bool pending, bool standIn) const
{
    if (baseCents <= 0) {
        return {0, true, pending, standIn};
    }
    const bool source = has_source();
    const long long cents = pricing_.display_value_cents(item, baseCents, from, [&](const std::string& name) {
        const std::string key = pricing_.price_key(loose_sticker(name));
        const auto found = cents_.find(key);
        if (found == cents_.end() && source && failed_.count(key) == 0) {
            standIn = true;  // the sheet's meanwhile: to show, not to judge by
        }
        return StudioStickerPrices::instance().worth(
            name, found != cents_.end() ? found->second : pricing_.sheet_cents_for_key(name));
    });
    return {cents, true, pending, standIn};
}

InventoryPriceCache::Price InventoryPriceCache::lookup(const InventoryItem& item) const
{
    // 20 Dec 2026 (the owner: "everything" from CSFloat first, the sheet for what
    // it cannot find). A pattern price of our own (pattern_prices.tsv or a
    // pattern tier) still comes first: a CSFloat listing of the same finish
    // does not know the pattern.
    const long long local = pricing_.local_cents(item);
    if (!pricing_.live_price_first(item)) {
        std::lock_guard<std::mutex> lock(mutex_);
        return price_locked(item, local, BasePrice::Sheet, false, false);
    }

    const std::string key = pricing_.price_key(item);
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = cents_.find(key);
    if (found != cents_.end()) {
        return price_locked(item, found->second, BasePrice::Market, false, false);
    }
    const bool sheetIsThePrice = failed_.count(key) != 0 || !has_source();
    if (sheetIsThePrice) {
        // The market has no price for it (or there is nowhere to ask): the
        // sheet's price is the price, not a stand-in.
        return price_locked(item, local, BasePrice::Sheet, false, false);
    }
    const bool pending = queued_.count(key) != 0;
    if (local > 0) {
        // Not known yet: the sheet's price meanwhile, never 0, marked so that
        // nothing is judged on it.
        return price_locked(item, local, BasePrice::Sheet, pending, true);
    }
    return {0, false, pending, false};
}

// Queues one item's own price unless it is known, settled or waiting. False when
// the queue is full.
bool InventoryPriceCache::request_one_locked(const InventoryItem& item, bool& anyQueued)
{
    const std::string key = pricing_.price_key(item);
    if (cents_.count(key) != 0 || failed_.count(key) != 0 || queued_.count(key) != 0) {
        return true;
    }
    if (queue_.size() >= kMaxQueue) {
        return false;
    }
    queued_.insert(key);
    queue_.push_back(key);
    anyQueued = true;
    return true;
}

// Ensures every item has a price or a queued lookup. Cheap to call repeatedly:
// items already known or already queued are skipped.
void InventoryPriceCache::request(const std::vector<InventoryItem>& items)
{
    bool anyQueued = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!has_source()) {
            return;
        }
        bool room = true;
        for (const InventoryItem& item : items) {
            // An item with a pattern price of its own is not asked for.
            room = !pricing_.live_price_first(item) || request_one_locked(item, anyQueued);
            for (const std::string& name : pricing_.counted_stickers(item)) {
                room = room && request_one_locked(loose_sticker(name), anyQueued);
            }
            if (!room) {
                break;
            }
        }
    }
    if (anyQueued) {
        start_worker();
        wake_.notify_one();
    }
}

std::size_t InventoryPriceCache::waiting() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return queue_.size();
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
InventoryPriceCache::Summary InventoryPriceCache::summarise(
    const std::vector<InventoryItem>& items) const
{
    Summary summary;
    for (const InventoryItem& item : items) {
        const Price price = lookup(item);
        if (price.known) {
            summary.totalCents += price.cents;
            if (price.cents > 0) {
                ++summary.priced;
            }
        } else {
            ++summary.pending;
        }
    }
    return summary;
}

// Prices older than kHostStaleAfterSeconds are asked again (20 Dec 2026), a few
// hundred at a time, oldest first. The old price stays until the answer is there.
void InventoryPriceCache::queue_stale_locked()
{
    const auto now = std::chrono::steady_clock::now();
    if (now - lastStaleScan_ < std::chrono::seconds(60) || !has_source()) {
        return;
    }
    lastStaleScan_ = now;
    const long long unixNow = static_cast<long long>(std::time(nullptr));
    std::vector<std::pair<long long, std::string>> stale;
    for (const auto& entry : learntAt_) {
        if (unixNow - entry.second > kHostStaleAfterSeconds && queued_.count(entry.first) == 0) {
            stale.emplace_back(entry.second, entry.first);
        }
    }
    std::sort(stale.begin(), stale.end());
    if (stale.size() > kStalePerScan) {
        stale.resize(kStalePerScan);
    }
    for (const auto& entry : stale) {
        if (queue_.size() >= kMaxQueue) {
            break;
        }
        queued_.insert(entry.second);
        queue_.push_back(entry.second);
    }
}

// Starts the thread and waits until it has a message queue, so the first wake-up
// can never be lost. False only if Windows would not start it.
void InventoryPriceCache::start_worker()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (worker_.joinable()) {
        return;
    }
    worker_ = std::thread([this]() {
        // Sleeps in small steps so stop() is never kept waiting.
        const std::function<void(std::chrono::milliseconds)> pause_for = [this](std::chrono::milliseconds total) {
            const auto until = std::chrono::steady_clock::now() + total;
            while (!stop_.load() && std::chrono::steady_clock::now() < until) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        };

        while (!stop_.load()) {
            {
                std::unique_lock<std::mutex> lock(mutex_);
                // Three reasons to wait, checked in order. A game is running
                // (set_paused); the host was out of reach and the back-off has
                // not run out; or there is nothing to ask.
                bool ready = false;
                while (!stop_.load() && !ready) {
                    if (queue_.empty()) {
                        queue_stale_locked();
                    }
                    if (paused_.load()) {
                        wake_.wait_for(lock, std::chrono::seconds(1));
                    } else if (std::chrono::steady_clock::now() < backoffUntil_) {
                        wake_.wait_until(lock, backoffUntil_);
                    } else if (queue_.empty()) {
                        wake_.wait_for(lock, std::chrono::seconds(5));
                    } else {
                        ready = true;
                    }
                }
                if (stop_.load()) {
                    break;
                }
            }
            run_host_batch(pause_for);
        }
    });
}

// A launcher (20 Dec 2026): up to kHostBatch keys in one call to the host.
void InventoryPriceCache::run_host_batch(const std::function<void(std::chrono::milliseconds)>& pause_for)
{
    std::vector<std::string> keys;
    HostSource source;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        while (!queue_.empty() && keys.size() < kHostBatch) {
            keys.push_back(queue_.front());
            queue_.pop_front();
        }
        source = hostSource_;
    }
    if (keys.empty() || !source) {
        return;
    }
    std::vector<KeyAnswer> answers;
    const int result = source(keys, answers);

    std::function<void()> notify;
    bool anyWaiting = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (result == 0) {
            // The host could not be reached: the same keys, again later; the
            // sheet's price shows meanwhile, as a stand-in.
            for (auto it = keys.rbegin(); it != keys.rend(); ++it) {
                queue_.push_front(*it);
            }
            backoffSeconds_ = backoffSeconds_ == 0 ? 30 : std::min(600, backoffSeconds_ * 2);
            backoffUntil_ = std::chrono::steady_clock::now() + std::chrono::seconds(backoffSeconds_);
            return;
        }
        backoffSeconds_ = 0;
        bool changed = false;
        const long long unixNow = static_cast<long long>(std::time(nullptr));
        if (result < 0) {
            // A host from before this: its sheet is the price, as it always was.
            for (const std::string& key : keys) {
                queued_.erase(key);
                if (cents_.count(key) == 0) {
                    failed_.insert(key);
                }
            }
            changed = true;
        } else {
            std::unordered_set<std::string> answered;
            for (const KeyAnswer& answer : answers) {
                if (queued_.count(answer.key) == 0) {
                    continue;  // not asked for
                }
                answered.insert(answer.key);
                if (answer.state == 'm' && answer.cents > 0) {
                    queued_.erase(answer.key);
                    failed_.erase(answer.key);
                    cents_[answer.key] = answer.cents;
                    learntAt_[answer.key] = unixNow;
                    ++unsavedPrices_;
                    changed = true;
                } else if (answer.state == 'n') {
                    // 29 Dec 2026: our list is the price now, also when CSFloat's was
                    // until today. A launcher shows what the host pays, so the old one
                    // goes, and the host is asked again in an hour like for any other.
                    queued_.erase(answer.key);
                    unsavedPrices_ += static_cast<int>(cents_.erase(answer.key));
                    failed_.insert(answer.key);
                    learntAt_[answer.key] = unixNow;
                    changed = true;
                } else {
                    // The host has not asked CSFloat yet: asked again shortly.
                    queue_.push_back(answer.key);
                    anyWaiting = true;
                }
            }
            for (const std::string& key : keys) {
                if (answered.count(key) == 0 && queued_.count(key) != 0) {
                    queue_.push_back(key);
                    anyWaiting = true;
                }
            }
        }
        if (changed) {
            notify = onResolved_;
        }
        const auto now = std::chrono::steady_clock::now();
        if (unsavedPrices_ >= 25 || (unsavedPrices_ > 0 && now - lastSave_ >= std::chrono::seconds(30))) {
            save_disk_cache_locked();
        }
    }
    if (notify) {
        notify();
    }
    // No point asking again for the same keys before CSFloat can have answered.
    pause_for(anyWaiting ? std::chrono::milliseconds(15000) : std::chrono::milliseconds(200));
}

void InventoryPriceCache::stop()
{
    stop_.store(true);
    wake_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (unsavedPrices_ > 0) {
        save_disk_cache_locked();
    }
}

void InventoryPriceCache::set_paused(bool paused)
{
    paused_.store(paused);
    wake_.notify_all();
}

// 20 Dec 2026: every price is kept (up to a month), however old, so a restart
// never asks again and a price is never lost; the worker asks again for the
// ones past kHostStaleAfterSeconds, a few at a time.
void InventoryPriceCache::use_disk_cache(const std::filesystem::path& file)
{
    bool anyStale = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        diskFile_ = file;
        lastSave_ = std::chrono::steady_clock::now();
        std::ifstream in(file, std::ios::binary);
        if (!in) {
            return;
        }
        const long long now = static_cast<long long>(std::time(nullptr));
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            const std::size_t first = line.find('\t');
            const std::size_t second = first == std::string::npos ? std::string::npos : line.find('\t', first + 1);
            if (first == 0 || second == std::string::npos) {
                continue;
            }
            const std::string key = line.substr(0, first);
            const long long cents = std::strtoll(line.c_str() + first + 1, nullptr, 10);
            const long long learnt = std::strtoll(line.c_str() + second + 1, nullptr, 10);
            if (cents <= 0 || learnt <= 0 || now - learnt > kDiskCacheMaxAgeSeconds || learnt > now + 300) {
                continue;
            }
            if (cents_.count(key) == 0) {
                cents_[key] = cents;
                learntAt_[key] = learnt;
                anyStale = anyStale || now - learnt > kHostStaleAfterSeconds;
            }
        }
    }
    if (anyStale && has_source()) {
        start_worker();
        wake_.notify_one();
    }
}

// Saves the prices found to disk.
void InventoryPriceCache::save_disk_cache_locked()
{
    lastSave_ = std::chrono::steady_clock::now();
    unsavedPrices_ = 0;
    if (diskFile_.empty()) {
        return;
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    std::filesystem::path partial = diskFile_;
    partial += L".part";
    {
        std::ofstream out(partial, std::ios::binary | std::ios::trunc);
        if (!out) {
            return;
        }
        for (const auto& entry : cents_) {
            const auto learnt = learntAt_.find(entry.first);
            if (learnt == learntAt_.end() || now - learnt->second > kDiskCacheMaxAgeSeconds ||
                entry.first.find_first_of("\t\r\n") != std::string::npos) {
                continue;
            }
            out << entry.first << '\t' << entry.second << '\t' << learnt->second << '\n';
        }
        if (!out) {
            return;
        }
    }
    std::error_code ec;
    std::filesystem::rename(partial, diskFile_, ec);
    if (ec) {
        std::filesystem::remove(partial, ec);
    }
}

}  // namespace cs
