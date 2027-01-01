// The shop's prices, refreshed once a week when the host is quiet. What other
// files may use from here is listed in host_shop_prices.hpp.

#include "csgo_project/host_shop_prices.hpp"

#include "csgo_project/inventory_pricing.hpp"
#include "csgo_project/studio_sticker_prices.hpp"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <sstream>
#include <system_error>

namespace cs {

namespace {
constexpr long long kWarmEverySeconds = 12LL * 3600;     // ask the market about every shop item twice a day
constexpr long long kFlashKeepSeconds = 30LL * 24 * 3600; // a finished round's price is kept this long
}  // namespace

HostShopPrices& HostShopPrices::instance()
{
    static HostShopPrices prices;
    return prices;
}

// Sets up the weekly prices.
void HostShopPrices::configure(const std::filesystem::path& diskFile, std::vector<std::string> names,
                               MarketValue market, SheetValue sheet, QuietNow quiet,
                               std::chrono::milliseconds checkEvery)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (configured_ || !market || !sheet || !quiet) {
        return;  // once
    }
    diskFile_ = diskFile;
    names_ = std::move(names);
    nameSet_ = std::unordered_set<std::string>(names_.begin(), names_.end());
    market_ = std::move(market);
    sheet_ = std::move(sheet);
    quiet_ = std::move(quiet);
    checkEvery_ = checkEvery;
    load_locked();
    stickerCount_ = 0;
    for (const auto& [name, cents] : week_) {
        (void)cents;
        if (name.rfind("Sticker | ", 0) == 0) {
            ++stickerCount_;
            stickerBoughtAt_.emplace(name, takenAt_);  // a file without buy times: counted from the week
        }
    }
    StudioStickerPrices::instance().take_week(week_);
    configured_ = true;
    stopping_ = false;
    worker_ = std::thread([this]() { run(); });
}

// Switched off (month_price_switch.hpp) is the same as never configured: the shop
// and the studio sell at the sheet at once, and the week is kept for later.
bool HostShopPrices::live_locked() const
{
    return configured_ && MonthPriceSwitch::on();
}

bool HostShopPrices::configured() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return live_locked();
}

long long HostShopPrices::week_cents(const std::string& name) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = week_.find(name);
    return found != week_.end() && live_locked() ? found->second : 0;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
long long HostShopPrices::shop_cents(const std::string& name) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = week_.find(name);
    if (found != week_.end() && found->second > 0 && live_locked()) {
        return found->second;
    }
    return sheet_ ? std::max(0LL, sheet_(name)) : 0;
}

// A flash round's price, fixed the first time it is asked. 0 when nothing can
// price it.
long long HostShopPrices::flash_cents(const FlashRoundRow& round)
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = flash_.find(round.flashId);
    if (found != flash_.end() && found->second.name == round.itemName) {
        return found->second.cents;  // fixed for the whole round
    }
    long long base = 0;
    if (const auto week = week_.find(round.itemName); week != week_.end()) {
        base = week->second;
    }
    if (base <= 0 && sheet_) {
        base = sheet_(round.itemName);
    }
    const long long cents = base > 0 ? flash_price_cents(base, round.priceOffsetPercent)
                                     : static_cast<long long>(std::max(0, round.price));
    if (cents > 0 && configured_ && round.flashId != 0) {
        Flash entry;
        entry.name = round.itemName;
        entry.cents = cents;
        entry.startsAt = static_cast<long long>(round.startsAt);
        entry.endsAt = static_cast<long long>(round.endsAt);
        flash_[round.flashId] = std::move(entry);
        save_locked();
    }
    return cents;
}

namespace {
long long lower_of(long long a, long long b)
{
    if (a <= 0) return b > 0 ? b : 0;
    if (b <= 0) return a;
    return std::min(a, b);
}
}  // namespace

namespace {
bool is_sticker_name(const std::string& name)
{
    return name.rfind("Sticker | ", 0) == 0;
}
}  // namespace

// The price of a sticker this week.
long long HostShopPrices::sticker_buy_cents_locked(const std::string& name, long long utcNow)
{
    const long long oldStudio = sticker_sale_cents(sheet_ ? sheet_(name) : 0);
    if (!live_locked() || !is_sticker_name(name)) {
        return oldStudio;
    }
    stickerBoughtAt_[name] = utcNow;
    dirty_ = true;
    if (const auto found = week_.find(name); found != week_.end() && found->second > 0) {
        return found->second;
    }
    if (stickerCount_ >= kMaxStickers) {
        return oldStudio;
    }
    // New to the week. Asking queues it with CSFloat; until CSFloat answers
    // the buy is refused, so no waiting price ever goes into the week.
    bool pending = false;
    const long long market = market_(name, pending);
    if (pending) {
        return kBeingPriced;
    }
    const long long cents = market > 0 ? market : oldStudio;  // CSFloat, the sheet, the flat $5
    week_[name] = cents;
    StudioStickerPrices::instance().take_one(name, cents);
    ++stickerCount_;
    return cents;
}

