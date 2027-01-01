#pragma once

// ---------------------------------------------------------------------------
// AppHost — owns the application core, independent of any front end.
//
// Before this existed, ClientState and all six backend services were private
// members of the GDI window class (gui_app.cpp), and main.cpp owned nothing.
// Deleting the renderer therefore meant deleting the application — the blocker
// the React/WebView2 migration had to clear before anything else could start.
//
// AppHost now owns them. GraphicalClient holds references to the same objects
// and is otherwise unchanged; the WebView2 host will hold references to the
// same AppHost. Two front ends, one application core, one lifetime.
//
// Deliberately NOT here:
//
//   * Anything that draws, or knows a window exists.
//
//   * The worker threads and WM_APP marshalling. Those belong to whichever
//     front end is running, because the channel they post results to is
//     front-end specific — a message pump today, a bridge later.
//
//   * Service WIRING. It is tempting to give this class a wire_up() that
//     installs the coordinator handlers, and the first draft did. It was
//     wrong: update_inventory_service_hosting() installs and *tears down* the
//     inventory-service and Elo handlers depending on
//     InventoryManager::host_mode(), which can change at runtime. Hoisting it
//     into construction would make every client start serving the inventory
//     service. Wiring stays with the front end that manages its lifecycle;
//     this class only guarantees the objects outlive it.
// ---------------------------------------------------------------------------

#include "csgo_project/closing_limit.hpp"
#include "csgo_project/client_state.hpp"
#include "csgo_project/coordinator_api_client.hpp"
#include "csgo_project/coordinator_settings.hpp"
#include "csgo_project/elo_service.hpp"
#include "csgo_project/host_upkeep.hpp"
#include "csgo_project/inventory_manager.hpp"
#include "csgo_project/local_coordinator.hpp"
#include "csgo_project/matchmaking_service.hpp"
#include "csgo_project/host_web_service.hpp"
#include "csgo_project/partner_service.hpp"
#include "csgo_project/stats_service.hpp"
#include "csgo_project/auction_service.hpp"
#include "csgo_project/cup_service.hpp"
#include "csgo_project/duel_service.hpp"
#include "csgo_project/coach_sunday_service.hpp"
#include "csgo_project/year_card_service.hpp"
#include "csgo_project/team_service.hpp"

#include <atomic>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <utility>

namespace cs {

class AppHost {
public:
    explicit AppHost(CoordinatorSettings settings)
        : settings_(std::move(settings))
        , coordinatorApiClient_(settings_)
    {
    }


    AppHost(const AppHost&) = delete;
    AppHost& operator=(const AppHost&) = delete;

    ~AppHost() { stop_services(); }

    /**
     * Stops the services that own threads, in the one order that is safe.
     *
     * H3(3). Member destruction order alone could never get this right,
     * because the dependencies point BOTH ways: the coordinator's connection
     * threads call into InventoryManager / EloService / MatchmakingService
     * (a POST /v1/invsvc in flight), while the matchmaking timer thread calls
     * back into the coordinator to broadcast. Whichever member was destroyed
     * first, the other side had a live thread pointing at it. inventoryManager_
     * is declared last, so it was destroyed FIRST -- an in-flight hosted-service
     * request during teardown called into a destroyed manager.
     *
     * So: quiesce in dependency order before anything is destroyed. Since
     * 23 Dec 2026 the REQUESTS go first (close_requests): a match result that
     * is being saved as the host closes still finds everything it is handed on
     * to -- league points, the lobby, the leave bans -- running and wired. Then
     * the services, then a last wait for any request that is still busy, and
     * only then does the compiler get to destroy members. ClosingLimit ends the
     * program if all of that ever takes too long.
     *
     * A broadcast from a service whose coordinator has stopped does nothing:
     * the coordinator is there until the very end, it only no longer sends.
     *
     * Idempotent, so a front end that calls it explicitly on the way out and
     * the destructor calling it again is fine, and correct: the front end wants
     * the wait to happen while it can still log about it.
     */
    void stop_services()
    {
        close_requests();
        matchmakingService_.stop();
        // The team mode's maintenance tick.
        teamService_.stop();
        auctionService_.stop();
        // The Weekly Cup's tick (25 Oct 2026): it starts matches in matchmaking.
        cupService_.stop();
        cup2Service_.stop();  // the Wednesday 2v2 cup (24 Dec 2026)
        // Honour duels (2 Nov 2026): its timer and its log listener.
        duelService_.stop();
        // The Sunday coaching session (22 Dec 2026): its own thread and connection.
        coachSundayService_.stop();
        // Your 2026 (23 Dec 2026): its own thread and connection.
        yearCardService_.stop();
        // The numbers recorder: a last flush of the minute it was holding.
        statsService_.stop();
        localCoordinator_.wait_until_idle();
        // Again (23 Dec 2026): a late request, the cup or a duel may have started
        // a last piece of matchmaking work, such as a rating loss.
        matchmakingService_.stop();
        // Host upkeep (8 Nov 2026): float medals and the dead item clear-out, on
        // its own connection. LAST, because one of its steps may take minutes:
        // if ClosingLimit ends the program here, that step rolls back and is
        // done again another time, and everything else is safely stored.
        hostUpkeep_.stop();
    }

