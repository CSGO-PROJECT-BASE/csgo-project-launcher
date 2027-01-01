// ---------------------------------------------------------------------------
// Clearing the inventory out: "inventory/clear", "inventory/clear-by", "inventory/clear-under".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

namespace cs {
namespace bridge {

// Registers the commands for clearing an inventory, all of it or only the cheap
// items.
void register_inventory_clear_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    InventoryPriceCache& prices = context.prices;

    // "Clear items under <amount>": the full clear's little brother, for the
    // player whose backpack is 400 consumer-grade drops. The amount arrives in
    // the DISPLAY currency the page shows prices in and is turned into USD
    // cents here, against the same rate the prices were drawn with, so what
    // the player reads as "$0.50" and what the rule compares are one number.
    //
    // UNPRICED ITEMS ARE NEVER DELETED, whatever the amount: no settled price
    // (or a lookup still running) means the item is kept and counted in
    // `keptUnpriced` / `keptPending` so the page can say so. Locked, equipped,
    // storage units and their contents are spared too (plan_inventory_clear_under).
    //
    // `dryRun` true answers with the plan and touches nothing: that is the
    // preview the page shows before the confirm press. The host deletes
    // first, as with every removal (M19).
    dispatcher.register_command("inventory/clear-under", Thread::Background,
        [&host, &prices](const json::Value& params, Responder responder) {
            const double amount = params["max"].as_number(0.0);
            const bool dryRun = params["dryRun"].as_bool(false);
            const std::string code = trim_copy(params["currency"].as_string());
            const CurrencyDefinition* currency = find_currency(code);
            if (!currency) {
                currency = &display_currency();
            }
            // 7 Oct 2026: an upper limit too. A huge or endless number used to
            // go into a whole-number conversion that has no defined answer.
            if (!(amount > 0.0) || !(amount <= 1000000000.0) || currency->rateFromUsd <= 0.0) {
                responder.fail("Enter an amount above zero.");
                return;
            }
            const long long maxCents = static_cast<long long>(std::llround((amount / currency->rateFromUsd) * 100.0));
            if (maxCents <= 0) {
                responder.fail("That amount is below a cent.");
                return;
            }

            const auto pricer = [&prices](const InventoryItem& item, long long& centsOut) -> int {
                const InventoryPriceCache::Price price = prices.lookup(item);
                if (price.standIn) {
                    return 1;  // 20 Dec 2026: the sheet's stand-in, not the market price yet: kept, like pending
                }
                if (price.known && price.cents > 0) {
                    centsOut = price.cents;
                    return 2;
                }
                return price.pending ? 1 : 0;
            };

            std::vector<int> localIds;
            std::vector<long long> dbItemIds;
            long long valueCents = 0;
            int keptUnpriced = 0;
            int keptPending = 0;
            ActionResult plan;
            host.run_on_state_thread([&]() {
                plan = host.state().plan_inventory_clear_under(maxCents, pricer, localIds, dbItemIds,
                                                               valueCents, keptUnpriced, keptPending);
            });
            if (!plan.success) {
                responder.fail(plan.message);
                return;
            }

            json::Value payload = json::Value::object();
            payload.set("count", static_cast<long long>(localIds.size()));
            payload.set("valueCents", valueCents);
            payload.set("value", format_currency_value(valueCents, *currency));
            payload.set("maxCents", maxCents);
            payload.set("max", format_currency_value(maxCents, *currency));
            payload.set("keptUnpriced", static_cast<long long>(keptUnpriced));
            payload.set("keptPending", static_cast<long long>(keptPending));

            if (dryRun) {
                payload.set("message", localIds.empty()
                    ? "Nothing priced under " + format_currency_value(maxCents, *currency) + "."
                    : std::to_string(localIds.size()) + " item" + (localIds.size() == 1 ? "" : "s") +
                          " worth " + format_currency_value(valueCents, *currency) + " would be deleted.");
                responder.ok(std::move(payload));
                return;
            }
            if (localIds.empty()) {
                responder.fail("Nothing priced under " + format_currency_value(maxCents, *currency) + " to clear.");
                return;
            }
            if (!dbItemIds.empty()) {
                int deleted = 0;
                std::string error;
                if (!host.inventory().delete_items(dbItemIds, "clear_under", deleted, error)) {
                    responder.fail(error.empty() ? "The host refused to clear those items." : error);
                    return;
                }
            }
            ActionResult result;
            host.run_on_state_thread([&]() {
                result = host.state().remove_planned_items(localIds, "Cleared");
            });
            if (!result.success) {
                responder.fail(result.message);
                return;
            }
            std::string message = result.message;
            if (keptUnpriced + keptPending > 0) {
                message += " " + std::to_string(keptUnpriced + keptPending) + " unpriced item" +
                           (keptUnpriced + keptPending == 1 ? " was" : "s were") + " kept.";
            }
            payload.set("message", message);
            responder.ok(std::move(payload));
        });