long long HostShopPrices::sticker_buy_cents(const std::string& name, long long utcNow)
{
    std::lock_guard<std::mutex> lock(mutex_);
    return sticker_buy_cents_locked(name, utcNow);
}

// Quick sell / item limit for a loose sticker: never above what the studio sells
// it for now. Adds nothing.
long long HostShopPrices::cap_sticker_value(const std::string& name, long long value) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (value <= 0 || !live_locked()) {
        return value;
    }
    // What the studio sells it for this week. A sticker not in the week
    // would join it at its market price, which `value` already is. (the owner,
    // "25 ye": buys without a shown price are refused, so there is no older
    // studio price to count any more.)
    const auto found = week_.find(name);
    return found != week_.end() && found->second > 0 ? std::min(value, found->second) : value;
}

void HostShopPrices::save_if_changed()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (configured_ && dirty_) {
        save_locked();
        dirty_ = false;
    }
}

// the owner, "25 ye": a shop or studio buy must carry the price shown ("expect="
// lines, `needed` of them). The refusal for one that does not (a launcher from
// before this change), or empty when it is fine.
std::string HostShopPrices::missing_price_refusal(const std::vector<std::string>& expects, std::size_t needed)
{
    if (needed == 0 || expects.size() != needed) {
        return kUpdateToBuy;
    }
    for (const std::string& text : expects) {
        if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos) {
            return kUpdateToBuy;
        }
    }
    return std::string();
}

bool HostShopPrices::sells(const std::string& name) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return nameSet_.count(name) != 0;
}

// The value quick sell and the item limit may use for an item: `value`, but
// never more than the lowest price the shop sells it for right now (its weekly
// price, or a running flash round's).
long long HostShopPrices::cap_house_value(const std::string& name, long long value, long long utcNow) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (!live_locked() || value <= 0 || nameSet_.count(name) == 0) {
        return value;
    }
    // The lowest price anyone can buy it for right now: this week's (the
    // sheet's when the week has none, which is what the shop then charges)
    // or a running flash round's. (the owner, "25 ye": buys without a shown
    // price are refused, so there is no older price to count.)
    long long lowest = 0;
    if (const auto week = week_.find(name); week != week_.end()) {
        lowest = week->second;
    }
    if (lowest <= 0 && sheet_) {
        lowest = sheet_(name);
    }
    for (const auto& [id, flash] : flash_) {
        (void)id;
        if (flash.name == name && utcNow >= flash.startsAt && utcNow < flash.endsAt) {
            lowest = lower_of(lowest, flash.cents);
        }
    }
    return lowest > 0 ? std::min(value, lowest) : value;
}

long long HostShopPrices::week_taken_at() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return takenAt_;
}

std::vector<std::pair<std::string, long long>> HostShopPrices::week_table() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::pair<std::string, long long>> rows(week_.begin(), week_.end());
    std::sort(rows.begin(), rows.end());
    return rows;
}

bool HostShopPrices::week_due(long long utcNow, long long takenAt, int quiet)
{
    if (quiet <= 0) {
        return false;
    }
    return takenAt <= 0 || utcNow - takenAt >= kWeekSeconds - kEarlySeconds;
}

// Called often: takes the new week's prices when it is quiet.
bool HostShopPrices::tick(long long utcNow)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (!live_locked()) {
        return false;
    }
    // Keep every shop item on the market list, so the prices are fresh when
    // the week turns. Asking queues the ones CSFloat has not been asked yet.
    // The shop's items plus the stickers bought in the last four weeks;
    // stickers nobody has bought for longer leave the week.
    for (auto it = stickerBoughtAt_.begin(); it != stickerBoughtAt_.end();) {
        it = utcNow - it->second > kStickerUnusedSeconds ? stickerBoughtAt_.erase(it) : std::next(it);
    }
    std::vector<std::string> all = names_;
    for (const auto& [name, cents] : week_) {
        (void)cents;
        if (is_sticker_name(name) && stickerBoughtAt_.count(name) != 0) {
            all.push_back(name);
        }
    }
    if (utcNow - lastWarmAt_ >= kWarmEverySeconds) {
        lastWarmAt_ = utcNow;
        for (const std::string& name : all) {
            bool pending = false;
            (void)market_(name, pending);
        }
    }
    const int quiet = quiet_(utcNow);
    if (!week_due(utcNow, takenAt_, quiet)) {
        return false;
    }
    std::unordered_map<std::string, long long> next;
    std::size_t pendingCount = 0;
    for (const std::string& name : all) {
        bool pending = false;
        long long cents = market_(name, pending);
        const auto old = week_.find(name);
        if (pending) {
            // Review: a waiting price never goes into the week. Last week's
            // stands; a sticker with none stays out (its buy asks again). A
            // shop item with none keeps the sheet's stand-in: the shop must
            // be able to sell it.
            ++pendingCount;
            if (old != week_.end()) {
                next[name] = old->second;
            } else if (!is_sticker_name(name) && cents > 0) {
                next[name] = cents;
            }
            continue;
        }
        if (is_sticker_name(name) && cents <= 0) {
            cents = sticker_sale_cents(sheet_ ? sheet_(name) : 0);  // the flat price, last of all
        }
        if (cents > 0) {
            next[name] = cents;
        } else if (old != week_.end()) {
            next[name] = old->second;  // no price at all this week: last week's stands
        }
    }
    // CSFloat still answering: wait, but no later than the last quiet hour.
    if (pendingCount > 0 && quiet < 2) {
        return false;
    }
    week_ = std::move(next);
    StudioStickerPrices::instance().take_week(week_);
    takenAt_ = utcNow;
    stickerCount_ = 0;
    for (const auto& [name, cents] : week_) {
        (void)cents;
        stickerCount_ += is_sticker_name(name) ? 1 : 0;
    }
    for (auto it = flash_.begin(); it != flash_.end();) {
        it = it->second.endsAt + kFlashKeepSeconds < utcNow ? flash_.erase(it) : std::next(it);
    }
    save_locked();
    dirty_ = false;
    return true;
}

