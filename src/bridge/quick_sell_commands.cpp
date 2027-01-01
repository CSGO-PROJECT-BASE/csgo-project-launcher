// ---------------------------------------------------------------------------
// Quick sell and selling down to the item limit: "quicksell/...", "inventory/limit-...".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"
#include "auction_calls.hpp"

namespace cs {
namespace bridge {

// Registers the commands for quick sell.
void register_quick_sell_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    GameProcess& game = context.game;
    InventoryPricing& pricing = context.pricing;
    InventoryPriceCache& prices = context.prices;
    ItemImageResolver& images = context.images;
    const auto auction_pass = make_auction_pass(host, dispatcher, pricing, prices, images);

    // -- quick sell (10 Oct 2026) -------------------------------------------
    //
    // A skin sold straight back for wallet money, through the auction
    // service (it holds the prize pool the sale feeds). The page names items
    // by host id where it has one and by local id otherwise; both become host
    // ids here, the same way a listing's are found.
    const auto quicksell_ids = [&host](const json::Value& params) {
        std::vector<long long> ids;
        const auto add = [&ids](long long id) {
            if (id > 0 && std::find(ids.begin(), ids.end(), id) == ids.end()) {
                ids.push_back(id);
            }
        };
        for (const json::Value& value : params["dbItemIds"].items()) {
            add(value.as_integer(0));
        }
        std::vector<long long> localIds;
        for (const json::Value& value : params["itemIds"].items()) {
            if (value.as_integer(0) > 0) {
                localIds.push_back(value.as_integer(0));
            }
        }
        if (!localIds.empty()) {
            host.run_on_state_thread([&]() {
                for (const InventoryItem& item : host.state().sorted_inventory(InventorySort::MostRecent)) {
                    if (item.dbItemId > 0 &&
                        std::find(localIds.begin(), localIds.end(), static_cast<long long>(item.itemId)) != localIds.end()) {
                        add(item.dbItemId);
                    }
                }
            });
        }
        return ids;
    };

    // Prices a selection; changes nothing.
    dispatcher.register_command("quicksell/quote", Thread::Background,
        [quicksell_ids, auction_pass](const json::Value& params, Responder responder) {
            const std::vector<long long> ids = quicksell_ids(params);
            if (ids.empty()) {
                responder.fail("Those skins are not on the host yet; try again in a moment.");
                return;
            }
            json::Value list = json::Value::array();
            for (long long id : ids) {
                list.push_back(id);
            }
            json::Value forward = json::Value::object();
            forward.set("dbItemIds", std::move(list));
            auction_pass("quicksell_quote", forward, responder, "");
        });

    // Sells them. Refused while the game runs, like a listing: the game
    // holds its own copy of the inventory. On success the items leave this
    // launcher's copy the way a listed item does, and the wallet follows on
    // the host's inventory nudge.
    dispatcher.register_command("quicksell/sell", Thread::Background,
        [&host, &game, &dispatcher, quicksell_ids, auction_pass](const json::Value& params, Responder responder) {
            if (game.running()) {
                responder.fail("Close the game first. Quick selling from the launcher works on its copy of "
                               "your inventory, and a running game holds its own.");
                return;
            }
            const std::vector<long long> ids = quicksell_ids(params);
            if (ids.empty()) {
                responder.fail("Those skins are not on the host yet; try again in a moment.");
                return;
            }
            json::Value list = json::Value::array();
            for (long long id : ids) {
                list.push_back(id);
            }
            json::Value forward = json::Value::object();
            forward.set("dbItemIds", std::move(list));
            forward.set("expectedCents", params["expectedCents"].as_integer(0));
            const bool sold = auction_pass("quicksell_sell", forward, responder, "auction.changed");
            if (sold) {
                host.run_on_state_thread([&]() { host.state().remove_host_consumed(ids); });
                dispatcher.emit("inventory.changed");
            }
        });

    // The inventory limit (6 Dec 2026, item_limits.hpp): "quick sell the
    // cheapest items until I am at 10,000". The quote says how many would go
    // and roughly what they pay; each sell sells the next part (up to 1,000
    // items) of the list the host picked, so the pop-up can show progress.
    dispatcher.register_command("inventory/limit-quote", Thread::Background,
        [auction_pass](const json::Value&, Responder responder) {
            auction_pass("quicksell_limit_quote", json::Value::object(), responder, "");
        });
    dispatcher.register_command("inventory/limit-sell", Thread::Background,
        [&host, &game, &dispatcher](const json::Value&, Responder responder) {
            if (game.running()) {
                responder.fail("Close the game first. Quick selling from the launcher works on its copy of "
                               "your inventory, and a running game holds its own.");
                return;
            }
            AuctionClient client(host);
            const AuctionClient::Reply reply = client.call("quicksell_limit_sell", json::Value::object());
            if (!reply.ok) {
                responder.fail(reply.error.empty() ? "The host refused the request." : reply.error);
                return;
            }
            std::vector<long long> sold;
            for (const json::Value& id : reply.result["soldDbItemIds"].items()) {
                const long long value = id.is_string() ? std::strtoll(id.as_string().c_str(), nullptr, 10)
                                                       : id.as_integer(0);
                if (value > 0) {
                    sold.push_back(value);
                }
            }
            const CurrencyDefinition& currency = display_currency();
            json::Value result = json::Value::object();
            result.set("soldCount", reply.result["soldCount"].as_integer(0));
            result.set("totalCents", reply.result["totalCents"].as_integer(0));
            result.set("total", format_currency_value(reply.result["totalCents"].as_integer(0), currency));
            result.set("count", reply.result["count"].as_integer(0));
            result.set("remaining", reply.result["remaining"].as_integer(0));
            result.set("done", reply.result["done"].as_bool(false));
            result.set("nothingLeftToSell", reply.result["nothingLeftToSell"].as_bool(false));
            result.set("money", currency_json(currency));
            responder.ok(std::move(result));
            if (!sold.empty()) {
                host.run_on_state_thread([&host, sold]() { host.state().remove_host_consumed(sold); });
                dispatcher.emit("inventory.changed");
            }
        });
}

}  // namespace bridge
}  // namespace cs
