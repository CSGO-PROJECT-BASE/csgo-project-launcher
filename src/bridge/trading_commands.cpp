// ---------------------------------------------------------------------------
// Trading: "trade/...", and what is inside a storage unit ("inventory/stored").
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"
#include "item_json.hpp"

namespace cs {
namespace bridge {

// Registers the commands for trading.
void register_trading_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    InventoryPricing& pricing = context.pricing;
    InventoryPriceCache& prices = context.prices;
    ItemImageResolver& images = context.images;
    const auto trade_item_json = make_trade_item_json(pricing, prices, images);

    // -- trading ------------------------------------------------------------
    //
    // Trades move real items between real accounts, so every one of these is a
    // request the community host validates and executes atomically. The page
    // proposes; the host decides. Thread::Background throughout -- each is a
    // blocking call into the backend.
    //
    // Item IDENTITY on this page is the database item id, not the local one:
    // a trade names items in the shared inventory, and the local id only means
    // something inside one launcher.

    // What a STORAGE UNIT on a trade screen carries with it. The inventory
    // grid already says "N stored · $value" on a unit card; a unit in the
    // trade composer has to say the same, or the sender is offering a box
    // without being told what is in it. Same three-state rule as the grid:
    // the value is null while any of the contents is still being priced.
    const auto set_stored_summary = [&prices](json::Value& row,
                                              const std::vector<const InventoryItem*>& contents,
                                              const CurrencyDefinition& currency) {
        long long cents = 0;
        int pending = 0;
        for (const InventoryItem* stored : contents) {
            const InventoryPriceCache::Price price = prices.lookup(*stored);
            if (price.known) {
                cents += price.cents;
            } else {
                ++pending;
            }
        }
        row.set("storedCount", static_cast<long long>(contents.size()));
        row.set("storedPending", pending);
        const bool valued = !contents.empty() && pending == 0;
        row.set("storedValueCents", valued ? json::Value(cents) : json::Value());
        row.set("storedValue", valued ? json::Value(format_currency_value(cents, currency))
                                      : json::Value());
    };

    // ---- what is inside ONE storage unit --------------------------------
    //
    // inventory/list sends a unit's contents as a count and a value and
    // nothing more, on purpose: hovering a unit is rare and a unit can hold
    // hundreds of items, so inlining every unit's contents on every list would
    // make the common case pay for the rare one. This is the rare one. The
    // page asks for a single unit, by the LOCAL id the grid already holds
    // (`casketId` on a stored item is the unit's local id -- see the rebind in
    // apply_db_inventory), and gets the rows in the trade shape so the popover
    // draws the same compact card an offer row does.
    //
    // Thread::Caller: it reads the signed-in player's own in-memory inventory
    // and nothing else. Prices are already warm -- inventory/list queues a
    // lookup for every stored item precisely because nothing else asks for
    // them -- and artwork is the page's to request, by artKey, as it does for
    // every other card it draws.
    dispatcher.register_command("inventory/stored", Thread::Caller,
        [&host, &prices, trade_item_json](const json::Value& params, Responder responder) {
            const long long unitId = params["unitId"].as_integer(0);
            if (unitId <= 0) {
                responder.fail("That storage unit could not be identified.");
                return;
            }
            json::Value result = json::Value::object();
            const PlayerProfile* player = host.state().current_player();
            if (player == nullptr) {
                result.set("items", json::Value::array());
                responder.ok(std::move(result));
                return;
            }
            const InventoryItem* unit = nullptr;
            for (const InventoryItem& item : player->inventory) {
                if (item.itemId == unitId) {
                    unit = &item;
                    break;
                }
            }
            if (unit == nullptr || !is_storage_unit(*unit)) {
                responder.fail("That item is not a storage unit.");
                return;
            }
            const CurrencyDefinition& currency = display_currency();
            json::Value rows = json::Value::array();
            for (const InventoryItem& item : player->inventory) {
                if (is_stored_in_unit(item) && item.casketId == unitId) {
                    rows.push_back(trade_item_json(item, currency));
                }
            }
            result.set("money", currency_json(currency));
            // The unit's own name, so the popover can say which unit this is
            // without the page keeping a second copy of the card's data.
            result.set("unitName", unit->nameTag.empty() ? std::string("Storage Unit")
                                                         : unit->nameTag);
            result.set("items", std::move(rows));
            responder.ok(std::move(result));
        });