    /**
     * The filtered clear (9 Oct 2026): the one Clear inventory button. Every
     * filter is optional and ANDed:
     *
     *   types        ["weapons","special","stickers","cases","other"] -- the
     *                inventory page's own type buckets; empty = any
     *   rarities     launcher rarity names ("Mil-Spec"); empty = any
     *   collections  catalog collection names; empty = any
     *   floatMin/Max 0..1, skins only: a non-skin matches only when the range
     *                is the whole [0, 1]
     *   priceMin/Max in `currency` (0 = unbounded); an item whose price is
     *                still being looked up is never deleted; one no source
     *                has a price for is deleted only with includeUnpriced
     *   query        name contains (case-insensitive)
     *   dryRun       the plan only
     *
     * Locked and equipped items, storage units and their contents are
     * always kept (ClientState::plan_inventory_clear_by). Money arithmetic
     * stays here: the page sends an amount and a currency code, never cents.
     */
    dispatcher.register_command("inventory/clear-by", Thread::Background,
        [&host, &prices](const json::Value& params, Responder responder) {
            const auto strings_of = [&params](const char* key) {
                std::vector<std::string> out;
                for (const json::Value& value : params[key].items()) {
                    const std::string text = trim_copy(value.as_string());
                    if (!text.empty()) {
                        out.push_back(text);
                    }
                }
                return out;
            };
            const std::vector<std::string> types = strings_of("types");
            const std::vector<std::string> rarities = strings_of("rarities");
            const std::vector<std::string> collections = strings_of("collections");
            const double floatMin = std::clamp(params["floatMin"].as_number(0.0), 0.0, 1.0);
            const double floatMax = std::clamp(params["floatMax"].as_number(1.0), 0.0, 1.0);
            const bool floatNarrowed = floatMin > 0.0 || floatMax < 1.0;
            const bool includeUnpriced = params["includeUnpriced"].as_bool(false);
            const bool dryRun = params["dryRun"].as_bool(false);
            std::string query = trim_copy(params["query"].as_string());
            std::transform(query.begin(), query.end(), query.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

            const CurrencyDefinition* currency = find_currency(trim_copy(params["currency"].as_string()));
            if (!currency) {
                currency = &display_currency();
            }
            const auto to_cents = [currency](double amount) -> long long {
                if (!(amount > 0.0) || currency->rateFromUsd <= 0.0) {
                    return 0;
                }
                return static_cast<long long>(std::llround((amount / currency->rateFromUsd) * 100.0));
            };
            const long long priceMinCents = to_cents(params["priceMin"].as_number(0.0));
            const long long priceMaxCents = to_cents(params["priceMax"].as_number(0.0));
            const bool priced = priceMinCents > 0 || priceMaxCents > 0;
            if (floatMin > floatMax) {
                responder.fail("The float range is upside down.");
                return;
            }
            if (priceMinCents > 0 && priceMaxCents > 0 && priceMinCents > priceMaxCents) {
                responder.fail("The price range is upside down.");
                return;
            }

            // The inventory page's type buckets, so the dialog and the grid
            // filter agree about what a "case" is.
            const auto bucket_of = [](const InventoryItem& item) -> const char* {
                if (item.rarity == RarityTier::Extraordinary) {
                    return "special";
                }
                switch (effective_item_type(item)) {
                case InventoryItemType::Sticker: return "stickers";
                case InventoryItemType::Case:
                case InventoryItemType::Key: return "cases";
                case InventoryItemType::Skin: return "weapons";
                default: return "other";
                }
            };
            const auto matcher = [&](const InventoryItem& item, long long& centsOut) -> int {
                if (!types.empty() &&
                    std::find(types.begin(), types.end(), bucket_of(item)) == types.end()) {
                    return 0;
                }
                if (!rarities.empty() &&
                    std::find(rarities.begin(), rarities.end(), to_string(item.rarity)) == rarities.end()) {
                    return 0;
                }
                if (!collections.empty() &&
                    std::find(collections.begin(), collections.end(), item.collectionName) == collections.end()) {
                    return 0;
                }
                if (!query.empty()) {
                    std::string name = item.itemName;
                    std::transform(name.begin(), name.end(), name.begin(),
                                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (name.find(query) == std::string::npos) {
                        return 0;
                    }
                }
                const bool isSkin = effective_item_type(item) == InventoryItemType::Skin &&
                                    !cs::is_vanilla_item_name(item.itemName);
                if (floatNarrowed) {
                    if (!isSkin) {
                        return 0;
                    }
                    if (item.floatValue < floatMin || item.floatValue > floatMax) {
                        return 0;
                    }
                }
                const InventoryPriceCache::Price price = prices.lookup(item);
                if (priced && price.standIn) {
                    return 1;  // 20 Dec 2026: never judged on the sheet's stand-in, like pending
                }
                if (price.known && price.cents > 0) {
                    centsOut = price.cents;
                    if (priceMinCents > 0 && price.cents < priceMinCents) {
                        return 0;
                    }
                    if (priceMaxCents > 0 && price.cents > priceMaxCents) {
                        return 0;
                    }
                    return 3;
                }
                if (price.pending) {
                    return 1;  // never deleted while a lookup is in flight
                }
                // No price anywhere. With a price filter it cannot be judged;
                // without one, the player chooses.
                if (priced || !includeUnpriced) {
                    return 2;
                }
                centsOut = 0;
                return 3;
            };

            // ---- SELECT, not clear (18 Oct 2026) -----------------------------
            //
            // The Inventory page's "Select by filter": the same filters, the
            // same matcher, and the answer is the matching items' local ids
            // for the grid to select -- nothing is deleted, whatever else the
            // request says. Unlike a clear it does take equipped items (the
            // selection's own buttons guard those), and locked ones unless
            // `skipLocked`. Without a price range an item still being priced,
            // or with no price at all, still matches: the filter is about
            // what it is, not what it is worth. Storage units (and what is
            // inside them) are never selected, as the grid never shows the
            // contents and a unit takes them with it.
            // `includeUnits` (the Inventory page's standing filter panel, 18 Oct
            // 2026): a storage unit itself may match, as the grid shows units;
            // what is inside one still never does.
            if (params["select"].as_bool(false)) {
                const bool skipLocked = params["skipLocked"].as_bool(true);
                const bool includeUnits = params["includeUnits"].as_bool(false);
                std::vector<std::pair<long long, int>> matched;  // cents, local id
                long long selectedCents = 0;
                long long skippedLocked = 0;
                host.run_on_state_thread([&]() {
                    for (const InventoryItem& item : host.state().sorted_inventory(InventorySort::MostRecent)) {
                        if (is_stored_in_unit(item) || (!includeUnits && is_storage_unit(item))) {
                            continue;
                        }
                        long long cents = 0;
                        const int verdict = matcher(item, cents);
                        if (verdict != 3 && (priced || verdict == 0)) {
                            continue;
                        }
                        if (skipLocked && item.locked) {
                            ++skippedLocked;
                            continue;
                        }
                        selectedCents += cents > 0 ? cents : 0;
                        matched.emplace_back(cents, item.itemId);
                    }
                });
                json::Value ids = json::Value::array();
                for (const auto& entry : matched) {
                    ids.push_back(static_cast<long long>(entry.second));
                }
                std::vector<std::pair<long long, int>> dearest = matched;
                std::sort(dearest.begin(), dearest.end(), [](const auto& l, const auto& r) {
                    return l.first != r.first ? l.first > r.first : l.second < r.second;
                });
                json::Value previewIds = json::Value::array();
                for (std::size_t i = 0; i < dearest.size() && i < 12; ++i) {
                    previewIds.push_back(static_cast<long long>(dearest[i].second));
                }
                json::Value payload = json::Value::object();
                payload.set("count", static_cast<long long>(matched.size()));
                payload.set("valueCents", selectedCents);
                payload.set("value", format_currency_value(selectedCents, *currency));
                payload.set("keptLocked", skippedLocked);
                payload.set("keptEquipped", 0LL);
                payload.set("keptUnpriced", 0LL);
                payload.set("keptPending", 0LL);
                payload.set("itemIds", std::move(ids));
                payload.set("previewIds", std::move(previewIds));
                payload.set("message", matched.empty()
                    ? std::string("Nothing matches those filters.")
                    : std::to_string(matched.size()) + " item" + (matched.size() == 1 ? "" : "s") +
                          " worth " + format_currency_value(selectedCents, *currency) + " match.");
                responder.ok(std::move(payload));
                return;
            }

            std::vector<int> localIds;
            std::vector<long long> dbItemIds;
            long long valueCents = 0;
            int keptLocked = 0, keptEquipped = 0, keptUnpriced = 0, keptPending = 0;
            ActionResult plan;
            host.run_on_state_thread([&]() {
                plan = host.state().plan_inventory_clear_by(matcher, localIds, dbItemIds, valueCents,
                                                            keptLocked, keptEquipped, keptUnpriced, keptPending);
            });
            if (!plan.success) {
                responder.fail(plan.message);
                return;
            }
            json::Value payload = json::Value::object();
            payload.set("count", static_cast<long long>(localIds.size()));
            payload.set("valueCents", valueCents);
            payload.set("value", format_currency_value(valueCents, *currency));
            payload.set("keptLocked", static_cast<long long>(keptLocked));
            payload.set("keptEquipped", static_cast<long long>(keptEquipped));
            payload.set("keptUnpriced", static_cast<long long>(keptUnpriced));
            payload.set("keptPending", static_cast<long long>(keptPending));
            if (dryRun) {
                payload.set("message", localIds.empty()
                    ? "Nothing matches those filters."
                    : std::to_string(localIds.size()) + " item" + (localIds.size() == 1 ? "" : "s") +
                          " worth " + format_currency_value(valueCents, *currency) + " would be deleted.");
                // The dearest of what would go, for the dialog's preview
                // cards (10 Oct 2026): the plan's own ids, valued by the same
                // matcher, dearest first, a dozen at most.
                std::vector<std::pair<long long, int>> dearest;
                if (!localIds.empty()) {
                    const std::set<int> chosen(localIds.begin(), localIds.end());
                    host.run_on_state_thread([&]() {
                        for (const InventoryItem& item : host.state().sorted_inventory(InventorySort::MostRecent)) {
                            if (!chosen.count(item.itemId)) continue;
                            long long cents = 0;
                            matcher(item, cents);
                            dearest.emplace_back(cents, item.itemId);
                        }
                    });
                    std::sort(dearest.begin(), dearest.end(), [](const auto& l, const auto& r) {
                        return l.first != r.first ? l.first > r.first : l.second < r.second;
                    });
                }
                json::Value previewIds = json::Value::array();
                for (std::size_t i = 0; i < dearest.size() && i < 12; ++i) {
                    previewIds.push_back(static_cast<long long>(dearest[i].second));
                }
                payload.set("previewIds", std::move(previewIds));
                responder.ok(std::move(payload));
                return;
            }
            if (localIds.empty()) {
                responder.fail("Nothing matches those filters.");
                return;
            }
            if (!dbItemIds.empty()) {
                int deleted = 0;
                std::string error;
                if (!host.inventory().delete_items(dbItemIds, "clear_by", deleted, error)) {
                    responder.fail(error.empty() ? "The host refused to clear those items." : error);
                    return;
                }
            }
            ActionResult result;
            host.run_on_state_thread([&]() {
                result = host.state().remove_planned_items(localIds, "Cleared");
            });
            if (!result.success) {
                responder.fail(result.message);
                return;
            }
            payload.set("message", result.message);
            responder.ok(std::move(payload));
        });

    dispatcher.register_command("inventory/clear", Thread::Background,
        [&host](const json::Value&, Responder responder) {
            std::vector<int> localIds;
            std::vector<long long> dbItemIds;
            ActionResult plan;
            host.run_on_state_thread([&]() {
                plan = host.state().plan_inventory_clear(localIds, dbItemIds);
            });
            if (!plan.success) {
                responder.fail(plan.message);
                return;
            }
            if (!dbItemIds.empty()) {
                int deleted = 0;
                std::string error;
                if (!host.inventory().delete_items(dbItemIds, "clear", deleted, error)) {
                    responder.fail(error.empty() ? "The host refused to clear your inventory." : error);
                    return;
                }
            }
            ActionResult result;
            host.run_on_state_thread([&]() {
                result = host.state().remove_planned_items(localIds, "Cleared");
            });
            if (!result.success) {
                responder.fail(result.message);
                return;
            }
            json::Value payload = json::Value::object();
            payload.set("message", result.message);
            responder.ok(std::move(payload));
        });
}

}  // namespace bridge
}  // namespace cs
