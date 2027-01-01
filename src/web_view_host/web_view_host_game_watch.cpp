// ---------------------------------------------------------------------------
// Keeping out of the way while the game runs, and noticing when it closes.
//
// Split out of web_view_host.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#if defined(CS_HAVE_WEBVIEW2)

#include "web_view_host_impl.hpp"

#include "csgo_project/fps_share.hpp"
#include "csgo_project/game_failed_report.hpp"
#include "csgo_project/game_problem.hpp"
#include "csgo_project/game_problem_rules.hpp"

namespace cs {

void WebViewHost::Impl::step_back_while_game_runs()
{
    const bool running = game.running();
    // The WebView2 processes are re-checked every half minute while a
    // game runs: a renderer that restarts mid-match comes back at normal
    // priority and has to be stepped back again.
    if (running && ++stepBackTicks >= 30) {
        stepBackTicks = 0;
        set_webview_processes_background(true);
    }
    // Prices that landed during the match reach the page every fifteen
    // seconds, and at once when the game closes (see load_price_tables).
    if ((!running || stepBackTicks % 15 == 0) && pricesWaiting.exchange(false) && bridge) {
        bridge->emit("inventory.prices");
    }
    update_page_visibility();
    if (running == steppedBack.load()) {
        return;
    }
    steppedBack = running;
    stepBackTicks = 0;
    // No CSFloat lookups while the game runs (22 Oct 2026); the queue
    // picks up where it left off when it closes.
    prices.set_paused(running);
    power::efficiency_mode_process(GetCurrentProcess(), running);
    // Below normal as well (22 Oct 2026): efficiency mode moves the
    // launcher to the slow cores, but at normal priority it still won a
    // tie against the game's own threads on a busy CPU.
    SetPriorityClass(GetCurrentProcess(), running ? BELOW_NORMAL_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS);
    set_webview_processes_background(running);
    update_page_visibility();
    if (webView) {
        ComPtr<ICoreWebView2_19> webView19;
        if (SUCCEEDED(webView.As(&webView19)) && webView19) {
            webView19->put_MemoryUsageTargetLevel(running ? COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_LOW
                                                          : COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_NORMAL);
        }
    }
    log_info("launch", running ? "a game is running: the launcher steps back to efficiency mode and low memory"
                               : "the game closed: the launcher is back to normal");
    if (!running && gameLookingToPlay.exchange(false) && !backgroundJobsStop.load()) {
        // Off the window thread: it is a request to the host. Guarded
        // (10 Nov 2026): an unexpected error is logged instead of closing
        // the launcher, and run() waits for it at shutdown.
        if (lookingToPlayRemoveThread.joinable()) {
            lookingToPlayRemoveThread.join();  // the previous one, from an earlier game
        }
        lookingToPlayRemoveThread = spawn_guarded_thread("looking-to-play-remove", [this]() {
            mmproto::Fields values;
            std::string error;
            if (matchmaking.raw_post("lfg_remove", std::string(), values, error)) {
                log_info("matchmaking", "Looking to Play: the game closed, so this player came off the list");
            }
        });
    }
}

// WEBVIEW2'S OWN PROCESSES STEP BACK TOO (22 Oct 2026). The launcher's
// interface does not run in the launcher's process: WebView2 draws it in
// its own browser, renderer and GPU processes, and efficiency mode on
// ours never reached them -- the renderer ran its scripts and the GPU
// process composited the page at full priority beside the game. While a
// game runs they go to below-normal priority and efficiency mode; both
// are undone when it closes. Only WebView2's processes for THIS launcher
// are touched (the environment lists exactly those).
void WebViewHost::Impl::set_webview_processes_background(bool background)
{
    if (!webView) {
        return;
    }
    ComPtr<ICoreWebView2_2> webView2;
    ComPtr<ICoreWebView2Environment> environment;
    ComPtr<ICoreWebView2Environment8> environment8;
    ComPtr<ICoreWebView2ProcessInfoCollection> infos;
    if (FAILED(webView.As(&webView2)) || !webView2 || FAILED(webView2->get_Environment(&environment)) ||
        !environment || FAILED(environment.As(&environment8)) || !environment8 ||
        FAILED(environment8->GetProcessInfos(&infos)) || !infos) {
        return;
    }
    UINT32 count = 0;
    if (FAILED(infos->get_Count(&count))) {
        return;
    }
    for (UINT32 index = 0; index < count; ++index) {
        ComPtr<ICoreWebView2ProcessInfo> info;
        INT32 processId = 0;
        if (FAILED(infos->GetValueAtIndex(index, &info)) || !info || FAILED(info->get_ProcessId(&processId)) ||
            processId <= 0) {
            continue;
        }
        const HANDLE process = OpenProcess(PROCESS_SET_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                           static_cast<DWORD>(processId));
        if (process == nullptr) {
            continue;
        }
        SetPriorityClass(process, background ? BELOW_NORMAL_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS);
        power::efficiency_mode_process(process, background);
        CloseHandle(process);
    }
}

// True when the game covers the launcher, so the launcher can rest.
bool WebViewHost::Impl::launcher_hidden_behind_game() const
{
    if (hwnd == nullptr) {
        return false;
    }
    if (IsIconic(hwnd) || !IsWindowVisible(hwnd)) {
        return true;
    }
    const HWND front = GetForegroundWindow();
    if (front == nullptr || front == hwnd || GetAncestor(front, GA_ROOTOWNER) == hwnd) {
        return false;
    }
    DWORD frontProcess = 0;
    GetWindowThreadProcessId(front, &frontProcess);
    if (frontProcess == 0 || frontProcess != game.process_id()) {
        return false;  // something else is in front: leave the page alone
    }
    // The game is in front. Hidden only when it fills the launcher's own
    // screen (fullscreen or borderless windowed).
    const HMONITOR gameMonitor = MonitorFromWindow(front, MONITOR_DEFAULTTONULL);
    if (gameMonitor == nullptr || gameMonitor != MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)) {
        return false;
    }
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    RECT gameRect{};
    if (!GetMonitorInfoW(gameMonitor, &monitor) || !GetWindowRect(front, &gameRect)) {
        return false;
    }
    return gameRect.left <= monitor.rcMonitor.left && gameRect.top <= monitor.rcMonitor.top &&
           gameRect.right >= monitor.rcMonitor.right && gameRect.bottom >= monitor.rcMonitor.bottom;
}

