// ---------------------------------------------------------------------------
// The Sticker Studio: "studio/sticker-search", "inventory/craft".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"
#include "item_json.hpp"

namespace cs {
namespace bridge {

// Registers the commands for the Sticker Studio.
void register_sticker_studio_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    GameProcess& game = context.game;
    InventoryPricing& pricing = context.pricing;
    ItemImageResolver& images = context.images;
    SessionOps& session = context.session;
    const auto stickers_json = make_stickers_json(pricing, images);

    /**
     * The sticker studio's shop (6 Nov 2026): every sticker in the catalog,
     * searchable, with the price sheet's figure -- what Make craft pays for
     * a sticker the player does not own.
     *
     *   query   ranked search over the catalog's stickers (the same ranking
     *           every other name search uses), at most `limit` rows, each
     *           with its artwork key; absent or empty means no search
     *   names   exact catalog names to price (the tray's own stickers, so a
     *           tile whose copies are all placed can offer another one);
     *           no artwork, the tray has it
     *
     * Answers { items: [{ name, kit, rarity, price, priceCents, artKey }],
     *           wallet, walletCents, signedIn, truncated }. The price is the
     * sheet's figure, or the flat kUnpricedStickerCents for a sticker the
     * sheet cannot value (sticker_sale_cents), so every sticker found is for
     * sale. The kit is the catalog's number for the sticker (its defIndex),
     * which is what the host sells by.
     *
     * Thread::Background: the search scans the catalog.
     */
    dispatcher.register_command("studio/sticker-search", Thread::Background,
        [&host, &pricing, &images](const json::Value& params, Responder responder) {
            const std::string query = trim_copy(params["query"].as_string());
            const long long limit = std::clamp<long long>(params["limit"].as_integer(48), 1, 200);
            const CurrencyDefinition& currency = display_currency();

            json::Value result = json::Value::object();
            bool signedIn = false;
            long long walletCents = 0;
            host.run_on_state_thread([&]() {
                if (const PlayerProfile* current = host.state().current_player()) {
                    signedIn = true;
                    walletCents = current->walletBalanceCents;
                }
            });
            result.set("signedIn", signedIn);
            set_money(result, "wallet", walletCents, currency);
            result.set("money", currency_json(currency));

            const auto is_sticker = [](const cs::ItemCatalogEntry& entry) {
                return entry.collection == std::string_view("Stickers") && entry.defIndex > 0;
            };
            // 20 Dec 2026: the studio's weekly prices, refreshed at most every ten minutes.
            host.inventory().refresh_shop_prices();
            const auto row_for = [&host, &pricing, &images, &currency](const cs::ItemCatalogEntry& entry, bool withArt) {
                json::Value row = json::Value::object();
                const std::string name(entry.name);
                row.set("name", name);
                row.set("kit", static_cast<long long>(entry.defIndex));
                row.set("rarity", to_string(entry.rarity));
                // What the host charges (mint_sticker), from the one shared
                // definition, so the tag on the tile and the receipt cannot
                // disagree.
                // 20 Dec 2026: this week's studio price, else the old one.
                set_money(row, "price", host.inventory().studio_sticker_cents(name, pricing.sheet_cents_for_key(name)),
                          currency);
                std::string artKey;
                if (withArt) {
                    // The same path every other item picture takes: the key
                    // of the row a grant would insert, built and thrown away.
                    GrantSpec preview;
                    preview.catalogName = name;
                    preview.quantity = 1;
                    std::vector<InventoryItem> previewItems;
                    std::string previewError;
                    if (build_grant_items(preview, previewItems, previewError) && !previewItems.empty()) {
                        images.remember(previewItems.front());
                        artKey = ItemImageResolver::cache_key(previewItems.front());
                    }
                }
                row.set("artKey", artKey);
                return row;
            };

            json::Value rows = json::Value::array();
            std::unordered_set<std::string> seen;
            for (const json::Value& value : params["names"].items()) {
                const std::string name = trim_copy(value.as_string());
                const auto found = catalog_by_exact_name().find(name);
                if (name.empty() || found == catalog_by_exact_name().end() || !is_sticker(*found->second) ||
                    !seen.insert(name).second) {
                    continue;
                }
                rows.push_back(row_for(*found->second, false));
            }

            bool truncated = false;
            if (!query.empty()) {
                const auto matches = host.state().catalog_matches_for_query(
                    query, ClientState::CatalogFilter::ExcludeContainers, std::numeric_limits<int>::max());
                long long shown = 0;
                for (const cs::ItemCatalogEntry* entry : matches) {
                    if (!is_sticker(*entry)) {
                        continue;
                    }
                    if (!seen.insert(std::string(entry->name)).second) {
                        continue;
                    }
                    if (shown >= limit) {
                        truncated = true;
                        break;
                    }
                    rows.push_back(row_for(*entry, true));
                    ++shown;
                }
            }
            result.set("items", std::move(rows));
            result.set("truncated", truncated);
            responder.ok(std::move(result));
        });

