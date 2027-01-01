// ---------------------------------------------------------------------------
// The inventory grid: "inventory/list", lock, store, retrieve, equip, delete and the like.
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"
#include "item_json.hpp"

namespace cs {
namespace bridge {

// Registers every command the pages can call about the inventory.
void register_inventory_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    InventoryPricing& pricing = context.pricing;
    InventoryPriceCache& prices = context.prices;
    ItemImageResolver& images = context.images;
    const auto stickers_json = make_stickers_json(pricing, images);

    // -- inventory ----------------------------------------------------------
    //
    // The whole list crosses in one read, not a page at a time, and the page
    // virtualises it. That is deliberate: the sort is a total order computed
    // natively (ClientState::sorted_inventory), so paging it across the bridge
    // would mean either re-sorting per request or sending an index the page
    // could get wrong. A thousand items of metadata is tens of kilobytes; the
    // expensive parts -- artwork and prices -- are fetched separately and only
    // for what is on screen.

    const auto sort_from_name = [](const std::string& name) {
        if (name == "float") return InventorySort::FloatValue;
        if (name == "rarity") return InventorySort::Rarity;
        if (name == "collection") return InventorySort::Collection;
        return InventorySort::MostRecent;
    };

    dispatcher.register_command("inventory/list", Thread::Caller,
        [&host, &pricing, &prices, &images, sort_from_name, stickers_json](
            const json::Value& params, Responder responder) {
            json::Value result = json::Value::object();
            const PlayerProfile* player = host.state().current_player();
            if (player == nullptr) {
                result.set("signedIn", false);
                result.set("items", json::Value::array());
                responder.ok(std::move(result));
                return;
            }

            const InventorySort sort = sort_from_name(params["sort"].as_string());
            std::vector<InventoryItem> items = host.state().sorted_inventory(sort);

            // The name filter, the one rule the classic page keeps outside
            // sorted_inventory. Applied here so "12 items" and the grid can
            // never disagree about what matched.
            const std::string filter = lower_copy(trim_copy(params["filter"].as_string()));
            if (!filter.empty()) {
                items.erase(std::remove_if(items.begin(), items.end(),
                                           [&filter](const InventoryItem& item) {
                                               return lower_copy(item.itemName).find(filter) ==
                                                      std::string::npos;
                                           }),
                            items.end());
            }

            // ---- what is inside the storage units -------------------------
            //
            // sorted_inventory deliberately leaves stored items OUT of the
            // grid: the unit holds them and the unit is what the grid shows.
            // The consequence nobody had accounted for is that their value
            // left with them -- a player who put four knives away saw a total
            // that said their inventory was worth nothing, and a Storage Unit
            // card with no hint of what was in it.
            //
            // So the contents are gathered here, keyed by the unit's LOCAL
            // item id, which is what `casketId` holds (see the rebind in
            // apply_db_inventory: casketId is remapped to the unit's local id
            // whenever ids move). Gathered from the player's own inventory
            // rather than from the grid, because the grid is exactly the list
            // these are missing from.
            std::unordered_map<int, std::vector<const InventoryItem*>> storedByUnit;
            std::vector<InventoryItem> storedItems;
            for (const InventoryItem& item : player->inventory) {
                if (is_stored_in_unit(item)) {
                    storedByUnit[static_cast<int>(item.casketId)].push_back(&item);
                    storedItems.push_back(item);
                }
            }

            // Queue lookups for anything the local tables cannot price. Cheap
            // to repeat: already-known and already-queued items are skipped.
            //
            // Stored items are queued too, and they have to be: nothing else
            // ever asks for them. They are absent from every list the page
            // draws, so before this their prices were never requested and a
            // unit's total would have sat at "pending" forever.
            prices.request(items);
            prices.request(storedItems);

            // Sorting by VALUE is not one of ClientState's modes, because
            // ClientState does not know what anything is worth -- the price
            // cache does. So it is applied here, after the native sort has
            // already produced a total order, and it stays native for the same
            // reason every other rule does: the page must not be the thing
            // deciding what an item is worth.
            //
            // std::stable_sort, so items that are not priced YET keep the
            // order the sort above gave them instead of shuffling as each
            // lookup lands.
            if (params["sort"].as_string() == "value") {
                // What an item is worth FOR THE SORT: its own price, plus --
                // for a storage unit -- everything inside it, the same sum the
                // card's badge and the grand total below use. Without this a
                // unit sorted on the price of the empty box, so four knives
                // put away dropped from the top of the grid to the bottom of
                // it. A unit is "known" only when every one of its contents
                // is: a partial total is not a total.
                const auto worth = [&prices, &storedByUnit](const InventoryItem& item) {
                    InventoryPriceCache::Price price = prices.lookup(item);
                    if (!is_storage_unit(item)) {
                        return price;
                    }
                    const auto contents = storedByUnit.find(item.itemId);
                    if (contents == storedByUnit.end() || contents->second.empty()) {
                        return price;
                    }
                    // The box itself is worth next to nothing and its own
                    // lookup may still be pending; the contents decide, and
                    // the box's own price rides along when it is known -- the
                    // same sum the trade composer sorts on.
                    InventoryPriceCache::Price total;
                    total.known = true;
                    total.cents = price.known ? price.cents : 0;
                    for (const InventoryItem* stored : contents->second) {
                        const InventoryPriceCache::Price storedPrice = prices.lookup(*stored);
                        if (!storedPrice.known) {
                            total.known = false;
                            break;
                        }
                        total.cents += storedPrice.cents;
                    }
                    return total;
                };
                // SPEED: each item is valued ONCE, then the sort compares the
                // saved figures. Valuing inside the comparison looked every
                // item up some twenty times over (two lookups per comparison),
                // on the window thread. Same order as before.
                std::vector<InventoryPriceCache::Price> worths;
                worths.reserve(items.size());
                for (const InventoryItem& item : items) {
                    worths.push_back(worth(item));
                }
                std::vector<std::size_t> order(items.size());
                for (std::size_t index = 0; index < order.size(); ++index) {
                    order[index] = index;
                }
                std::stable_sort(order.begin(), order.end(),
                                 [&worths](std::size_t left, std::size_t right) {
                                     const InventoryPriceCache::Price& a = worths[left];
                                     const InventoryPriceCache::Price& b = worths[right];
                                     // An unpriced item sorts last rather than
                                     // as zero: "not valued yet" is not "worthless".
                                     if (a.known != b.known) {
                                         return a.known;
                                     }
                                     return a.cents > b.cents;
                                 });
                std::vector<InventoryItem> sorted;
                sorted.reserve(items.size());
                for (const std::size_t index : order) {
                    sorted.push_back(std::move(items[index]));
                }
                items = std::move(sorted);
            }

            const std::string currencyCode = params["currency"].as_string();
            const CurrencyDefinition* currency = find_currency(currencyCode);
            if (currency == nullptr) {
                currency = find_currency("USD");
            }

            json::Value rows = json::Value::array();
            long long totalCents = 0;
            int pendingPrices = 0;
            for (const InventoryItem& item : items) {
                json::Value row = json::Value::object();
                row.set("id", item.itemId);
                // The shared database's id (0 for a local-only item), which is
                // what the not-for-trade list is keyed by -- the page marks
                // cards by it and sends it back on trade/no-offers-set.
                row.set("dbItemId", item.dbItemId);
                // Registered so the page can ask for artwork by key, the same
                // way it does for a trade partner's items -- one path for all
                // three places items come from.
                images.remember(item);
                row.set("artKey", ItemImageResolver::cache_key(item));
                row.set("name", item.itemName);
                row.set("collection", item.collectionName);
                row.set("rarity", to_string(item.rarity));
                // 9 Oct 2026: for the filtered clear's type facet
                // (Skin, Sticker, Case, Key, Agent, Graffiti, MusicKit).
                row.set("itemType", to_string(effective_item_type(item)));
                row.set("locked", item.locked);
                // M38: where it is equipped ("T", "CT") and whether the
                // launcher can equip it at all, and for which teams. The page
                // draws the badge from the first and offers the buttons from
                // the second.
                {
                    json::Value equipped = json::Value::array();
                    if (cs::is_equipped_for_team(item, cs::kLoadoutTeamT)) {
                        equipped.push_back(json::Value(std::string("T")));
                    }
                    if (cs::is_equipped_for_team(item, cs::kLoadoutTeamCT)) {
                        equipped.push_back(json::Value(std::string("CT")));
                    }
                    row.set("equipped", std::move(equipped));
                    cs::LoadoutSlotInfo slot;
                    const bool equippable = cs::loadout_slot_for_item(item, slot) && item.casketId == 0;
                    json::Value canEquip = json::Value::object();
                    canEquip.set("t", equippable && slot.terrorist);
                    canEquip.set("ct", equippable && slot.counterTerrorist);
                    row.set("canEquip", std::move(canEquip));
                }
                // StatTrak and Souvenir are separate market items, and the
                // classic card labels them so they cannot be mistaken for the
                // plain version at a glance.
                row.set("statTrak", item.statTrakCount >= 0);
                row.set("statTrakKills", item.statTrakCount >= 0 ? item.statTrakCount : 0);
                row.set("souvenir", item.souvenir);
                row.set("nameTag", item.nameTag);

                // A vanilla knife or a stickered stock gun is a Skin by type
                // and has no finish: no float, no wear, no pattern to draw.
                const bool isSkin = effective_item_type(item) == InventoryItemType::Skin
                    && !cs::is_vanilla_item_name(item.itemName);
                row.set("isSkin", isSkin);
                if (isSkin) {
                    row.set("floatValue", static_cast<double>(item.floatValue));
                    row.set("wear", wear_name_for_float(item.floatValue));
                    // The same derivation the GC file writer uses, so the
                    // number matches the pattern the game actually renders.
                    row.set("pattern", item.paintSeed > 0 ? item.paintSeed
                                                          : (item.itemId % 1000) + 1);
                } else {
                    row.set("floatValue", json::Value());
                    row.set("wear", json::Value());
                    row.set("pattern", json::Value());
                }

                // Named and drawable, not bare kit ids -- see stickers_json.
                row.set("stickers", stickers_json(item));

                // Blue-gem tier, for the seeds the pattern sheet prices at a
                // premium. 0 for everything else, which is almost everything.
                {
                    // 8 Nov 2026: every pattern skin in pattern_tiers.tsv, not only blue gems,
                    // and what the special version is called, for the badge's hover text.
                    const InventoryPricing::PatternTier patternTier = pricing.pattern_tier_info(item);
                    row.set("patternTier", patternTier.tier);
                    row.set("patternLabel", patternTier.label);
                }

                const InventoryPriceCache::Price price = prices.lookup(item);
                row.set("priceKnown", price.known);
                row.set("pricePending", price.pending);
                if (price.known && price.cents > 0) {
                    row.set("priceCents", price.cents);
                    row.set("price", currency ? format_currency_value(price.cents, *currency)
                                              : format_usd_cents(price.cents));
                    totalCents += price.cents;
                } else {
                    // null, not 0. A price still being looked up and an item
                    // with no market price are different things, and neither
                    // is "worth nothing".
                    row.set("priceCents", json::Value());
                    row.set("price", json::Value());
                }
                if (!price.known) {
                    ++pendingPrices;
                }

                // ---- a storage unit's contents, as a number --------------
                //
                // Sent on every row so the page never has to ask what kind of
                // item this is: 0 stored on something that is not a unit reads
                // the same as an empty unit, and neither draws anything.
                //
                // `storedValueCents` is null rather than 0 while any of the
                // contents are still being priced, for the same reason a
                // single item's price is: a partial total presented as a total
                // is a wrong number, and "worth nothing" is not "not valued
                // yet". `storedPending` is what lets the card say which.
                if (is_storage_unit(item)) {
                    const auto contents = storedByUnit.find(item.itemId);
                    long long storedCents = 0;
                    int storedPending = 0;
                    int storedCount = 0;
                    if (contents != storedByUnit.end()) {
                        storedCount = static_cast<int>(contents->second.size());
                        for (const InventoryItem* stored : contents->second) {
                            const InventoryPriceCache::Price storedPrice = prices.lookup(*stored);
                            if (storedPrice.known) {
                                storedCents += storedPrice.cents;
                            } else {
                                ++storedPending;
                            }
                        }
                    }
                    row.set("storedCount", storedCount);
                    row.set("storedPending", storedPending);
                    if (storedCount > 0 && storedPending == 0) {
                        row.set("storedValueCents", storedCents);
                        row.set("storedValue",
                                currency ? format_currency_value(storedCents, *currency)
                                         : format_usd_cents(storedCents));
                    } else {
                        row.set("storedValueCents", json::Value());
                        row.set("storedValue", json::Value());
                    }
                    // The unit's contents ARE part of what this player owns.
                    // A grand total that stops at the lid is a total that goes
                    // down when you tidy up.
                    totalCents += storedCents;
                    pendingPrices += storedPending;
                } else {
                    row.set("storedCount", 0);
                    row.set("storedPending", 0);
                    row.set("storedValueCents", json::Value());
                    row.set("storedValue", json::Value());
                }

                rows.push_back(std::move(row));
            }

            result.set("signedIn", true);
            result.set("items", std::move(rows));
            result.set("totalCents", totalCents);
            result.set("total", currency ? format_currency_value(totalCents, *currency)
                                         : format_usd_cents(totalCents));
            result.set("pendingPrices", pendingPrices);
            result.set("currency", currency ? currency->code : std::string("USD"));
            // The whole inventory, before the filter -- so the page can say
            // "no items match" rather than "your inventory is empty".
            result.set("ownedTotal", static_cast<long long>(player->inventory.size()));
            responder.ok(std::move(result));
        });