void WebViewHost::Impl::update_page_visibility()
{
    if (!controller) {
        return;
    }
    const bool hide = steppedBack && !attentionHoldsPage && launcher_hidden_behind_game();
    if (hide == pageHiddenForGame) {
        return;
    }
    pageHiddenForGame = hide;
    controller->put_IsVisible(hide ? FALSE : TRUE);
    log_info("launch", hide ? "the game covers the launcher: its page stops drawing"
                            : "the launcher is in view again: its page draws again");
}

void WebViewHost::Impl::hold_page_for_attention(bool hold)
{
    attentionHoldsPage = hold;
    update_page_visibility();
}

void WebViewHost::Impl::watch_match_recording_if_game_runs()
{
    if (++recordWatchTicks < 3) {
        return;
    }
    recordWatchTicks = 0;
    if (game.process_id() == 0) {
        return;
    }
    game.watch_match_recording(GameLaunchSettings::load());
}

// Until the host answers: every 10 seconds, later once a minute, and again
// after the launcher was closed and opened (game_failed_report.hpp).
void WebViewHost::Impl::send_game_failed_reports()
{
    game_failed_report::Report report;
    if (gameFailedSending.load() || backgroundJobsStop.load() ||
        !game_failed_report::due(matchmaking.identity(), report)) {
        return;
    }
    if (gameFailedThread.joinable()) {
        gameFailedThread.join();  // the last one is done
    }
    gameFailedSending.store(true);
    gameFailedThread = spawn_guarded_thread("game-failed-report", [this, report]() {
        mmproto::Fields fields;
        std::string error;
        bool reached = false;
        try {
            reached = matchmaking.raw_post(
                "game_failed", "lobbyId=" + report.lobbyId + "\nkind=" + report.kind + "\n", fields, error);
        } catch (...) {
        }
        if (reached) {
            game_failed_report::answered(report);
        } else {
            game_failed_report::not_reached(report);
        }
        gameFailedSending.store(false);
    });
}

