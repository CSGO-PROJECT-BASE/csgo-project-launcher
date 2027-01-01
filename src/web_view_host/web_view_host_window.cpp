// ---------------------------------------------------------------------------
// The window itself: making it, its Windows messages, moving, sizing and closing.
//
// Split out of web_view_host.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#if defined(CS_HAVE_WEBVIEW2)

#include "web_view_host_impl.hpp"
#include "csgo_project/host_market_prices.hpp"
#include "csgo_project/host_shop_prices.hpp"

namespace cs {

// Every message from Windows to the window comes in here.
LRESULT CALLBACK WebViewHost::Impl::window_proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    Impl* self = nullptr;
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<Impl*>(create->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd = hwnd;
    } else {
        self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self != nullptr) {
        // NOTHING THROWS OUT OF A WINDOW PROCEDURE (sweep, 27 Sep 2026).
        // An exception unwinding through user32's frames is undefined and
        // in practice ends the process, so a bad_alloc or a bad parse in
        // any handler below closed the launcher. It is logged and the
        // message is treated as handled.
        try {
            return self->handle_message(hwnd, message, wParam, lParam);
        } catch (const std::exception& exception) {
            log_error("window", "Message " + std::to_string(message) + " failed: " + exception.what());
            return 0;
        } catch (...) {
            log_error("window", "Message " + std::to_string(message) + " failed.");
            return 0;
        }
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT WebViewHost::Impl::handle_message(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    // Explorer made the taskbar again: the tray icon is gone with the old
    // one and has to be put back (not a fixed number, so not a case).
    if (taskbarCreatedMessage != 0 && message == taskbarCreatedMessage) {
        matchTrayIconShown = false;
        if (trayResident) {
            ensure_tray_icon();
        }
        return 0;
    }
    switch (message) {
    case WM_ACTIVATE:
        // Back in front (or not): the page is shown at once rather than on
        // the next once-a-second check (see update_page_visibility).
        update_page_visibility();
        return DefWindowProcW(window, message, wParam, lParam);

    case WM_SIZE:
        layout_controller();
        update_page_visibility();
        // The page is deliberately NOT hidden when the window is
        // minimised (reviewed 28 Sep 2026): a hidden WebView2 page has its
        // timers slowed to once a minute after five minutes, and the
        // queue timer, ping check and Discord link poll run on timers.
        // The drifting backdrop already stops while the launcher is not
        // the active window, which is where the saving was.
        return 0;

    case WM_DPICHANGED: {
        dpi = HIWORD(wParam);
        const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
        if (suggested != nullptr) {
            SetWindowPos(window, nullptr,
                suggested->left, suggested->top,
                suggested->right - suggested->left,
                suggested->bottom - suggested->top,
                SWP_NOZORDER | SWP_NOACTIVATE);
        }
        layout_controller();
        return 0;
    }

    case WM_GETMINMAXINFO: {
        auto* minMax = reinterpret_cast<MINMAXINFO*>(lParam);
        minMax->ptMinTrackSize.x = scale_for_dpi(kMinimumWidth, dpi);
        minMax->ptMinTrackSize.y = scale_for_dpi(kMinimumHeight, dpi);
        return 0;
    }

    case WM_NCCALCSIZE:
        // Same custom frame as the GDI client: no native title bar, but
        // WS_OVERLAPPEDWINDOW is kept so snap layouts, the minimise
        // animation and the DWM shadow all still work.
        if (wParam == TRUE) {
            auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
            if (IsZoomed(window)) {
                const int frameX = GetSystemMetrics(SM_CXSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
                const int frameY = GetSystemMetrics(SM_CYSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
                params->rgrc[0].left += frameX;
                params->rgrc[0].top += frameY;
                params->rgrc[0].right -= frameX;
                params->rgrc[0].bottom -= frameY;
            }
            return 0;
        }
        return DefWindowProcW(window, message, wParam, lParam);

    case WM_NCACTIVATE:
        // Stops DefWindowProc repainting a native frame on activation.
        return DefWindowProcW(window, message, wParam, static_cast<LPARAM>(-1));

    case WM_NCHITTEST: {
        // Eating WM_NCCALCSIZE removes the whole non-client area, so
        // DefWindowProc would answer HTCLIENT everywhere and the window
        // could never be resized. The edges have to be classified by hand
        // -- the same thing GraphicalClient does.
        //
        // These hits only ever arrive because the control is inset by
        // kResizeGutter: a child HWND swallows the mouse for everything it
        // covers, so without that band there is nothing left to grab.
        if (IsZoomed(window) || IsIconic(window)) {
            return HTCLIENT;
        }
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(window, &point);
        RECT client{};
        GetClientRect(window, &client);

        const int border = scale_for_dpi(kResizeGutter, dpi);
        const bool onLeft = point.x < border;
        const bool onRight = point.x >= client.right - border;
        const bool onTop = point.y < border;
        const bool onBottom = point.y >= client.bottom - border;

        if (onTop && onLeft) return HTTOPLEFT;
        if (onTop && onRight) return HTTOPRIGHT;
        if (onBottom && onLeft) return HTBOTTOMLEFT;
        if (onBottom && onRight) return HTBOTTOMRIGHT;
        if (onLeft) return HTLEFT;
        if (onRight) return HTRIGHT;
        if (onTop) return HTTOP;
        if (onBottom) return HTBOTTOM;
        return HTCLIENT;
    }

    case WM_ERASEBKGND:
        return 1;  // WM_PAINT fills the gutter; erasing first would flicker.

    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const HDC deviceContext = BeginPaint(window, &paint);
        HBRUSH brush = CreateSolidBrush(kBackgroundColor);
        FillRect(deviceContext, &paint.rcPaint, brush);
        DeleteObject(brush);
        EndPaint(window, &paint);
        return 0;
    }

    case WM_BRIDGE_SEND: {
        std::unique_ptr<std::string> payload(reinterpret_cast<std::string*>(lParam));
        if (payload && webView) {
            webView->PostWebMessageAsJson(utf8_to_wide(*payload).c_str());
        }
        return 0;
    }

    case WM_COORDINATOR_FRAME: {
        std::unique_ptr<std::string> payload(reinterpret_cast<std::string*>(lParam));
        if (payload) {
            forward_coordinator_event(*payload);
        }
        return 0;
    }

    case WM_BACKEND_SYNC: {
        std::unique_ptr<BackendSync> sync(reinterpret_cast<BackendSync*>(lParam));
        adopt_backend_sync(*sync);
        return 0;
    }

    case WM_BACKEND_PUSH_DONE: {
        std::unique_ptr<BackendPushResult> result(
            reinterpret_cast<BackendPushResult*>(lParam));
        apply_backend_push(*result);
        return 0;
    }

    case WM_BACKEND_PUSH_REQUEST:
        // M27: arm the debounce; pushRequestPosted stays set until the
        // timer fires, so further requests fold into this one.
        if (SetTimer(window, kPushDebounceTimerId, kPushDebounceMs, nullptr) == 0) {
            pushRequestPosted.store(false);
            request_backend_push();  // no timer: push now, as before
        }
        return 0;

    case WM_RUN_ON_STATE_THREAD: {
        std::unique_ptr<std::shared_ptr<StateThreadJob>> holder(
            reinterpret_cast<std::shared_ptr<StateThreadJob>*>(lParam));
        if (!holder || !*holder) {
            return 0;
        }
        StateThreadJob& job = **holder;
        int expected = StateThreadJob::kPending;
        if (!job.state.compare_exchange_strong(expected, StateThreadJob::kRunning)) {
            return 0;  // the sender gave up before we got here; nothing may run
        }
        try {
            if (job.work) {
                job.work();
            }
        } catch (const std::exception& exception) {
            log_error("window", std::string("Work handed to the window thread failed: ") +
                                    exception.what());
        } catch (...) {
            log_error("window", "Work handed to the window thread failed.");
        }
        {
            std::lock_guard<std::mutex> lock(job.mutex);
            job.state.store(StateThreadJob::kDone);
        }
        job.finished.notify_all();
        return 0;
    }

    case WM_DEFERRED_PERSIST:
        deferredPersistPosted.store(false);
        // rewriteGcInventory = false: the game has just been handed this
        // item directly and is about to write its own file. Stamping over
        // that here is the race the sync repair spent Phase 1 removing --
        // and it is also what the minted-item withholding rule depends on.
        host.state().flush_state_to_disk();
        return 0;

    case WM_MATCH_ATTENTION:
        hold_page_for_attention(true);
        draw_attention_to_match();
        return 0;

    case WM_MATCH_ATTENTION_END:
        end_match_attention();
        hold_page_for_attention(false);
        return 0;

    case WM_FILL_ALERT:
        draw_attention_to_filling(static_cast<int>(wParam));
        return 0;

    case WM_QUEUE_CONFIRM_ATTENTION:
        hold_page_for_attention(true);
        draw_attention_to_queue_confirm();
        return 0;

    case WM_QUEUE_CONFIRM_ATTENTION_END:
        end_queue_confirm_attention();
        hold_page_for_attention(false);
        return 0;

    case WM_MATCH_TRAY_CALLBACK:
        // A click on the notification or on the icon brings the launcher
        // to the front, hidden in the tray or minimised. A click is user
        // input, so Windows allows the foreground change here where it
        // refuses it from the poll. A right-click opens Open / Quit.
        if (lParam == NIN_BALLOONUSERCLICK || lParam == WM_LBUTTONUP || lParam == WM_LBUTTONDBLCLK) {
            show_from_tray();
        } else if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
            show_tray_menu();
        }
        return 0;

    case WM_TIMER:
        if (wParam == kHostServicesTimerId) {
            // The host window's own tick (see backendRetryStop).
            update_inventory_service_hosting();
            host_window_status_tick();
        } else if (wParam == kGcImportTimerId) {
            gc_import_tick();
            pass_link_tick();
            report_game_exit_if_any();
            send_game_failed_reports();
            watch_match_recording_if_game_runs();
            step_back_while_game_runs();
        } else if (wParam == kPushDebounceTimerId) {
            KillTimer(window, kPushDebounceTimerId);
            pushRequestPosted.store(false);
            request_backend_push();
        }
        return 0;

    case WM_CLIENT_BACKEND_READY:
        log_info("backend", "Backend connect finished: " + host.inventory().status().message);
        debug_log("Inventory backend: " + host.inventory().status().message);
        // Whether this launcher is the community host is only known once
        // connect_backend() has answered, which is what this message says.
        // The hosting decision, first and unconditionally. This is the
        // line the whole mode exists to reach.
        update_inventory_service_hosting();

        // KEPT on the host, deliberately. The price sheet is not decoration
        // here: load_price_tables installs the price lookup that the
        // end-of-season reward pool uses to band cases, and the rollover
        // runs on the HOST. A host that skipped this as "a player feature"
        // would pay out the wrong pool, or refuse to pay at all, and
        // nothing would say why.
        load_price_tables();
        announce_client_status();

        if (host_ui_mode()) {
            // No sign-in: the host has no player to remember. No roster
            // poll and no queue poll: both exist to keep one person's
            // friends list and lobby fresh, and cost a thread each.
            log_info("host", "Host window: no sign-in, no roster poll, no queue poll.");
        } else {
            // Count this start, and send the summary of the last crash if
            // there was one. Its own short-lived thread: it must never hold
            // up the window, and it gives up quietly without a host.
            {
                const std::string serviceUrl = host.inventory().configured_service_url();
                const std::string base = serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
#if defined(CS_VERSION)
                const std::string version = CS_VERSION;
#else
                const std::string version = "unknown";
#endif
                const std::string installId = LauncherActivity::get().install_id();
                LauncherActivity::get().set_host_base(base);
                std::thread([base, version, installId]() {
                    // The refresh rate on first open and the old FPS boost
                    // options (22 Dec 2026).
                    apply_first_open_launch_fixes();
                    crash_report_send_pending(base, version, installId);
                    // Any game crash Windows saved since last time (15 Nov 2026).
                    game_crash_reports_send(base, version);
                    // Then the game's own crash files in the game folder that
                    // are more than 7 days old (22 Dec 2026), after the
                    // check above has had its turn. Never while a game runs.
                    try {
                        const std::string gamePath = GameLaunchSettings::load().executablePath;
                        if (!gamePath.empty()) {
                            game_old_crash_files_tidy(std::filesystem::u8path(gamePath).parent_path().wstring());
                        }
                    } catch (...) {
                    }
                    // The PC basics, once per start, beside the start report.
                    if (!installId.empty()) {
                        try {
                            LauncherActivity::get().post_event("pc", pc_basics_json(installId));
                        } catch (...) {
                        }
                    }
                }).detach();
            }
            sign_in_if_remembered();
            start_social_poll();
            start_matchmaking_poll();
        }
        // The picture worth having. Everything the launcher decides -- which
        // backend it selected, whether it reached it, who got signed back
        // in, what they own -- is settled by this point and by nothing
        // earlier. Dumped once, here, so the top of the file explains the
        // rest of it.
        log_launcher_state(host, "backend ready");
        return 0;

    case WM_SETFOCUS:
        if (controller) {
            controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
        }
        return 0;

    case WM_QUERYENDSESSION:
        // Windows is logging off or shutting down. Remember it, so the
        // hosting prompt below does not appear at a moment when nobody can
        // answer it and the OS is counting seconds before it kills us.
        systemShuttingDown = true;
        return TRUE;

    case WM_CLOSE:
        // M27: a push still waiting on the debounce goes now, so the
        // window closing does not swallow the last change.
        if (pushRequestPosted.exchange(false)) {
            KillTimer(window, kPushDebounceTimerId);
            request_backend_push();
        }
        // H-H1: closing this window used to end the community.
        //
        // On a machine that is HOSTING -- coordinator, inventory service,
        // matchmaking, Elo -- WM_CLOSE ran DestroyWindow, which ran
        // PostQuitMessage, which ended the message loop and destroyed
        // AppHost with LocalCoordinator inside it. An admin closing the
        // window over RDP to tidy up, or a stray Alt+F4, signed every
        // remote player out mid-trade.
        //
        // So the window is not the host any more. Closing it hides it and
        // the services keep serving; stopping the host is a SECOND,
        // explicit answer to a question that names what is about to
        // happen. A system logoff/shutdown skips the question -- there is
        // no one to ask and no time to ask them.
        if (inventoryServiceHosted && !hostShutdownConfirmed && !systemShuttingDown) {
            log_info("window", "Window close requested while hosting the community services.");
            const int answer = MessageBoxW(
                window,
                L"This launcher is hosting the community services (inventory, matchmaking, "
                L"Elo).\n\nKeep hosting in the background?\n\n"
                L"Yes  -  hide this window, keep serving remote players.\n"
                L"No   -  stop hosting and exit. Everyone signed in loses the service.",
                L"CS:GO Project - still hosting",
                MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON1);
            if (answer != IDNO) {
                // Anything other than an explicit No keeps the host alive,
                // including the dialog failing to appear at all.
                ShowWindow(window, SW_HIDE);
                log_info("window", "Window hidden; the community services keep running. "
                                   "Close again and answer No to stop hosting.");
                return 0;
            }
            hostShutdownConfirmed = true;
            log_info("window", "Operator confirmed: stopping the hosted services and exiting.");
        }

        // Keep running in the tray (14 Nov 2026): closing hides the
        // launcher instead, unless the player chose Quit, the updater is
        // closing it, Windows is shutting down, or it failed to start.
        // This comes before the game check below: a launcher in the tray
        // is still the game's coordinator, so a game that is open is no
        // reason to refuse.
        if (trayResident && !quitRequested && !systemShuttingDown && startupError.empty() &&
            !inventoryServiceHosted) {
            hide_to_tray();
            return 0;
        }

        // The launcher does not close while the game is open.
        //
        // The game's GC is this process: the mint bridge that creates
        // every item, the once-a-second import of what the game wrote,
        // the push to the host. A launcher that exits mid-session leaves
        // the game with a GC that answers nothing -- an unbox that never
        // lands, a trade-up that eats the inputs and returns no output --
        // and the file the game writes on exit is imported by nobody.
        // Players were closing it to "tidy up" and losing exactly that.
        //
        // "The game is open" is answered by the process list, not by the
        // mint-bridge heartbeat the sync predicate (apply_game_sync_paths)
        // also leans on: the heartbeat stays warm for kGameHeartbeatSeconds
        // after the last ping, which would refuse a close for a minute and
        // more after the game had actually quit. GameProcess::any_running
        // sees the child this launcher started and any CSGO Project.exe on
        // the machine (a Steam-started game included, elevated or not).
        // A system logoff skips the check for the same reason the hosting
        // prompt does; a startup failure skips it because there is nothing
        // to keep open.
        //
        // After the hosting prompt, deliberately: a host answering Yes has
        // hidden the window and the process -- sync included -- lives on,
        // so only the exit needs guarding. A host that got as far as No is
        // reset so the next close asks again rather than exiting on a
        // stale confirmation.
        // A CLIP BEING FILMED IS STOPPED, NOT A REASON TO STAY OPEN (11 Oct
        // 2026). Its game is out of sight, so the player cannot close it
        // as the box below asks; the filming is stopped and its game
        // closed (sound back on) first. Waited on for up to twelve
        // seconds, the time the clip maker allows to close the game.
        if (clips::busy()) {
            log_info("window", "The launcher is closing while a clip is being filmed: the filming is "
                               "stopped and its game closed first.");
            clips::stop_filming();
            for (int waited = 0; waited < 120 && clips::busy(); ++waited) {
                Sleep(100);
            }
        }
        if (!systemShuttingDown && startupError.empty()) {
            if (game.any_running(GameLaunchSettings::load())) {
                hostShutdownConfirmed = false;
                quitRequested = false;
                log_info("window", "Window close refused: the game is running and the launcher "
                                   "is its game coordinator.");
                MessageBoxW(
                    window,
                    L"Counter-Strike is still running.\n\n"
                    L"The launcher has to stay open while the game is running - it is the "
                    L"game coordinator that keeps your inventory in sync. Closing it now would "
                    L"lose anything you unbox, craft or trade in this session.\n\n"
                    L"Close the game first, then close the launcher.",
                    L"CS:GO Project - game still running",
                    MB_OK | MB_ICONWARNING);
                return 0;
            }
        }

        // The player closed the launcher. This is the line that pairs with
        // the session header, and the reason a file that lacks it means the
        // process died rather than exited.
        log_info("window", "The launcher window is closing.");
        log_launcher_shutdown_state(host, "the window was closed");
        DestroyWindow(window);
        return 0;

    case WM_DESTROY:
        // The notification icon belongs to this window; left behind it
        // would sit in the tray as a ghost until the mouse passed over it.
        // Taken away even when "keep running in the tray" is on.
        delete_tray_icon();
        // Stop everything that posts to this window BEFORE it is destroyed.
        // The listener's sink and the bridge's workers both do, and neither
        // should still be running when the window goes.
        if (gcImportTimerStarted) {
            KillTimer(window, kGcImportTimerId);
            gcImportTimerStarted = false;
        }
        if (hostServicesTimerStarted) {
            KillTimer(window, kHostServicesTimerId);
            hostServicesTimerStarted = false;
        }
        {
            // The host window's retry loop stops waiting now.
            std::lock_guard<std::mutex> retryLock(backendRetryMutex);
            backendRetryStop.store(true);
        }
        backendRetryWake.notify_all();
        // Outside the timer guard: the bridge is armed as soon as a game
        // folder is known, which can happen whether or not the timer did.
        // Its accept thread must be joined before the window goes.
        mintBridge.stop();
        // The persist hook is deliberately NOT unhooked here. A bridge
        // worker can be inside persist_state() at this moment, and
        // reassigning the std::function it is calling is a data race on the
        // callable itself. pushStop is what makes the hook inert instead --
        // an atomic, which is safe to flip underneath a caller.
        pushStop.store(true);
        pushWake.notify_all();
        // The host heartbeat holds a reference to AppHost and touches the
        // coordinator; it goes before either can.
        heartbeat.stop();
        coordinatorEvents.stop();
        stop_service_events();
        socialStop.store(true);
        socialWake.notify_all();
        matchmakingStop.store(true);
        matchmakingWake.notify_all();
        // No new pass refresh or Looking to Play removal from here on;
        // run() collects any still running (10 Nov 2026).
        backgroundJobsStop.store(true);
        // Joins its worker. Unlike the polls this one is not asked and then
        // collected later: it holds no window handle and its listener is
        // the last thing that could touch `bridge` after shutdown.
        prices.stop();
        // 20 Dec 2026 (review): the host's price list too, so its worker is
        // joined and its last prices saved before the window goes.
        // The weekly shop prices first: their clock reads the list above.
        HostShopPrices::instance().stop();
        HostMarketPrices::instance().stop();
        if (bridge) {
            bridge->shutdown();
        }
        if (controller) {
            controller->Close();
            controller.Reset();
            webView.Reset();
        }
        if (!quitPosted) {
            quitPosted = true;
            PostQuitMessage(0);
        }
        log_info("window", "Window destroyed; services stopped and the message loop is ending.");
        return 0;

    default:
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

// The control covers the whole client area (changed 2 Nov 2026). It used
// to leave the resize gutter uncovered so the native edges could be
// grabbed, but that gutter showed as a dark band with its own corner
// between the window's rounded edge and the page's rounded edge. The page
// now has its own invisible edge handles that call window/resize, so the
// gutter is only kept when kResizeGutterVisible is switched back on.
void WebViewHost::Impl::layout_controller()
{
    if (!controller || hwnd == nullptr) {
        return;
    }
    RECT client{};
    GetClientRect(hwnd, &client);
    if (kResizeGutterVisible && !IsZoomed(hwnd) && !IsIconic(hwnd)) {
        const int gutter = scale_for_dpi(kResizeGutter, dpi);
        client.left += gutter;
        client.top += gutter;
        client.right -= gutter;
        client.bottom -= gutter;
        if (client.right < client.left) {
            client.right = client.left;
        }
        if (client.bottom < client.top) {
            client.bottom = client.top;
        }
    }
    controller->put_Bounds(client);
}

void WebViewHost::Impl::apply_frame_styling()
{
    if (hwnd == nullptr) {
        return;
    }
    const UINT cornerPreference = 2;  // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &cornerPreference, sizeof(cornerPreference));
    const COLORREF borderColor = DWMWA_COLOR_NONE;
    DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &borderColor, sizeof(borderColor));
    const BOOL darkMode = TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &darkMode, sizeof(darkMode));
}

bool WebViewHost::Impl::begin_drag_or_toggle()
{
    // Two presses close together in time and space are a double-click on
    // the title bar, which maximises. This has to be decided here rather
    // than in the page: the first press hands the mouse to a modal move
    // loop, so the WebView never sees the second one and its own dblclick
    // event can never fire.
    const ULONGLONG now = GetTickCount64();
    POINT cursor{};
    GetCursorPos(&cursor);
    const int slopX = GetSystemMetrics(SM_CXDOUBLECLK) / 2;
    const int slopY = GetSystemMetrics(SM_CYDOUBLECLK) / 2;
    const bool isDoubleClick =
        lastDragTick != 0
        && now - lastDragTick <= GetDoubleClickTime()
        && labs(cursor.x - lastDragPoint.x) <= slopX
        && labs(cursor.y - lastDragPoint.y) <= slopY;

    if (isDoubleClick) {
        lastDragTick = 0;  // a third click starts a fresh pair
        toggle_maximize();
        return true;
    }

    lastDragTick = now;
    lastDragPoint = cursor;

    // The control is a child window, so it - not the host - receives the
    // mouse. Handing the drag back to the non-client path is the only way a
    // frameless WebView2 window can be moved by its header.
    ReleaseCapture();
    SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
    return false;
}

// Hands an edge or corner resize to the platform's sizing loop.
void WebViewHost::Impl::begin_resize(const std::string& edge)
{
    if (IsZoomed(hwnd) || IsIconic(hwnd)) {
        return;
    }
    WPARAM hit = 0;
    if (edge == "left") hit = HTLEFT;
    else if (edge == "right") hit = HTRIGHT;
    else if (edge == "top") hit = HTTOP;
    else if (edge == "bottom") hit = HTBOTTOM;
    else if (edge == "top-left") hit = HTTOPLEFT;
    else if (edge == "top-right") hit = HTTOPRIGHT;
    else if (edge == "bottom-left") hit = HTBOTTOMLEFT;
    else if (edge == "bottom-right") hit = HTBOTTOMRIGHT;
    if (hit == 0) {
        return;
    }
    // Same hand-over as the header drag: the control has the mouse, so
    // give it back and start the sizing loop as if the frame was pressed.
    ReleaseCapture();
    SendMessageW(hwnd, WM_NCLBUTTONDOWN, hit, 0);
}

void WebViewHost::Impl::minimize()
{
    ShowWindow(hwnd, SW_MINIMIZE);
}

bool WebViewHost::Impl::toggle_maximize()
{
    ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
    layout_controller();
    return IsZoomed(hwnd) != FALSE;
}

void WebViewHost::Impl::close()
{
    PostMessageW(hwnd, WM_CLOSE, 0, 0);
}

// Closes for real, even with "keep running in the tray" on (the updater).
void WebViewHost::Impl::quit()
{
    quitRequested = true;
    PostMessageW(hwnd, WM_CLOSE, 0, 0);
}

bool WebViewHost::Impl::is_maximized() const
{
    return IsZoomed(hwnd) != FALSE;
}

// Makes the window.
bool WebViewHost::Impl::create_window()
{
    const HINSTANCE instance = GetModuleHandleW(nullptr);

    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = &Impl::window_proc;
    windowClass.hInstance = instance;
    windowClass.lpszClassName = kWindowClassName;
    // LoadCursor, not LoadCursorW: this project is not built with UNICODE
    // defined, so IDC_ARROW expands to MAKEINTRESOURCEA and only the
    // neutral macro accepts it. GraphicalClient does the same.
    windowClass.hCursor = LoadCursor(nullptr, IDC_ARROW);
    windowClass.hbrBackground = nullptr;
    windowClass.style = CS_HREDRAW | CS_VREDRAW;
    windowClass.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    RegisterClassExW(&windowClass);

    HWND window = CreateWindowExW(
        0,
        kWindowClassName,
        host_ui_mode() ? L"CS:GO Project - Community Host" : L"CS:GO Project",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        kInitialWidth,
        kInitialHeight,
        nullptr,
        nullptr,
        instance,
        this);
    if (window == nullptr) {
        log_error("window", "CreateWindowExW failed (error " +
                                std::to_string(GetLastError()) + ").");
        startupError = L"Could not create the launcher window.";
        return false;
    }

    dpi = GetDpiForWindow(window);
    log_info("window", "Launcher window created at " + std::to_string(dpi) + " DPI.");
    SetWindowPos(window, nullptr, 0, 0, 0, 0,
        SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    apply_frame_styling();
    // Keep running in the tray: the icon from the start, as long as the
    // setting is on.
    taskbarCreatedMessage = RegisterWindowMessageW(L"TaskbarCreated");
    set_tray_resident(close_to_tray_setting());
    create_bridge();
    return true;
}

}  // namespace cs

#endif  // CS_HAVE_WEBVIEW2