    /**
     * No new requests from here on, and the open ones are finished. The first
     * thing to do when closing; stop_services() does it for whoever did not.
     */
    void close_requests()
    {
        if (closing_) {
            return;
        }
        closing_ = true;
        start_closing_limit();
        localCoordinator_.stop(communityHost_ ? kHostRequestsFinishWithin : kLauncherRequestsFinishWithin);
    }

    /**
     * The time allowed for closing starts now (once, from any thread). For
     * whatever comes before close_requests(): waiting for the database to finish
     * connecting, which had no limit at all (23 Dec 2026).
     */
    void start_closing_limit()
    {
        closingLimit_.start(communityHost_ ? kHostClosesWithin : kLauncherClosesWithin);
    }

    /** Set when this process serves the community; it then takes longer to close. */
    void set_community_host() { communityHost_ = true; }

    // Accessors return references so a front end can bind them to reference
    // members and keep every existing call site (`state_.foo()`,
    // `inventoryManager_.bar()`) compiling untouched. The point of the
    // extraction is to move ownership, not to churn 289 call sites.
    //
    // Declaration order below mirrors the order these were constructed in as
    // GraphicalClient members, so construction and destruction sequencing is
    // unchanged by the move.
    ClientState& state() { return state_; }
    const ClientState& state() const { return state_; }

    /**
     * Runs `work` on the thread that owns ClientState, and BLOCKS until it has.
     *
     * ClientState belongs to the window thread: the GC import tick reads it
     * there once a second, and the backend push worker snapshots the
     * inventory there. A Thread::Background bridge command that mutates it is
     * a second writer, and for `walletBalanceCents` that is a torn read at
     * worst -- but for `inventory`, a vector that reallocates, it is a crash.
     *
     * GameLaunch already carries this exact hook for exactly this reason (see
     * StateThreadRunner there); this is the same thing where ClientState
     * actually lives, so anything holding an AppHost can reach it.
     *
     * With no runner installed the work runs INLINE, which is what a
     * single-threaded caller wants and what the tests get. So a front end that
     * forgets to wire it is no worse off than before it existed -- unlike a
     * hosted route, an unwired runner cannot silently do nothing.
     */
    using StateThreadRunner = std::function<void(const std::function<void()>&)>;
    void set_state_thread_runner(StateThreadRunner runner) { stateThreadRunner_ = std::move(runner); }

    void run_on_state_thread(const std::function<void()>& work)
    {
        if (stateThreadRunner_) {
            stateThreadRunner_(work);
            return;
        }
        work();
    }