    /**
     * The sticker studio's Make craft (21 Oct 2026). The page composed a
     * craft in the 3D view -- up to ten sticker items placed on one of the
     * player's guns -- and this puts it on in ONE host transaction
     * (InventoryManager::craft_stickers): every sticker goes on and every
     * sticker item is used up, or nothing happens. Nothing is applied one at
     * a time, so no sticker is wasted on a craft that stops half way.
     *
     *   itemId      the gun's local id
     *   stickers    [{ slot, kit, placement?, stickerItemId (local) }]
     *               or, 6 Nov 2026, [{ slot, kit, placement?, buy: { name } }]
     *               for a sticker the player does not own: bought from the
     *               host at the sheet's price (mint_sticker) just before the
     *               craft, from the wallet
     *   scrape      [slot]: stickers already on the gun that come off in the
     *               same transaction -- destroyed, as scraping does in game.
     *               A scraped slot may take a new sticker; a craft may only scrape.
     *   requestKey  the page's key for this composition (see
     *               purchase_unit_uid): the bought units' idempotency keys are
     *               made from it, so pressing Make craft again after a lost
     *               answer is the same purchase to the host, not a second one
     *
     * TWO HOST TRANSACTIONS when something is bought: the purchase, then the
     * craft. If the craft is refused after the purchase went through, the
     * stickers are the player's -- they are in the inventory and nothing was
     * charged twice -- and the answer says so with `crafted: false` and the
     * bought items by slot (`bought`), so the studio keeps them on the gun as
     * owned stickers and a second Make craft does not buy them again.
     *
     * Refused while the game runs, like a trade-up: a craft changes an item
     * the running game already knows, and csgo_gc does not adopt a launcher
     * change to a known item mid-session (RefreshFromFile), so it would show
     * up one restart late and look lost until then. The gun and the stickers
     * are checked here against the launcher's copy (ownership, a gun, free
     * slots, sticker kits, the wallet) and again by the host under its locks;
     * the host's reason comes back verbatim when it says no.
     */
    dispatcher.register_command("inventory/craft", Thread::Background,
        [&host, &game, &dispatcher, &pricing, stickers_json](const json::Value& params, Responder responder) {
            if (game.running()) {
                responder.fail("Close the game first. A craft made from the launcher goes on its copy of your "
                               "inventory, and a running game holds its own.");
                return;
            }
            const int weaponId = static_cast<int>(params["itemId"].as_integer(0));
            const std::string requestKey = trim_copy(params["requestKey"].as_string());
            if (!requestKey.empty() && !valid_request_key(requestKey)) {
                responder.fail("The craft request was not valid. Close the studio and try again.");
                return;
            }
            struct Pick {
                int slot = -1;
                int stickerLocalId = 0;
                int kit = 0;
                StickerPlacement placement;
                // A sticker to buy first (6 Nov 2026): the catalog name the
                // page sent, resolved below to the kit the host sells by and
                // the sheet price the pre-check adds up; `uid` is the unit's
                // idempotency key once the purchase is composed.
                bool buy = false;
                std::string buyName;
                long long buyPriceCents = 0;
                long long shownCents = 0;  // 20 Dec 2026: the price the tile showed (buy.priceCents)
                std::string uid;
            };
            std::vector<Pick> picks;
            for (const json::Value& entry : params["stickers"].items()) {
                Pick pick;
                pick.slot = static_cast<int>(entry["slot"].as_integer(-1));
                pick.stickerLocalId = static_cast<int>(entry["stickerItemId"].as_integer(0));
                pick.kit = static_cast<int>(entry["kit"].as_integer(0));
                const json::Value& buy = entry["buy"];
                if (buy.is_object()) {
                    pick.buy = true;
                    pick.buyName = trim_copy(buy["name"].as_string());
                    pick.shownCents = buy["priceCents"].as_integer(0);
                }
                const json::Value& where = entry["placement"];
                if (where.is_object()) {
                    char text[128];
                    std::snprintf(text, sizeof(text), "%.4f:%.4f:%.4f:%.4f", where["across"].as_number(0.0),
                                  where["up"].as_number(0.0), where["rotate"].as_number(0.0), where["size"].as_number(1.0));
                    if (!parse_sticker_placement_values(text, pick.placement)) {
                        responder.fail("One of the placements is not a number.");
                        return;
                    }
                }
                picks.push_back(pick);
            }
            std::vector<int> scrapeSlots;
            for (const json::Value& slot : params["scrape"].items()) {
                scrapeSlots.push_back(static_cast<int>(slot.as_integer(-1)));
            }
            if (weaponId <= 0 || (picks.empty() && scrapeSlots.empty())) {
                responder.fail("Place or scrape off at least one sticker first.");
                return;
            }
            if (picks.size() > static_cast<std::size_t>(kGcStickerSlots)) {
                responder.fail("A gun holds at most ten stickers.");
                return;
            }

            // The stickers to buy: the name picks the catalog entry, the
            // entry's defIndex is the kit the host sells by, and the sheet
            // prices the name (or the flat price stands in, sticker_sale_cents).
            // All three are checked again by the host; this is the pre-check
            // that refuses an unknown sticker without a round trip, and adds
            // up what the wallet must cover.
            long long buyTotalCents = 0;
            std::size_t buyCount = 0;
            for (Pick& pick : picks) {
                if (!pick.buy) {
                    continue;
                }
                const auto found = catalog_by_exact_name().find(pick.buyName);
                if (pick.buyName.empty() || found == catalog_by_exact_name().end() ||
                    found->second->collection != std::string_view("Stickers") || found->second->defIndex <= 0) {
                    responder.fail("The launcher does not know a sticker called '" + pick.buyName + "'.");
                    return;
                }
                if (pick.kit != 0 && pick.kit != found->second->defIndex) {
                    responder.fail(pick.buyName + " is not the sticker that was placed. Reopen the studio and try again.");
                    return;
                }
                pick.kit = found->second->defIndex;
                // 20 Dec 2026: this week's studio price; the host is sent the
                // price the tile showed (buy.priceCents) and refuses a higher one.
                pick.buyPriceCents = host.inventory().studio_sticker_cents(
                    pick.buyName, pricing.sheet_cents_for_key(pick.buyName));
                if (pick.shownCents <= 0) {
                    pick.shownCents = pick.buyPriceCents;  // an older screen: this launcher's own figure
                }
                buyTotalCents += pick.buyPriceCents;
                ++buyCount;
            }

            // The launcher's own reading of the request, on the state thread.
            std::vector<InventoryRepository::CraftSticker> stickers;
            long long weaponDbId = 0;
            std::string weaponName;
            std::string problem;
            long long walletCents = 0;
            host.run_on_state_thread([&]() {
                if (const PlayerProfile* current = host.state().current_player()) {
                    walletCents = current->walletBalanceCents;
                }
                const std::vector<InventoryItem> inventory = host.state().active_inventory_snapshot();
                const InventoryItem* weapon = nullptr;
                for (const InventoryItem& item : inventory) {
                    if (item.itemId == weaponId) {
                        weapon = &item;
                        break;
                    }
                }
                if (!weapon) {
                    problem = "That weapon is no longer in your inventory.";
                    return;
                }
                LoadoutSlotInfo slotInfo;
                if (weapon->itemType != InventoryItemType::Skin || !loadout_slot_for_item(*weapon, slotInfo) ||
                    slotInfo.slotId == kLoadoutSlotMelee || slotInfo.slotId == kLoadoutSlotGloves ||
                    slotInfo.slotId == kLoadoutSlotTaser) {
                    // The Zeus has a loadout slot (21 Nov 2026) but no sticker
                    // places in items_game, so it stays refused here as before.
                    problem = "Stickers only go on guns.";
                    return;
                }
                if (is_stored_in_unit(*weapon)) {
                    problem = "Take the weapon out of its storage unit first.";
                    return;
                }
                if (weapon->dbItemId <= 0) {
                    problem = "That weapon is not on the host yet. Reconnect and try again.";
                    return;
                }
                weaponDbId = weapon->dbItemId;
                weaponName = weapon->itemName;
                const auto kitIn = [weapon](int slot) {
                    return static_cast<std::size_t>(slot) < weapon->stickerKits.size()
                        ? weapon->stickerKits[static_cast<std::size_t>(slot)] : 0;
                };
                std::set<int> scraped;
                for (int slot : scrapeSlots) {
                    if (slot < 0 || slot >= kGcStickerSlots || !scraped.insert(slot).second) {
                        problem = "That sticker slot does not exist.";
                        return;
                    }
                    if (kitIn(slot) == 0) {
                        problem = "There is no sticker in slot " + std::to_string(slot + 1) + " to scrape off.";
                        return;
                    }
                }
                std::set<int> slots;
                std::set<int> stickerIds;
                for (const Pick& pick : picks) {
                    if (pick.slot < 0 || pick.slot >= kGcStickerSlots) {
                        problem = "That sticker slot does not exist.";
                        return;
                    }
                    if (!slots.insert(pick.slot).second) {
                        problem = "Two stickers were placed in the same slot.";
                        return;
                    }
                    if (kitIn(pick.slot) != 0 && scraped.count(pick.slot) == 0) {
                        problem = "Slot " + std::to_string(pick.slot + 1) + " already has a sticker on it.";
                        return;
                    }
                    if (pick.buy) {
                        // Bought below, after every check has passed; its row
                        // is filled in from the host's answer. The slot order
                        // is kept so the two lists line up.
                        InventoryRepository::CraftSticker craft;
                        craft.slot = pick.slot;
                        craft.stickerItemId = 0;
                        craft.kit = pick.kit;
                        craft.placement = pick.placement;
                        stickers.push_back(craft);
                        continue;
                    }
                    if (pick.stickerLocalId <= 0 || pick.stickerLocalId == weaponId || !stickerIds.insert(pick.stickerLocalId).second) {
                        problem = "The same sticker was placed twice.";
                        return;
                    }
                    const InventoryItem* sticker = nullptr;
                    for (const InventoryItem& item : inventory) {
                        if (item.itemId == pick.stickerLocalId) {
                            sticker = &item;
                            break;
                        }
                    }
                    if (!sticker) {
                        problem = "One of those stickers is no longer in your inventory.";
                        return;
                    }
                    if (sticker->itemType != InventoryItemType::Sticker &&
                        inventory_item_type_from_name(sticker->itemName) != InventoryItemType::Sticker) {
                        problem = sticker->itemName + " is not a sticker.";
                        return;
                    }
                    if (is_stored_in_unit(*sticker)) {
                        problem = "Take " + sticker->itemName + " out of its storage unit first.";
                        return;
                    }
                    if (sticker->dbItemId <= 0) {
                        problem = sticker->itemName + " is not on the host yet. Reconnect and try again.";
                        return;
                    }
                    // The kit is the catalog's number for the sticker item (its
                    // def index); the page's number must agree.
                    const auto entryIt = catalog_by_exact_name().find(sticker->itemName);
                    const int kit = entryIt != catalog_by_exact_name().end() ? entryIt->second->defIndex : 0;
                    if (kit <= 0) {
                        problem = "The launcher does not know " + sticker->itemName + "'s sticker kit.";
                        return;
                    }
                    if (pick.kit != 0 && pick.kit != kit) {
                        problem = sticker->itemName + " is not the sticker that was placed. Reopen the studio and try again.";
                        return;
                    }
                    InventoryRepository::CraftSticker craft;
                    craft.slot = pick.slot;
                    craft.stickerItemId = sticker->dbItemId;
                    craft.kit = kit;
                    craft.placement = pick.placement;
                    stickers.push_back(craft);
                }
            });
            if (!problem.empty()) {
                responder.fail(problem);
                return;
            }
            const CurrencyDefinition& currency = display_currency();
            if (buyCount > 0 && walletCents < buyTotalCents) {
                // A pre-check with the launcher's copy of the balance; the
                // host's transaction is what refuses for real.
                responder.fail("Your Wallet holds " + format_currency_value(walletCents, currency) +
                               " and the stickers to buy come to " +
                               format_currency_value(buyTotalCents, currency) + ".");
                return;
            }

            // THE PURCHASE, when something is bought: one `mint_sticker`
            // request for every sticker the player does not own, at the
            // host's sheet price, from the host's wallet, in one transaction
            // with idempotent unit keys. Adopted into the launcher's copy the
            // way a shop purchase is, so the craft below finds the rows and
            // the game is told about them before its next sync.
            std::string boughtNote;
            json::Value bought = json::Value::array();
            if (buyCount > 0) {
                const unsigned long long steamId = host.inventory().status().steamId64;
                std::ostringstream body;
                std::size_t unit = 0;
                for (Pick& pick : picks) {
                    if (!pick.buy) {
                        continue;
                    }
                    pick.uid = purchase_unit_uid(requestKey, steamId, pick.kit, 0,
                                                 static_cast<long long>(buyCount), static_cast<long long>(unit++));
                    body << "uid=" << pick.uid << '\n' << "kit=" << pick.kit << '\n'
                         << "expect=" << pick.shownCents << '\n';
                }
                std::vector<std::string> lines;
                std::string mintError;
                if (!host.inventory().mint_request("mint_sticker", body.str(), lines, mintError)) {
                    if (mintError.find("Unknown action") != std::string::npos) {
                        responder.fail("This community host has not been updated to sell single stickers yet. "
                                       "Place only stickers you own for now.");
                    } else {
                        responder.fail(mintError.empty() ? "The host refused the sticker purchase." : mintError);
                    }
                    return;
                }
                std::vector<InventoryItem> minted;
                long long walletAfter = -1;
                long long chargedTotal = 0;
                for (const std::string& line : lines) {
                    InventoryItem item;
                    if (line.rfind("ITEM\t", 0) == 0 && InventoryManager::parse_service_item_line(line, item)) {
                        minted.push_back(std::move(item));
                    } else if (line.rfind("balanceCents=", 0) == 0) {
                        walletAfter = std::strtoll(line.c_str() + 13, nullptr, 10);
                    } else if (line.rfind("priceCents=", 0) == 0) {
                        chargedTotal += std::strtoll(line.c_str() + 11, nullptr, 10);
                    }
                }
                // Adopted before anything else can go wrong: whatever the
                // host minted is the player's and paid for, and the
                // launcher's copy must say so even if the answer is short.
                host.run_on_state_thread([&]() {
                    if (walletAfter >= 0) {
                        host.state().adopt_wallet_balance(walletAfter);
                    }
                    if (!minted.empty()) {
                        host.state().adopt_host_minted_items(minted);
                    }
                });
                if (minted.size() != buyCount) {
                    responder.fail("The host accepted the sticker purchase but returned " + std::to_string(minted.size()) +
                                   " of " + std::to_string(buyCount) + " stickers. Reconnect to reload your inventory; "
                                   "what was bought is yours.");
                    dispatcher.emit("inventory.changed");
                    return;
                }
                // Each bought unit to its slot: by the unit key the host
                // echoes, with the request's order as the fallback for a
                // host that does not.
                std::size_t nextByOrder = 0;
                for (std::size_t i = 0; i < picks.size(); ++i) {
                    Pick& pick = picks[i];
                    if (!pick.buy) {
                        continue;
                    }
                    const InventoryItem* unitItem = nullptr;
                    for (const InventoryItem& item : minted) {
                        if (!item.clientUid.empty() && item.clientUid == pick.uid) {
                            unitItem = &item;
                            break;
                        }
                    }
                    if (!unitItem && nextByOrder < minted.size()) {
                        unitItem = &minted[nextByOrder];
                    }
                    ++nextByOrder;
                    if (!unitItem || unitItem->dbItemId <= 0) {
                        responder.fail("The host's answer to the sticker purchase could not be read. "
                                       "Reconnect to reload your inventory; the stickers are yours.");
                        dispatcher.emit("inventory.changed");
                        return;
                    }
                    // The craft list was built in pick order, so the same
                    // index holds this pick's row.
                    stickers[i].stickerItemId = unitItem->dbItemId;
                    int localId = 0;
                    host.run_on_state_thread([&]() {
                        for (const InventoryItem& item : host.state().active_inventory_snapshot()) {
                            if (item.dbItemId == unitItem->dbItemId) {
                                localId = item.itemId;
                                break;
                            }
                        }
                    });
                    json::Value row = json::Value::object();
                    row.set("slot", pick.slot);
                    row.set("stickerItemId", localId);
                    row.set("name", unitItem->itemName);
                    bought.push_back(std::move(row));
                }
                boughtNote = "Bought " + std::to_string(buyCount) + (buyCount == 1 ? " sticker" : " stickers") + " for " +
                             format_currency_value(chargedTotal > 0 ? chargedTotal : buyTotalCents, currency);
            }

            InventoryRepository::CraftResult result;
            std::string error;
            if (!host.inventory().craft_stickers(weaponDbId, stickers, scrapeSlots, result, error)) {
                const std::string reason = error.empty() ? "The host could not make that craft." : error;
                if (buyCount == 0) {
                    responder.fail(reason);
                    return;
                }
                // Paid for and held, not applied: say exactly that, and hand
                // the bought items back by slot so the studio keeps them on
                // the gun as the player's own and a retry buys nothing twice.
                json::Value payload = json::Value::object();
                payload.set("crafted", false);
                payload.set("message", boughtNote + " - they are in your inventory - but the craft could not be made: " + reason);
                payload.set("stickers", json::Value::array());
                payload.set("bought", std::move(bought));
                responder.ok(std::move(payload));
                dispatcher.emit("inventory.changed");
                return;
            }

            // The launcher's copy catches up: the gun's layout as the host
            // answered, the sticker items gone, the files rewritten.
            ActionResult adopted;
            json::Value applied = json::Value::array();
            host.run_on_state_thread([&]() {
                adopted = host.state().apply_craft(weaponId, result.stickerKits, result.stickerWears,
                                                   result.stickerPlacements, result.consumedItemIds);
                for (const InventoryItem& item : host.state().active_inventory_snapshot()) {
                    if (item.itemId == weaponId) {
                        applied = stickers_json(item);
                        break;
                    }
                }
            });
            json::Value payload = json::Value::object();
            std::string done;
            if (!stickers.empty()) {
                done = std::to_string(stickers.size()) + (stickers.size() == 1 ? " sticker" : " stickers") + " went on";
            }
            if (!scrapeSlots.empty()) {
                done += (done.empty() ? std::string() : std::string(" and ")) + std::to_string(scrapeSlots.size()) +
                        (scrapeSlots.size() == 1 ? " sticker was" : " stickers were") + " scraped off";
            }
            if (!boughtNote.empty()) {
                done = boughtNote + ", and " + done;
            }
            payload.set("crafted", true);
            payload.set("message", adopted.success
                                       ? done + (stickers.empty() ? " your " : " - your ") + weaponName + "."
                                       : "The craft was made on the host, but the launcher could not adopt it: " +
                                             adopted.message + " Reconnect to reload your inventory.");
            payload.set("stickers", std::move(applied));
            payload.set("bought", std::move(bought));
            responder.ok(std::move(payload));
            dispatcher.emit("inventory.changed");
        });
}

}  // namespace bridge
}  // namespace cs
