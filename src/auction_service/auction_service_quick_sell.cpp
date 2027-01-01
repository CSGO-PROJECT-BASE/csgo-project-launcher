// ---------------------------------------------------------------------------
// Quick sell: the price the house pays for an item, selling straight away, and selling a full
// inventory down to the limit.
//
// Split out of auction_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "auction_service_internal.hpp"
#include "csgo_project/price_wait.hpp"

namespace cs {

namespace {

// ---------------------------------------------------------------------------
// Quick sell (10 Oct 2026)
//
// A skin sold straight back for wallet money: a share of its price sheet
// value that falls the dearer the item is and the more the player has quick
// sold in the last week (quick_sell.hpp has the maths and the reasons). On
// top of what the player is paid, quicksell_pool_percent of it is added to
// the Major prize pool. The item is taken out of play exactly as a delete
// takes it, inside the same transaction as the money, so a sale is whole or
// not at all.
// ---------------------------------------------------------------------------

quick_sell::Rules quick_sell_rules(const AuctionService::Config& config)
{
    quick_sell::Rules rules;
    rules.maxPercent = static_cast<int>(config.i("quicksell_max_percent"));
    rules.minPercent = static_cast<int>(config.i("quicksell_min_percent"));
    rules.fullRateUpToCents = config.i("quicksell_full_rate_up_to_cents");
    rules.floorFromCents = config.i("quicksell_floor_from_cents");
    rules.salesToFloor = static_cast<int>(config.i("quicksell_sales_to_floor"));
    rules.recoveryDays = static_cast<int>(config.i("quicksell_recovery_days"));
    rules.fullWeightCents = config.i("quicksell_full_weight_cents");
    rules.poolPercent = static_cast<int>(config.i("quicksell_pool_percent"));
    return quick_sell::sane(rules);
}

}  // namespace

struct AuctionService::QuickSellPlan {
    struct Entry {
        long long dbItemId = 0;
        InventoryItem item;
        std::string itemLine;
        bool ok = false;
        std::string reason;          // why it cannot be quick sold, when !ok
        quick_sell::Offer offer;
    };
    quick_sell::Rules rules;
    std::vector<Entry> entries;      // in the order they are priced: sellable ones dearest first, then the rest
    long long totalCents = 0;
    long long poolCents = 0;
    long long valueCents = 0;
    int freshnessNow = 1000;
    int freshnessAfter = 1000;
    long long fullAgainAt = 0;       // before selling
    int sellable = 0;
};

// Works out what each item of a quick sell pays, without selling anything.
bool AuctionService::plan_quick_sell_locked(const Caller& caller, const json::Value& ids, QuickSellPlan& planOut,
                                            std::string& errorOut, int& statusOut, bool ignoreMaxItems)
{
    planOut = QuickSellPlan{};
    planOut.rules = quick_sell_rules(caller.config);
    // 25 Oct 2026: a Supporter or Supporter+ gets a few points more.
    planOut.rules.memberBonusPercent =
        member_terms(caller.steamId, static_cast<int>(std::max(0LL, std::min(100LL, caller.config.i("auction_tax_percent")))))
            .quickSellBonusPercent;
    planOut.rules = quick_sell::sane(planOut.rules);
    statusOut = 400;

    std::vector<long long> wanted;
    for (const json::Value& value : ids.items()) {
        const long long id = static_cast<long long>(id_of(value));
        if (id > 0 && std::find(wanted.begin(), wanted.end(), id) == wanted.end()) {
            wanted.push_back(id);
        }
    }
    if (wanted.empty()) {
        errorOut = "Pick at least one skin, sticker or case to quick sell.";
        return false;
    }
    const long long most = caller.config.i("quicksell_max_items");
    if (!ignoreMaxItems && static_cast<long long>(wanted.size()) > most) {
        errorOut = "You can quick sell up to " + std::to_string(most) + " items at a time.";
        return false;
    }
    std::shared_ptr<AuctionInventory> inventory;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        inventory = inventory_;
    }
    if (!inventory) {
        statusOut = 503;
        errorOut = "This host has no inventory to sell from.";
        return false;
    }

