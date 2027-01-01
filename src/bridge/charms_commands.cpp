// ---------------------------------------------------------------------------
// Charms and sticker slabs on guns: "inventory/charm...".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

namespace cs {
namespace bridge {

// Registers every command the pages can call about charms and sticker slabs on
// guns.
void register_charms_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    GameProcess& game = context.game;
    InventoryPricing& pricing = context.pricing;
    ItemImageResolver& images = context.images;

    // ---- charms and sticker slabs on guns (6 Dec 2026, weapon_charms.hpp) ----
    //
    // inventory/charms: which of the player's guns carry one, and what they
    // cost; also hands the list to the launcher's state, which writes them into
    // the GC file. inventory/charm: puts one on (buying a Dog Tag, or making a
    // sticker slab from one of the player's stickers), moves it, or takes it off.
    const auto charm_placement_json = [](std::uint32_t packed) {
        CharmPlacement::Value where;
        CharmPlacement::Decode(packed, where);
        json::Value out = json::Value::object();
        out.set("anchor", static_cast<long long>(where.anchor));
        out.set("across", static_cast<double>(where.across));
        out.set("up", static_cast<double>(where.up));
        out.set("rotate", static_cast<double>(where.rotate));
        out.set("out", static_cast<double>(where.out));
        return out;
    };
    const auto charm_json = [&pricing, &images, charm_placement_json](const WeaponCharm& charm, int localId) {
        json::Value row = json::Value::object();
        row.set("itemId", static_cast<long long>(localId));
        row.set("charmId", static_cast<long long>(charm.charmId));
        row.set("name", std::string(weapon_charm_name(charm.charmId)));
        row.set("stickerKit", static_cast<long long>(charm.stickerKit));
        std::string stickerName;
        std::string artKey;
        if (charm.stickerKit > 0) {
            stickerName = pricing.sticker_display_name(charm.stickerKit);
            if (!stickerName.empty()) {
                InventoryItem art;
                art.itemName = stickerName;
                art.collectionName = "Stickers";
                art.itemType = InventoryItemType::Sticker;
                images.remember(art);
                artKey = ItemImageResolver::cache_key(art);
            }
        }
        row.set("stickerName", stickerName);
        row.set("stickerArtKey", artKey);
        row.set("placement", charm_placement_json(charm.placement));
        // a CS2 charm's pattern (8 Dec 2026)
        row.set("hasPattern", weapon_charm_has_pattern(charm.charmId));
        row.set("pattern", static_cast<long long>(charm.pattern));
        return row;
    };
    dispatcher.register_command("inventory/charms", Thread::Background,
        [&host, charm_json](const json::Value&, Responder responder) {
            std::vector<WeaponCharm> charms;
            std::string error;
            const bool ok = host.inventory().list_weapon_charms(charms, error);
            json::Value list = json::Value::array();
            host.run_on_state_thread([&]() {
                if (ok) {
                    host.state().set_weapon_charms(charms);
                }
                std::unordered_map<long long, int> localOf;
                for (const InventoryItem& item : host.state().active_inventory_snapshot()) {
                    if (item.dbItemId > 0) {
                        localOf[item.dbItemId] = item.itemId;
                    }
                }
                for (const auto& entry : host.state().weapon_charms()) {
                    const auto local = localOf.find(entry.first);
                    if (local != localOf.end()) {
                        list.push_back(charm_json(entry.second, local->second));
                    }
                }
            });
            const CurrencyDefinition& currency = display_currency();
            json::Value payload = json::Value::object();
            payload.set("available", ok);
            payload.set("error", ok ? std::string() : error);
            payload.set("charms", std::move(list));
            payload.set("dogTagCents", static_cast<long long>(kCharmDogTagPriceCents));
            payload.set("dogTagPrice", format_currency_value(kCharmDogTagPriceCents, currency));
            payload.set("slabFeeCents", static_cast<long long>(kCharmSlabFeeCents));
            payload.set("slabFee", format_currency_value(kCharmSlabFeeCents, currency));
            // the CS2 charms on sale (6 Dec 2026), with their pictures in assets/charms
            json::Value catalog = json::Value::array();
            for (const Cs2Charm& cs2 : kCs2Charms) {
                json::Value row = json::Value::object();
                row.set("id", static_cast<long long>(cs2.id));
                row.set("name", std::string(cs2.name));
                row.set("grade", std::string(cs2.grade));
                row.set("priceCents", cs2.priceCents);
                row.set("price", format_currency_value(cs2.priceCents, currency));
                row.set("icon", "/charms/icons/" + std::to_string(cs2.id) + ".png");
                row.set("model", "/charms/" + std::to_string(cs2.id) + ".csch");
                catalog.push_back(std::move(row));
            }
            payload.set("catalog", std::move(catalog));
            responder.ok(std::move(payload));
        });