    // trade/list is the most expensive read on this bridge: a full backend
    // round trip (list_trade_offers holds the backend mutex for its network
    // call), and a large reply on an account with real history. The page asks
    // for it after every inventory.changed, and a player unboxing cases emits
    // one of those per case -- which is how a burst of unboxes once queued
    // dozens of identical multi-second reads behind 3 workers, pushed queue
    // delays past the page's 15s call timeout, and made every OTHER panel
    // report "timed out". Two guards, shared through this one object:
    //
    //   TTL cache -- a reply younger than kTradeListCacheTtl answers the next
    //   caller outright. Keyed by account, so a sign-out cannot serve one
    //   player another's offers.
    //
    //   Single flight -- when the cache is stale, exactly ONE caller performs
    //   the backend read (fetchMutex); the rest wait on that mutex and then
    //   serve what the winner stored, so a burst costs one backend call.
    //
    // Mutations (trade/create, accept, decline) invalidate, so "refresh after
    // an action" still reads fresh state rather than a 3-second-old list.
    struct TradeListCache {
        std::mutex mutex;       // guards the fields below
        std::mutex fetchMutex;  // serialises the actual backend fetch
        json::Value result;
        bool valid = false;
        unsigned long long steamId = 0;
        std::chrono::steady_clock::time_point fetchedAt{};

        void invalidate()
        {
            std::lock_guard<std::mutex> lock(mutex);
            valid = false;
        }
    };
    auto tradeListCache = std::make_shared<TradeListCache>();
    static constexpr std::chrono::seconds kTradeListCacheTtl{3};

    // The page re-reads trade/list on exactly these events, so the cached
    // reply must be gone before the re-read arrives -- otherwise the event
    // that announced a change would be answered with the list from before it.
    dispatcher.add_emit_observer([tradeListCache](const std::string& event) {
        if (event == "inventory.changed" || event == "trade.changed" ||
            event == "settings.changed" || event == "auth.changed") {
            tradeListCache->invalidate();
        }
    });