    // Judge every item the way a listing is judged (theirs, live, not trade
    // locked, not in a storage unit or a pending trade), then: skins and
    // stickers only (stickers from 12 Oct 2026, unless the admin has turned
    // them off), and only what the price sheet can value.
    // All of them in one read (22 Oct 2026): one at a time was four
    // statements an item, and a hundred skins outlived the launcher's wait.
    std::vector<InventoryItem> checkedItems;
    std::vector<std::string> checkErrors;
    inventory->check_listable_many(caller.steamId, wanted, checkedItems, checkErrors);
    std::vector<QuickSellPlan::Entry> sellable;
    std::vector<QuickSellPlan::Entry> refused;
    for (std::size_t index = 0; index < wanted.size(); ++index) {
        QuickSellPlan::Entry entry;
        entry.dbItemId = wanted[index];
        if (index < checkedItems.size()) {
            entry.item = std::move(checkedItems[index]);
        }
        const std::string itemError = index < checkErrors.size() ? checkErrors[index] : std::string("?");
        if (!itemError.empty()) {
            entry.reason = itemError == "?" ? "This item cannot be quick sold." : itemError;
            refused.push_back(std::move(entry));
            continue;
        }
        entry.itemLine = inventory->encode_item(entry.item);
        const bool skin = inventory->quick_sell_is_skin(entry.item);
        const bool sticker = !skin && inventory->quick_sell_is_sticker(entry.item);
        // Cases (6 Dec 2026): sellable everywhere, the owner's choice.
        const bool isCase = !skin && !sticker && inventory->quick_sell_is_case(entry.item);
        if (!skin && !sticker && !isCase) {
            entry.reason = "Only skins, stickers and cases can be quick sold.";
            refused.push_back(std::move(entry));
            continue;
        }
        if (isCase && !caller.config.b("quicksell_cases_enabled")) {
            entry.reason = "Cases cannot be quick sold right now.";
            refused.push_back(std::move(entry));
            continue;
        }
        if (sticker && !caller.config.b("quicksell_stickers_enabled")) {
            entry.reason = "Stickers cannot be quick sold right now.";
            refused.push_back(std::move(entry));
            continue;
        }
        if (inventory->quick_sell_being_priced(entry.item)) {
            entry.reason = PriceWait::kReason;
            refused.push_back(std::move(entry));
            continue;
        }
        entry.offer.valueCents = inventory->quick_sell_value_cents(entry.item);
        if (entry.offer.valueCents <= 0) {
            entry.reason = sticker  ? "This sticker has no price on the price sheet, so it cannot be quick sold."
                           : isCase ? "This case has no price on the price sheet, so it cannot be quick sold."
                                    : "This skin has no price on the price sheet, so it cannot be quick sold.";
            refused.push_back(std::move(entry));
            continue;
        }
        sellable.push_back(std::move(entry));
    }

    // The player's own recent quick sells, which wear the rate down.
    quick_sell::Wear wear;
    if (!repo().quick_sell_wear(caller.steamId, planOut.rules, caller.now, wear)) {
        statusOut = 503;
        errorOut = "Quick sell history could not be read: " + repo().last_error();
        return false;
    }
    planOut.freshnessNow = quick_sell::freshness_permille(planOut.rules, wear.wornMilli);
    planOut.fullAgainAt = quick_sell::full_again_at(planOut.rules, wear, caller.now);

    // Dearest first, so the item worth most is priced at the freshest rate.
    std::stable_sort(sellable.begin(), sellable.end(), [](const QuickSellPlan::Entry& a, const QuickSellPlan::Entry& b) {
        return a.offer.valueCents > b.offer.valueCents;
    });
    // Twice: an item worth so little that it would pay nothing is left out,
    // and the rest are priced again without it counting against them.
    for (int pass = 0; pass < 2; ++pass) {
        std::vector<long long> values;
        values.reserve(sellable.size());
        for (const QuickSellPlan::Entry& entry : sellable) {
            values.push_back(entry.offer.valueCents);
        }
        const std::vector<quick_sell::Offer> offers = quick_sell::price_batch(planOut.rules, wear.wornMilli, values);
        std::vector<QuickSellPlan::Entry> kept;
        for (std::size_t index = 0; index < sellable.size(); ++index) {
            sellable[index].offer = offers[index];
            if (offers[index].payoutCents <= 0) {
                sellable[index].reason = "This item is worth too little to quick sell.";
                refused.push_back(std::move(sellable[index]));
            } else {
                kept.push_back(std::move(sellable[index]));
            }
        }
        sellable = std::move(kept);
    }

