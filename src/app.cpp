// ---------------------------------------------------------------------------
// The application entry point.
//
// This is what is left of gui_app.cpp. That file was ~15,800 lines, of which
// all but these sixty were the GDI client: a window procedure, forty draw_*
// functions, an activate_button() chain that had grown past 1,600 lines, and
// the state those needed. Stage 10 of docs/MIGRATION.md deleted it.
//
// What survived is what was never UI: constructing AppHost -- the application
// core, which has outlived two front ends -- and handing it to the one that
// presents it. The two to_string overloads came along because models.hpp
// declares them and gui_app.cpp happened to be where they were defined.
// ---------------------------------------------------------------------------

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include "csgo_project/app.hpp"

#include "csgo_project/app_host.hpp"
#include "csgo_project/host_runtime.hpp"
#include "csgo_project/client_state.hpp"
#include "csgo_project/models.hpp"
#include "csgo_project/web_view_host.hpp"

#include <string>
#include <utility>

namespace cs {

CsgoProjectApp::CsgoProjectApp(CoordinatorSettings settings)
    : settings_(std::move(settings))
{
}

std::string to_string(QueueType queueType)
{
    if (queueType == QueueType::Casual) {
        return "Casual";
    }
    return "Competitive";
}

// The name of a rarity.
std::string to_string(RarityTier rarityTier)
{
    switch (rarityTier) {
    case RarityTier::Consumer:
        return "Consumer";
    case RarityTier::Industrial:
        return "Industrial";
    case RarityTier::MilSpec:
        return "Mil-Spec";
    case RarityTier::Restricted:
        return "Restricted";
    case RarityTier::Classified:
        return "Classified";
    case RarityTier::Covert:
        return "Covert";
    case RarityTier::Contraband:
        return "Contraband";
    case RarityTier::Extraordinary:
        return "Gold";
    }
    return "Unknown";
}

int CsgoProjectApp::run()
{
    // H2: the headless community host. Branches BEFORE the WebViewHost gate
    // below, because that gate is the whole point -- a VPS has no WebView2
    // runtime, no desktop session and nobody to install one for it, and until
    // now that meant a machine which could serve the community perfectly well
    // refused to start.
    //
    // No AppHost is constructed here: run_headless_host owns its own, so the
    // headless path never touches a front end object at all.
    if (headless_mode()) {
        return run_headless_host(settings_);
    }

    // The application core outlives - and is independent of - the front end
    // presenting it. The WebView2 host is constructed against this same
    // AppHost rather than owning its own copy of the world.
    AppHost host(settings_);

    // There is no longer anywhere to fall back TO. Until Stage 10 this said
    // "falling through is deliberate -- someone who asks for the web UI on a
    // machine that cannot run it still gets a working launcher", and the GDI
    // client was that launcher. Now a missing WebView2 runtime is a stop, and
    // it has to SAY so: the alternative is a process that exits silently and a
    // player who thinks the launcher is broken rather than missing a component.
    if (!WebViewHost::available()) {
        const std::string reason = WebViewHost::unavailable_reason();
        debug_log("Web front end unavailable: " + reason);
        report_fatal_startup_error(
            "CS:GO Project - cannot start",
            reason + "\n\nCS:GO Project needs the Microsoft Edge WebView2 runtime. "
                     "Install it and start the launcher again.\n\nTo run this machine as a "
                     "community host with no UI at all, start it with --headless.");
        return 1;
    }

    WebViewHost webHost(host);
    if (!webHost.run()) {
        // No message box here. WebViewHost::run() has already shown the
        // specific reason, and a generic one on top of it means two dialogs
        // describing one failure -- which is what a colleague saw the first
        // time a build went out without its assets folder.
        debug_log("Web front end failed to start.");
        return 1;
    }
    return 0;
}

}  // namespace cs
