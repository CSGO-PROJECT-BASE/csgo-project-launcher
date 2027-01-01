// ---------------------------------------------------------------------------
// The live events from the coordinator and the community host.
//
// Split out of web_view_host.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#if defined(CS_HAVE_WEBVIEW2)

#include "web_view_host_impl.hpp"

namespace cs {

void WebViewHost::Impl::stop_service_events()
{
    if (serviceEventsWindow) {
        serviceEventsWindow->store(nullptr);
        serviceEventsWindow.reset();
    }
    if (serviceEvents) {
        std::shared_ptr<CoordinatorEventListener> listener = std::move(serviceEvents);
        serviceEvents.reset();
        try {
            std::thread([listener]() { listener->stop(); }).detach();
        } catch (...) {
            listener->stop();
        }
    }
}

// The coordinator vocabulary reaches React as nudges. Payloads are not
// forwarded: the page re-reads whatever command owns that state, which is
// the same discipline the coordinator's own channel uses.
void WebViewHost::Impl::start_coordinator_events()
{
    CoordinatorEventListener::Config config;

    config.endpoint = [this](CoordinatorEventListener::Endpoint& endpoint,
                             std::string& errorOut) {
        CoordinatorUrlParseResult parsed;
        if (!try_parse_coordinator_url(host.settings().coordinatorUrl, parsed, errorOut)) {
            return false;
        }
        endpoint.host = parsed.host;
        endpoint.port = parsed.port;
        endpoint.secure = parsed.secure;
        return true;
    };

    config.session = [this]() { return host.coordinator_session_id(); };

    config.hello = [this]() -> std::optional<std::string> {
        const CoordinatorApiResult<std::string> hello =
            host.coordinator_api().getClientHelloTemplate();
        if (!hello.ok) {
            return std::nullopt;
        }
        return hello.data;
    };

    // Off the listener thread and onto the UI thread, same as every other
    // bridge message.
    config.sink = [this](std::string frame) {
        if (hwnd == nullptr) {
            return false;
        }
        auto* payload = new std::string(std::move(frame));
        if (!PostMessageW(hwnd, WM_COORDINATOR_FRAME, 0, reinterpret_cast<LPARAM>(payload))) {
            delete payload;
            return false;
        }
        return true;
    };

    config.logger = [](const std::string& line) { debug_log(line); };

    // 7 Oct 2026: THE COMMUNITY HOST'S FEED AS WELL.
    //
    // The listener above dials settings().coordinatorUrl, which on a
    // player's PC is the launcher's own built-in coordinator. The nudges
    // that matter to a player -- "your inventory changed", "the shop
    // changed", "your queue or party moved", "you were banned", team
    // updates -- are broadcast by the COMMUNITY host, on its own /events
    // feed at the service address, and nothing here ever dialled that. So
    // they never arrived and every page fell back on its 1 to 10 second
    // poll.
    //
    // A second listener, pointed at the service address (https included,
    // through Endpoint.secure). Same sink, so its frames take exactly the
    // path the local ones do, including the "is this addressed to me"
    // filter in forward_coordinator_event. It sends no hello: that
    // template comes from the local coordinator and means nothing to
    // another machine. Not started when no service address is set, or
    // when the service address IS this machine's own coordinator (then the
    // first listener already hears everything).
    //
    // It captures nothing of this object: the address is read once, here,
    // and the window comes through a shared slot that stop_service_events
    // empties. That is what lets it be stopped without waiting for it.
    bool wantServiceFeed = false;
    CoordinatorUrlParseResult service;
    {
        const std::string serviceUrl = host.inventory().configured_service_url();
        std::string ignored;
        if (!serviceUrl.empty() && try_parse_coordinator_url(serviceUrl, service, ignored)) {
            wantServiceFeed = true;
            CoordinatorUrlParseResult local;
            if (try_parse_coordinator_url(host.settings().coordinatorUrl, local, ignored) &&
                local.port == service.port) {
                std::string a = local.host;
                std::string b = service.host;
                const auto lower = [](std::string& text) {
                    for (char& c : text) {
                        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    }
                };
                lower(a);
                lower(b);
                const auto own = [](const std::string& name) {
                    return name == "localhost" || name == "127.0.0.1" || name == "[::1]";
                };
                if (a == b || (own(a) && own(b))) {
                    wantServiceFeed = false;
                }
            }
        }
    }

    coordinatorEvents.start(std::move(config));
    if (wantServiceFeed && !serviceEvents) {
        CoordinatorEventListener::Config serviceConfig;
        serviceConfig.endpoint = [service](CoordinatorEventListener::Endpoint& endpoint,
                                           std::string&) {
            endpoint.host = service.host;
            endpoint.port = service.port;
            endpoint.secure = service.secure;
            return true;
        };
        auto window = std::make_shared<std::atomic<HWND>>(hwnd);
        serviceConfig.sink = [window](std::string frame) {
            const HWND target = window->load();
            if (target == nullptr) {
                return false;
            }
            auto* payload = new std::string(std::move(frame));
            if (!PostMessageW(target, WM_COORDINATOR_FRAME, 0, reinterpret_cast<LPARAM>(payload))) {
                delete payload;
                return false;
            }
            return true;
        };
        serviceConfig.logger = [](const std::string& line) { debug_log(line); };
        serviceConfig.logLabel = "Community host";
        serviceEventsWindow = window;
        serviceEvents = std::make_shared<CoordinatorEventListener>();
        serviceEvents->start(std::move(serviceConfig));
    }
}

// Turns one coordinator frame into a bridge nudge.
//
// The page is only ever told an event NAME. Payloads are not forwarded:
// whatever changed, React re-reads the command that owns it. That is the
// same discipline the coordinator uses internally -- mm.state and
// party.state carry no payload at all and exist purely to prompt a
// re-fetch.
//
// The allow-list is deliberate. An event the page does not declare is
// logged and dropped rather than passed through, so the TypeScript event
// union stays the true description of what can arrive.
void WebViewHost::Impl::forward_coordinator_event(const std::string& frame)
{
    if (!bridge) {
        return;
    }

    std::string parseError;
    const json::Value message = json::parse(frame, parseError);
    if (!parseError.empty()) {
        debug_log("Coordinator frame was not valid JSON: " + parseError);
        return;
    }

    const std::string name = message["event"].as_string();
    if (name.empty()) {
        return;
    }

    static const char* const kForwarded[] = {
        "bootstrap.health",
        "bootstrap.warning",
        "coordinator.hello",
        // The host's item integrity checks (mint rate anomaly, a refused
        // item) recorded something (inventory_manager.cpp). No page
        // listens for it yet; forwarded so the Diagnostics count sees it
        // and the admin page can re-read once it listens.
        "integrity.event",
        "inv.update",
        "lobby.created",
        "lobby.joined",
        "mint.event",
        "mm.state",
        "party.state",
        "player.banned",
        "session.created",
        // An admin changed the shop or the season calendar on the host
        // (inventory_manager.cpp). Emitting it also drops this launcher's
        // shop and season-reward caches (bridge_commands.cpp).
        "shop.changed",
        "steam.connected",
        "steam.error",
        // The 5v5 team mode: a nudge that the gate, a season, a roster
        // or a match changed. Payload is a "scope" the page may use to
        // narrow its re-read; every team hook re-reads on it.
        "team.update",
        // The auction house (10 Oct 2026): a listing, a bid, a settlement
        // or a config change. Every auction page re-reads on it.
        "auction.update",
        // The Weekly Cup (25 Oct 2026): a sign-up, a check-in, a result.
        "cup.update",
        // The Wednesday 2v2 cup (24 Dec 2026).
        "cup2.update",
        // Honour duels (2 Nov 2026): a challenge, an answer, a score.
        "duel.update",
    };
    bool forwarded = false;
    for (const char* candidate : kForwarded) {
        if (name == candidate) {
            forwarded = true;
            break;
        }
    }
    if (!forwarded) {
        debug_log("Coordinator event not forwarded to the UI: " + name);
        return;
    }
#if !(defined(CS_ADMIN_BUILD) && CS_ADMIN_BUILD)
    // 22 Oct 2026: only the admin pages listen for these two, and a busy
    // evening sends thousands (4,755 mint and 665 integrity nudges in one
    // three-hour log). A player build drops them here instead of handing
    // each one to the page.
    if (name == "mint.event" || name == "integrity.event") {
        return;
    }
#endif

    // These two are addressed to a specific player. The GDI client filters
    // them the same way; without it every player's inventory change would
    // make this one re-read its own.
    if (name == "inv.update" || name == "player.banned") {
        const std::string target = message["payload"]["steamId"].as_string();
        const unsigned long long mine = host.inventory().status().steamId64;
        if (target.empty() || mine == 0 || target != std::to_string(mine)) {
            return;
        }
    }

    // A queue or party nudge brings the next poll forward rather than
    // driving the page directly. The page acts on `mm.changed`, which is
    // emitted only when the snapshot that comes back is actually
    // different -- so a nudge that repeats state costs nothing, and a
    // nudge that never arrives costs nothing either, because the poll runs
    // regardless. That second half is the bug this exists to fix.
    //
    // Still forwarded as well: the Diagnostics page counts coordinator
    // events, and silently swallowing two of them would hide exactly the
    // symptom someone would be looking for.
    if (name == "mm.state" || name == "party.state") {
        wake_matchmaking_poll();
    }

    // This player was banned. Not handled here: this is the event
    // listener's own thread, and signing out stops the listener. The
    // social poll is woken to do it (enforce_ban_if_refused).
    if (name == "player.banned") {
        banCheckRequested.store(true);
        socialNudged.store(true);
        socialWake.notify_all();
    }

    // The host says THIS player's inventory changed -- a trade the other
    // side just accepted, an admin grant. Bring the version check forward
    // instead of waiting out the ten seconds. The poll still runs
    // regardless: this nudge is best-effort, and section 22 is what
    // happens when something depends on one arriving.
    if (name == "inv.update") {
        // The flag is what the predicate reads; the notify only wakes the
        // thread up to read it. Set BEFORE the notify, or the wake can
        // observe the old value and go straight back to sleep.
        socialNudged.store(true);
        socialWake.notify_all();
    }

    // 22 Oct 2026: the auction house and the team mode say WHAT moved
    // ("scope": pool, bid, settled, config...). Passed on, so a page can
    // skip a re-read the change cannot affect -- the outbid badge does not
    // need the whole auction house again because somebody quick sold.
    if ((name == "auction.update" || name == "team.update") && message["payload"].is_object()) {
        bridge->emit(name, message["payload"]);
        return;
    }
    bridge->emit(name);
}

}  // namespace cs

#endif  // CS_HAVE_WEBVIEW2
