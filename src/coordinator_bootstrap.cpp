// Starts the built-in coordinator and matchmaking on a host. What other files
// may use from here is listed in coordinator_bootstrap.hpp.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "csgo_project/coordinator_bootstrap.hpp"

#include "csgo_project/app_host.hpp"
#include "csgo_project/host_runtime.hpp"

#include <windows.h>

#include <cstdlib>
#include <string>

namespace cs {

CoordinatorBootstrap::~CoordinatorBootstrap()
{
    stop();
}

void CoordinatorBootstrap::stop()
{
    if (mutex_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(mutex_));
        mutex_ = nullptr;
    }
}

// Makes sure only one coordinator runs.
bool CoordinatorBootstrap::acquire_mutex()
{
    if (mutex_ != nullptr) {
        return true;
    }

    mutex_ = CreateMutexW(nullptr, TRUE, L"Local\\CsgoProjectCoordinatorBootstrapMutex");
    if (mutex_ == nullptr) {
        return false;
    }

    const DWORD lastError = GetLastError();
    if (lastError == ERROR_ALREADY_EXISTS) {
        CloseHandle(static_cast<HANDLE>(mutex_));
        mutex_ = nullptr;
        return false;
    }

    return true;
}

// Starts the embedded coordinator (sessions, lobbies, inventory, matchmaking
// stub, and the /events feed) directly inside this process. Replaces the old
// approach of spawning `npm start` in a separate "CS:GO Project Game
// Coordinator" directory -- everything now runs from this single app.
void CoordinatorBootstrap::start(AppHost& host)
{
    // A community host does not need this lock (20 Dec 2026): a launcher open in
    // the same login can hold it without having the port, and the host would then
    // never start. The port decides, and Windows gives it to one program only.
    if (!acquire_mutex() && !host_ui_mode() && !headless_mode()) {
        debug_log("Embedded coordinator not started here; another instance already owns the bootstrap mutex.");
        return;
    }

    std::string errorMessage;
    if (host.local_coordinator().start(host.settings(), errorMessage)) {
        hosting_ = true;
        set_host_has_port(true);
        debug_log("Embedded coordinator listening at " + host.settings().coordinatorUrl);
        // Host the authoritative matchmaking service on whichever instance
        // owns the coordinator: the player's own machine for local play, or
        // the community VPS host that players' service_url points at.
        host.matchmaking().configure(module_directory());
        host.matchmaking().set_default_public_base_url(host.settings().coordinatorUrl);
        host.matchmaking().set_logger([](const std::string& line) { debug_log(line); });
        host.matchmaking().set_broadcast([&host](const std::string& name, const std::string& payload) {
            host.local_coordinator().broadcast(name, payload);
        });
        host.local_coordinator().set_matchmaking_handler([&host](const std::string& action, const std::string& body) {
            // 7 Oct 2026: the identity, admin, ban and team checks that were
            // written out here are now the one function the community host
            // uses too (handle_matchmaking_request, host_runtime.cpp), so
            // the two can no longer drift apart.
            return handle_matchmaking_request(host, action, body);
        });
        host.matchmaking().start();
        // The coordinator host is presence-authoritative: queue membership,
        // live lobbies and the 15s RCON game-server probe override client
        // heartbeats when friend statuses are computed.
        host.inventory().set_presence_override_provider([&host](unsigned long long steamId64) {
            return host.matchmaking().presence_code_for(std::to_string(steamId64));
        });
    } else {
        debug_log("Embedded coordinator did not start: " + errorMessage);
    }
}
}  // namespace cs