    dispatcher.register_command("trade/list", Thread::Background,
        [&host, &prices, trade_item_json, tradeListCache](const json::Value&, Responder responder) {
            json::Value result = json::Value::object();
            const unsigned long long mine = host.inventory().status().steamId64;
            if (!host.inventory().ready() || mine == 0) {
                result.set("available", false);
                result.set("pending", json::Value::array());
                result.set("history", json::Value::array());
                responder.ok(std::move(result));
                return;
            }

            // A fresh cached reply for this account answers without touching
            // the backend at all. The copy leaves the lock before ok() runs --
            // same rule as CommandCache::serve.
            const auto serve_cached = [&]() -> bool {
                json::Value reply;
                {
                    std::lock_guard<std::mutex> lock(tradeListCache->mutex);
                    if (!tradeListCache->valid || tradeListCache->steamId != mine ||
                        std::chrono::steady_clock::now() - tradeListCache->fetchedAt >=
                            kTradeListCacheTtl) {
                        return false;
                    }
                    reply = tradeListCache->result;
                }
                responder.ok(std::move(reply));
                return true;
            };
            if (serve_cached()) {
                return;
            }

            // Stale: take the fetch lock. Whoever wins does the backend read;
            // everyone who queued behind them re-checks the cache the winner
            // just filled and serves it instead of fetching again.
            std::lock_guard<std::mutex> fetchLock(tradeListCache->fetchMutex);
            if (serve_cached()) {
                return;
            }

            std::vector<TradeRow> trades;
            std::vector<TradeItemRow> tradeItems;
            std::string error;
            if (!host.inventory().list_trade_offers(trades, tradeItems, error)) {
                // Failures are never cached: the next caller should retry.
                responder.fail(error.empty() ? "The trade centre is unavailable right now." : error);
                return;
            }

            // Price every attached item in one pass, so a trade summary is not
            // the thing that discovers a price is missing.
            {
                std::vector<InventoryItem> priceable;
                priceable.reserve(tradeItems.size());
                for (const TradeItemRow& row : tradeItems) {
                    priceable.push_back(row.item);
                }
                prices.request(priceable);
            }

            // Resolved ONCE for the whole list: every card, every unit's
            // contents and both cash lines are written in the same currency.
            const CurrencyDefinition& currency = display_currency();
            json::Value pending = json::Value::array();
            json::Value history = json::Value::array();
            // 7 Oct 2026: the items sorted by the trade they belong to, once.
            // Every trade used to walk the whole list of every trade's items
            // twice, which grows with the square of a long trade history.
            std::unordered_map<unsigned long long, std::vector<const TradeItemRow*>> itemsByTrade;
            for (const TradeItemRow& attached : tradeItems) {
                itemsByTrade[static_cast<unsigned long long>(attached.tradeId)].push_back(&attached);
            }
            static const std::vector<const TradeItemRow*> kNoItems;
            for (const TradeRow& trade : trades) {
                const auto ownItems = itemsByTrade.find(static_cast<unsigned long long>(trade.tradeId));
                const std::vector<const TradeItemRow*>& tradeOwnItems =
                    ownItems == itemsByTrade.end() ? kNoItems : ownItems->second;
                const bool incoming = trade.receiverSteamId == mine;
                json::Value row = json::Value::object();
                row.set("tradeId", std::to_string(trade.tradeId));
                row.set("incoming", incoming);
                row.set("status", trade.status);
                row.set("createdAt", static_cast<long long>(trade.createdAt));
                row.set("resolvedAt", static_cast<long long>(trade.resolvedAt));
                const std::string& persona =
                    incoming ? trade.senderPersona : trade.receiverPersona;
                const unsigned long long other =
                    incoming ? trade.senderSteamId : trade.receiverSteamId;
                row.set("withSteamId", std::to_string(other));
                row.set("with", persona.empty() ? std::to_string(other) : persona);

                // Why it ended, when nobody ended it (a unit's contents
                // changed). Empty for every trade a person resolved.
                row.set("cancelReason", trade.cancelReason);
                // Trades overhaul: when it expires (0 = the host has no
                // expiry), the sender's note, and the offer it countered
                // ('' = none). The page draws the countdown from expiresAt
                // and disables Accept at zero; the host refuses regardless.
                row.set("expiresAt", static_cast<long long>(trade.expiresAt));
                row.set("note", trade.note);
                row.set("counterOf", trade.counterOfTradeId == 0 ? std::string() : std::to_string(trade.counterOfTradeId));

                // What each storage unit in this trade HELD when it was
                // offered -- the snapshot rows, grouped under the unit's item
                // id. Shown under the unit's card, and counted into the side's
                // total: a unit valued at the lid is a unit valued wrong.
                std::unordered_map<unsigned long long, std::vector<json::Value>> contentsByUnit;
                std::unordered_map<unsigned long long, long long> contentsCentsByUnit;
                for (const TradeItemRow* attachedRow : tradeOwnItems) {
                    const TradeItemRow& attached = *attachedRow;
                    if (attached.tradeId != trade.tradeId || attached.insideUnitItemId == 0) {
                        continue;
                    }
                    json::Value item = trade_item_json(attached.item, currency);
                    contentsCentsByUnit[attached.insideUnitItemId] +=
                        item["priceCents"].is_number() ? item["priceCents"].as_integer(0) : 0;
                    contentsByUnit[attached.insideUnitItemId].push_back(std::move(item));
                }

                // Split by who OWNED each item before the trade, which is what
                // "you give" and "you get" mean regardless of who asked.
                json::Value giving = json::Value::array();
                json::Value getting = json::Value::array();
                long long givingCents = 0;
                long long gettingCents = 0;
                for (const TradeItemRow* attachedRow : tradeOwnItems) {
                    const TradeItemRow& attached = *attachedRow;
                    if (attached.tradeId != trade.tradeId || attached.insideUnitItemId != 0) {
                        continue;
                    }
                    json::Value item = trade_item_json(attached.item, currency);
                    long long cents = item["priceCents"].is_number()
                        ? item["priceCents"].as_integer(0) : 0;
                    const unsigned long long unitId = static_cast<unsigned long long>(attached.item.dbItemId);
                    const auto contents = contentsByUnit.find(unitId);
                    if (contents != contentsByUnit.end()) {
                        // The same stored summary the composer's unit card
                        // gets, from the snapshot rows: the card's price badge
                        // shows the contents' value, and null while any of
                        // them is still unpriced.
                        int pending = 0;
                        for (const json::Value& carried : contents->second) {
                            if (!carried["priceKnown"].as_bool()) {
                                ++pending;
                            }
                        }
                        item.set("storedCount", static_cast<long long>(contents->second.size()));
                        item.set("storedPending", pending);
                        item.set("storedValueCents",
                                 pending == 0 ? json::Value(contentsCentsByUnit[unitId]) : json::Value());
                        item.set("storedValue",
                                 pending == 0 ? json::Value(format_currency_value(
                                                    contentsCentsByUnit[unitId], currency))
                                              : json::Value());
                        json::Value list = json::Value::array();
                        for (json::Value& carried : contents->second) {
                            list.push_back(std::move(carried));
                        }
                        item.set("contents", std::move(list));
                        cents += contentsCentsByUnit[unitId];
                    }
                    if (attached.originalOwner == mine) {
                        givingCents += cents;
                        giving.push_back(std::move(item));
                    } else {
                        gettingCents += cents;
                        getting.push_back(std::move(item));
                    }
                }
                row.set("giving", std::move(giving));
                row.set("getting", std::move(getting));
                row.set("givingCents", givingCents);
                row.set("gettingCents", gettingCents);

                // Money, kept SEPARATE from the item totals above rather than
                // folded into them. givingCents is what the items are reckoned
                // to be worth -- an estimate, and one that moves as lookups
                // land. The cash is an exact figure that will actually leave a
                // wallet. Adding the two would produce a number that is part
                // valuation and part fact, and no row could say which part.
                set_money(row, "givingMoney",
                          incoming ? trade.receiverCents : trade.senderCents, currency);
                set_money(row, "gettingMoney",
                          incoming ? trade.senderCents : trade.receiverCents, currency);

                if (trade.status == 0) {
                    pending.push_back(std::move(row));
                } else {
                    history.push_back(std::move(row));
                }
            }

            result.set("available", true);
            result.set("pending", std::move(pending));
            result.set("history", std::move(history));
            // The display currency itself, for the one figure the page adds
            // up (a side's items plus a unit's contents) -- see currency_json.
            result.set("money", currency_json(currency));

            // Store BEFORE answering, so a caller waiting on fetchMutex finds
            // the fresh reply the moment it gets in.
            {
                std::lock_guard<std::mutex> lock(tradeListCache->mutex);
                tradeListCache->result = result;
                tradeListCache->valid = true;
                tradeListCache->steamId = mine;
                tradeListCache->fetchedAt = std::chrono::steady_clock::now();
            }
            responder.ok(std::move(result));
        });

