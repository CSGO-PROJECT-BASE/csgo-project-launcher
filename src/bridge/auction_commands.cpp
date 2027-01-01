// ---------------------------------------------------------------------------
// The auction house, the player's side and the admin's: "auction/...", "admin/auction-...".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"
#include "auction_calls.hpp"

namespace cs {
namespace bridge {

// Registers every command the pages can call about the auction house.
void register_auction_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    GameProcess& game = context.game;
    InventoryPricing& pricing = context.pricing;
    InventoryPriceCache& prices = context.prices;
    ItemImageResolver& images = context.images;
    const auto auction_pass = make_auction_pass(host, dispatcher, pricing, prices, images);

    struct AuctionPassthrough {
        const char* command;
        const char* action;
        const char* emitOnSuccess;
    };
    static const AuctionPassthrough kAuctionCommands[] = {
        {"auction/features", "features", ""},
        {"auction/list", "list", ""},
        {"auction/get", "get", ""},
        {"auction/mine", "mine", ""},
        // 22 Oct 2026: the sidebar badge's read -- the outbid ids alone.
        {"auction/outbid", "outbid", ""},
        {"auction/bid", "bid", "auction.changed"},
        // 4 Nov 2026: Buy Now -- ends the auction at its Buy Now price.
        {"auction/buynow", "buynow", "auction.changed"},
        {"auction/cancel", "cancel", "auction.changed"},
    };
    for (const AuctionPassthrough& entry : kAuctionCommands) {
        const std::string action = entry.action;
        const std::string emitOnSuccess = entry.emitOnSuccess;
        dispatcher.register_command(entry.command, Thread::Background,
            [auction_pass, action, emitOnSuccess](const json::Value& params, Responder responder) {
                auction_pass(action, params, responder, emitOnSuccess.c_str());
            });
    }

    // Listing is the one call that changes THIS launcher's inventory: the
    // item leaves for the host's escrow account, so the local copy drops it
    // the way a trade-up drops its inputs. Refused while the game runs, for
    // the same reason trade-ups and storage are.
    dispatcher.register_command("auction/create", Thread::Background,
        [&host, &game, &dispatcher, auction_pass](const json::Value& params, Responder responder) {
            if (game.running()) {
                responder.fail("Close the game first. Listing an item from the launcher works on its copy of "
                               "your inventory, and a running game holds its own.");
                return;
            }
            const long long localId = params["itemId"].as_integer(0);
            long long dbItemId = params["dbItemId"].as_integer(0);
            if (dbItemId <= 0 && localId > 0) {
                host.run_on_state_thread([&]() {
                    for (const InventoryItem& item : host.state().sorted_inventory(InventorySort::MostRecent)) {
                        if (static_cast<long long>(item.itemId) == localId) {
                            dbItemId = item.dbItemId;
                            break;
                        }
                    }
                });
            }
            if (dbItemId <= 0) {
                responder.fail("That item is not on the host yet; try again in a moment.");
                return;
            }
            json::Value forward = json::Value::object();
            forward.set("dbItemId", dbItemId);
            forward.set("startCents", params["startCents"].as_integer(0));
            forward.set("durationMinutes", params["durationMinutes"].as_integer(0));
            // 4 Nov 2026: optional Buy Now price, US cents; 0 = none.
            forward.set("buyNowCents", params["buyNowCents"].as_integer(0));
            const bool listed = auction_pass("create", forward, responder, "auction.changed");
            if (listed) {
                host.run_on_state_thread([&]() { host.state().remove_host_consumed({dbItemId}); });
                dispatcher.emit("inventory.changed");
            }
        });

#ifdef CS_ADMIN_BUILD
    // -- auction house, admin (10 Oct 2026) ---------------------------------
    {
        static const AuctionPassthrough kAuctionAdminCommands[] = {
            {"admin/auction-config", "admin_config", ""},
            {"admin/auction-config-set", "admin_config_set", "auction.changed"},
            {"admin/auction-list", "admin_list", ""},
            {"admin/auction-cancel", "admin_cancel", "auction.changed"},
            {"admin/auction-pool-adjust", "admin_pool_adjust", "auction.changed"},
            {"admin/quicksell-list", "admin_quicksell_list", ""},
        };
        for (const AuctionPassthrough& entry : kAuctionAdminCommands) {
            const std::string action = entry.action;
            const std::string emitOnSuccess = entry.emitOnSuccess;
            dispatcher.register_command(entry.command, Thread::Background,
                [auction_pass, action, emitOnSuccess](const json::Value& params, Responder responder) {
                    auction_pass(action, params, responder, emitOnSuccess.c_str());
                });
        }
    }
#endif  // CS_ADMIN_BUILD
}

}  // namespace bridge
}  // namespace cs
