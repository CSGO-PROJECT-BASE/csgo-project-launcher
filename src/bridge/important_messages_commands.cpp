// ---------------------------------------------------------------------------
// Important staff messages pop-up (27 Dec 2026): "messages/important".
//
// Answers {open, important}: whether the website's Messages page is live and
// how many unread important staff messages this player has. Refused while the
// game runs, so the pop-up never asks (or shows) over a game. The page
// (ImportantMessagePopup.tsx) also keeps it away from a found match.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

namespace cs {
namespace bridge {

// important staff messages, 27 Dec 2026.
void register_important_messages_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;

    dispatcher.register_command("messages/important", Thread::Background,
        [&host, &game = context.game](const json::Value&, Responder responder) {
            if (game.process_id() != 0) {
                responder.fail("game_running");
                return;
            }
            int important = 0;
            bool open = false;
            std::string error;
            if (!host.inventory().messages_important(important, open, error)) {
                // An older host without the page is a clear "off".
                if (error.find("Unknown action") == std::string::npos) {
                    responder.fail(error);
                    return;
                }
                open = false;
                important = 0;
            }
            json::Value result = json::Value::object();
            result.set("open", open);
            result.set("important", important);
            responder.ok(std::move(result));
        });
}

}  // namespace bridge
}  // namespace cs