    // A read-only snapshot of somebody else's inventory, for building an offer.
    // Works regardless of friendship -- trading is not gated on it, and the
    // classic client says so on the Trade Center card.
    dispatcher.register_command("trade/partner", Thread::Background,
        [&host, &prices, trade_item_json, set_stored_summary](const json::Value& params, Responder responder) {
            const unsigned long long target = parse_steam_id(trim_copy(params["steamId"].as_string()));
            if (target == 0) {
                responder.fail("That player could not be identified.");
                return;
            }
            if (target == host.inventory().status().steamId64) {
                responder.fail("You cannot trade with yourself.");
                return;
            }

            std::vector<InventoryItem> items;
            std::string error;
            std::vector<long long> noOffers;
            if (!host.inventory().load_partner_inventory(target, items, error, nullptr, &noOffers)) {
                responder.fail(error.empty() ? "That player's inventory is unavailable." : error);
                return;
            }
            // Trades overhaul: what they marked not for trade is not on offer.
            // Omitted rather than greyed, so nobody composes an offer the host
            // will refuse at the door.
            if (!noOffers.empty()) {
                const std::unordered_set<long long> hidden(noOffers.begin(), noOffers.end());
                items.erase(std::remove_if(items.begin(), items.end(),
                                           [&hidden](const InventoryItem& item) {
                                               return hidden.count(item.dbItemId) != 0;
                                           }),
                            items.end());
            }
            prices.request(items);

            // A partner's load DOES include what is inside their storage
            // units (casketId is the unit's database item id there), so
            // without this filter a player could be asked for an item they
            // cannot give -- the host would refuse it as stored, but only
            // after the offer was composed. Filtered the same way trade/mine
            // filters your own; the stored items instead feed the unit's own
            // "N stored" line, so the asker knows what a unit holds.
            std::unordered_map<long long, std::vector<const InventoryItem*>> storedByUnit;
            for (const InventoryItem& item : items) {
                if (is_stored_in_unit(item)) {
                    storedByUnit[item.casketId].push_back(&item);
                }
            }
            const CurrencyDefinition& currency = display_currency();
            json::Value rows = json::Value::array();
            for (const InventoryItem& item : items) {
                if (is_stored_in_unit(item) || is_base_weapon(item)) {
                    continue;
                }
                json::Value row = trade_item_json(item, currency);
                if (is_storage_unit(item)) {
                    set_stored_summary(row,
                                       storedByUnit.count(item.dbItemId)
                                           ? storedByUnit[item.dbItemId]
                                           : std::vector<const InventoryItem*>{},
                                       currency);
                }
                rows.push_back(std::move(row));
            }
            json::Value result = json::Value::object();
            result.set("steamId", std::to_string(target));
            result.set("items", std::move(rows));
            result.set("money", currency_json(currency));
            responder.ok(std::move(result));
        });