void WebViewHost::Impl::report_game_exit_if_any()
{
    // 22 Dec 2026: a game problem waiting to be shown (the crash thread sets
    // one about 15 seconds after the game closed). The page reads game/problem.
    if (game_problem::take_unannounced() && bridge) {
        bridge->emit("game.problem");
    }
    game.running();  // reaps a game that has just ended, noting how
    fps_share::tick();  // FPS sharing: notes a PC on battery (23 Dec 2026)
    GameProcess::ExitNote exit;
    if (!game.take_exit(exit)) {
        return;
    }
    fps_share::game_closed();  // FPS sharing: the last read of fps_report.txt
    // The map and match result time of this game, forgotten at every close so
    // a later game's crash never carries them (round 2 review, 22 Dec 2026).
    const game_state_feed::LastSeen lastSeen = game_state_feed::take_last_seen();
    const mmproto::MatchmakingSnapshot snapshot = matchmaking.matchmaking();
    const LauncherActivity& activity = LauncherActivity::get();
#if defined(CS_VERSION)
    const std::string version = CS_VERSION;
#else
    const std::string version = "unknown";
#endif
    // THE GAME'S OWN ERROR MESSAGE (19 Nov 2026). A game that stops
    // itself ("Engine Error") says why, and the GC keeps that line in
    // cs_engine_error.txt (GC/client_error_note.cpp). Read for any game
    // that did not end cleanly and sent as the exit's reason, so the
    // numbers export names what is stopping games, not only how many.
    std::wstring gameFolder;
    std::string engineError;
    if (exit.code != 0) {
        try {
            const std::string gamePath = GameLaunchSettings::load().executablePath;
            if (!gamePath.empty()) {
                gameFolder = std::filesystem::u8path(gamePath).parent_path().wstring();
            }
        } catch (...) {
        }
        engineError = game_engine_error_note(gameFolder, exit.exitedAt);
    }
    // WHO HELD THE MEMORY (20 Dec 2026). A game that ran short of memory has
    // the GC's breakdown in gc_log.txt (GC/client_memory_breakdown.h). Sent
    // with the same report in a field of its own, so the reason keeps
    // grouping on the dashboard and the breakdown is there to read per crash.
    std::string memoryBreakdown;
    if (exit.code != 0) {
        memoryBreakdown = game_memory_breakdown(gameFolder, exit.exitedAt);
    }
    const std::string bodyStart =
        "{\"kind\":\"exit\",\"installId\":" + LauncherActivity::json_string(activity.install_id()) +
        ",\"steamId\":" + LauncherActivity::json_string(matchmaking.identity()) +
        ",\"version\":" + LauncherActivity::json_string(version) +
        ",\"exitCode\":" + std::to_string(exit.code) +
        ",\"ranSeconds\":" + std::to_string(exit.ranSeconds) +
        ",\"phase\":" + LauncherActivity::json_string(snapshot.phase) +
        ",\"inMatch\":" + (snapshot.phase == "complete" ? "true" : "false");
    const auto exit_body = [bodyStart, memoryBreakdown](const std::string& reason) {
        return bodyStart +
               (reason.empty() ? std::string() : ",\"reason\":" + LauncherActivity::json_string(reason.substr(0, 96))) +
               (memoryBreakdown.empty() ? std::string() : ",\"memory\":" + LauncherActivity::json_string(memoryBreakdown)) +
               "}";
    };
    // 22 Dec 2026: a game that caught its own crash (a stack overflow on the
    // menu system's thread, for one) writes "CS:GO Project_..._crash.mdmp"
    // in its folder and may end with a smaller code. Any code but 0 with
    // such a file from this run counts as a crash too; 0 is a clean exit.
    const bool gameWroteCrashFile =
        exit.code != 0 && exit.code < 0xC0000000ul &&
        !game_own_crash_file(gameFolder, exit.exitedAt, exit.ranSeconds).empty();
    const bool crashed = game_crash_file::counts_as_crash(exit.code, gameWroteCrashFile);
    if (!crashed) {
        activity.post_event("game_event", exit_body(engineError));
    }
    // DAMAGED GAME FILES (22 Dec 2026). Exit code 1 within a minute is the
    // game's start program failing to load bin\launcher.dll or another file
    // it needs (216 players in four weeks). The page offers
    // Check and fix files at once.
    // Round 2 review: only for a game that never got going (no window, and
    // nothing from our GC in gc_log.txt during the run).
    long long gcLogWrittenAt = 0;
    if (!gameFolder.empty()) {
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (GetFileAttributesExW((std::filesystem::path(gameFolder) / L"gc_log.txt").c_str(), GetFileExInfoStandard,
                                 &data)) {
            ULARGE_INTEGER t;
            t.LowPart = data.ftLastWriteTime.dwLowDateTime;
            t.HighPart = data.ftLastWriteTime.dwHighDateTime;
            gcLogWrittenAt = static_cast<long long>(t.QuadPart / 10000000ULL) - 11644473600LL;
        } else if (GetLastError() == ERROR_FILE_NOT_FOUND) {
            gcLogWrittenAt = -1;  // no log at all: the GC never wrote one
        }
    }
    const bool gcWrote = gcLogWrittenAt < 0
                             ? false
                             : game_problem::written_during_run(gcLogWrittenAt, exit.exitedAt, exit.ranSeconds);
    const bool damagedFiles =
        !crashed && game_problem::looks_like_damaged_files(exit.code, exit.ranSeconds, exit.launchedHere,
                                                           exit.windowSeen, gcWrote);
    // 23 Dec 2026: how the game ended while a match waits for this player, so
    // a first crash before getting in is let off. The host ignores it once
    // they have been in the match. A normal close is not reported: it takes
    // nothing back.
    if ((crashed || damagedFiles) && game_failed_report::phase_counts(snapshot.phase)) {
        game_failed_report::note(matchmaking.identity(), snapshot.lobbyId, crashed ? "crash" : "launch_failed");
    }
    if (damagedFiles) {
        game_problem::Problem problem;
        problem.kind = "files";
        problem.at = exit.exitedAt > 0 ? exit.exitedAt : static_cast<long long>(std::time(nullptr));
        game_problem::set(std::move(problem));
        log_warn("launch", "the game closed after " + std::to_string(exit.ranSeconds) +
                               " s with exit code 1: its files look damaged; the page offers Check and fix files");
    }
    if (crashed) {
        const std::string base = activity.host_base();
        GameExitDetails details;
        details.exitedAt = exit.exitedAt;
        details.ranSeconds = exit.ranSeconds;
        details.exitCode = exit.code;
        details.inMatch = snapshot.phase == "complete";
        details.phase = snapshot.phase;
        details.gameFolder = gameFolder;
        details.engineError = engineError;
        details.memoryBreakdown = memoryBreakdown;
        // For the crash record (22 Dec 2026): the map and the match result time.
        details.lastMap = lastSeen.mapName;
        details.matchEndedAt = lastSeen.matchEndedAt;
        std::thread([base, version, details, exit_body]() {
            std::string reason = details.engineError;
            try {
                std::this_thread::sleep_for(std::chrono::seconds(15));
                GameCrashForPage page;
                const std::string fromCrashFile = game_crash_reports_send(base, version, &details, &page);
                if (reason.empty()) {
                    reason = fromCrashFile;
                }
                // The crash window on the page (22 Dec 2026).
                if (page.filled) {
                    game_problem::Problem problem;
                    problem.kind = "crash";
                    problem.at = page.crashedAt;
                    problem.ticketedBefore = game_problem::ticket_opened_before(page.signature);
                    problem.crash = std::move(page);
                    game_problem::set(std::move(problem));
                }
            } catch (...) {
            }
            try {
                LauncherActivity::get().post_event("game_event", exit_body(reason));
            } catch (...) {
            }
        }).detach();
    }
    log_info("stats", "game ended (exit code " + std::to_string(exit.code) + " after " +
                          std::to_string(exit.ranSeconds) + "s" +
                          (snapshot.phase == "complete" ? ", during a match" : "") + ")" +
                          (engineError.empty() ? std::string() : ". The game said: " + engineError));
    // Which recordings that game saved (not for a game that was only
    // filming a highlight clip: that one never records).
    if (!clips::busy()) {
        log_match_recordings_after_game(GameLaunchSettings::load(), exit.ranSeconds);
    }
}

}  // namespace cs

#endif  // CS_HAVE_WEBVIEW2
