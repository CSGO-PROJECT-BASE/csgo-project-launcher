// The host's one shared price list, CSFloat first, then the sheet. What other
// files may use from here is listed in host_market_prices.hpp.

#include "csgo_project/host_market_prices.hpp"

#include "csgo_project/studio_sticker_prices.hpp"

#include <ctime>

namespace cs {

namespace {
InventoryItem plain_item(const std::string& name)
{
    InventoryItem item;
    item.itemName = name;
    item.itemType = inventory_item_type_from_name(name);
    return item;
}
}  // namespace

HostMarketPrices& HostMarketPrices::instance()
{
    static HostMarketPrices prices;
    return prices;
}

void HostMarketPrices::configure(const std::filesystem::path& assetDir, const std::filesystem::path& diskFile,
                                 const std::string& apiKey, bool thinMarketRule, bool askInBackground)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (month_ || apiKey.empty()) {
        return;  // once; and without a key the sheet answers, as before
    }
    set_thin_market_rule(thinMarketRule);
    pricing_ = std::make_unique<InventoryPricing>();
    pricing_->load(assetDir);
    month_ = std::make_unique<CsfloatMonthPrices>(*pricing_, apiKey);
    month_->load(diskFile, static_cast<long long>(std::time(nullptr)));
    if (askInBackground) {
        month_->start();
    }
}

bool HostMarketPrices::configured() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return live_locked();
}

// There is a key and the switch is on. Otherwise everything here answers as if
// there were no CSFloat at all.
bool HostMarketPrices::live_locked() const
{
    return month_ && MonthPriceSwitch::on();
}

// The price of an item when the lock is held.
InventoryPriceCache::Price HostMarketPrices::price_locked(const InventoryItem& item)
{
    CsfloatMonthPrices::Found found;
    if (pricing_->live_price_first(item)) {
        const std::string key = pricing_->price_key(item);
        month_->want(key);
        found = month_->find(key);
    }
    const long long base = found.market ? found.cents : pricing_->local_cents(item);
    if (base <= 0) {
        return {0, !found.waiting, found.waiting, false};
    }
    const long long cents = pricing_->display_value_cents(
        item, base, found.market ? BasePrice::Market : BasePrice::Sheet, [this](const std::string& name) {
            const std::string key = pricing_->price_key(plain_item(name));
            month_->want(key);
            const CsfloatMonthPrices::Found sticker = month_->find(key);
            return StudioStickerPrices::instance().worth(
                name, sticker.market ? sticker.cents : pricing_->sheet_cents_for_key(name));
        });
    return {StudioStickerPrices::instance().worth(item.itemName, cents), true, false, false};
}

long long HostMarketPrices::value_cents(const InventoryPricing& fallback, const InventoryItem& item)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (!live_locked()) {
        const long long base = fallback.local_cents(item);
        return base > 0 ? fallback.display_value_cents(item, base) : 0;
    }
    return price_locked(item).cents;
}

// What the shop and the sticker studio sell one plain item for, by name
// (CsfloatMonthPrices::house_cents). pendingOut is true for a sticker that
// CSFloat was never asked about: it is asked now, and not sold until the answer
// is there. 0 when not configured.
long long HostMarketPrices::name_value_cents(const std::string& name, bool& pendingOut)
{
    pendingOut = false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!live_locked()) {
        return 0;
    }
    const std::string key = pricing_->price_key(plain_item(name));
    const bool sticker = StudioStickerPrices::is_sticker(name);
    month_->want(key, sticker);
    const CsfloatMonthPrices::Found found = month_->find(key);
    // A sticker our list has far too cheap would be bought by the hundred before
    // its first reading, so the studio waits for that one.
    pendingOut = found.waiting || (sticker && found.known && !found.read);
    const long long house = month_->house_cents(key);
    return house > 0 ? house : pricing_->sheet_cents_for_key(name);
}

bool HostMarketPrices::being_priced(const InventoryItem& item)
{
    std::lock_guard<std::mutex> lock(mutex_);
    return live_locked() && price_locked(item).pending;
}

long long HostMarketPrices::sheet_cents(const std::string& name) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return pricing_ ? pricing_->sheet_cents_for_key(name) : 0;
}

// Answers the players' question what items are worth.
std::vector<InventoryPriceCache::KeyAnswer> HostMarketPrices::answer(const std::vector<std::string>& keys,
                                                                    unsigned long long requester)
{
    std::lock_guard<std::mutex> lock(mutex_);
    const bool live = live_locked();
    std::size_t room = static_cast<std::size_t>(-1);
    if (live && requester != 0) {
        const auto now = std::chrono::steady_clock::now();
        if (allowances_.size() > 20000) {
            allowances_.clear();  // a bound, not a policy: players come back fresh
        }
        Allowance& allowance = allowances_[requester];
        if (now - allowance.minuteStart >= std::chrono::minutes(1)) {
            allowance.minuteStart = now;
            allowance.calls = 0;
        }
        if (now - allowance.hourStart >= std::chrono::hours(1)) {
            allowance.hourStart = now;
            allowance.newKeys = 0;
        }
        // Too many calls: answered from what is known, nothing new asked for.
        room = ++allowance.calls > kCallsPerMinute || allowance.newKeys >= kNewKeysPerHour
                   ? 0
                   : kNewKeysPerHour - allowance.newKeys;
    }
    std::vector<InventoryPriceCache::KeyAnswer> out;
    out.reserve(keys.size());
    std::size_t joined = 0;
    for (const std::string& key : keys) {
        InventoryPriceCache::KeyAnswer answer;
        answer.key = key;
        answer.state = 'n';
        if (live) {
            if (joined < room && month_->want(key)) {
                ++joined;
            }
            const CsfloatMonthPrices::Found found = month_->find(key);
            answer.state = found.market ? 'm' : found.waiting ? 'w' : 'n';
            answer.cents = found.cents;
            // A launcher shows a sticker at what the host pays for it.
            const std::string name = key.substr(0, key.rfind("|p"));
            const long long known = found.market ? found.cents : found.waiting ? 0 : pricing_->sheet_cents_for_key(name);
            if (const long long worth = StudioStickerPrices::instance().worth(name, known); worth < known) {
                answer.cents = worth;
                answer.state = 'm';
            }
        }
        out.push_back(std::move(answer));
    }
    if (live && requester != 0) {
        allowances_[requester].newKeys += joined;
    }
    return out;
}

InventoryPriceCache::Price HostMarketPrices::lookup(const InventoryItem& item)
{
    std::lock_guard<std::mutex> lock(mutex_);
    return live_locked() ? price_locked(item) : InventoryPriceCache::Price{};
}

void HostMarketPrices::stop()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (month_) {
        month_->stop();
    }
}

}  // namespace cs