    /**
     * Artwork for the items the page is actually showing, asked for BY KEY.
     *
     * Keys are opaque and are only ever ones this process handed out, so the
     * page cannot ask for artwork for an item it was never shown. That also
     * means one command covers all three sources -- your inventory, a trade
     * partner's, and the items attached to an offer.
     *
     * Separate from the lists, and asked a screenful at a time, because the
     * FIRST call resolves a multi-megabyte item sheet over the network.
     * Bundling that into a list would have made the grid wait on it before
     * drawing anything.
     */
    /**
     * Who has held an item: the present holder and the chain of hands before
     * them, newest first, for the 3D preview's ownership strip. The host
     * answers for any item id it knows -- as public as the item is on a
     * profile or in a trade -- and the launcher adds nothing of its own.
     */
    dispatcher.register_command("items/history", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            const unsigned long long dbItemId =
                static_cast<unsigned long long>(params["dbItemId"].as_integer(0));
            if (dbItemId == 0) {
                responder.fail("That item has no host record.");
                return;
            }
            InventoryRepository::ItemOwnership ownership;
            std::string error;
            if (!host.inventory().load_item_ownership(dbItemId, ownership, error)) {
                responder.fail(error.empty() ? "The item's history is unavailable." : error);
                return;
            }
            const auto player_json = [](unsigned long long steamId, const std::string& name) {
                json::Value player = json::Value::object();
                player.set("steamId", steamId == 0 ? std::string() : std::to_string(steamId));
                player.set("name", name);
                return player;
            };
            json::Value result = json::Value::object();
            result.set("owner", player_json(ownership.currentOwner, ownership.currentOwnerName));
            result.set("deleted", ownership.deleted);
            json::Value rows = json::Value::array();
            for (const InventoryRepository::OwnershipRecord& record : ownership.history) {
                json::Value row = json::Value::object();
                row.set("historyId", static_cast<long long>(record.historyId));
                row.set("to", player_json(record.newOwner, record.newOwnerName));
                row.set("fromSteamId", record.previousOwner == 0 ? std::string()
                                                                 : std::to_string(record.previousOwner));
                row.set("at", static_cast<long long>(record.changedAt));
                row.set("reason", record.reason);
                rows.push_back(std::move(row));
            }
            result.set("history", std::move(rows));
            responder.ok(std::move(result));
        });

