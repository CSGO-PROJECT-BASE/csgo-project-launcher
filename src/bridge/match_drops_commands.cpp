// ---------------------------------------------------------------------------
// What matches dropped: "home/big-drops", "matches/my-drops".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"
#include "item_json.hpp"

namespace cs {
namespace bridge {

// Registers the commands for match drops.
void register_match_drops_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    ItemImageResolver& images = context.images;
    const auto drop_json = make_drop_json(images);

    // Every player's match drops worth GBP 500 or more from the last seven
    // days, newest first. Background: a host round trip.
    dispatcher.register_command("home/big-drops", Thread::Background,
        [&host, drop_json](const json::Value&, Responder responder) {
            std::vector<InventoryRepository::RecentDrop> drops;
            std::string error;
            if (!host.inventory().big_drops(drops, error)) {
                responder.fail(error.empty() ? "The host did not answer." : error);
                return;
            }
            const CurrencyDefinition& currency = display_currency();
            json::Value list = json::Value::array();
            for (const auto& drop : drops) {
                list.push_back(drop_json(drop, currency));
            }
            json::Value payload = json::Value::object();
            payload.set("drops", std::move(list));
            payload.set("windowDays", static_cast<long long>(InventoryManager::kBigDropsWindowSeconds / 86400));
            payload.set("minCents", InventoryManager::kBigDropMinUsdCents);
            payload.set("min", format_currency_value(InventoryManager::kBigDropMinUsdCents, currency));
            responder.ok(std::move(payload));
        });

    // The signed-in player's own match drops since `since` (a unix time on
    // the host's clock, which match times are also on). The after-match
    // screen asks this a few times after a match, as the drops land.
    dispatcher.register_command("matches/my-drops", Thread::Background,
        [&host, drop_json](const json::Value& params, Responder responder) {
            const long long since = params["since"].as_integer(0);
            if (since <= 0) {
                responder.fail("Since when?");
                return;
            }
            std::vector<InventoryRepository::RecentDrop> drops;
            std::string error;
            if (!host.inventory().my_drops_since(since, drops, error)) {
                responder.fail(error.empty() ? "The host did not answer." : error);
                return;
            }
            const CurrencyDefinition& currency = display_currency();
            json::Value list = json::Value::array();
            for (const auto& drop : drops) {
                list.push_back(drop_json(drop, currency));
            }
            json::Value payload = json::Value::object();
            payload.set("drops", std::move(list));
            responder.ok(std::move(payload));
        });
}

}  // namespace bridge
}  // namespace cs
