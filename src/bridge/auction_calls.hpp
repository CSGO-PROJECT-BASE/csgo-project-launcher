#pragma once

// ---------------------------------------------------------------------------
// Passing a request through to the host's auction route. Shared by the auction and quick sell commands.
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"
#include "item_json.hpp"

namespace cs {
namespace bridge {

// -- auction house (10 Oct 2026) ----------------------------------------
//
// Pass-throughs to the host's auction service (AuctionClient), with one
// translation on the way back: the host describes a listed item as its
// own "ITEM\t..." line, and the page draws a TradeItem, so every
// `itemLine` in a reply becomes an `item` built by trade_item_json --
// the same card the trade screen draws, priced and with its stickers.
// Money crosses as US cents with the display currency attached (`money`),
// like every other wallet figure.
inline auto make_auction_translate(InventoryPricing& pricing, InventoryPriceCache& prices, ItemImageResolver& images)
{
    const auto trade_item_json = make_trade_item_json(pricing, prices, images);
    const auto auction_translate = [trade_item_json](json::Value& value, const CurrencyDefinition& currency,
                                                     const auto& self) -> void {
        if (value.is_object()) {
            json::Value rebuilt = json::Value::object();
            for (const auto& member : value.members()) {
                if (member.first == "itemLine") {
                    InventoryItem item;
                    const std::string& line = member.second.as_string();
                    if (!line.empty() && InventoryManager::parse_service_item_line(line, item)) {
                        rebuilt.set("item", trade_item_json(item, currency));
                    } else {
                        rebuilt.set("item", json::Value());
                    }
                    continue;
                }
                json::Value child = member.second;
                self(child, currency, self);
                rebuilt.set(member.first, std::move(child));
            }
            value = std::move(rebuilt);
        } else if (value.is_array()) {
            json::Value rebuilt = json::Value::array();
            for (const json::Value& entry : value.items()) {
                json::Value child = entry;
                self(child, currency, self);
                rebuilt.push_back(std::move(child));
            }
            value = std::move(rebuilt);
        }
    };
    return auction_translate;
}

// Makes the function that passes an auction command from the page to the host.
inline auto make_auction_pass(AppHost& host, BridgeDispatcher& dispatcher, InventoryPricing& pricing, InventoryPriceCache& prices, ItemImageResolver& images)
{
    const auto auction_translate = make_auction_translate(pricing, prices, images);
    const auto auction_pass = [&host, &dispatcher, auction_translate](const std::string& action,
                                                                      const json::Value& params,
                                                                      Responder& responder,
                                                                      const char* emitOnSuccess) -> bool {
        AuctionClient client(host);
        const AuctionClient::Reply reply = client.call(action, params);
        if (!reply.ok) {
            responder.fail(reply.error.empty() ? "The host refused the request." : reply.error);
            return false;
        }
        const CurrencyDefinition& currency = display_currency();
        json::Value result = json::Value::object();
        for (const auto& member : reply.result.members()) {
            if (member.first != "ok") {
                result.set(member.first, member.second);
            }
        }
        auction_translate(result, currency, auction_translate);
        result.set("available", true);
        result.set("money", currency_json(currency));
        responder.ok(std::move(result));
        if (emitOnSuccess != nullptr && *emitOnSuccess != '\0') {
            dispatcher.emit(emitOnSuccess);
        }
        return true;
    };
    return auction_pass;
}

}  // namespace bridge
}  // namespace cs
