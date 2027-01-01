#include "csgo_project/web_view_host.hpp"
#include "csgo_project/watch_evidence_job.hpp"

#include "csgo_project/app_host.hpp"
#include "csgo_project/host_runtime.hpp"
#include "csgo_project/launcher_log.hpp"
#include "csgo_project/power_qos.hpp"
#include "csgo_project/profile.hpp" // Tracy zones, profiling build only (CS_TRACY)
#include "csgo_project/launcher_state_report.hpp"
#include "csgo_project/mint_bridge_host.hpp"
#include "csgo_project/mint_journal.hpp"
#include "csgo_project/mint_service.hpp"
// Rich Presence, through a facade that names nothing from the Discord SDK --
// so this file compiles identically whether or not the SDK is present. See
// src/discord_status.hpp for why the module needed connecting at all.
#include "discord_status.hpp"
#include "csgo_project/game_state_feed.hpp"
// The presence rating is fetched from the Elo host, not read out of local
// state -- see the note where it is used in the matchmaking poll thread.
#include "csgo_project/http_client.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/duel_client.hpp"
#include "csgo_project/demo_list.hpp"

#include <string>

#if !defined(CS_HAVE_WEBVIEW2)

// ---------------------------------------------------------------------------
// Stub build. The WebView2 SDK was not present when CMake configured, so the
// control cannot be compiled in. The launcher still builds and still runs -
// on the GDI front end, exactly as before. Mirrors the DATABASE STUB pattern
// used for the MariaDB connector.
// ---------------------------------------------------------------------------

namespace cs {

struct WebViewHost::Impl {};

bool WebViewHost::available()
{
    return false;
}

std::string WebViewHost::unavailable_reason()
{
    return "This launcher was built without the WebView2 SDK, so the web front end "
           "is not compiled in. Re-run CMake on a machine that can reach nuget.org "
           "(or drop the SDK into build-vs22/_deps/webview2) to enable it.";
}

WebViewHost::WebViewHost(AppHost&)
{
}

WebViewHost::~WebViewHost() = default;

bool WebViewHost::run()
{
    return false;
}

}  // namespace cs

#else  // CS_HAVE_WEBVIEW2

#include "web_view_host/web_view_host_impl.hpp"