    long long wornAfter = wear.wornMilli;
    for (QuickSellPlan::Entry& entry : sellable) {
        entry.ok = true;
        planOut.totalCents += entry.offer.payoutCents;
        planOut.valueCents += entry.offer.valueCents;
        wornAfter += entry.offer.weightMilli;
        planOut.entries.push_back(std::move(entry));
    }
    planOut.sellable = static_cast<int>(planOut.entries.size());
    planOut.freshnessAfter = quick_sell::freshness_permille(planOut.rules, wornAfter);
    planOut.poolCents = quick_sell::pool_cents(planOut.rules, planOut.totalCents);
    for (QuickSellPlan::Entry& entry : refused) {
        planOut.entries.push_back(std::move(entry));
    }
    return true;
}

// Request: what would these items pay.
TeamHttpReply AuctionService::act_quicksell_quote(const Caller& caller)
{
    QuickSellPlan plan;
    std::string error;
    int status = 400;
    if (!plan_quick_sell_locked(caller, caller.params["dbItemIds"], plan, error, status)) {
        return fail(status, error);
    }
    json::Value items = json::Value::array();
    for (const QuickSellPlan::Entry& entry : plan.entries) {
        json::Value row = json::Value::object();
        row.set("dbItemId", entry.dbItemId);
        row.set("itemLine", entry.itemLine);  // the bridge turns this into a TradeItem
        row.set("itemName", entry.item.itemName);
        row.set("ok", entry.ok);
        row.set("reason", entry.reason);
        row.set("valueCents", entry.offer.valueCents);
        row.set("valueRateBp", entry.offer.valueRateBp);
        row.set("rateBp", entry.offer.rateBp);
        row.set("payoutCents", entry.offer.payoutCents);
        items.push_back(std::move(row));
    }
    json::Value result = json::Value::object();
    result.set("enabled", caller.config.b("quicksell_enabled"));
    result.set("items", std::move(items));
    result.set("sellableCount", plan.sellable);
    result.set("totalCents", plan.totalCents);
    result.set("valueCents", plan.valueCents);
    result.set("poolCents", plan.poolCents);
    result.set("poolPercent", plan.rules.poolPercent);
    result.set("maxPercent", plan.rules.maxPercent);
    result.set("minPercent", plan.rules.minPercent);
    result.set("recoveryDays", plan.rules.recoveryDays);
    result.set("freshnessPermille", plan.freshnessNow);
    result.set("freshnessAfterPermille", plan.freshnessAfter);
    result.set("fullAgainAt", plan.fullAgainAt);
    result.set("memberBonusPercent", static_cast<long long>(plan.rules.memberBonusPercent));
    long long wallet = 0;
    repo().get_wallet_balance(caller.steamId, wallet);
    result.set("walletCents", wallet);
    result.set("now", caller.now);
    return ok(std::move(result));
}

// Request: sell them. Stops when the price went down since it was shown.
TeamHttpReply AuctionService::act_quicksell_sell(const Caller& caller)
{
    if (!caller.config.b("quicksell_enabled")) {
        return fail(403, "Quick sell is turned off right now.");
    }
    QuickSellPlan plan;
    std::string error;
    int status = 400;
    if (!plan_quick_sell_locked(caller, caller.params["dbItemIds"], plan, error, status)) {
        return fail(status, error);
    }
    for (const QuickSellPlan::Entry& entry : plan.entries) {
        if (!entry.ok) {
            const std::string name = entry.item.itemName.empty() ? std::string("One of those items") : entry.item.itemName;
            return fail(409, name + " cannot be quick sold: " + entry.reason);
        }
    }
    if (plan.entries.empty() || plan.totalCents <= 0) {
        return fail(409, "Nothing to quick sell.");
    }
    // The player agreed to what they were shown. If the offer has dropped
    // since (another quick sell in between, a price sheet change), they see
    // the new one before anything is sold.
    const long long expected = caller.params["expectedCents"].as_integer(0);
    if (expected > 0 && plan.totalCents < expected) {
        json::Value result = json::Value::object();
        result.set("ok", false);
        result.set("error", "The offer has changed since you looked. Check the new offer and try again.");
        result.set("changed", true);
        result.set("totalCents", plan.totalCents);
        TeamHttpReply reply;
        reply.status = 409;
        reply.body = result.serialize();
        return reply;
    }

    return run_quick_sell_locked(caller, plan);
}