    // inventory/charm-marks {dbItemIds} (11 Dec 2026): which of these items carry
    // a charm or a sticker slab, and for a slab which sticker is in it. Anyone's
    // items, by their permanent ids, so the mark shows in the inventory, the
    // loadout, the inspect window, trades and auctions alike. Items without a
    // charm are left out of the answer.
    dispatcher.register_command("inventory/charm-marks", Thread::Background,
        [&host, charm_json](const json::Value& params, Responder responder) {
            std::vector<long long> ids;
            for (const json::Value& entry : params["dbItemIds"].items()) {
                const long long id = entry.as_integer(0);
                if (id > 0 && ids.size() < InventoryRepository::kItemCharmsMost) {
                    ids.push_back(id);
                }
            }
            std::vector<WeaponCharm> charms;
            std::string error;
            if (!host.inventory().list_item_charms(ids, charms, error)) {
                responder.fail(error.empty() ? "The host could not read those charms." : error);
                return;
            }
            json::Value marks = json::Value::array();
            for (const WeaponCharm& charm : charms) {
                json::Value row = charm_json(charm, 0);
                row.set("dbItemId", charm.itemId);
                // a CS2 charm's own picture (assets/charms/icons); a slab shows its sticker instead
                row.set("icon", cs2_charm(charm.charmId) != nullptr
                                    ? "/charms/icons/" + std::to_string(charm.charmId) + ".png"
                                    : std::string());
                marks.push_back(std::move(row));
            }
            json::Value payload = json::Value::object();
            payload.set("marks", std::move(marks));
            responder.ok(std::move(payload));
        });

    // inventory/charm-price {charmId, pattern} (8 Dec 2026): what a CS2 charm
    // costs in that pattern. The host's price (CSFloat listings of that charm
    // near that pattern), the same one inventory/charm is charged.
    dispatcher.register_command("inventory/charm-price", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            const int charmId = static_cast<int>(params["charmId"].as_integer(0));
            const int pattern = clamp_charm_pattern(params["pattern"].as_integer(0));
            if (!weapon_charm_has_pattern(charmId)) {
                responder.fail("That charm has no pattern to price.");
                return;
            }
            InventoryManager::CharmQuote quote;
            std::string error;
            if (!host.inventory().quote_charm_price(charmId, pattern, quote, error)) {
                responder.fail(error.empty() ? "The host could not price that pattern." : error);
                return;
            }
            const CurrencyDefinition& currency = display_currency();
            json::Value payload = json::Value::object();
            payload.set("charmId", static_cast<long long>(charmId));
            payload.set("pattern", static_cast<long long>(pattern));
            payload.set("cents", quote.cents);
            payload.set("price", format_currency_value(quote.cents, currency));
            payload.set("fromMarket", quote.fromMarket);
            payload.set("low", static_cast<long long>(quote.low));
            payload.set("high", static_cast<long long>(quote.high));
            payload.set("listings", static_cast<long long>(quote.listings));
            responder.ok(std::move(payload));
        });