    // Every currency the launcher offers, so the page renders the picker from
    // the same list the conversion uses.
    dispatcher.register_command("inventory/currencies", Thread::Caller,
        [](const json::Value&, Responder responder) {
            json::Value rows = json::Value::array();
            for (const CurrencyDefinition& currency : supported_currencies()) {
                json::Value row = json::Value::object();
                row.set("code", currency.code);
                row.set("name", currency.name);
                row.set("symbol", currency.symbol);
                rows.push_back(std::move(row));
            }
            json::Value result = json::Value::object();
            result.set("currencies", std::move(rows));
            responder.ok(std::move(result));
        });

    // Locking an item is what makes Clear Inventory spare it.
    dispatcher.register_command("inventory/lock", Thread::Caller,
        [&host](const json::Value& params, Responder responder) {
            const long long itemId = params["itemId"].as_integer(0);
            if (itemId <= 0) {
                responder.fail("That item could not be identified.");
                return;
            }
            const ActionResult result = host.state().toggle_item_locked(static_cast<int>(itemId));
            if (!result.success) {
                responder.fail(result.message.empty() ? "That item could not be locked."
                                                      : result.message);
                return;
            }
            json::Value payload = json::Value::object();
            payload.set("message", result.message);
            responder.ok(std::move(payload));
        });

