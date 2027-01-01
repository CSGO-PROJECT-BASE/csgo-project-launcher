// ---------------------------------------------------------------------------
// The Demos page, the player's own match recordings: "demos/...".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

namespace cs {
namespace bridge {

// Registers every command the pages can call about recordings.
void register_demos_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    GameProcess& game = context.game;
    MatchmakingSession& matchmaking = context.matchmaking;

    // -- demos (10 Nov 2026) --------------------------------------------------
    //
    // The Demos page in the Misc menu: every match recording on this PC
    // (demo_list.hpp), opened straight into the game, and made into a clip
    // with clips/find and clips/make given {demo}. The page only ever names a
    // recording by the place demos/list gave it; demos::demo_path refuses
    // anything else.

    dispatcher.register_command("demos/list", Thread::Background,
        [](const json::Value&, Responder responder) {
            const GameLaunchSettings settings = GameLaunchSettings::load();
            json::Value list = json::Value::array();
            for (const demos::DemoFile& demo : demos::list(settings)) {
                json::Value row = json::Value::object();
                row.set("file", demo.file);
                row.set("title", demo.title);
                row.set("map", demo.map);
                row.set("player", demo.player);
                row.set("server", demo.server);
                row.set("seconds", demo.seconds);
                row.set("tickRate", demo.tickRate);
                row.set("playedAt", demo.playedAt);
                row.set("endedAt", demo.endedAt);
                row.set("bytes", demo.bytes);
                row.set("own", demo.own);
                row.set("gotv", demo.gotv);
                row.set("writing", demo.writing);
                list.push_back(std::move(row));
            }
            json::Value result = json::Value::object();
            result.set("demos", std::move(list));
            const std::filesystem::path csgo = demos::csgo_folder(settings);
            result.set("folder", csgo.empty() ? std::string() : (csgo / "cs_recordings").u8string());
            result.set("gameSet", !csgo.empty());
            responder.ok(std::move(result));
        });

    // Opens a recording in the game. The open game (one this launcher started)
    // is told to play it; with no game open, the game is started straight
    // into it. Never while a match needs the player: "playdemo" leaves
    // whatever server the game is on, and leaving a live match is an abandon.
    dispatcher.register_command("demos/watch", Thread::Background,
        [&host, &game, &matchmaking](const json::Value& params, Responder responder) {
            if (clips::busy()) {
                responder.fail("A highlight clip is being made in the background. Recordings can be watched as soon "
                               "as it is done, which is usually within a minute or two.");
                return;
            }
            const mmproto::MatchmakingSnapshot snapshot = matchmaking.matchmaking();
            if (snapshot.ready_check() || snapshot.phase == "veto" || snapshot.phase == "changing_map" ||
                snapshot.phase == "complete") {
                responder.fail("You are in a match right now. Watch recordings once it is over.");
                return;
            }
            const GameLaunchSettings settings = GameLaunchSettings::load();
            const std::filesystem::path path = demos::demo_path(settings, params["demo"].as_string());
            if (path.empty()) {
                responder.fail("That recording is not on this PC any more.");
                return;
            }
            const demos::Header header = demos::read_header(path);
            if (!header.ok) {
                responder.fail("That file is not a match recording the game can play.");
                return;
            }
            const InventoryManager::Status& account = host.inventory().status();
            const demos::Prepared prepared = demos::prepare_to_watch(
                settings, path,
                server_baselines_asker(host, account.steamId64, header.map, demos::ended_at(path)));
            if (!prepared.ok) {
                responder.fail(prepared.error);
                return;
            }
            json::Value payload = json::Value::object();
            payload.set("note", prepared.note);
            const std::string sent = game.send_to_open_game("playdemo " + prepared.playName + "\n");
            if (sent == "sent") {
                log_info("core", "demos: the open game was told to play " + prepared.playName);
                payload.set("message", std::string("Opening the recording in your game."));
                payload.set("started", false);
                responder.ok(std::move(payload));
                return;
            }
            if (sent == "filming") {
                responder.fail("A highlight clip is being made in the background. Try again once it is done.");
                return;
            }
            if (sent == "unreachable") {
                responder.fail("Your game did not answer. If it is still loading, wait for its menu and press Watch "
                               "again.");
                return;
            }
            if (game.any_running(settings)) {
                responder.fail("The game is open, but it was not started from the launcher, so it cannot be told "
                               "to play the recording. Close it and press Watch again.");
                return;
            }
            const GameLaunchResult result = game.launch(settings, host.state(), "+playdemo " + prepared.playName);
            if (!result.success) {
                report_launch_failure(std::string(), false, result.message);
                responder.fail(result.message);
                return;
            }
            log_info("core", "demos: started the game straight into " + prepared.playName);
            payload.set("message", std::string("Starting the game. The recording plays as soon as it has loaded."));
            payload.set("started", true);
            responder.ok(std::move(payload));
        });

    dispatcher.register_command("demos/show", Thread::Background,
        [](const json::Value& params, Responder responder) {
            const std::filesystem::path path =
                demos::demo_path(GameLaunchSettings::load(), params["demo"].as_string());
            if (path.empty() || !demos::show_in_folder(path)) {
                responder.fail(path.empty() ? "That recording is not on this PC any more."
                                            : "Windows could not open the folder. The recording is at " +
                                                  path.u8string());
                return;
            }
            responder.ok(json::Value::object());
        });

    dispatcher.register_command("demos/delete", Thread::Background,
        [](const json::Value& params, Responder responder) {
            if (!demos::remove_demo(GameLaunchSettings::load(), params["demo"].as_string())) {
                responder.fail("The recording could not be deleted. Close the game if it is playing it.");
                return;
            }
            responder.ok(json::Value::object());
        });
}

}  // namespace bridge
}  // namespace cs
