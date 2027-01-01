#pragma once

// ---------------------------------------------------------------------------
// CoordinatorBootstrap -- starts the embedded coordinator, and the matchmaking
// service that rides on it.
//
// This was a method on GraphicalClient, but unusually for that class it never
// touched the UI: no window, no view state, no repaint. Every line reaches into
// services AppHost already owns. It was front-end agnostic code sitting in the
// front end, which is exactly what Stage 2 set out to separate.
//
// Exactly one process on a machine hosts the coordinator. That is enforced by a
// named mutex: whoever creates it first hosts, everyone else talks to the one
// that won. The mutex is held for the lifetime of this object, so ownership
// ends when the object does rather than depending on someone remembering to
// release it.
//
// The coordinator SESSION is deliberately not here. Creating one requires a
// signed-in player (CoordinatorApiClient::createSession takes a persona name
// and a Steam identity), so it belongs with the sign-in flow -- see
// docs/MIGRATION.md section 10.
// ---------------------------------------------------------------------------

namespace cs {

class AppHost;

class CoordinatorBootstrap {
public:
    CoordinatorBootstrap() = default;
    ~CoordinatorBootstrap();

    CoordinatorBootstrap(const CoordinatorBootstrap&) = delete;
    CoordinatorBootstrap& operator=(const CoordinatorBootstrap&) = delete;

    // Starts the coordinator if this process wins the mutex. Safe to call when
    // it does not: the launcher then simply uses the instance that did.
    void start(AppHost& host);

    // True when this process is the one hosting.
    bool hosting() const { return hosting_; }

    // Releases the mutex. Called by the destructor; also callable early.
    void stop();

private:
    bool acquire_mutex();

    // A Win32 HANDLE, kept as void* so this header needs no windows.h -- it is
    // included by gui_app.cpp and web_view_host.cpp, both of which are
    // particular about winsock/windows include order.
    void* mutex_ = nullptr;
    bool hosting_ = false;
};

}  // namespace cs