// The sale itself, for a plan whose entries are all sellable (shared by
// quicksell_sell and quicksell_limit_sell).
TeamHttpReply AuctionService::run_quick_sell_locked(const Caller& caller, const QuickSellPlan& plan)
{
    const std::string batchRef = "quicksell:" + std::to_string(plan.entries.front().dbItemId);
    DatabaseManager& db = repo().database();
    if (!db.begin_transaction()) {
        return fail(503, "Quick sell failed: " + db.last_error());
    }
    const auto abort = [&](int code, const std::string& message) {
        db.rollback();
        return fail(code, message);
    };
    // The whole batch in a handful of statements (22 Oct 2026): it was six
    // per item, which a hundred skins on a remote database could not finish
    // inside the launcher's wait.
    std::vector<unsigned long long> itemIds;
    std::vector<QuickSaleRow> saleRows;
    itemIds.reserve(plan.entries.size());
    saleRows.reserve(plan.entries.size());
    for (const QuickSellPlan::Entry& entry : plan.entries) {
        itemIds.push_back(static_cast<unsigned long long>(entry.dbItemId));
        QuickSaleRow row;
        row.steamId = caller.steamId;
        row.itemId = static_cast<unsigned long long>(entry.dbItemId);
        row.itemName = entry.item.itemName;
        row.valueCents = entry.offer.valueCents;
        row.rateBp = entry.offer.rateBp;
        row.paidCents = entry.offer.payoutCents;
        row.weightMilli = entry.offer.weightMilli;
        row.batchRef = batchRef;
        row.soldAt = caller.now;
        saleRows.push_back(std::move(row));
    }
    std::vector<unsigned long long> goneIds;
    if (!repo().remove_items_for_quick_sell(itemIds, caller.steamId, caller.now, goneIds)) {
        return abort(503, "Quick sell failed: " + db.last_error());
    }
    if (!goneIds.empty()) {
        std::string name = "One of those items";
        for (const QuickSellPlan::Entry& entry : plan.entries) {
            if (static_cast<unsigned long long>(entry.dbItemId) == goneIds.front() && !entry.item.itemName.empty()) {
                name = entry.item.itemName;
                break;
            }
        }
        return abort(409, name + " is no longer in your inventory. Nothing was sold.");
    }
    if (!repo().insert_quick_sales(saleRows)) {
        return abort(503, "Quick sell failed: " + db.last_error());
    }
    const int count = static_cast<int>(plan.entries.size());
    const std::string note = count == 1 ? "Quick sold " + plan.entries.front().item.itemName
                                        : "Quick sold " + std::to_string(count) + " items";
    bool already = false;
    std::string walletError;
    if (!repo().wallet_credit(caller.steamId, plan.totalCents, "quick_sell", batchRef, 0, note, caller.now,
                                   already, walletError)) {
        return abort(503, "Quick sell failed: " + walletError);
    }
    if (already) {
        return abort(409, "That quick sell has already been paid.");
    }
    if (plan.poolCents > 0 &&
        !repo().prize_pool_add(plan.poolCents, "quicksell", batchRef, caller.steamId, note, caller.now, already)) {
        return abort(503, "Quick sell failed: the prize pool could not be credited: " + db.last_error());
    }
    if (!repo().bump_inventory_version(caller.steamId)) {
        return abort(503, "Quick sell failed: " + db.last_error());
    }
    if (!db.commit()) {
        return fail(503, "Quick sell failed: " + db.last_error());
    }

    log("quick sell " + batchRef + " by " + id_text(caller.steamId) + ": " + std::to_string(count) + " item(s) worth " +
        std::to_string(plan.valueCents) + "c for " + std::to_string(plan.totalCents) + "c, pool +" +
        std::to_string(plan.poolCents) + "c");
    pendingInventoryPokes_.push_back(caller.steamId);
    if (plan.poolCents > 0) {
        json::Value payload = json::Value::object();
        payload.set("scope", "pool");
        broadcast_locked("auction.update", payload);
    }

    json::Value sold = json::Value::array();
    for (const QuickSellPlan::Entry& entry : plan.entries) {
        sold.push_back(entry.dbItemId);
    }
    json::Value result = json::Value::object();
    result.set("soldDbItemIds", std::move(sold));
    result.set("soldCount", count);
    result.set("totalCents", plan.totalCents);
    result.set("poolCents", plan.poolCents);
    result.set("freshnessPermille", plan.freshnessAfter);
    long long wallet = 0;
    repo().get_wallet_balance(caller.steamId, wallet);
    result.set("walletCents", wallet);
    result.set("message", note + ".");
    return ok(std::move(result));
}

