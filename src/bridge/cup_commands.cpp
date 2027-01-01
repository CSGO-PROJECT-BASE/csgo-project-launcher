// ---------------------------------------------------------------------------
// The Weekly Cup: "cup/...", "admin/cup-...".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

namespace cs {
namespace bridge {

// Registers every command the pages can call about the cups.
void register_cup_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;

    // -- The Weekly Cup (25 Oct 2026) --------------------------------------
    //
    // Straight through to the host's /v1/cup route, with the wallet's money
    // format added so the page can show the prize pool in the player's
    // currency. The admin pair is refused by the host for anyone who is not
    // an admin; the Admin page only shows them to admins.
    {
        const auto cup_pass = [&host, &dispatcher](const std::string& action, const json::Value& params,
                                                   Responder& responder, bool twoVTwo) {
            CupClient client(host);
            const CupClient::Reply reply = client.call(action, params, twoVTwo);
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
            result.set("money", currency_json(display_currency()));
            responder.ok(std::move(result));
            if (action != "state") {
                dispatcher.emit(twoVTwo ? "cup2.update" : "cup.update");
            }
        };
        struct CupPassthrough {
            const char* command;
            const char* action;
            bool twoVTwo;
        };
        static const CupPassthrough kCupCommands[] = {
            {"cup/state", "state", false},
            {"cup/signup", "signup", false},
            {"cup/leave", "leave", false},
            {"cup/checkin", "checkin", false},
            {"admin/cup-settings", "admin_settings", false},
            {"admin/cup-action", "admin_action", false},
            // The Wednesday 2v2 cup (24 Dec 2026): the same, on /v1/cup2/.
            {"cup2/state", "state", true},
            {"cup2/signup", "signup", true},
            {"cup2/leave", "leave", true},
            {"cup2/checkin", "checkin", true},
            {"admin/cup2-settings", "admin_settings", true},
            {"admin/cup2-action", "admin_action", true},
        };
        for (const CupPassthrough& entry : kCupCommands) {
            const std::string action = entry.action;
            const bool twoVTwo = entry.twoVTwo;
            dispatcher.register_command(entry.command, Thread::Background,
                [cup_pass, action, twoVTwo](const json::Value& params, Responder responder) {
                    cup_pass(action, params, responder, twoVTwo);
                });
        }
    }
}

}  // namespace bridge
}  // namespace cs