    // Your own items, in the same shape, so the composer can put the two side
    // by side without the page reconciling two different item types.
    dispatcher.register_command("trade/mine", Thread::Caller,
        [&host, &prices, trade_item_json, set_stored_summary](const json::Value&, Responder responder) {
            json::Value result = json::Value::object();
            const CurrencyDefinition& currency = display_currency();
            const PlayerProfile* player = host.state().current_player();
            if (player == nullptr) {
                result.set("items", json::Value::array());
                set_money(result, "wallet", 0, currency);
                result.set("currency", currency.code);
                responder.ok(std::move(result));
                return;
            }
            // The wallet travels with your own tradeable items because the
            // composer needs a ceiling to hold the cash field to, and asking a
            // second command for it would let the two answers disagree about
            // what you can afford. It is NOT sent for a partner: what somebody
            // else can pay is between them and the host, which re-checks it at
            // the moment of acceptance anyway.
            set_money(result, "wallet", player->walletBalanceCents, currency);
            result.set("currency", currency.code);
            prices.request(player->inventory);
            // Your own units' contents, keyed by the unit's LOCAL id (which is
            // what casketId holds in your own inventory -- a partner's holds
            // the database id; see trade/partner).
            std::unordered_map<long long, std::vector<const InventoryItem*>> storedByUnit;
            for (const InventoryItem& item : player->inventory) {
                if (is_stored_in_unit(item)) {
                    storedByUnit[item.casketId].push_back(&item);
                }
            }
            json::Value rows = json::Value::array();
            for (const InventoryItem& item : player->inventory) {
                // Only items the shared database knows can be traded: a local
                // item has no id the other side could ever receive.
                if (item.dbItemId == 0) {
                    continue;
                }
                // An item inside a storage unit is put away, not on offer. It
                // is absent from the in-game backpack for the same reason, and
                // it travels WITH the unit if the unit is offered -- so it is
                // the unit's card, not its own, that says it is on the table.
                if (is_stored_in_unit(item) || is_base_weapon(item)) {
                    continue;  // put away, or the stock gun everybody has
                }
                json::Value row = trade_item_json(item, currency);
                if (is_storage_unit(item)) {
                    set_stored_summary(row,
                                       storedByUnit.count(item.itemId)
                                           ? storedByUnit[item.itemId]
                                           : std::vector<const InventoryItem*>{},
                                       currency);
                }
                rows.push_back(std::move(row));
            }
            result.set("items", std::move(rows));
            // The currency itself, because the composer derives figures no
            // command can precompute: a side's running total as items are
            // ticked, and the cash typed into the money field.
            result.set("money", currency_json(currency));
            responder.ok(std::move(result));
        });

    dispatcher.register_command("trade/create", Thread::Background,
        [&host, tradeListCache](const json::Value& params, Responder responder) {
            const unsigned long long target = parse_steam_id(trim_copy(params["steamId"].as_string()));
            if (target == 0) {
                responder.fail("That player could not be identified.");
                return;
            }

            const auto read_ids = [](const json::Value& list) {
                std::vector<long long> ids;
                for (const json::Value& id : list.items()) {
                    const long long value = id.as_integer(0);
                    if (value > 0) {
                        ids.push_back(value);
                    }
                }
                return ids;
            };
            const std::vector<long long> give = read_ids(params["give"]);
            const std::vector<long long> receive = read_ids(params["receive"]);
            // Money, in cents, on either side. The page sends CENTS and never
            // a formatted amount: parsing "$1,250.00" back into a number is
            // exactly the sort of round trip that eventually loses a decimal
            // place, and the wallet has been in cents since it became money.
            const long long giveCents = params["giveCents"].as_integer(0);
            const long long receiveCents = params["receiveCents"].as_integer(0);
            if (give.empty() && receive.empty() && giveCents <= 0 && receiveCents <= 0) {
                responder.fail("Pick at least one item, or put some money in, to trade.");
                return;
            }

            // Whether a storage unit is on either side. The page knows (it
            // drew the cards); the host does its own expansion regardless, so
            // this only chooses the verb -- see create_trade_offer.
            const bool carriesUnits = params["carriesUnits"].as_bool();
            // The note (up to 200 characters; the host counts and refuses
            // too) and, for a COUNTER, the offer being answered. The page
            // sends counterOf as the string id every trade row carries.
            const std::string note = trim_copy(params["note"].as_string());
            const unsigned long long counterOf = parse_steam_id(trim_copy(params["counterOf"].as_string()));

            std::string error;
            if (!host.inventory().create_trade_offer(target, give, receive,
                                                     giveCents, receiveCents, error, carriesUnits, note,
                                                     static_cast<long long>(counterOf))) {
                // The host validates and RESERVES every item; its refusal is
                // the only one that matters and it is passed through unedited.
                responder.fail(error.empty() ? "The offer was refused." : error);
                return;
            }
            // The pending list just gained a row; the cached reply no longer
            // describes it.
            tradeListCache->invalidate();
            json::Value payload = json::Value::object();
            payload.set("message", counterOf != 0 ? "Counter offer sent." : "Offer sent.");
            responder.ok(std::move(payload));
        });