    // ---- the Season Pass changed (6 Nov 2026) ------------------------
    //
    // The game reads the pass from inventory.txt (season_pass_link.hpp),
    // so anything that moves Stars or claims a tier -- a mission claimed, a
    // pass drop claimed on the launcher's page -- says so here, and the web
    // host asks the host for the pass again and rewrites the block. No hook
    // installed (the tests, the classic front end): nothing happens, which
    // only means the game sees the change on the next periodic refresh.
    void set_pass_changed_hook(std::function<void()> hook) { passChangedHook_ = std::move(hook); }
    void notify_pass_changed()
    {
        if (passChangedHook_) {
            passChangedHook_();
        }
    }

    // ---- coordinator session -------------------------------------------
    //
    // Empty until sign-in creates one. It lives here rather than as a
    // file-static in gui_app.cpp because both front ends need it: it is how
    // each decides whether subscribing to /events means anything yet.
    //
    // Guarded, unlike the global it replaced. That global was written on the
    // UI thread at sign-in and read from the event-listener thread on every
    // reconnect -- a data race on a std::string that happened not to have
    // bitten yet.
    std::string coordinator_session_id() const
    {
        std::lock_guard<std::mutex> lock(sessionMutex_);
        return coordinatorSessionId_;
    }

    void set_coordinator_session_id(std::string id)
    {
        std::lock_guard<std::mutex> lock(sessionMutex_);
        coordinatorSessionId_ = std::move(id);
    }

    void clear_coordinator_session_id()
    {
        std::lock_guard<std::mutex> lock(sessionMutex_);
        coordinatorSessionId_.clear();
    }

    /**
     * Points ClientState at the game folder, so what the player owns reaches
     * the game.
     *
     * This is GraphicalClient::update_game_sync_path, moved here because the
     * WebView2 host never had it -- and that was not a cosmetic gap. With
     * gcInventoryPath_ empty, every write_gc_inventory call in ClientState is
     * skipped, so under `--ui web` a granted or traded skin was stored, priced
     * and drawn, and never reached csgo_gc/inventory.txt. The launcher's whole
     * job, silently not done.
     *
     * `gameRunning` is how ClientState tells a write the game has definitely
     * seen (game closed) from a best-effort one (game running) -- see
     * mark_gc_inventory_acknowledged. It is a callback rather than a bool
     * because the answer changes while the launcher runs.
     *
     * Safe to call repeatedly; the executable path changes whenever the player
     * edits it or folder discovery finds one.
     */
    void wire_game_sync_paths(const std::string& executablePath,
                              std::function<bool()> gameRunning)
    {
        if (executablePath.empty()) {
            return;
        }
        // 18 Dec 2026: the saved path is UTF-8, like everywhere else in the
        // launcher. Reading it as a plain string used the old Windows code
        // page instead, so a game folder with Russian (or any non-English)
        // letters in it came out garbled: inventory.txt and mint_bridge.txt
        // were written to a folder that does not exist, and the player
        // started every game with no skins and no unboxing.
        const std::filesystem::path gameDir =
            std::filesystem::path(utf8_to_wide(executablePath)).parent_path();
        if (gameDir.empty()) {
            return;
        }
        const std::filesystem::path syncPath = gameDir / "csgo_project_state.tsv";
        state_.set_game_sync_path(syncPath);
        state_.set_gc_inventory_path(gameDir / "csgo_gc" / "inventory.txt");

        // A3: the reconnect used to be wired here, on every inventory.txt
        // write, as a "hot reload" signal to the game. It never was one.
        //
        // csgo_gc contains no socket, WebSocket or HTTP-client code at all
        // (its networking_* files are Steam datagram P2P to the game server),
        // so nothing in the game has ever subscribed to /events and
        // trigger_gc_reconnect could not reach it. What it DID reach was every
        // real subscriber: this launcher's own CoordinatorEventListener and,
        // on a community host, every remote client's listener. Each one
        // reconnected after a 500ms-8s backoff with no event replay, so an
        // inv.update or player.banned broadcast during that blind window was
        // simply lost -- a chatty writer degrading the exact push channel that
        // makes a grant land in under a second.
        //
        // The game picks up the write on its own, through the only channel
        // that exists: the inventory.txt mtime poll in steam_hook.cpp.
        //
        // The hook itself is deliberately left in place, unset: it is the one
        // place a future launcher->game signal would attach.
        state_.set_on_inventory_written(nullptr);
        state_.set_game_running_provider(std::move(gameRunning));
        state_.set_gc_voucher_provider([this]() { return inventoryManager_.status().gcVoucher; });

        // Immediately copy the app's state file to the game directory so any items
        // added previously are visible the next time the game is launched.
        // B6/G5: atomically, for the same reason persist_state's mirror is.
        // copy_file(overwrite_existing) truncates the destination first, and
        // the destination is the file csgo.exe's embedded coordinator reads.
        const std::filesystem::path appStatePath = module_directory() / "csgo_project_state.tsv";
        if (appStatePath != syncPath) {
            std::error_code existsEc;
            if (std::filesystem::exists(appStatePath, existsEc) && !existsEc) {
                mirror_file_atomically(appStatePath, syncPath);
            }
        }
    }