namespace cs {

// ---------------------------------------------------------------------------

bool WebViewHost::available()
{
    LPWSTR version = nullptr;
    const HRESULT result = GetAvailableCoreWebView2BrowserVersionString(nullptr, &version);
    const bool present = SUCCEEDED(result) && version != nullptr;
    if (version != nullptr) {
        CoTaskMemFree(version);
    }
    return present;
}

std::string WebViewHost::unavailable_reason()
{
    if (available()) {
        return std::string();
    }
    return "The Microsoft Edge WebView2 Runtime is not installed. Install it from "
           "https://developer.microsoft.com/microsoft-edge/webview2/ and try again.";
}

WebViewHost::WebViewHost(AppHost& host)
    : impl_(std::make_unique<Impl>(host))
{
}

WebViewHost::~WebViewHost()
{
    if (impl_ && impl_->comInitialized) {
        CoUninitialize();
    }
}

// Opens the window and runs until it is closed.
bool WebViewHost::run()
{
    if (!available()) {
        return false;
    }

    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    impl_->comInitialized = SUCCEEDED(comResult);
    if (!impl_->comInitialized && comResult != RPC_E_CHANGED_MODE) {
        return false;
    }

    if (!impl_->create_window()) {
        return false;
    }
    if (!impl_->start_environment()) {
        DestroyWindow(impl_->hwnd);
        impl_->hwnd = nullptr;
        // start_client_backend() runs only after the control is created, so
        // there is nothing to join on this path -- asserted rather than assumed.
        return false;
    }

    ShowWindow(impl_->hwnd, SW_SHOW);
    UpdateWindow(impl_->hwnd);
    impl_->startup.mark_window();
    log_info("window", "Window shown; entering the message loop. The launcher is now live.");

    // Rich Presence. Started here rather than earlier because it is the one
    // thing in startup that nothing else waits on -- if Discord is slow, shut
    // or absent, the launcher has already drawn.
    //
    // SAID OUT LOUD in the log, both ways. "Discord is not running" and "this
    // launcher cannot talk to Discord at all" look identical from the outside,
    // and only one of them is fixed by starting Discord -- which is exactly
    // how a module that was never compiled in went unnoticed for so long.
    // Rich Presence tells Discord what the PLAYER is doing. On a host there is
    // no player, and starting it would put "Playing CS:GO Project" on the
    // operator's account for as long as the community is up.
    if (host_ui_mode()) {
        log_info("discord", "Host window: Rich Presence not started (no player to present).");
    } else if (discord_status::available()) {
        discord_status::start();
        discord_status::set_launcher();
        log_info("discord", discord_status::running()
            ? "Rich Presence connected."
            : "Rich Presence is compiled in but could not reach Discord - is the Discord "
              "desktop app running?");
    } else {
        log_info("discord", "Rich Presence is not compiled into this build (no discordpp.h at "
                            "configure time), so nothing will appear on Discord.");
    }

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    // connect_backend() can still be running. Join before returning: it holds
    // `this` and calls into AppHost's InventoryManager, both of which outlive
    // this function only by accident. Deliberately not joined in WM_DESTROY --
    // that would block the UI thread mid-teardown for as long as a slow backend
    // takes to time out.
    log_info("shutdown", "Message loop ended; joining background workers.");
    if (host_ui_mode()) {
        // 23 Dec 2026: before the first wait. The database may still be
        // connecting, and that had no limit.
        impl_->host.set_community_host();
        impl_->host.start_closing_limit();
    }

    // Before the workers, and before anything this process owns goes away:
    // stop() joins the pump thread, and that thread must not still be calling
    // into the SDK while the rest of teardown runs. Clearing the activity is
    // the visible half -- a launcher that exits without it leaves the player
    // shown as playing CS:GO Project until Discord notices otherwise.
    discord_status::stop();
    game_state_feed::stop();

    {
        // Normally already asked in WM_DESTROY; asked again in case the window
        // never got that far.
        std::lock_guard<std::mutex> retryLock(impl_->backendRetryMutex);
        impl_->backendRetryStop.store(true);
    }
    impl_->backendRetryWake.notify_all();
    if (impl_->backendThread.joinable()) {
        impl_->backendThread.join();
    }

    // The community host (23 Dec 2026): before the rest is taken down, the
    // requests that are open are finished, everything they started is saved, and
    // only then is it all unwired. The log has the start and the end of it.
    if (host_ui_mode()) {
        log_info("shutdown", "Closing the host: no new requests; finishing the ones that are open.");
        impl_->host.stop_services();
        remove_host_services(impl_->host);
        log_info("shutdown", "Everything is saved.");
    }

    // Same reasoning for the roster poll: WM_DESTROY only ASKED it to stop, so
    // that a list_friends call already in flight could not block teardown. This
    // is where it is actually collected, before `bridge` -- which the poll
    // emits through -- can be destroyed.
    if (impl_->socialThread.joinable()) {
        impl_->socialStop.store(true);
        impl_->socialWake.notify_all();
        impl_->socialThread.join();
    }

    if (impl_->matchmakingThread.joinable()) {
        impl_->matchmakingStop.store(true);
        impl_->matchmakingWake.notify_all();
        impl_->matchmakingThread.join();
    }

    // The push worker, same reasoning: WM_DESTROY only asked it to stop so a
    // save already in flight against MariaDB could not block teardown. It is
    // collected here, before `bridge` -- which it posts results through -- can
    // be destroyed.
    if (impl_->pushThread.joinable()) {
        impl_->pushStop.store(true);
        impl_->pushWake.notify_all();
        impl_->pushThread.join();
    }

    // The Season Pass refresh and the Looking to Play removal (10 Nov
    // 2026), same reasoning: both hold `this`, and the pass refresh posts
    // through `bridge`. They used to be detached, so a launcher closed while
    // one was half way through could crash on the way out.
    impl_->backgroundJobsStop.store(true);
    {
        std::lock_guard<std::mutex> passLock(impl_->passLinkThreadMutex);
        if (impl_->passLinkThread.joinable()) {
            impl_->passLinkThread.join();
        }
    }
    if (impl_->lookingToPlayRemoveThread.joinable()) {
        impl_->lookingToPlayRemoveThread.join();
    }
    if (impl_->gameFailedThread.joinable()) {
        impl_->gameFailedThread.join();
    }

    // A failure raised after the window existed (environment, control, virtual
    // host) closes the window and lands here. Report it rather than exiting
    // silently, so "nothing happened" is never the whole story.
    if (!impl_->startupError.empty()) {
        log_error("shutdown", "The front end stopped with an error; it is being shown to the "
                              "player.");
        MessageBoxW(nullptr, impl_->startupError.c_str(),
            L"CS:GO Project - Web UI", MB_OK | MB_ICONERROR);
        return false;
    }
    log_info("shutdown", "Front end shut down cleanly.");
    return true;
}

}  // namespace cs

#endif  // CS_HAVE_WEBVIEW2