    // -- trades overhaul (2026-09-14): blocks, settings, Looking-for, ----------
    // -- not-for-trade, admin view. Every one is a blocking host round trip. --

    // A host that predates a verb answers "Unknown action."; the page shows
    // one sentence for that rather than the host's, because it is the one
    // case the launcher knows something the host could not.
    const auto reword_unknown = [](std::string& error, const char* feature) {
        if (error.find("Unknown action") != std::string::npos) {
            error = std::string("This community host has not been updated for ") + feature +
                    " yet. The host operator needs to update it.";
        }
    };

    struct BlockVerb {
        const char* command;
        bool (InventoryManager::*call)(unsigned long long, std::string&);
        const char* success;
    };
    static const BlockVerb kBlockVerbs[] = {
        {"trade/block", &InventoryManager::block_player, "Player blocked. Any open offers between you were cancelled."},
        {"trade/unblock", &InventoryManager::unblock_player, "Player unblocked."},
    };
    for (const BlockVerb& verb : kBlockVerbs) {
        dispatcher.register_command(verb.command, Thread::Background,
            [&host, &dispatcher, verb, tradeListCache, reword_unknown](const json::Value& params, Responder responder) {
                const unsigned long long target = parse_steam_id(trim_copy(params["steamId"].as_string()));
                if (target == 0) {
                    responder.fail("That player could not be identified.");
                    return;
                }
                std::string error;
                if (!(host.inventory().*verb.call)(target, error)) {
                    reword_unknown(error, "blocking");
                    responder.fail(error.empty() ? "The community host refused that." : error);
                    return;
                }
                // A block cancels offers and drops requests: both lists moved.
                tradeListCache->invalidate();
                dispatcher.emit("trade.changed");
                dispatcher.emit("social.changed");
                json::Value payload = json::Value::object();
                payload.set("message", verb.success);
                responder.ok(std::move(payload));
            });
    }

    dispatcher.register_command("trade/blocks", Thread::Background,
        [&host, reword_unknown](const json::Value&, Responder responder) {
            std::vector<BlockRow> blocks;
            std::string error;
            if (!host.inventory().list_blocks(blocks, error)) {
                reword_unknown(error, "blocking");
                responder.fail(error.empty() ? "The block list is unavailable right now." : error);
                return;
            }
            json::Value rows = json::Value::array();
            for (const BlockRow& block : blocks) {
                json::Value row = json::Value::object();
                row.set("steamId", std::to_string(block.steamId));
                row.set("persona", block.persona.empty() ? std::to_string(block.steamId) : block.persona);
                row.set("createdAt", static_cast<long long>(block.createdAt));
                rows.push_back(std::move(row));
            }
            json::Value result = json::Value::object();
            result.set("blocks", std::move(rows));
            responder.ok(std::move(result));
        });

    dispatcher.register_command("trade/settings", Thread::Background,
        [&host, reword_unknown](const json::Value&, Responder responder) {
            int offersFrom = 0;
            bool reverse = false;
            std::string error;
            if (!host.inventory().get_trade_settings(offersFrom, reverse, error)) {
                reword_unknown(error, "trade settings");
                responder.fail(error.empty() ? "Trade settings are unavailable right now." : error);
                return;
            }
            json::Value result = json::Value::object();
            result.set("offersFrom", offersFrom);
            result.set("reverseView", reverse);
            responder.ok(std::move(result));
        });

    dispatcher.register_command("trade/settings-set", Thread::Background,
        [&host, reword_unknown](const json::Value& params, Responder responder) {
            const long long offersFrom = params["offersFrom"].as_integer(0);
            const bool reverse = params["reverseView"].as_bool();
            if (offersFrom < 0 || offersFrom > 2) {
                responder.fail("That is not a valid setting.");
                return;
            }
            std::string error;
            if (!host.inventory().set_trade_settings(static_cast<int>(offersFrom), reverse, error)) {
                reword_unknown(error, "trade settings");
                responder.fail(error.empty() ? "The community host refused that." : error);
                return;
            }
            json::Value payload = json::Value::object();
            payload.set("message", "Saved.");
            responder.ok(std::move(payload));
        });

