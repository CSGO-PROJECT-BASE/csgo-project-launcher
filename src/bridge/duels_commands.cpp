// ---------------------------------------------------------------------------
// Honour duels: "duel/...".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

namespace cs {
namespace bridge {

// Registers every command the pages can call about honour duels.
void register_duels_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    GameProcess& game = context.game;

    // -- honour duels (2 Nov 2026) --------------------------------------------
    //
    // Straight through to the host's /v1/duel route. duel/join is the one
    // that does something here: it asks the host which server this player's
    // duel is on (never an address from the page) and joins it like the
    // Servers tab does.
    {
        const auto duel_pass = [&host, &dispatcher](const std::string& action, const json::Value& params,
                                                    Responder& responder) {
            DuelClient client(host);
            const DuelClient::Reply reply = client.call(action, params);
            // 22 Dec 2026: they are searching for a match. The page asks, then
            // sends the same thing again with stopSearch.
            const std::string ask = reply.ok ? std::string() : reply.result["ask"].as_string();
            if (!ask.empty()) {
                json::Value question = json::Value::object();
                question.set("ask", ask);
                responder.ok(std::move(question));
                return;
            }
            if (!reply.ok) {
                responder.fail(reply.error.empty() ? "The host refused the request." : reply.error);
                return;
            }
            json::Value result = json::Value::object();
            for (const auto& member : reply.result.members()) {
                if (member.first != "ok") {
                    result.set(member.first, member.second);
                }
            }
            responder.ok(std::move(result));
            if (action != "state" && action != "record") {
                dispatcher.emit("duel.update");
            }
        };
        struct DuelPassthrough {
            const char* command;
            const char* action;
        };
        static const DuelPassthrough kDuelCommands[] = {
            {"duel/state", "state"},
            {"duel/challenge", "challenge"},
            {"duel/accept", "accept"},
            {"duel/decline", "decline"},
            {"duel/cancel", "cancel"},
            {"duel/record", "record"},
        };
        for (const DuelPassthrough& entry : kDuelCommands) {
            const std::string action = entry.action;
            dispatcher.register_command(entry.command, Thread::Background,
                [duel_pass, action](const json::Value& params, Responder responder) {
                    duel_pass(action, params, responder);
                });
        }
        dispatcher.register_command("duel/join", Thread::Background,
            [&host, &game](const json::Value&, Responder responder) {
                DuelClient client(host);
                const DuelClient::Reply reply = client.call("state", json::Value::object());
                if (!reply.ok) {
                    responder.fail(reply.error.empty() ? "The host did not answer." : reply.error);
                    return;
                }
                const json::Value& active = reply.result["active"];
                const std::string connect = active["connect"].as_string();
                if (!active.is_object() || connect.empty()) {
                    responder.fail("Your duel server is not ready yet. The Join button lights up when it is.");
                    return;
                }
                if (reply.result["inMatch"].as_bool(false)) {
                    responder.fail("Finish your match first.");
                    return;
                }
                join_server_in_game(host, game, connect, "your honour duel", std::move(responder));
            });
    }
}

}  // namespace bridge
}  // namespace cs