    // 18 Oct 2026: lock or unlock a whole selection, one persist. `locked`
    // says which -- not a toggle, so a mixed selection ends up all one way.
    dispatcher.register_command("inventory/lock-many", Thread::Caller,
        [&host](const json::Value& params, Responder responder) {
            std::vector<int> itemIds;
            for (const json::Value& id : params["itemIds"].items()) {
                if (id.as_integer(0) > 0) {
                    itemIds.push_back(static_cast<int>(id.as_integer(0)));
                }
            }
            if (itemIds.empty()) {
                responder.fail("Nothing selected.");
                return;
            }
            const ActionResult result = host.state().set_items_locked(itemIds, params["locked"].as_bool(true));
            if (!result.success) {
                responder.fail(result.message.empty() ? "Those items could not be locked." : result.message);
                return;
            }
            json::Value payload = json::Value::object();
            payload.set("message", result.message);
            responder.ok(std::move(payload));
        });

    // Storage units from the launcher (9 Oct 2026): put items in, take items
    // out. State only, like equip -- the persist rewrites the game file and
    // pushes the membership to the host. Refused while the game runs.
    dispatcher.register_command("inventory/store", Thread::Caller,
        [&host, &dispatcher](const json::Value& params, Responder responder) {
            const long long unitId = params["unitId"].as_integer(0);
            std::vector<int> itemIds;
            for (const json::Value& id : params["itemIds"].items()) {
                if (id.as_integer(0) > 0) {
                    itemIds.push_back(static_cast<int>(id.as_integer(0)));
                }
            }
            if (unitId <= 0 || itemIds.empty()) {
                responder.fail("Pick the items and the storage unit.");
                return;
            }
            const ActionResult result = host.state().store_items_in_unit(itemIds, static_cast<int>(unitId));
            if (!result.success) {
                responder.fail(result.message.empty() ? "Those items could not be stored." : result.message);
                return;
            }
            json::Value payload = json::Value::object();
            payload.set("message", result.message);
            responder.ok(std::move(payload));
            dispatcher.emit("inventory.changed");
        });