namespace {

// ---------------------------------------------------------------------------
// The inventory limit (6 Dec 2026, item_limits.hpp)
//
// A player whose main inventory is over the limit gets one button: quick
// sell the cheapest items until they are at the limit. The quote picks the
// items (cheapest first: skins, stickers and cases a quick sell takes, no
// stickers stuck on them, not trade locked, not in a storage unit) and keeps
// the list here; each sell then sells the next part of it at the normal
// quick sell rates, so the launcher can show progress and a 200,000-item
// inventory is never one giant transaction.
// ---------------------------------------------------------------------------

constexpr std::size_t kLimitSellPart = 1000;   // items per sell call
constexpr long long kLimitSellListSeconds = 3600;  // a kept list goes stale after an hour
}  // namespace

// "" when `steamId` has room for one more item; the refusal otherwise.
std::string AuctionService::full_inventory_refusal(unsigned long long steamId)
{
    std::shared_ptr<AuctionInventory> inventory;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        inventory = inventory_;
    }
    if (!inventory) {
        return std::string();
    }
    long long held = 0;
    std::string error;
    if (!inventory->main_inventory_count(steamId, held, error)) {
        return std::string();  // an older inventory provider: no limit to apply
    }
    if (held >= kMainInventoryLimit) {
        return "Your inventory is full (" + std::to_string(kMainInventoryLimit / 1000) +
               ",000 items). Make room first: quick sell items or put some in a storage unit.";
    }
    return std::string();
}

// Makes the list of the cheapest items to sell to get under the item limit.
bool AuctionService::build_limit_sell_list_locked(const Caller& caller, long long need, LimitSellList& listOut,
                                                  std::vector<long long>& valuesOut, std::string& errorOut)
{
    listOut = LimitSellList{};
    valuesOut.clear();
    std::shared_ptr<AuctionInventory> inventory;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        inventory = inventory_;
    }
    if (!inventory) {
        errorOut = "This host has no inventory to sell from.";
        return false;
    }
    const bool stickers = caller.config.b("quicksell_stickers_enabled");
    const bool cases = caller.config.b("quicksell_cases_enabled");
    std::vector<std::pair<long long, long long>> candidates;  // value, id
    if (!inventory->for_each_quick_sell_candidate(
            caller.steamId,
            [&](long long dbItemId, long long valueCents, char kind) {
                if ((kind == 't' && !stickers) || (kind == 'c' && !cases) || valueCents <= 0) {
                    return;
                }
                candidates.emplace_back(valueCents, dbItemId);
            },
            errorOut)) {
        return false;
    }
    std::sort(candidates.begin(), candidates.end());
    const std::size_t take = static_cast<std::size_t>(std::max(0LL, std::min<long long>(need, candidates.size())));
    listOut.ids.reserve(take);
    valuesOut.reserve(take);
    for (std::size_t index = 0; index < take; ++index) {
        listOut.ids.push_back(candidates[index].second);
        valuesOut.push_back(candidates[index].first);
    }
    listOut.builtAt = caller.now;
    return true;
}