    dispatcher.register_command("inventory/charm", Thread::Background,
        [&host, &game, &dispatcher, charm_json](const json::Value& params, Responder responder) {
            if (game.running()) {
                responder.fail("Close the game first. A charm put on from the launcher goes on its copy of your "
                               "inventory, and a running game holds its own.");
                return;
            }
            const int weaponId = static_cast<int>(params["itemId"].as_integer(0));
            const int charmId = static_cast<int>(params["charmId"].as_integer(0));
            const int stickerLocalId = static_cast<int>(params["stickerItemId"].as_integer(0));
            // a CS2 charm's pattern, and the price the studio showed for it (8 Dec 2026)
            const int pattern = weapon_charm_has_pattern(charmId) ? clamp_charm_pattern(params["pattern"].as_integer(0)) : 0;
            const long long expectedCents = params["expectedCents"].as_integer(-1);
            const std::string requestKey = trim_copy(params["requestKey"].as_string());
            if (!requestKey.empty() && !valid_request_key(requestKey)) {
                responder.fail("The charm request was not valid. Close the studio and try again.");
                return;
            }
            if (weaponId <= 0 || (charmId != 0 && !weapon_charm_known(charmId))) {
                responder.fail("Pick a charm first.");
                return;
            }
            CharmPlacement::Value where = CharmPlacement::Default();
            const json::Value& place = params["placement"];
            if (place.is_object()) {
                where.anchor = static_cast<int>(place["anchor"].as_integer(0));
                where.across = static_cast<float>(place["across"].as_number(0.0));
                where.up = static_cast<float>(place["up"].as_number(-1.0));
                where.rotate = static_cast<float>(place["rotate"].as_number(0.0));
                where.out = static_cast<float>(place["out"].as_number(0.4));
                if (!std::isfinite(where.across) || !std::isfinite(where.up) || !std::isfinite(where.rotate)
                    || !std::isfinite(where.out)) {
                    responder.fail("The charm's spot is not a number.");
                    return;
                }
            }

            InventoryRepository::CharmApply request;
            request.charmId = charmId;
            request.placement = CharmPlacement::Encode(where);
            request.pattern = pattern;
            request.expectedCents = expectedCents;
            std::string problem;
            std::string weaponName;
            long long walletCents = 0;
            bool moving = false;
            host.run_on_state_thread([&]() {
                if (const PlayerProfile* current = host.state().current_player()) {
                    walletCents = current->walletBalanceCents;
                }
                const std::vector<InventoryItem> inventory = host.state().active_inventory_snapshot();
                const InventoryItem* weapon = nullptr;
                const InventoryItem* sticker = nullptr;
                for (const InventoryItem& item : inventory) {
                    if (item.itemId == weaponId) {
                        weapon = &item;
                    }
                    if (stickerLocalId > 0 && item.itemId == stickerLocalId) {
                        sticker = &item;
                    }
                }
                if (!weapon) {
                    problem = "That gun is no longer in your inventory.";
                    return;
                }
                LoadoutSlotInfo slotInfo;
                if (weapon->itemType != InventoryItemType::Skin || !loadout_slot_for_item(*weapon, slotInfo) ||
                    slotInfo.slotId == kLoadoutSlotMelee || slotInfo.slotId == kLoadoutSlotGloves ||
                    slotInfo.slotId == kLoadoutSlotTaser) {
                    problem = "Charms only go on guns.";
                    return;
                }
                if (is_stored_in_unit(*weapon)) {
                    problem = "Take the gun out of its storage unit first.";
                    return;
                }
                if (weapon->dbItemId <= 0) {
                    problem = "That gun is not on the host yet. Reconnect and try again.";
                    return;
                }
                request.weaponItemId = weapon->dbItemId;
                weaponName = weapon->itemName;
                const auto& charms = host.state().weapon_charms();
                const auto on = charms.find(weapon->dbItemId);
                moving = on != charms.end() && on->second.charmId == charmId && stickerLocalId <= 0
                    && (!weapon_charm_has_pattern(charmId) || on->second.pattern == pattern);
                if (charmId == CharmPlacement::StickerSlab && !moving) {
                    if (!sticker) {
                        problem = "Pick one of your stickers to go in the slab.";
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
                    const auto entryIt = catalog_by_exact_name().find(sticker->itemName);
                    request.stickerKit = entryIt != catalog_by_exact_name().end() ? entryIt->second->defIndex : 0;
                    request.stickerItemId = sticker->dbItemId;
                }
            });
            if (!problem.empty()) {
                responder.fail(problem);
                return;
            }
            // the host charges its own price; this only stops a press the Wallet cannot cover
            const long long price = charmId == 0 || moving ? 0
                : (weapon_charm_has_pattern(charmId) && expectedCents > 0 ? expectedCents : weapon_charm_price_cents(charmId));
            const CurrencyDefinition& currency = display_currency();
            if (price > walletCents) {
                responder.fail("Your Wallet holds " + format_currency_value(walletCents, currency) + " and that costs " +
                               format_currency_value(price, currency) + ".");
                return;
            }
            request.requestKey = purchase_unit_uid(requestKey, host.inventory().status().steamId64, request.weaponItemId,
                                                   static_cast<unsigned long long>(charmId), 1,
                                                   static_cast<long long>(request.stickerItemId));

            InventoryRepository::CharmApplyResult result;
            std::string error;
            if (!host.inventory().apply_weapon_charm(request, result, error)) {
                responder.fail(error.empty() ? "The host could not put that charm on." : error);
                return;
            }
            json::Value charm;
            host.run_on_state_thread([&]() {
                if (result.walletAfterCents >= 0) {
                    host.state().adopt_wallet_balance(result.walletAfterCents);
                }
                host.state().adopt_weapon_charm(result.charm, result.consumedItemId);
                if (result.charm.charmId != 0) {
                    charm = charm_json(result.charm, weaponId);
                }
            });
            std::string message;
            if (charmId == 0) {
                message = "The charm came off your " + weaponName + ".";
            } else if (moving) {
                message = "The " + std::string(weapon_charm_name(charmId)) + " moved on your " + weaponName + ".";
            } else if (weapon_charm_has_pattern(charmId)) {
                message = std::string(weapon_charm_name(charmId)) + " (pattern " + std::to_string(pattern) + ") put on your " +
                          weaponName +
                          (result.chargedCents > 0 ? " for " + format_currency_value(result.chargedCents, currency) : std::string()) + ".";
            } else {
                message = std::string(weapon_charm_name(charmId)) + " put on your " + weaponName +
                          (result.chargedCents > 0 ? " for " + format_currency_value(result.chargedCents, currency) : std::string()) + ".";
            }
            json::Value payload = json::Value::object();
            payload.set("message", message);
            payload.set("charm", std::move(charm));
            responder.ok(std::move(payload));
            dispatcher.emit("inventory.changed");
        });
}

}  // namespace bridge
}  // namespace cs