    // `dbItemIds` (the rows the popover shows) and/or `itemIds` (local ids);
    // both empty takes everything out.
    dispatcher.register_command("inventory/retrieve", Thread::Caller,
        [&host, &dispatcher](const json::Value& params, Responder responder) {
            const long long unitId = params["unitId"].as_integer(0);
            std::vector<long long> dbItemIds;
            for (const json::Value& id : params["dbItemIds"].items()) {
                if (id.as_integer(0) > 0) {
                    dbItemIds.push_back(id.as_integer(0));
                }
            }
            std::vector<int> itemIds;
            for (const json::Value& id : params["itemIds"].items()) {
                if (id.as_integer(0) > 0) {
                    itemIds.push_back(static_cast<int>(id.as_integer(0)));
                }
            }
            if (unitId <= 0) {
                responder.fail("That storage unit could not be identified.");
                return;
            }
            const ActionResult result =
                host.state().retrieve_items_from_unit(static_cast<int>(unitId), dbItemIds, itemIds);
            if (!result.success) {
                responder.fail(result.message.empty() ? "Those items could not be taken out." : result.message);
                return;
            }
            json::Value payload = json::Value::object();
            payload.set("message", result.message);
            responder.ok(std::move(payload));
            dispatcher.emit("inventory.changed");
        });

    // M38 (2026-09-11): equip from the launcher. team is "T", "CT", "both" or
    // "none" (unequip). State only -- the persist that follows rewrites the
    // game file and pushes to the host, which stores it in player_loadouts.
    dispatcher.register_command("inventory/equip", Thread::Caller,
        [&host](const json::Value& params, Responder responder) {
            const long long itemId = params["itemId"].as_integer(0);
            const std::string team = params["team"].as_string();
            if (itemId <= 0) {
                responder.fail("That item could not be identified.");
                return;
            }
            if (team != "T" && team != "CT" && team != "both" && team != "none") {
                responder.fail("Pick T, CT, both or none.");
                return;
            }
            const ActionResult result = host.state().set_item_equipped(
                static_cast<int>(itemId), team == "T" || team == "both", team == "CT" || team == "both",
                team == "none");
            if (!result.success) {
                responder.fail(result.message.empty() ? "That item could not be equipped." : result.message);
                return;
            }
            json::Value payload = json::Value::object();
            payload.set("message", result.message);
            responder.ok(std::move(payload));
        });

