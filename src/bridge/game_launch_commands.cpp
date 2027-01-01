// ---------------------------------------------------------------------------
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

#include <windows.h>

namespace cs {
namespace bridge {

// Registers every command the pages can call about starting the game.
void register_game_launch_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    WindowOps& window = context.window;
    GameProcess& game = context.game;

    // -- game ---------------------------------------------------------------

    // Starts the game.
    //
    // Thread::Background: CreateProcessW plus a filesystem check, neither of
    // which belongs on the thread drawing the window.
    //
    // Settings are re-read from disk on every launch rather than cached, so an
    // option changed in the classic launcher's Settings screen takes effect
    // here without restarting anything.
    dispatcher.register_command("game/launch", Thread::Background,
        [&host, &game](const json::Value&, Responder responder) {
            // A highlight clip is filmed by a copy of the game running out of
            // sight. Said plainly, because "already running" would make no
            // sense to a player who cannot see any game.
            if (clips::busy() && game.running()) {
                responder.fail("A highlight clip is being filmed in the background. The game can be started as "
                               "soon as it is done, which is usually within a minute or two.");
                return;
            }
            const GameLaunchSettings settings = GameLaunchSettings::load();
            // THE GAME IS ALREADY OPEN (19 Nov 2026). Pressing Start Game with
            // the game open used to be refused with "Game controller is
            // already running (PID n)": 382 times in four weeks on 95 PCs,
            // half of them within 30 seconds of the game being started, while
            // it was still loading and had no window to see. Now the open
            // game is shown instead, and none of this counts as a failed
            // launch.
            {
                const GameProcess::OpenGame open = game.show_open_game(true);
                if (open.open && !open.filming) {
                    json::Value payload = json::Value::object();
                    payload.set("processId", static_cast<long long>(game.process_id()));
                    if (game.delayed_join_pending()) {
                        payload.set("message", std::string("The game is already starting for your match."));
                        payload.set("alreadyOpen", true);
                        responder.ok(std::move(payload));
                        return;
                    }
                    if (open.hasWindow) {
                        payload.set("message", std::string("The game is already open. It has been brought to the front."));
                        payload.set("alreadyOpen", true);
                        responder.ok(std::move(payload));
                        return;
                    }
                    // No window yet. A game takes up to a minute to show one
                    // on a slow disk; three minutes without one is a copy
                    // that is stuck out of sight, and that one is closed and
                    // started again here instead of being left to the player.
                    static constexpr long long kStuckWithoutWindowSeconds = 180;
                    if (open.openSeconds < kStuckWithoutWindowSeconds) {
                        payload.set("message", std::string("The game is still opening. It can take up to a minute "
                                                           "to appear."));
                        payload.set("alreadyOpen", true);
                        responder.ok(std::move(payload));
                        return;
                    }
                    log_warn("launch", "start game: the open game has had no window for "
                                           + std::to_string(open.openSeconds)
                                           + " seconds; closing it and starting again");
                    static constexpr DWORD kStuckGameCloseTimeoutMs = 15000;
                    const GameCloseResult closed = game.close_running(settings, kStuckGameCloseTimeoutMs);
                    if (!closed.allExited) {
                        responder.fail("A copy of the game that was stuck is still closing. Try again in a moment.");
                        return;
                    }
                }
            }
            // Too many items for the game (6 Dec 2026). Checked here as well as
            // in the launch itself so it is not counted as a failed launch:
            // nothing went wrong, the player has something to sort out. The
            // page asks inventory/game-limit first and shows its pop-up; this
            // is for an older page or a count that changed in between.
            {
                const std::size_t items = host.state().game_item_count();
                if (items > kGameItemLimit) {
                    responder.fail(game_item_limit_refusal(items));
                    return;
                }
            }
            const GameLaunchResult result = game.launch(settings, host.state());
            if (!result.success) {
                report_launch_failure(std::string(), false, result.message);
                responder.fail(result.message);
                return;
            }
            json::Value payload = json::Value::object();
            payload.set("message", result.message);
            payload.set("processId", static_cast<long long>(game.process_id()));
            responder.ok(std::move(payload));
        });

    // Whether a game started by THIS launcher is still running. The Start Game
    // button uses it to avoid offering a launch that would be refused.
    dispatcher.register_command("game/state", Thread::Caller,
        [&game](const json::Value&, Responder responder) {
            json::Value payload = json::Value::object();
            const bool running = game.running();
            payload.set("running", running);
            payload.set("processId", running ? static_cast<long long>(game.process_id()) : 0);
            // 19 Nov 2026: whether the game can be seen yet, so Start Game
            // can stay on "Starting..." until it can. Looks only; moves nothing.
            const GameProcess::OpenGame open = game.show_open_game(false);
            payload.set("hasWindow", open.hasWindow);
            payload.set("filming", open.filming);
            payload.set("openSeconds", open.openSeconds);
            responder.ok(std::move(payload));
        });

    // Connect to the match server.
    //
    // The address never crosses the bridge: the page asks to connect, and the
    // launcher -- which is what starts the game anyway -- supplies the server
    // it was told about with the final state.
    // The game's item limit (6 Dec 2026, kGameItemLimit in client_state.hpp).
    // Asked by the Home page before Start Game and the Play page before Find
    // Match, so a player over the limit gets a pop-up saying why and what to
    // do, rather than a search that goes nowhere or a game that crashes.
    // Thread::Caller like inventory/list: a count of what is already in
    // memory, nothing that can block.
    dispatcher.register_command("inventory/game-limit", Thread::Caller,
        [&host](const json::Value&, Responder responder) {
            const std::size_t items = host.state().game_item_count();
            json::Value result = json::Value::object();
            result.set("count", static_cast<long long>(items));
            result.set("limit", static_cast<long long>(kGameItemLimit));
            result.set("over", items > kGameItemLimit);
            responder.ok(std::move(result));
        });
}

}  // namespace bridge
}  // namespace cs