    dispatcher.register_command("trade/definition-search", Thread::Background,
        [&host, reword_unknown](const json::Value& params, Responder responder) {
            const std::string query = trim_copy(params["query"].as_string());
            std::vector<DefinitionSearchRow> rows;
            std::string error;
            if (!query.empty() && !host.inventory().search_definitions(query, rows, error)) {
                reword_unknown(error, "the Looking-for board");
                responder.fail(error.empty() ? "The catalog search is unavailable right now." : error);
                return;
            }
            json::Value list = json::Value::array();
            for (const DefinitionSearchRow& row : rows) {
                json::Value entry = json::Value::object();
                entry.set("definitionId", std::to_string(row.definitionId));
                entry.set("name", row.displayName);
                entry.set("itemType", row.itemType);
                entry.set("rarity", row.rarity);
                list.push_back(std::move(entry));
            }
            json::Value result = json::Value::object();
            result.set("definitions", std::move(list));
            responder.ok(std::move(result));
        });

    dispatcher.register_command("trade/wants", Thread::Background,
        [&host, reword_unknown](const json::Value&, Responder responder) {
            std::vector<TradeWantRow> wants;
            std::string error;
            if (!host.inventory().list_wants(wants, error)) {
                reword_unknown(error, "the Looking-for board");
                responder.fail(error.empty() ? "The Looking-for list is unavailable right now." : error);
                return;
            }
            json::Value list = json::Value::array();
            for (const TradeWantRow& want : wants) {
                json::Value entry = json::Value::object();
                entry.set("wantId", std::to_string(want.wantId));
                entry.set("definitionId", std::to_string(want.definitionId));
                entry.set("name", want.displayName);
                entry.set("wearMin", want.wearMin);
                entry.set("wearMax", want.wearMax);
                entry.set("statTrak", want.statTrak);
                entry.set("createdAt", static_cast<long long>(want.createdAt));
                list.push_back(std::move(entry));
            }
            json::Value result = json::Value::object();
            result.set("wants", std::move(list));
            responder.ok(std::move(result));
        });

    dispatcher.register_command("trade/want-add", Thread::Background,
        [&host, reword_unknown](const json::Value& params, Responder responder) {
            const unsigned long long definitionId = parse_steam_id(trim_copy(params["definitionId"].as_string()));
            if (definitionId == 0) {
                responder.fail("Pick an item from the catalog first.");
                return;
            }
            const double wearMin = params["wearMin"].as_number();
            const double wearMax = params["wearMax"].is_null() ? 1.0 : params["wearMax"].as_number();
            const long long statTrak = params["statTrak"].is_null() ? -1 : params["statTrak"].as_integer(-1);
            std::string error;
            if (!host.inventory().add_want(definitionId, wearMin, wearMax, static_cast<int>(statTrak), error)) {
                reword_unknown(error, "the Looking-for board");
                responder.fail(error.empty() ? "The community host refused that." : error);
                return;
            }
            json::Value payload = json::Value::object();
            payload.set("message", "Added to your list.");
            responder.ok(std::move(payload));
        });

    dispatcher.register_command("trade/want-remove", Thread::Background,
        [&host, reword_unknown](const json::Value& params, Responder responder) {
            const unsigned long long wantId = parse_steam_id(trim_copy(params["wantId"].as_string()));
            if (wantId == 0) {
                responder.fail("That entry is no longer valid.");
                return;
            }
            std::string error;
            if (!host.inventory().remove_want(wantId, error)) {
                reword_unknown(error, "the Looking-for board");
                responder.fail(error.empty() ? "The community host refused that." : error);
                return;
            }
            json::Value payload = json::Value::object();
            payload.set("message", "Removed.");
            responder.ok(std::move(payload));
        });

    // The matches: one row per (want, owner, item), the item in the same
    // shape trade/list uses so the page draws it with ItemCard and prices it
    // from the same cache. The reverse view rides along as `wanted` and is
    // empty unless the player turned it on.
    dispatcher.register_command("trade/want-matches", Thread::Background,
        [&host, &prices, trade_item_json, reword_unknown](const json::Value&, Responder responder) {
            std::vector<TradeWantMatchRow> matches;
            std::vector<TradeWantMatchRow> wanted;
            std::string error;
            if (!host.inventory().match_wants(matches, wanted, error)) {
                reword_unknown(error, "the Looking-for board");
                responder.fail(error.empty() ? "The Looking-for board is unavailable right now." : error);
                return;
            }
            std::vector<InventoryItem> priceable;
            priceable.reserve(matches.size() + wanted.size());
            for (const TradeWantMatchRow& match : matches) priceable.push_back(match.item);
            for (const TradeWantMatchRow& match : wanted) priceable.push_back(match.item);
            prices.request(priceable);
            const CurrencyDefinition& currency = display_currency();
            const auto to_rows = [&](const std::vector<TradeWantMatchRow>& source) {
                json::Value list = json::Value::array();
                for (const TradeWantMatchRow& match : source) {
                    json::Value entry = json::Value::object();
                    entry.set("wantId", std::to_string(match.wantId));
                    entry.set("steamId", std::to_string(match.ownerSteamId));
                    entry.set("persona", match.ownerPersona.empty() ? std::to_string(match.ownerSteamId) : match.ownerPersona);
                    // Presence decided exactly as a friend row's is, so the
                    // dot on a match means what it means on the friends list.
                    const FriendPresence presence = match.ownerPresence >= 0
                        ? presence_from_wire(match.ownerPresence)
                        : presence_from_last_seen(match.ownerLastSeenAt);
                    entry.set("presence", presence_label(presence));
                    entry.set("online", presence != FriendPresence::Offline);
                    entry.set("lastSeenAt", static_cast<long long>(match.ownerLastSeenAt));
                    entry.set("item", trade_item_json(match.item, currency));
                    list.push_back(std::move(entry));
                }
                return list;
            };
            json::Value result = json::Value::object();
            result.set("matches", to_rows(matches));
            result.set("wanted", to_rows(wanted));
            result.set("money", currency_json(currency));
            responder.ok(std::move(result));
        });