// The inventory limit (6 Dec 2026): "quick sell the cheapest items until I am at
// 10,000". The quote picks the items and keeps the list; each sell sells the
// next part of it, so the launcher can show progress.
TeamHttpReply AuctionService::act_quicksell_limit_quote(const Caller& caller)
{
    std::shared_ptr<AuctionInventory> inventory;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        inventory = inventory_;
    }
    if (!inventory) {
        return fail(503, "This host has no inventory to sell from.");
    }
    long long held = 0;
    std::string error;
    if (!inventory->main_inventory_count(caller.steamId, held, error)) {
        return fail(503, "Your inventory could not be counted: " + error);
    }
    const long long need = std::max(0LL, held - kMainInventoryLimit);
    json::Value result = json::Value::object();
    result.set("enabled", caller.config.b("quicksell_enabled"));
    result.set("count", held);
    result.set("limit", kMainInventoryLimit);
    result.set("over", need > 0);
    result.set("need", need);
    if (need == 0) {
        limitSellLists_.erase(caller.steamId);
        result.set("sellCount", 0LL);
        result.set("shortBy", 0LL);
        result.set("totalCents", 0LL);
        result.set("valueCents", 0LL);
        return ok(std::move(result));
    }
    LimitSellList list;
    std::vector<long long> values;
    if (!build_limit_sell_list_locked(caller, need, list, values, error)) {
        return fail(503, "Your items could not be read: " + error);
    }
    // Priced the way the sells will price them: part by part, each part at
    // the freshness the parts before it left, dearest first within a part.
    quick_sell::Rules rules = quick_sell_rules(caller.config);
    rules.memberBonusPercent =
        member_terms(caller.steamId, static_cast<int>(std::max(0LL, std::min(100LL, caller.config.i("auction_tax_percent")))))
            .quickSellBonusPercent;
    rules = quick_sell::sane(rules);
    quick_sell::Wear wear;
    repo().quick_sell_wear(caller.steamId, rules, caller.now, wear);
    long long total = 0;
    long long value = 0;
    for (std::size_t start = 0; start < values.size(); start += kLimitSellPart) {
        std::vector<long long> part(values.begin() + static_cast<std::ptrdiff_t>(start),
                                    values.begin() + static_cast<std::ptrdiff_t>(std::min(values.size(), start + kLimitSellPart)));
        std::sort(part.begin(), part.end(), std::greater<long long>());
        for (const quick_sell::Offer& offer : quick_sell::price_batch(rules, wear.wornMilli, part)) {
            total += offer.payoutCents;
            value += offer.valueCents;
            wear.wornMilli += offer.weightMilli;
        }
    }
    const long long sellCount = static_cast<long long>(list.ids.size());
    limitSellLists_[caller.steamId] = std::move(list);
    result.set("sellCount", sellCount);
    result.set("shortBy", need - sellCount);
    result.set("totalCents", total);
    result.set("valueCents", value);
    long long wallet = 0;
    repo().get_wallet_balance(caller.steamId, wallet);
    result.set("walletCents", wallet);
    return ok(std::move(result));
}

