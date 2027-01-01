// ---------------------------------------------------------------------------
// Connecting to the host or database at the start, and the host window's own status tick.
//
// Split out of web_view_host.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#if defined(CS_HAVE_WEBVIEW2)

#include "web_view_host_impl.hpp"
#include "csgo_project/host_market_prices.hpp"

namespace cs {

// Starts the part of the client that is not the UI.
//
// AppHost constructs the services but deliberately does not start them --
// starting belongs to whichever front end is running, because the way
// results are delivered is front-end specific. GraphicalClient does this in
// start_database_backend_init(); this is the same two InventoryManager
// calls in the same documented order, reported over the bridge instead of
// through WM_APP and set_status().
//
// No inventory, backend or Steam logic is reimplemented here. What is NOT
// yet started is everything that needs the sign-in flow and the coordinator
// event listener -- see docs/MIGRATION.md section 8.6 and Stage 7. Until
// then `client/status` reports exactly what the launcher knows, which for a
// signed-out client is Steam identity and backend reachability.
void WebViewHost::Impl::start_client_backend()
{
    // Same order GraphicalClient::run() uses: the coordinator comes up
    // before the inventory backend, because the backend's URL may point at
    // it. Only one process on the machine wins the mutex and actually
    // hosts; the rest talk to the one that did.
    coordinatorBootstrap.start(host);

    // Fast phase: Steam identity and config files only. Documented as safe
    // on the UI thread because it never touches the network.
    host.inventory().initialize_local(module_directory());
    startup.mark_backend();
    announce_client_status();
    log_launcher_state(host, "local startup, before the backend is contacted");

    // ---- the player half of startup ----------------------------------
    //
    // Everything from here to the end of this function serves the person
    // sitting at this machine: syncing their skins into the game, pushing
    // their state to the backend, and the launcher's sounds. A community
    // host has no player -- there is no sign-in, so ClientState holds
    // nobody -- and on the host machine this was a one-second timer
    // reading a game folder on behalf of an account that is not signed in.
    //
    // Skipped rather than made harmless, which is the whole point of the
    // mode: work that is never started cannot go wrong at three in the
    // morning on the machine everybody else depends on.
    if (host_ui_mode()) {
        log_info("host", "Host window: skipping game sync, the backend push worker and "
                         "sounds. This process hosts; it does not play.");
        // The state-thread runner is skipped with them, and that is safe
        // rather than merely tolerated: AppHost::run_on_state_thread runs
        // the work INLINE when no runner is installed (see app_host.hpp),
        // and there is no UI thread mutating ClientState here to race
        // with -- nobody is signed in, and the one-second import tick
        // that would have been the other writer is one of the things
        // this branch is skipping.
        // Slow phase still runs -- the database is the reason this
        // process exists. Same call, same thread, same message.
        if (hwnd != nullptr && SetTimer(hwnd, kHostServicesTimerId, 2000, nullptr) != 0) {
            hostServicesTimerStarted = true;
        }
        backendThread = spawn_guarded_thread("backend-connect", [this]() {
            for (;;) {
                // The port first: without it connect_backend leaves the
                // database alone (20 Dec 2026). A host restarted right after
                // closing can have to wait a moment for it.
                if (!coordinatorBootstrap.hosting()) {
                    coordinatorBootstrap.start(host);
                }
                host.inventory().connect_backend();
                PostMessageW(hwnd, WM_CLIENT_BACKEND_READY, 0, 0);
                if (host_services_should_run(host)) {
                    return;
                }
                log_info("host", "Host window: not hosting yet (" + host.inventory().status().message +
                                     "). Trying again in 15 seconds.");
                std::unique_lock<std::mutex> retryLock(backendRetryMutex);
                if (backendRetryWake.wait_for(retryLock, std::chrono::seconds(15),
                                              [this]() { return backendRetryStop.load(); })) {
                    return;
                }
                if (host_services_should_run(host)) {
                    return;  // Reconnect got there first
                }
            }
        });
        return;
    }

    // Point ClientState at the game folder. This host did not do it at all
    // until now, which meant csgo_gc/inventory.txt was never written under
    // --ui web: the player owned skins the game never saw. The path comes
    // from the same config file the classic launcher reads.
    apply_game_sync_paths();

    // -- the GC seam, re-wired ------------------------------------------
    //
    // Three links lived only in the GDI renderer and went with it in Stage
    // 10: the one-second import tick (game -> launcher), the persist hook
    // (launcher -> backend) and the thread the acknowledgement runs on.
    // Without the first two, nothing a player did in game ever reached the
    // launcher, and the launcher's own writes then erased it.
    //
    // Ordered deliberately: the worker and the hook exist before the timer
    // can fire, so the first import already has somewhere to push to.
    start_backend_push_worker();
    host.state().set_on_state_persisted([this] { queue_backend_push(); });
    game.set_state_thread_runner([this](const std::function<void()>& work) {
        run_on_state_thread(work);
    });
    // The same hop, reachable from anything holding the AppHost -- which
    // is every bridge command. Thread::Background handlers that touch
    // ClientState (the shop's debit and delivery, to begin with) go
    // through this rather than writing it from the worker pool.
    host.set_state_thread_runner([this](const std::function<void()>& work) {
        run_on_state_thread(work);
    });
    // The Season Pass for inventory.txt (season_pass_link.hpp): the
    // writer asks for the block every time it writes; pass changes made
    // through the launcher's own pages ask for a fresh one at once.
    host.state().set_gc_operation_provider([this] {
        std::lock_guard<std::mutex> lock(passLinkMutex);
        return passLinkBlock;
    });
    host.set_pass_changed_hook([this] { refresh_pass_link("launcher"); });
    if (hwnd != nullptr && SetTimer(hwnd, kGcImportTimerId, 1000, nullptr) != 0) {
        gcImportTimerStarted = true;
    } else {
        debug_log("GC import tick: SetTimer FAILED - in-game changes will NOT reach the launcher.");
    }

    // Open the launcher's clips at the saved volume. Same ordering the
    // classic client uses -- config first, then init_sounds, so this picks
    // up the player's volume rather than MCI's default of full.
    {
        const std::map<std::string, std::string> config =
            read_launcher_config(controller_config_path());
        const auto entry = config.find("sound_volume");
        const auto muted = config.find("sound_enabled");
        int volume = kDefaultSoundVolumePercent;
        if (entry != config.end()) {
            volume = std::atoi(entry->second.c_str());
        }
        sounds.initialise(volume, muted == config.end() || muted->second != "0");
    }

    // Slow phase: may block for seconds, so it never runs here.
    backendThread = spawn_guarded_thread("backend-connect", [this]() {
        host.inventory().connect_backend();
        // If the window has already gone, PostMessage simply fails; there
        // is nothing left to tell.
        PostMessageW(hwnd, WM_CLIENT_BACKEND_READY, 0, 0);
    });
}

// Emits `trade.changed` when the set of offers is not what it was.
void WebViewHost::Impl::poll_trade_offers(std::string& fingerprint, bool& seeded)
{
    if (!host.inventory().ready() || host.inventory().status().steamId64 == 0) {
        return;
    }
    std::vector<TradeRow> trades;
    std::vector<TradeItemRow> items;
    std::string error;
    if (!host.inventory().list_trade_offers(trades, items, error)) {
        return;
    }
    std::string next;
    for (const TradeRow& trade : trades) {
        next += std::to_string(trade.tradeId);
        next += ':';
        next += std::to_string(trade.status);
        next += ';';
    }
    if (next == fingerprint) {
        seeded = true;
        return;
    }
    fingerprint = std::move(next);
    if (seeded && bridge) {
        bridge->emit("trade.changed");
    }
    seeded = true;
}

// A nudge, not a payload: the page re-reads client/status when it sees this.
void WebViewHost::Impl::host_window_status_tick()
{
    if (!bridge) {
        return;
    }
    ++hostServicesTicks;  // every two seconds
    if (!bridge->page_ready()) {
        if (hostServicesTicks < 5) {
            return;
        }
        log_info("host", "Host window: the page never said it was ready; counting it as ready now so its "
                         "status stays up to date.");
        bridge->mark_page_ready();
        lastHostStatusSeen.clear();
    }
    const auto& status = host.inventory().status();
    const std::string seen = std::to_string(static_cast<int>(status.backendMode)) + "|" +
                             (status.databaseConnected ? "1" : "0") + "|" + (status.schemaReady ? "1" : "0") +
                             "|" + (host_services_installed() ? "1" : "0");
    // Not the message text: the connect thread may be writing it right
    // now, and copying a string mid-write is not safe. The page reads the
    // message itself when it re-reads the status.
    if (seen != lastHostStatusSeen) {
        lastHostStatusSeen = seen;
        announce_client_status();
    }
}

void WebViewHost::Impl::announce_client_status()
{
    if (bridge) {
        bridge->emit("client.status-changed");
    }
}

// The same assets folder the classic launcher walks to. Loaded once the
// backend is up rather than at construction, because nothing shows a price
// before then and the two TSVs are a few hundred KB of parsing.
void WebViewHost::Impl::load_price_tables()
{
    std::filesystem::path assetDir = module_directory() / "assets";
    if (!std::filesystem::exists(assetDir)) {
        assetDir = module_directory() / ".." / "assets";
    }
    pricing.load(assetDir, [](const std::string& line) { debug_log(line); });

    // The end-of-season reward pool bands cases by their SHEET price, and
    // InventoryManager has never known anything about the price sheet --
    // it is owned here, next to the shop and the inventory grid. Handing it
    // over as a callback keeps it that way: the manager gets an answer to
    // "what is this worth", not a dependency on the tables that know.
    //
    // Installed the moment the sheet is loaded, and deliberately not
    // before: a lookup that answered 0 for everything would band every
    // case as unpriced, and a run that found an empty pool would refuse
    // rather than pay. The rollover checks for this callback and simply
    // waits for the next observation if it is not here yet.
    host.inventory().set_price_sheet_lookup([this](const std::string& itemName) -> long long {
        return pricing.sheet_cents_for_key(itemName);
    });
    // The same sheet, asked about one whole item (wear, StatTrak, pattern
    // premium): what the big drops feed on the Home page is priced and
    // filtered by, on the host. Gloves are skipped: they never drop from
    // a match, and pricing them reads a name cache this window's own
    // thread also writes.
    host.inventory().set_item_price_lookup([this](const InventoryItem& item) -> long long {
        if (item.itemName.find("Gloves") != std::string::npos ||
            item.itemName.find("Hand Wraps") != std::string::npos) {
            return 0;
        }
        // 20 Dec 2026: on the host with a CSFloat key, the shared list (the
        // sheet when CSFloat has none), stickers counted like quick sell. With
        // no key, exactly as before: the sheet, no stickers (review).
        if (!HostMarketPrices::instance().configured()) {
            return pricing.local_cents(item);
        }
        return HostMarketPrices::instance().value_cents(pricing, item);
    });

    // A price landing is a change the page must see. It is a nudge like
    // every other: React re-reads the item list, which is also what keeps
    // the total value honest while lookups are still in flight.
    itemImages.set_logger([](const std::string& line) { debug_log(line); });

    //
    // While a game runs (22 Oct 2026) the nudges are held and sent at most
    // every fifteen seconds from step_back_while_game_runs: each one is a
    // full inventory read and re-render, and lookups land every few
    // seconds -- work nobody in a match is waiting for.
    // Prices learnt in the last day come back from disk (22 Oct 2026), so
    // a start does not look every knife up on CSFloat again.
    prices.use_disk_cache(module_directory() / "price_cache.tsv");
    // 20 Dec 2026: this launcher's prices come from the host, which alone asks
    // CSFloat. Never CSFloat from here; the sheet when the host has none.
    prices.set_host_source([this](const std::vector<std::string>& keys,
                                  std::vector<InventoryPriceCache::KeyAnswer>& out) -> int {
        return host.inventory().fetch_market_prices(keys, out);
    });
    prices.set_listener([this]() {
        if (steppedBack.load()) {
            pricesWaiting = true;
            return;
        }
        if (bridge) {
            bridge->emit("inventory.prices");
        }
    });
}

void WebViewHost::Impl::update_inventory_service_hosting()
{
    // H2: the wiring itself now lives in host_runtime.cpp so the headless
    // host installs exactly the same handlers. What stays here is the
    // LIFECYCLE -- deciding when to install and when to tear down -- which
    // is the front end's job (see the warning at the top of app_host.hpp).
    const bool hosting = host_services_should_run(host);
    if (hosting == inventoryServiceHosted) {
        update_admin_database_helpers(host);
        return;
    }
    inventoryServiceHosted = hosting;

    if (!hosting) {
        heartbeat.stop();
        remove_host_services(host);
        update_admin_database_helpers(host);
        return;
    }

    update_admin_database_helpers(host);  // off, before the host's own go in
    install_host_services(host);
    // The 60-second aggregate line. A windowed host is still a host: the
    // operator watching its log after an incident needs the same numbers
    // the headless one prints.
    heartbeat.start(host);
}

}  // namespace cs

#endif  // CS_HAVE_WEBVIEW2
