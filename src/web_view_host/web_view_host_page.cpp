// ---------------------------------------------------------------------------
// The page inside the window: starting WebView2, its settings, and sending to it.
//
// Split out of web_view_host.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#if defined(CS_HAVE_WEBVIEW2)

#include "web_view_host_impl.hpp"

namespace cs {

// Called by the dispatcher from ANY thread. PostWebMessageAsJson must run
// on the thread that owns the control, so the message is handed to the
// window and sent from the WM_BRIDGE_SEND case below.
void WebViewHost::Impl::send_to_page(const std::string& json)
{
    if (hwnd == nullptr) {
        return;
    }
    auto* payload = new std::string(json);
    if (!PostMessageW(hwnd, WM_BRIDGE_SEND, 0, reinterpret_cast<LPARAM>(payload))) {
        delete payload;  // the window is gone; nothing will collect it
    }
}

// Built as soon as the window exists, and before the control is created:
// the very first thing the page does on load is ask a question, and the
// channel has to be ready to answer it.
void WebViewHost::Impl::create_bridge()
{
    // Twelve workers, not the default six (28 Sep 2026). The page asks
    // for about twenty things at once when it opens and again at sign-in,
    // nearly all of them a round trip to the host, and with six workers
    // the last of them sat in the queue for a quarter of a second before
    // they were even sent (the "queued 250ms" lines in the launcher
    // logs). An idle worker costs nothing but a sleeping thread.
    bridge = std::make_unique<BridgeDispatcher>(
        [this](const std::string& json) { send_to_page(json); }, 12);
    // Straight to the log with a real category, not through debug_log():
    // the bridge is the highest-volume source in the file and being able to
    // grep [bridge] out of it -- or drop it with set_minimum_level -- is
    // what keeps a session log readable. Trace, for the same reason: the
    // per-command chatter is exactly what "everything except the chatter"
    // has to be able to exclude.
    bridge->set_logger([](const std::string& line) {
        log_trace("bridge", line);
    });

    HostIdentity identity;
#if defined(CS_VERSION)
    identity.version = CS_VERSION;
#else
    // Only reachable from a build that bypassed CMake. "0.0.0" is a
    // version, sorts below every real one, and is obviously not a release.
    identity.version = "0.0.0";
#endif
#if defined(CS_BUILD_STAMP)
    identity.buildStamp = CS_BUILD_STAMP;
#else
    identity.buildStamp = "unversioned";
#endif
#if defined(CS_ADMIN_BUILD) && CS_ADMIN_BUILD
    identity.adminBuild = true;
#else
    identity.adminBuild = false;
#endif
    identity.uiMode = "web";

    register_bridge_commands(*bridge, host, *this, game, matchmaking, pricing, prices,
                             itemImages, sounds, *this, startup, std::move(identity));
    log_info("bridge", std::to_string(bridge->command_names().size()) +
                           " commands registered; the channel is open.");
}

// The web part is ready: gives it its colour, size and pages.
HRESULT WebViewHost::Impl::on_controller_created(HRESULT result, ICoreWebView2Controller* createdController)
{
    if (FAILED(result) || createdController == nullptr) {
        startupError = L"The WebView2 control could not be created.";
        if (!userDataDirectory.empty()) {
            startupError += L"\n\nIts browser profile folder is:\n" + userDataDirectory +
                            L"\n\nIf Windows also showed \"Microsoft Edge can't read and write "
                            L"to its data directory\", that folder is the cause -- antivirus or "
                            L"folder permissions are the usual reasons.";
        }
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
        return result;
    }

    controller = createdController;
    startup.mark_webview();

    // Paint the control's own background in the app colour so the very
    // first frame is already dark - without this the control shows white
    // until the document's own background paints.
    ComPtr<ICoreWebView2Controller2> controller2;
    if (SUCCEEDED(controller.As(&controller2))) {
        const COREWEBVIEW2_COLOR background{255, 0x0b, 0x0e, 0x13};
        controller2->put_DefaultBackgroundColor(background);
    }
    ComPtr<ICoreWebView2Controller3> controller3;
    if (SUCCEEDED(controller.As(&controller3))) {
        controller3->put_ShouldDetectMonitorScaleChanges(TRUE);
    }

    if (FAILED(controller->get_CoreWebView2(&webView)) || !webView) {
        startupError = L"The WebView2 control reported no core object.";
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
        return E_FAIL;
    }

    configure_settings();

    if (!install_virtual_host()) {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
        return E_FAIL;
    }

    webView->add_WebMessageReceived(
        Callback<ICoreWebView2WebMessageReceivedEventHandler>(
            [this](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                if (args == nullptr) {
                    return S_OK;
                }
                LPWSTR raw = nullptr;
                if (FAILED(args->get_WebMessageAsJson(&raw)) || raw == nullptr) {
                    return S_OK;
                }
                // Nothing may throw back into WebView2 (sweep, 27 Sep
                // 2026): an exception crossing a COM callback ends the
                // process. dispatch() catches handler failures itself;
                // this covers the parse and the logging around them.
                try {
                    const std::string json = wide_to_utf8(raw);
                    CoTaskMemFree(raw);
                    raw = nullptr;
                    if (bridge) {
                        bridge->dispatch(json);
                    }
                } catch (const std::exception& exception) {
                    log_error("bridge", std::string("A message from the page could not be handled: ") +
                                            exception.what());
                } catch (...) {
                    log_error("bridge", "A message from the page could not be handled.");
                }
                if (raw != nullptr) {
                    CoTaskMemFree(raw);
                }
                return S_OK;
            })
            .Get(),
        &webMessageToken);

    // A renderer crash must not leave a blank window pretending to be the
    // launcher. Close instead, so the failure is visible.
    //
    // H-H1, second half: unless this process is HOSTING, in which case the
    // browser is the least important thing running here. A WebView2
    // renderer crash used to post WM_CLOSE -> WM_DESTROY ->
    // PostQuitMessage and take the coordinator, the inventory service and
    // matchmaking down with it, because a page had stopped painting. The
    // page is a view onto the host; it is not the host.
    webView->add_ProcessFailed(
        Callback<ICoreWebView2ProcessFailedEventHandler>(
            [this](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs*) -> HRESULT {
                if (inventoryServiceHosted) {
                    log_error("webview", "The WebView2 browser process stopped unexpectedly. "
                                         "This launcher is hosting the community services, so "
                                         "they keep running and only the page is gone. Restart "
                                         "the launcher when convenient to get the UI back.");
                    debug_log("WebView2 ProcessFailed while hosting: services kept running.");
                    return S_OK;
                }
                startupError = L"The WebView2 browser process stopped unexpectedly.";
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
                return S_OK;
            })
            .Get(),
        &processFailedToken);

    layout_controller();
    controller->put_IsVisible(TRUE);
    webView->Navigate(start_page());
    clipsMappedLate = true;

    // After Navigate, not before: the fast phase is quick but not free, and
    // the page should already be on its way while it runs.
    start_client_backend();
    return S_OK;
}

// What the web part may do. A player's version has no tools for developers.
void WebViewHost::Impl::configure_settings()
{
    ComPtr<ICoreWebView2Settings> settings;
    if (FAILED(webView->get_Settings(&settings)) || !settings) {
        return;
    }
    settings->put_AreDefaultContextMenusEnabled(FALSE);
    settings->put_IsStatusBarEnabled(FALSE);
    settings->put_IsZoomControlEnabled(FALSE);
    settings->put_IsBuiltInErrorPageEnabled(FALSE);

    // Dev tools ship only in the admin/host build. The player build is a
    // product, not a browser.
#if defined(CS_ADMIN_BUILD) && CS_ADMIN_BUILD
    settings->put_AreDevToolsEnabled(TRUE);
#else
    settings->put_AreDevToolsEnabled(FALSE);
    ComPtr<ICoreWebView2Settings3> settings3;
    if (SUCCEEDED(settings.As(&settings3))) {
        // Ctrl+Shift+I / F12 / Ctrl+R would otherwise still work.
        settings3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
    }
#endif
}

// Maps assets/ onto the virtual host. The whole art tree the GDI client
// loads from disk becomes reachable at its natural path, so images stay
// ordinary URLs the browser cache can hold - no base64 inlining, no second
// copy of the assets inside the bundle. DENY_CORS is the tightest setting
// that still allows same-origin loads, which is all this app makes.
bool WebViewHost::Impl::install_virtual_host()
{
    const std::wstring assets = resolve_assets_directory();
    if (assets.empty()) {
        startupError = L"Could not find the assets folder next to the launcher.";
        return false;
    }
    ComPtr<ICoreWebView2_3> webView3;
    if (FAILED(webView.As(&webView3)) || !webView3) {
        startupError = L"This WebView2 runtime is too old: it cannot map a local folder "
                       L"to a virtual host. Update the Microsoft Edge WebView2 Runtime.";
        return false;
    }
    const HRESULT mapped = webView3->SetVirtualHostNameToFolderMapping(
        kVirtualHost, assets.c_str(), COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY_CORS);
    if (FAILED(mapped)) {
        startupError = L"Could not map the assets folder to the launcher's virtual host.";
        return false;
    }

    // The 3D item preview's cache (models and textures extracted from the
    // game's VPKs) gets its own host. Optional: a launcher that cannot
    // create it still starts, and the preview says why when it is opened.
    {
        std::error_code previewError;
        const std::filesystem::path previewCache = ItemPreviewService::cache_directory();
        std::filesystem::create_directories(previewCache, previewError);
        if (!previewError) {
            const HRESULT previewMapped = webView3->SetVirtualHostNameToFolderMapping(
                ItemPreviewService::kVirtualHostW, previewCache.wstring().c_str(),
                // ALLOW, not DENY_CORS: the page is served from
                // csgoproject.assets and fetches these files, which is
                // a cross-origin read. The folder only ever holds files the
                // launcher itself extracted from the game.
                COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
            if (FAILED(previewMapped)) {
                debug_log("item preview: could not map the preview cache to its virtual host");
            }
        } else {
            debug_log("item preview: could not create the preview cache folder");
        }
    }

    // The Clips page's videos (csgo\cs_clips in the game folder) get
    // their web address HERE, before the page is loaded. A folder mapped
    // after the page is up is not seen by that page until it is loaded
    // again, which is why no clip would play inside the launcher (fixed
    // 7 Oct 2026). Optional: no game folder set yet means no clips yet.
    {
        const std::filesystem::path clipsFolder = clips::clips_folder(GameLaunchSettings::load());
        std::error_code clipsError;
        if (!clipsFolder.empty() && std::filesystem::is_directory(clipsFolder.parent_path(), clipsError)) {
            std::filesystem::create_directories(clipsFolder, clipsError);
            if (map_clips_folder(clipsFolder.u8string()).empty()) {
                log_warn("webview", "clips: the clips folder could not be given its web address at start-up");
            }
        }
    }

    // The React bundle is built separately (cd ui && npm run build) and is
    // the ONLY interface since Stage 10, so a launcher without it cannot
    // start at all. Navigating anyway would leave a blank window with the
    // built-in error page disabled -- a silent failure that looks like a
    // crash.
    //
    // The wording has to serve two people. A developer who has just cloned
    // the repository needs the build command. Somebody who was SENT a copy
    // needs to know their copy is incomplete, because "run npm install" is
    // advice they cannot act on -- and that is the case this message got
    // wrong: it told a colleague to run a build in a folder they did not
    // have, and finished with "try --ui web again", a flag that no longer
    // does anything.
    std::error_code ignored;
    const wchar_t* startFileName = host_ui_mode() ? L"host.html" : L"index.html";
    const std::filesystem::path startFile =
        std::filesystem::path(assets) / L"ui" / startFileName;
    if (!std::filesystem::exists(startFile, ignored)) {
        // Names the page THIS mode needs. A host told to look for
        // index.html when host.html is what is missing sends the operator
        // hunting for a file that is sitting right there.
        startupError =
            std::wstring(L"This copy of CS:GO Project is missing its interface files.\n\n"
                         L"Expected: assets\\ui\\") +
            startFileName +
            L" next to the launcher.\n\n"
            L"If you were sent this build, ask for the assets folder as well -- "
            L"the launcher cannot start without it.\n"
            L"If you are building from source, run 'npm install' and 'npm run build' "
            L"in the ui folder.";
        return false;
    }
    return true;
}

bool WebViewHost::Impl::start_environment()
{
    // Older builds kept the profile beside the exe, and some manifests
    // shipped a developer's own copy of it. In a Program Files install
    // neither can ever work, so clear it out before asking for the real
    // one -- it is dead weight, and its presence is what a confused
    // player finds when they go looking.
    purge_legacy_webview_profiles();

    const std::wstring userData = resolve_webview_user_data_directory();
    if (userData.empty()) {
        // Reachable now. It never was before: the old resolver returned
        // its path whether or not the folder had been created, so this
        // branch was dead code and the player got the WebView2 runtime's
        // own dialog about a data directory instead of anything from us.
        startupError = L"The launcher could not create a writable folder for its browser "
                       L"engine.\n\nIt tried %LOCALAPPDATA%\\CSGO Project, then your "
                       L"temp folder. The session log lists each path and why it was "
                       L"refused.\n\nAntivirus or a locked-down profile is the usual cause. "
                       L"Setting CS_WEBVIEW2_USER_DATA to a folder you can write to will "
                       L"override the choice.";
        return false;
    }
    userDataDirectory = userData;
    const HRESULT created = CreateCoreWebView2EnvironmentWithOptions(
        nullptr,
        userData.c_str(),
        nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this](HRESULT result, ICoreWebView2Environment* environment) -> HRESULT {
                if (FAILED(result) || environment == nullptr) {
                    startupError = L"The WebView2 environment could not be created.";
                    PostMessageW(hwnd, WM_CLOSE, 0, 0);
                    return result;
                }
                return environment->CreateCoreWebView2Controller(
                    hwnd,
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [this](HRESULT controllerResult, ICoreWebView2Controller* createdController) -> HRESULT {
                            // The whole of startup runs from here, so
                            // this is where an exception would cross
                            // into WebView2 and end the process.
                            try {
                                return on_controller_created(controllerResult, createdController);
                            } catch (const std::exception& exception) {
                                log_error("webview", std::string("Starting the interface failed: ") +
                                                         exception.what());
                            } catch (...) {
                                log_error("webview", "Starting the interface failed.");
                            }
                            startupError = L"The launcher could not finish starting its interface.";
                            PostMessageW(hwnd, WM_CLOSE, 0, 0);
                            return E_FAIL;
                        })
                        .Get());
            })
            .Get());
    if (FAILED(created)) {
        startupError = L"The WebView2 runtime is not available on this machine.";
        return false;
    }
    return true;
}

}  // namespace cs

#endif  // CS_HAVE_WEBVIEW2