    dispatcher.register_command("trade/no-offers", Thread::Background,
        [&host, reword_unknown](const json::Value&, Responder responder) {
            std::vector<unsigned long long> itemIds;
            std::string error;
            if (!host.inventory().list_no_offers(itemIds, error)) {
                reword_unknown(error, "the not-for-trade list");
                responder.fail(error.empty() ? "The not-for-trade list is unavailable right now." : error);
                return;
            }
            json::Value list = json::Value::array();
            for (const unsigned long long itemId : itemIds) {
                list.push_back(json::Value(static_cast<long long>(itemId)));
            }
            json::Value result = json::Value::object();
            result.set("itemIds", std::move(list));
            responder.ok(std::move(result));
        });

    dispatcher.register_command("trade/no-offers-set", Thread::Background,
        [&host, reword_unknown](const json::Value& params, Responder responder) {
            std::vector<unsigned long long> itemIds;
            for (const json::Value& id : params["itemIds"].items()) {
                const long long value = id.as_integer(0);
                if (value > 0) {
                    itemIds.push_back(static_cast<unsigned long long>(value));
                }
            }
            std::string error;
            if (!host.inventory().set_no_offers(itemIds, error)) {
                reword_unknown(error, "the not-for-trade list");
                responder.fail(error.empty() ? "The community host refused that." : error);
                return;
            }
            json::Value payload = json::Value::object();
            payload.set("message", "Saved.");
            responder.ok(std::move(payload));
        });

    // accept executes atomically; decline covers cancelling your own offer too,
    // because the host decides which of the two you are entitled to do.
    struct TradeVerb {
        const char* command;
        bool (InventoryManager::*call)(long long, std::string&);
        const char* success;
        // Whether the verb can have moved money. Only accept executes, so only
        // accept can: a cancel or a decline never touched a wallet, because
        // composing an offer never took anything out of one.
        bool movesMoney;
    };
    static const TradeVerb kTradeVerbs[] = {
        {"trade/accept", &InventoryManager::accept_trade_offer, "Trade completed.", true},
        {"trade/decline", &InventoryManager::decline_trade_offer, "Offer closed.", false},
    };
    for (const TradeVerb& verb : kTradeVerbs) {
        dispatcher.register_command(verb.command, Thread::Background,
            [&host, &dispatcher, verb, tradeListCache](const json::Value& params, Responder responder) {
                const std::string raw = trim_copy(params["tradeId"].as_string());
                const unsigned long long tradeId = parse_steam_id(raw);
                if (tradeId == 0) {
                    responder.fail("That offer is no longer valid.");
                    return;
                }
                std::string error;
                if (!(host.inventory().*verb.call)(static_cast<long long>(tradeId), error)) {
                    // A refusal can still have MOVED the offer: an accept on a
                    // storage unit whose contents changed cancels the trade
                    // as its answer. The page re-reads after any outcome, and
                    // that read must not be served from before the refusal.
                    tradeListCache->invalidate();
                    responder.fail(error.empty() ? "The community host refused that." : error);
                    return;
                }
                // The offer just moved between pending and history; the cached
                // list no longer says so.
                tradeListCache->invalidate();
                json::Value payload = json::Value::object();
                payload.set("message", verb.success);
                responder.ok(std::move(payload));

                // Items AND the wallet moved, and the header shows the wallet
                // on every page. Same call the admin top-up makes for the same
                // reason: the balance the launcher is holding is now the one
                // this account had a moment ago.
                if (verb.movesMoney) {
                    dispatcher.emit("inventory.changed");
                }
            });
    }
}

}  // namespace bridge
}  // namespace cs