    // FLOAT MEDALS (2026-09-06). Which of this player's skins are the No.1,
    // No.2 and No.3 lowest float of that exact skin across every player on
    // the host. The host ranks (InventoryRepository::float_ranks -- the
    // rule lives there, not here and not in TypeScript); this command only
    // translates the host's row ids into the grid's local ids, on the state
    // thread, because the mapping is the state's. Ranks 1-3 only: an item
    // with no entry has no medal, and the page draws nothing for it.
    //
    // Background thread: it is a host round trip (8s worst case) and the grid
    // must not wait on it -- the cards render without medals and gain them
    // when the answer lands.
    dispatcher.register_command("inventory/float-ranks", Thread::Background,
        [&host](const json::Value&, Responder responder) {
            std::vector<InventoryRepository::FloatRank> ranks;
            std::string error;
            if (!host.inventory().float_ranks(ranks, error)) {
                responder.fail(error.empty() ? "The host did not answer." : error);
                return;
            }
            std::unordered_map<long long, int> localIdByRow;
            host.run_on_state_thread([&]() {
                for (const InventoryItem& item : host.state().sorted_inventory(InventorySort::MostRecent)) {
                    if (item.dbItemId > 0) {
                        localIdByRow.emplace(item.dbItemId, item.itemId);
                    }
                }
            });
            json::Value list = json::Value::array();
            for (const auto& rank : ranks) {
                const auto found = localIdByRow.find(rank.dbItemId);
                if (found == localIdByRow.end()) {
                    // A row this launcher has not adopted yet (a mint still
                    // binding, a trade just landed). It gets its medal on the
                    // next inventory.changed, which is when the page asks again.
                    continue;
                }
                json::Value row = json::Value::object();
                row.set("id", found->second);
                row.set("rank", rank.rank);
                row.set("contenders", rank.contenders);
                // 8 Nov 2026: 1 to 3 for the highest floats (the cracked medal), else 0.
                row.set("worstRank", rank.worstRank);
                list.push_back(std::move(row));
            }
            json::Value payload = json::Value::object();
            payload.set("ranks", std::move(list));
            responder.ok(std::move(payload));
        });

    // Deleting is permanent and reaches the in-game inventory, so the page
    // must ask twice -- and the SECOND press is what arrives here. The native
    // side does not track an armed state; a command that deletes is a command
    // that deletes.
    //
    // M19: THE HOST DELETES FIRST. A save can no longer remove a row, so a
    // launcher that dropped its copies without asking would see them come
    // straight back on the next sync. The plan (which local items, which
    // rows) is computed on the state thread, the host is asked on this
    // background thread, and only a host that said yes leads to the local
    // removal. Rows the host has never heard of (dbItemId 0) need no asking.
    dispatcher.register_command("inventory/delete", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            std::unordered_set<int> ids;
            for (const json::Value& id : params["itemIds"].items()) {
                const long long value = id.as_integer(0);
                if (value > 0) {
                    ids.insert(static_cast<int>(value));
                }
            }
            if (ids.empty()) {
                responder.fail("Select at least one item first.");
                return;
            }
            std::vector<int> localIds;
            std::vector<long long> dbItemIds;
            ActionResult plan;
            host.run_on_state_thread([&]() {
                plan = host.state().plan_item_removal(ids, localIds, dbItemIds);
            });
            if (!plan.success) {
                responder.fail(plan.message);
                return;
            }
            if (!dbItemIds.empty()) {
                int deleted = 0;
                std::string error;
                if (!host.inventory().delete_items(dbItemIds, "delete", deleted, error)) {
                    responder.fail(error.empty() ? "The host refused to delete those items." : error);
                    return;
                }
            }
            ActionResult result;
            host.run_on_state_thread([&]() {
                result = host.state().remove_planned_items(localIds, "Deleted");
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
