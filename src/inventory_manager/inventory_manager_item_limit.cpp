// ---------------------------------------------------------------------------
// The item limit: what still fits, and paying for what does not.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

// ---------------------------------------------------------------------------
// The inventory limit (6 Dec 2026, item_limits.hpp)
//
// The main inventory holds at most kMainInventoryLimit items (storage unit
// contents and keys do not count). Past it the host refuses shop purchases,
// trades and auction wins, and pays for server-side grants (match drops,
// reward cases) as wallet money instead. Opening cases and trade-ups are
// always allowed: they never add to the count.
// ---------------------------------------------------------------------------

bool InventoryManager::main_inventory_count(unsigned long long steamId, long long& countOut, std::string& errorOut)
{
    countOut = 0;
    errorOut.clear();
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        errorOut = "Only the database host can count an inventory.";
        return false;
    }
    if (!repository_->count_main_inventory(steamId, 0, countOut)) {
        errorOut = repository_->last_error();
        return false;
    }
    return true;
}

// What the given items would pay if the player quick sold them now, with the
// auction house's settings and the player's own recent quick sells.
long long InventoryManager::full_inventory_payout_locked(unsigned long long steamId,
                                                         const std::vector<InventoryItem>& items)
{
    if (!repository_ || items.empty()) {
        return 0;
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    std::map<std::string, std::string> config;
    repository_->load_quick_sell_config(config);
    const auto setting = [&config](const char* key) -> long long {
        const auto found = config.find(key);
        if (found != config.end() && !found->second.empty()) {
            return std::strtoll(found->second.c_str(), nullptr, 10);
        }
        const auction_config::KeyDef* def = auction_config::find(key);
        return def ? std::strtoll(def->defaultValue, nullptr, 10) : 0;
    };
    quick_sell::Rules rules;
    rules.maxPercent = static_cast<int>(setting("quicksell_max_percent"));
    rules.minPercent = static_cast<int>(setting("quicksell_min_percent"));
    rules.fullRateUpToCents = setting("quicksell_full_rate_up_to_cents");
    rules.floorFromCents = setting("quicksell_floor_from_cents");
    rules.salesToFloor = static_cast<int>(setting("quicksell_sales_to_floor"));
    rules.recoveryDays = static_cast<int>(setting("quicksell_recovery_days"));
    rules.fullWeightCents = setting("quicksell_full_weight_cents");
    rules.poolPercent = static_cast<int>(setting("quicksell_pool_percent"));
    rules = quick_sell::sane(rules);

    const quick_sell::Wear wear = repository_->quick_sell_wear_by_record(steamId, rules, now);
    std::vector<long long> values;
    values.reserve(items.size());
    for (const InventoryItem& item : items) {
        long long value = itemPriceLookup_ ? itemPriceLookup_(item) : 0;
        if (value <= 0 && sheetPriceLookup_) {
            value = sheetPriceLookup_(item.itemName);
        }
        // 20 Dec 2026 (weekly shop prices): as quick sell, never more than the
        // shop sells it for right now, so buying cases past the limit cannot
        // be a profit. Only the host has the weekly table; elsewhere this is
        // the value as it is.
        value = HostShopPrices::instance().cap_house_value(item.itemName, value, now);
        if (HostShopPrices::instance().configured() && value > 0 && sheetPriceLookup_ &&
            item.itemName.rfind("Sticker | ", 0) == 0) {
            value = HostShopPrices::instance().cap_sticker_value(item.itemName, value);  // the sticker studio's price
        }
        values.push_back(std::max(0LL, value));
    }
    long long total = 0;
    for (const quick_sell::Offer& offer : quick_sell::price_batch(rules, wear.wornMilli, values)) {
        total += std::max(0LL, offer.payoutCents);
    }
    return total;
}

// Pays a player for items that no longer fit in their inventory.
bool InventoryManager::pay_for_items_that_do_not_fit_locked(unsigned long long steamId,
                                                            const std::vector<InventoryItem>& items,
                                                            const std::string& refKey, long long& paidCentsOut)
{
    paidCentsOut = 0;
    if (items.empty()) {
        return true;
    }
    const long long cents = full_inventory_payout_locked(steamId, items);
    std::string names;
    for (std::size_t index = 0; index < items.size() && index < 5; ++index) {
        names += (index == 0 ? "" : ", ") + items[index].itemName;
    }
    if (items.size() > 5) {
        names += " and " + std::to_string(items.size() - 5) + " more";
    }
    if (cents <= 0) {
        log_info("itemlimit", "inventory full for " + std::to_string(steamId) + ": " + names +
                                  " not given, and the price sheet has no value for it, so nothing was paid");
        return true;
    }
    const std::string note = "Inventory full (" + with_commas(kMainInventoryLimit) + " items): " + names +
                             " paid as wallet money";
    long long balance = 0;
    bool already = false;
    std::string error;
    if (!repository_->credit_wallet_cents(steamId, cents, "full_inventory", refKey.substr(0, 120), 0, note,
                                          balance, already, error)) {
        log_warn("itemlimit", "paying " + std::to_string(steamId) + " for " + names + " failed: " + error);
        return false;
    }
    if (!already) {
        paidCentsOut = cents;
        log_info("itemlimit", note + ": " + std::to_string(cents) + " cents to " + std::to_string(steamId));
    }
    return true;
}

bool InventoryManager::spawn_or_pay_locked(unsigned long long steamId, std::vector<InventoryItem>& items,
                                           int& versionOut, long long* paidCentsOut)
{
    if (paidCentsOut) {
        *paidCentsOut = 0;
    }
    long long counted = 0;
    for (const InventoryItem& item : items) {
        if (counts_towards_item_limit(item)) {
            ++counted;
        }
    }
    long long held = 0;
    if (counted > 0 && !repository_->count_main_inventory(steamId, kMainInventoryLimit + 1, held)) {
        return false;
    }
    long long room = std::max(0LL, kMainInventoryLimit - held);
    if (counted <= room) {
        return repository_->spawn_items(steamId, items, versionOut);
    }

    // Some do not fit: the first ones that fit are given, the rest are paid.
    std::vector<std::size_t> givenAt;
    std::vector<InventoryItem> given;
    std::vector<InventoryItem> paid;
    for (std::size_t index = 0; index < items.size(); ++index) {
        if (!counts_towards_item_limit(items[index]) || room > 0) {
            if (counts_towards_item_limit(items[index])) {
                --room;
            }
            givenAt.push_back(index);
            given.push_back(items[index]);
        } else {
            paid.push_back(items[index]);
        }
    }
    if (!given.empty()) {
        if (!repository_->spawn_items(steamId, given, versionOut)) {
            return false;
        }
        for (std::size_t at = 0; at < given.size(); ++at) {
            items[givenAt[at]] = given[at];
        }
    } else {
        repository_->get_inventory_version(steamId, versionOut);
    }
    // One payment per grant: the first paid item's uid when the sender gave
    // one (a retried drop then pays once), a fresh reference otherwise.
    std::string refKey = "full:" + std::to_string(steamId) + ":";
    if (!paid.front().clientUid.empty()) {
        refKey += paid.front().clientUid;
    } else {
        static std::atomic<unsigned long long> sequence{0};
        refKey += std::to_string(static_cast<long long>(std::time(nullptr))) + ":" +
                  std::to_string(sequence.fetch_add(1));
    }
    long long cents = 0;
    pay_for_items_that_do_not_fit_locked(steamId, paid, refKey, cents);
    if (paidCentsOut) {
        *paidCentsOut = cents;
    }
    return true;
}

// 23 Dec 2026: for a match drop, which the game server sends again until it
// hears "ok". Every item carries a uid made from the drop's reference. What does
// not fit is paid FIRST, so that:
//   * nothing is lost: a payment the database did not take fails the whole drop,
//     and it comes again (it used to be logged and forgotten);
//   * nothing comes twice: the payment's key says which items were paid, so a
//     repeat pays and gives the same ones even if there is room by now;
//   * one stored item means all of it was done (the items go in together, last).
bool InventoryManager::spawn_or_pay_once_locked(unsigned long long steamId, std::vector<InventoryItem>& items,
                                                int& versionOut, long long* paidCentsOut,
                                                const std::function<bool()>& beforeCommit)
{
    if (paidCentsOut) {
        *paidCentsOut = 0;
    }
    const std::string keyStart = "full:" + std::to_string(steamId) + ":";
    long long counted = 0;
    std::size_t paidFrom = items.size();
    for (std::size_t index = 0; index < items.size(); ++index) {
        if (!counts_towards_item_limit(items[index])) {
            continue;
        }
        ++counted;
        std::vector<DbRow> rows;
        if (paidFrom == items.size()) {
            if (!database_.query("SELECT 1 FROM wallet_ledger WHERE steam_id = ? AND ref_key = ? LIMIT 1",
                                 {steamId, keyStart + items[index].clientUid}, rows)) {
                return false;
            }
            if (!rows.empty()) {
                paidFrom = index;
            }
        }
    }
    if (counted > 0 && paidFrom == items.size()) {
        long long held = 0;
        if (!repository_->count_main_inventory(steamId, kMainInventoryLimit + 1, held)) {
            return false;
        }
        long long room = std::max(0LL, kMainInventoryLimit - held);
        for (std::size_t index = 0; index < items.size(); ++index) {
            if (counts_towards_item_limit(items[index]) && --room < 0) {
                paidFrom = index;
                break;
            }
        }
    }
    std::vector<InventoryItem> given;
    std::vector<InventoryItem> paid;
    for (std::size_t index = 0; index < items.size(); ++index) {
        (index >= paidFrom && counts_towards_item_limit(items[index]) ? paid : given).push_back(items[index]);
    }
    long long cents = 0;
    if (!paid.empty() &&
        !pay_for_items_that_do_not_fit_locked(steamId, paid, keyStart + paid.front().clientUid, cents)) {
        return false;
    }
    if (paidCentsOut) {
        *paidCentsOut = cents;
    }
    if (given.empty()) {
        repository_->get_inventory_version(steamId, versionOut);
        return true;
    }
    return repository_->spawn_items(steamId, given, versionOut, beforeCommit);
}

// Goes through every item a player could quick sell.
bool InventoryManager::for_each_quick_sell_candidate(unsigned long long owner,
                                                     const std::function<void(const InventoryItem&)>& each,
                                                     std::string& errorOut)
{
    errorOut.clear();
    {
        std::lock_guard<std::mutex> listing(listingReadMutex_);
        if (listingReadEnabled_) {
            if (listingReadRepository_ && !listingReadDatabase_.is_connected()) {
                listingReadRepository_.reset();
            }
            if (!listingReadRepository_ &&
                (listingReadDatabase_.is_connected() || listingReadDatabase_.connect(listingReadSettings_))) {
                listingReadRepository_ = std::make_unique<InventoryRepository>(listingReadDatabase_);
                listingReadRepository_->load_definition_aliases();
            }
            if (listingReadRepository_) {
                if (!listingReadRepository_->for_each_quick_sell_candidate(owner, each)) {
                    errorOut = listingReadRepository_->last_error();
                    return false;
                }
                return true;
            }
        }
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        errorOut = "Only the database host can quick sell.";
        return false;
    }
    if (!repository_->for_each_quick_sell_candidate(owner, each)) {
        errorOut = repository_->last_error();
        return false;
    }
    return true;
}

}  // namespace cs