    CoordinatorSettings& settings() { return settings_; }
    const CoordinatorSettings& settings() const { return settings_; }

    CoordinatorApiClient& coordinator_api() { return coordinatorApiClient_; }
    LocalCoordinator& local_coordinator() { return localCoordinator_; }
    MatchmakingService& matchmaking() { return matchmakingService_; }
    EloService& elo() { return eloService_; }
    InventoryManager& inventory() { return inventoryManager_; }
    TeamService& team() { return teamService_; }
    /** The auction house's host half (10 Oct 2026); configured by host_runtime like the team service. */
    AuctionService& auction() { return auctionService_; }
    /** The Weekly Cup's host half (25 Oct 2026). */
    CupService& cup() { return cupService_; }
    /** The Wednesday 2v2 cup (24 Dec 2026): a second CupService with its own table, route and event. */
    CupService& cup2() { return cup2Service_; }
    /** Honour duels' host half (2 Nov 2026). */
    DuelService& duels() { return duelService_; }
    StatsService& stats() { return statsService_; }
    /** Float medals in the background and the dead item clear-out (8 Nov 2026). */
    HostUpkeep& upkeep() { return hostUpkeep_; }
    /** Signing in through Steam and the website's skin database (host_web_service.hpp). */
    HostWebService& web() { return webService_; }
    CoachSundayService& sunday() { return coachSundayService_; }
    /** Your 2026, the year card (23 Dec 2026). */
    YearCardService& yearCard() { return yearCardService_; }
    /** The partner API for sites such as cstracker.gg (22 Nov 2026). */
    PartnerService& partner() { return partnerService_; }

private:
    ClosingLimit closingLimit_;  // first, so it still watches while the rest goes
    bool closing_ = false;       // these two: only the thread that owns the host
    std::atomic<bool> communityHost_{false};

    mutable std::mutex sessionMutex_;
    std::string coordinatorSessionId_;
    StateThreadRunner stateThreadRunner_;
    std::function<void()> passChangedHook_;

    CoordinatorSettings settings_;
    ClientState state_;
    CoordinatorApiClient coordinatorApiClient_;
    LocalCoordinator localCoordinator_;
    MatchmakingService matchmakingService_;
    EloService eloService_;
    // Declared BEFORE inventoryManager_ so it is destroyed after it: the
    // inventory manager is the last member and destroyed first, and nothing
    // here may still be running when that happens (stop_services quiesces
    // the tick before any destructor runs; this is the belt to that brace).
    TeamService teamService_;
    AuctionService auctionService_;
    CupService cupService_;
    CupService cup2Service_{true};
    DuelService duelService_;
    StatsService statsService_;
    HostUpkeep hostUpkeep_;
    HostWebService webService_;
    CoachSundayService coachSundayService_;
    YearCardService yearCardService_;
    PartnerService partnerService_;
    InventoryManager inventoryManager_;
};

}  // namespace cs