// Request: sell the next part of that list.
TeamHttpReply AuctionService::act_quicksell_limit_sell(const Caller& caller)
{
    if (!caller.config.b("quicksell_enabled")) {
        return fail(403, "Quick sell is turned off right now.");
    }
    std::shared_ptr<AuctionInventory> inventory;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        inventory = inventory_;
    }
    if (!inventory) {
        return fail(503, "This host has no inventory to sell from.");
    }
    long long held = 0;
    std::string error;
    if (!inventory->main_inventory_count(caller.steamId, held, error)) {
        return fail(503, "Your inventory could not be counted: " + error);
    }
    long long need = std::max(0LL, held - kMainInventoryLimit);
    const auto finished = [&](long long soldCount, long long totalCents, const json::Value& soldIds) {
        json::Value result = json::Value::object();
        result.set("soldCount", soldCount);
        result.set("totalCents", totalCents);
        result.set("soldDbItemIds", soldIds);
        result.set("count", held - soldCount);
        result.set("remaining", std::max(0LL, need - soldCount));
        long long wallet = 0;
        repo().get_wallet_balance(caller.steamId, wallet);
        result.set("walletCents", wallet);
        return result;
    };
    if (need == 0) {
        limitSellLists_.erase(caller.steamId);
        json::Value result = finished(0, 0, json::Value::array());
        result.set("done", true);
        return ok(std::move(result));
    }
    auto found = limitSellLists_.find(caller.steamId);
    if (found == limitSellLists_.end() || caller.now - found->second.builtAt > kLimitSellListSeconds ||
        found->second.next >= found->second.ids.size()) {
        LimitSellList list;
        std::vector<long long> values;
        if (!build_limit_sell_list_locked(caller, need, list, values, error)) {
            return fail(503, "Your items could not be read: " + error);
        }
        found = limitSellLists_.insert_or_assign(caller.steamId, std::move(list)).first;
    }
    LimitSellList& list = found->second;
    if (list.next >= list.ids.size()) {
        limitSellLists_.erase(found);
        json::Value result = finished(0, 0, json::Value::array());
        result.set("done", true);
        result.set("nothingLeftToSell", true);
        return ok(std::move(result));
    }
    const std::size_t take =
        std::min<std::size_t>({kLimitSellPart, list.ids.size() - list.next, static_cast<std::size_t>(need)});
    json::Value ids = json::Value::array();
    for (std::size_t index = 0; index < take; ++index) {
        ids.push_back(list.ids[list.next + index]);
    }
    list.next += take;

    QuickSellPlan plan;
    int status = 400;
    if (!plan_quick_sell_locked(caller, ids, plan, error, status, true)) {
        return fail(status, error);
    }
    // Anything that stopped being sellable since the list was made (sold,
    // traded, put in a storage unit, offered in a trade) is skipped rather
    // than stopping the rest.
    QuickSellPlan sellable = plan;
    sellable.entries.clear();
    for (const QuickSellPlan::Entry& entry : plan.entries) {
        if (entry.ok) {
            sellable.entries.push_back(entry);
        }
    }
    if (sellable.entries.empty() || sellable.totalCents <= 0) {
        json::Value result = finished(0, 0, json::Value::array());
        result.set("done", false);
        return ok(std::move(result));
    }
    const TeamHttpReply sold = run_quick_sell_locked(caller, sellable);
    if (sold.status != 200) {
        return sold;
    }
    json::Value soldIds = json::Value::array();
    for (const QuickSellPlan::Entry& entry : sellable.entries) {
        soldIds.push_back(entry.dbItemId);
    }
    const long long soldCount = static_cast<long long>(sellable.entries.size());
    json::Value result = finished(soldCount, sellable.totalCents, soldIds);
    result.set("done", need - soldCount <= 0);
    if (need - soldCount <= 0) {
        limitSellLists_.erase(caller.steamId);
    }
    return ok(std::move(result));
}

// Staff request: the list of quick sells.
TeamHttpReply AuctionService::act_admin_quicksell_list(const Caller& caller)
{
    const unsigned long long steamId = id_of(caller.params["steamId"]);
    const int limit = static_cast<int>(caller.params["limit"].as_integer(100));
    std::vector<QuickSaleRow> rows;
    if (!repo().list_quick_sales(steamId, limit, rows)) {
        return fail(503, "Quick sell read failed: " + repo().last_error());
    }
    json::Value list = json::Value::array();
    for (const QuickSaleRow& row : rows) {
        json::Value entry = json::Value::object();
        entry.set("saleId", id_text(row.saleId));
        entry.set("steamId", id_text(row.steamId));
        entry.set("playerName", row.playerName);
        entry.set("itemName", row.itemName);
        entry.set("valueCents", row.valueCents);
        entry.set("rateBp", row.rateBp);
        entry.set("paidCents", row.paidCents);
        entry.set("soldAt", row.soldAt);
        list.push_back(std::move(entry));
    }
    json::Value result = json::Value::object();
    result.set("sales", std::move(list));
    const auto totals = [&](long long seconds) {
        long long count = 0;
        long long paid = 0;
        long long value = 0;
        repo().quick_sale_totals(caller.now - seconds, count, paid, value);
        json::Value block = json::Value::object();
        block.set("count", count);
        block.set("paidCents", paid);
        block.set("valueCents", value);
        return block;
    };
    result.set("lastDay", totals(86400));
    result.set("lastWeek", totals(7 * 86400));
    result.set("now", caller.now);
    return ok(std::move(result));
}

}  // namespace cs
