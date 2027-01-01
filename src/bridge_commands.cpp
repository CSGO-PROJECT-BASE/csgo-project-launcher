#include "csgo_project/bridge_commands.hpp"

// The command list the launcher's pages talk to. Each feature's commands are in their own file in
// src/bridge (this one was split up on 19 Dec 2026); what is left here is the start-up, the caches they
// share, the window buttons, and the calls that add every feature.

#include "bridge/bridge_shared.hpp"

namespace cs {
namespace bridge {

const char* backend_mode_name(InventoryManager::BackendMode mode)
{
    switch (mode) {
    case InventoryManager::BackendMode::HostDatabase:
        return "host-database";
    case InventoryManager::BackendMode::RemoteService:
        return "remote-service";
    case InventoryManager::BackendMode::Disabled:
        break;
    }
    return "disabled";
}

namespace {

json::Value host_status_json(const InventoryManager::Status& status)
{
    json::Value result = json::Value::object();
    result.set("steamDetected", status.steamDetected);
    result.set("steamRunning", status.steamRunning);
    result.set("databaseConnected", status.databaseConnected);
    result.set("schemaReady", status.schemaReady);
    result.set("backendMode", backend_mode_name(status.backendMode));
    // A 64-bit Steam id does not survive a JS number: 2^53 is not enough and
    // the last digits would be silently rounded. It crosses as a string, and
    // the TypeScript side types it as one.
    result.set("steamId64", std::to_string(status.steamId64));
    result.set("personaName", status.personaName);
    result.set("inventoryVersion", status.inventoryVersion);
    result.set("message", status.message);
    result.set("isAdmin", status.isAdmin);
    result.set("adminNeedsProof", status.adminNeedsProof);
    return result;
}

}  // namespace

}  // namespace bridge

using namespace bridge;

void register_bridge_commands(
    BridgeDispatcher& dispatcher,
    AppHost& host,
    WindowOps& window,
    GameProcess& game,
    MatchmakingSession& matchmaking,
    InventoryPricing& pricing,
    InventoryPriceCache& prices,
    ItemImageResolver& images,
    SoundPlayer& sounds,
    SessionOps& session,
    StartupTrace& startup,
    HostIdentity identity)
{
    // -- result caches ------------------------------------------------------
    //
    // One CommandCache per expensive read; see the class comment for the
    // serve/fetch/store contract. TTLs are ceilings only -- the emit-observer
    // below drops the right caches the moment a change is announced, so pages
    // stay correct and merely stop paying a network round trip for every open.
    const auto friendsCache = std::make_shared<CommandCache>(std::chrono::seconds(8));
    const auto shopCache = std::make_shared<CommandCache>(std::chrono::seconds(10));
    const auto eloProfileCache = std::make_shared<CommandCache>(std::chrono::seconds(30));
    const auto matchesCache = std::make_shared<CommandCache>(std::chrono::seconds(30));
    // Short: the host keeps its answer 25 seconds, and the two together are how
    // late a new name or rating can be on the ladder (30 at most, 19 Dec 2026).
    const auto leaderboardCache = std::make_shared<CommandCache>(std::chrono::seconds(5));
    const auto ratingsCache = std::make_shared<CommandCache>(std::chrono::seconds(30));
    const auto profileCache = std::make_shared<CommandCache>(std::chrono::seconds(20));
    // discord/status is deliberately NOT cached: after discord/connect the
    // page polls it until the link appears, and a cached "not linked" would
    // stall that flow.
    const auto newsCache = std::make_shared<CommandCache>(std::chrono::minutes(5));
    const auto seasonRewardsCache = std::make_shared<CommandCache>(std::chrono::seconds(60));

    // What invalidates what. Deliberately generous: dropping a cache costs one
    // extra fetch, serving a stale reply to the re-read an event just triggered
    // costs a wrong page.
    dispatcher.add_emit_observer([friendsCache, shopCache, eloProfileCache, matchesCache,
                                  leaderboardCache, ratingsCache, profileCache,
                                  seasonRewardsCache](const std::string& event) {
        if (event == "social.changed") {
            friendsCache->invalidate();
            profileCache->invalidate();
        } else if (event == "inventory.changed") {
            // Wallet and items: the shop shows the balance, profiles show both.
            shopCache->invalidate();
            profileCache->invalidate();
        } else if (event == "mm.changed") {
            // A match just started or ended somewhere in the pipeline.
            eloProfileCache->invalidate();
            matchesCache->invalidate();
            leaderboardCache->invalidate();
            ratingsCache->invalidate();
            profileCache->invalidate();
        } else if (event == "matches.changed") {
            // This player's match has just been scored (19 Dec 2026). Not the
            // match history: the read that noticed is what filled it.
            eloProfileCache->invalidate();
            leaderboardCache->invalidate();
            ratingsCache->invalidate();
            profileCache->invalidate();
        } else if (event == "shop.changed") {
            shopCache->invalidate();
            seasonRewardsCache->invalidate();
        } else if (event == "settings.changed") {
            // Money crosses the bridge as formatted strings, so a currency
            // change re-prices every cached reply that shows cash.
            shopCache->invalidate();
            profileCache->invalidate();
            seasonRewardsCache->invalidate();
        } else if (event == "auth.changed") {
            // A different account signed in: nothing cached is about them.
            friendsCache->invalidate();
            shopCache->invalidate();
            eloProfileCache->invalidate();
            matchesCache->invalidate();
            ratingsCache->invalidate();
            profileCache->invalidate();
        }
    });

    // -- host -------------------------------------------------------------

    dispatcher.register_command("host/status", Thread::Caller,
        [&host, &dispatcher, identity](const json::Value&, Responder responder) {
            json::Value result = json::Value::object();
            result.set("version", identity.version);
            result.set("buildStamp", identity.buildStamp);
            result.set("adminBuild", identity.adminBuild);
            result.set("uiMode", identity.uiMode);
            result.set("coordinatorUrl", host.settings().coordinatorUrl);

            // Every command this build answers.
            //
            // The page holds its own list of the commands it expects, and the
            // two are edited in different files and built by different tools.
            // A launcher older than its interface therefore fails one command
            // at a time, when somebody happens to click the thing that needs
            // it -- which is how "trade/mine is not implemented" was found by
            // opening a trade rather than by building.
            //
            // Sent so the page can compare the two at startup and say plainly
            // that the launcher is behind, instead of looking broken.
            json::Value commands = json::Value::array();
            for (const std::string& name : dispatcher.command_names()) {
                commands.push_back(name);
            }
            result.set("commands", std::move(commands));
            // Whether THIS process is the one hosting the embedded coordinator.
            // Only one on a machine wins the bootstrap mutex; the rest use it.
            result.set("coordinatorHosting", host.local_coordinator().is_running());
            responder.ok(std::move(result));
        });

    // Thread::Caller, not Background, and not by preference: InventoryManager
    // hands out `const Status&` with no lock, and the launcher has always read
    // it on the UI thread. Reading it from a worker while the backend thread
    // updates it would be a data race for a value that is already in memory.
    dispatcher.register_command("client/status", Thread::Caller,
        [&host](const json::Value&, Responder responder) {
            responder.ok(host_status_json(host.inventory().status()));
        });

    // Called once by the page after it has registered its event handlers.
    // Until then, events are held rather than delivered into a void -- see
    // BridgeDispatcher::emit. The page has to say this itself: native code
    // cannot tell the difference between "the document loaded" and "React has
    // mounted and subscribed".
    dispatcher.register_command("ui/ready", Thread::Caller,
        [&dispatcher, &startup](const json::Value& params, Responder responder) {
            // Answer first: the flush that follows may be a burst, and the
            // page's own call should not queue behind it.
            responder.ok();
            // Stage 9, and the only startup number the launcher cannot measure
            // by itself: everything from process start to the window is native,
            // but "the interface is usable" is a fact only the page knows. It
            // reports its own marks here, once, as part of the call it already
            // makes.
            startup.record_page_marks(params["bootMs"].as_integer(-1),
                                      params["renderMs"].as_integer(-1));
            dispatcher.mark_page_ready();
        });

    dispatcher.register_command("stats/screen", Thread::Caller,
        [&host](const json::Value& params, Responder responder) {
            responder.ok();
            LauncherActivity& activity = LauncherActivity::get();
            const std::string screen = LauncherActivity::clean_name(params["screen"].as_string());
            activity.set_screen(screen);
            const std::string step = LauncherActivity::step_for_screen(screen);
            const std::string installId = activity.install_id();
            if (step.empty() || installId.empty() || !activity.first_time(step)) {
                return;
            }
            const std::string& serviceUrl = host.inventory().configured_service_url();
            std::string base = serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
            while (!base.empty() && base.back() == '/') {
                base.pop_back();
            }
            if (base.empty()) {
                return;
            }
            const std::string body = "{\"installId\":\"" + installId + "\",\"step\":\"" + step + "\"}";
            std::thread([base, body]() {
                try {
                    http_post_url(base + "/v1/stats/step", body, 5000);
                } catch (...) {
                }
            }).detach();
        });

    // Where the time went before anything was on screen.
    dispatcher.register_command("diag/startup", Thread::Caller,
        [&startup](const json::Value&, Responder responder) {
            responder.ok(startup.to_json());
        });

    // Per-command bridge timings. The page renders them as a table; what makes
    // it useful is the queue column, which separates "this command is slow"
    // from "this command waited behind a slow one".
    dispatcher.register_command("diag/bridge-metrics", Thread::Caller,
        [&dispatcher](const json::Value&, Responder responder) {
            json::Value rows = json::Value::array();
            for (const auto& entry : dispatcher.metrics()) {
                json::Value row = json::Value::object();
                row.set("command", entry.first);
                row.set("calls", entry.second.calls);
                row.set("failures", entry.second.failures);
                row.set("totalMicros", entry.second.totalMicros);
                row.set("maxMicros", entry.second.maxMicros);
                row.set("queueMicros", entry.second.queueMicros);
                row.set("maxQueueMicros", entry.second.maxQueueMicros);
                rows.push_back(std::move(row));
            }
            json::Value result = json::Value::object();
            result.set("commands", std::move(rows));
            responder.ok(std::move(result));
        });

    // -- player -----------------------------------------------------------

    // The signed-in player's own summary: what the Home page shows.
    //
    // Thread::Caller for the same reason client/status is -- this reads
    // ClientState, which the launcher has always read on the UI thread.
    //
    // Note what is NOT here: the skill rating. ClientState carries a
    // strikeRating field, but whether a player is allowed to SEE a rating is
    // decided by the Elo service (placements must be finished), and that
    // answer only arrives over the network. Returning the local field would
    // leak a rating the server deliberately withholds, so the rating comes
    // from elo/profile and nowhere else.
    dispatcher.register_command("player/summary", Thread::Caller,
        [&host](const json::Value&, Responder responder) {
            json::Value result = json::Value::object();
            const PlayerProfile* player = host.state().current_player();
            if (player == nullptr) {
                result.set("signedIn", false);
                responder.ok(std::move(result));
                return;
            }
            result.set("signedIn", true);
            result.set("personaName", player->username);
            // The player's own Steam id. The header's profile chip needs it to
            // show their avatar, and "me" is exactly the identity a summary of
            // me should carry -- every other page was resolving it from
            // client/status separately.
            result.set("steamId", std::to_string(host.inventory().status().steamId64));
            {
                const CurrencyDefinition& currency = display_currency();
                set_money(result, "wallet", player->walletBalanceCents, currency);
                result.set("currency", currency.code);
            }
            result.set("friendCount", static_cast<long long>(player->friendIds.size()));
            // The status this player chose, in the launcher's own words. The
            // GDI rail prefers a live heartbeat when it has one; that map is
            // its own cache, and what is stored here is what the player set.
            result.set("presence", presence_label(host.state().presence_for(player->playerId)));
            responder.ok(std::move(result));
        });

    // Changing it. The vocabulary is closed on purpose: the three statuses the
    // classic picker offers are the three a player may set, and "in match" or
    // "queueing" are things the launcher OBSERVES rather than things anyone
    // announces about themselves.
    dispatcher.register_command("presence/set", Thread::Caller,
        [&host, &dispatcher](const json::Value& params, Responder responder) {
            const std::string wanted = params["presence"].as_string();
            FriendPresence presence = FriendPresence::Online;
            if (wanted == "away") {
                presence = FriendPresence::Away;
            } else if (wanted == "offline") {
                presence = FriendPresence::Offline;
            } else if (wanted != "online") {
                responder.fail("That is not a status you can set.");
                return;
            }

            const ActionResult result = host.state().set_presence(presence);
            if (!result.success) {
                responder.fail(result.message);
                return;
            }
            json::Value payload = json::Value::object();
            payload.set("presence", presence_label(presence));
            payload.set("message", result.message);
            responder.ok(std::move(payload));
            // Anything else showing the player's own status re-reads it.
            dispatcher.emit("client.status-changed");
        });

    // -- one file per feature, in src/bridge ----------------------------------
    BridgeContext context{dispatcher, host, window, game, matchmaking, pricing, prices, images, sounds,
                          session, startup, identity, friendsCache, shopCache, eloProfileCache, matchesCache,
                          leaderboardCache, ratingsCache, profileCache, newsCache, seasonRewardsCache};
    register_missions_commands(context);
    register_rating_commands(context);
    register_game_launch_commands(context);
    register_game_problem_commands(context);
    register_clips_commands(context);
    register_clip_uploads_commands(context);
    register_montage_commands(context);
    register_demos_commands(context);
    register_warmup_commands(context);
    register_friends_commands(context);
    register_matchmaking_commands(context);
    register_server_list_commands(context);
    register_party_commands(context);
    register_match_history_commands(context);
    register_profile_commands(context);
    register_inventory_commands(context);
    register_item_preview_commands(context);
    register_skin_database_commands(context);
    register_loadouts_commands(context);
    register_match_drops_commands(context);
    register_sticker_studio_commands(context);
    register_charms_commands(context);
    register_inventory_clear_commands(context);
    register_trading_commands(context);
    register_sign_in_commands(context);
    register_join_commands(context);
    register_important_messages_commands(context);
    register_settings_commands(context);
    register_pass_commands(context);
    register_shop_commands(context);
    register_discord_commands(context);
    register_update_commands(context);
    register_news_commands(context);
    register_tradeup_commands(context);
    register_auction_commands(context);
    register_cup_commands(context);
    register_duels_commands(context);
    register_quick_sell_commands(context);
    // NOT IN THIS RELEASE: the commands behind our staff screens. The work they
    // did is still in inventory_manager and the services, marked NOT CONNECTED.
    // To make staff screens of your own, write a file in src/bridge that
    // registers your commands, for the host only (CS_ADMIN_BUILD), and call it
    // here.
    register_quick_open_commands(context);

    // -- window -----------------------------------------------------------
    //
    // All Thread::Caller: these must run on the thread that owns the window,
    // and each is a single call into the platform.

    dispatcher.register_command("window/drag", Thread::Caller,
        [&window](const json::Value&, Responder responder) {
            // Answer before the gesture starts. A drag does not return until
            // the user lets go, and the page's request would otherwise look
            // like a hung call for as long as the window is being moved.
            responder.ok();
            window.begin_drag_or_toggle();
        });

    dispatcher.register_command("window/resize", Thread::Caller,
        [&window](const json::Value& params, Responder responder) {
            // Answered first for the same reason as window/drag: the sizing
            // loop does not return until the mouse is let go.
            const std::string edge = params["edge"].as_string();
            responder.ok();
            window.begin_resize(edge);
        });

    dispatcher.register_command("window/minimize", Thread::Caller,
        [&window](const json::Value&, Responder responder) {
            window.minimize();
            responder.ok();
        });

    dispatcher.register_command("window/toggle-maximize", Thread::Caller,
        [&window](const json::Value&, Responder responder) {
            responder.ok(json::Value(window.toggle_maximize()));
        });

    dispatcher.register_command("window/state", Thread::Caller,
        [&window](const json::Value&, Responder responder) {
            json::Value result = json::Value::object();
            result.set("maximized", window.is_maximized());
            responder.ok(std::move(result));
        });

    dispatcher.register_command("window/close", Thread::Caller,
        [&window](const json::Value&, Responder responder) {
            responder.ok();
            window.close();
        });

    // 23 Dec 2026: really quits, even with "keep running in the tray" on. The
    // accept-the-terms screen's "close the app" ways out use it.
    dispatcher.register_command("window/quit", Thread::Caller,
        [&window](const json::Value&, Responder responder) {
            responder.ok();
            window.quit();
        });

    // -- team mode --------------------------------------------------------
    //
    // "team/..." in every build, "admin/team-..." in the admin build; all of
    // them pass-throughs to the host's /v1/team route. Registered last so
    // host/status's command list carries them like everything above.
    register_team_bridge_commands(dispatcher, host, identity.adminBuild);
}

}  // namespace cs