void HostShopPrices::run()
{
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stopping_) {
        wake_.wait_for(lock, checkEvery_, [this]() { return stopping_; });
        if (stopping_) {
            break;
        }
        lock.unlock();
        tick(static_cast<long long>(std::time(nullptr)));
        save_if_changed();  // the stickers bought since the last check
        lock.lock();
    }
}

void HostShopPrices::stop()
{
    std::thread worker;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
        worker = std::move(worker_);
    }
    wake_.notify_all();
    if (worker.joinable()) {
        worker.join();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (configured_) {
        save_locked();
    }
}

// Only for tests: nothing in the program itself calls this.
void HostShopPrices::reset_for_tests()
{
    stop();
    std::lock_guard<std::mutex> lock(mutex_);
    configured_ = false;
    names_.clear();
    nameSet_.clear();
    market_ = nullptr;
    sheet_ = nullptr;
    quiet_ = nullptr;
    takenAt_ = 0;
    week_.clear();
    StudioStickerPrices::instance().take_week(week_);
    flash_.clear();
    lastWarmAt_ = 0;
    stickerCount_ = 0;
    stickerBoughtAt_.clear();
    dirty_ = false;
    stopping_ = false;
}

// host_shop_prices.tsv: "week\t<taken at>", "p\t<cents>\t<name>" per item,
// "f\t<id>\t<cents>\t<starts>\t<ends>\t<name>" per flash round (a 7th
// column from an earlier test copy is ignored),
// "b\t<last bought at>\t<name>" per sticker the studio has sold.
void HostShopPrices::load_locked()
{
    std::ifstream in(diskFile_);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        std::vector<std::string> cells;
        std::stringstream split(line);
        std::string cell;
        while (std::getline(split, cell, '\t')) {
            cells.push_back(cell);
        }
        if (cells.size() == 2 && cells[0] == "week") {
            takenAt_ = std::strtoll(cells[1].c_str(), nullptr, 10);
        } else if (cells.size() == 3 && cells[0] == "p") {
            const long long cents = std::strtoll(cells[1].c_str(), nullptr, 10);
            if (cents > 0 && !cells[2].empty()) {
                week_[cells[2]] = cents;
            }
        } else if (cells.size() == 3 && cells[0] == "b") {
            const long long at = std::strtoll(cells[1].c_str(), nullptr, 10);
            if (at > 0 && !cells[2].empty()) {
                stickerBoughtAt_[cells[2]] = at;
            }
        } else if ((cells.size() == 6 || cells.size() == 7) && cells[0] == "f") {
            Flash entry;
            entry.cents = std::strtoll(cells[2].c_str(), nullptr, 10);
            entry.startsAt = std::strtoll(cells[3].c_str(), nullptr, 10);
            entry.endsAt = std::strtoll(cells[4].c_str(), nullptr, 10);
            entry.name = cells[5];
            const unsigned long long id = std::strtoull(cells[1].c_str(), nullptr, 10);
            if (id != 0 && entry.cents > 0 && !entry.name.empty()) {
                flash_[id] = std::move(entry);
            }
        }
    }
}

// Saves the week's prices to disk.
void HostShopPrices::save_locked() const
{
    if (diskFile_.empty()) {
        return;
    }
    const std::filesystem::path temp = diskFile_.string() + ".new";
    {
        std::ofstream out(temp, std::ios::trunc);
        if (!out) {
            return;
        }
        out << "# CS:GO Project shop prices for this week. Written by the host; do not edit.\n";
        out << "week\t" << takenAt_ << '\n';
        for (const auto& [name, cents] : week_) {
            out << "p\t" << cents << '\t' << name << '\n';
        }
        for (const auto& [name, at] : stickerBoughtAt_) {
            out << "b\t" << at << '\t' << name << '\n';
        }
        for (const auto& [id, flash] : flash_) {
            out << "f\t" << id << '\t' << flash.cents << '\t' << flash.startsAt << '\t' << flash.endsAt << '\t'
                << flash.name << '\n';
        }
        if (!out) {
            return;
        }
    }
    std::error_code error;
    std::filesystem::rename(temp, diskFile_, error);
}

}  // namespace cs
