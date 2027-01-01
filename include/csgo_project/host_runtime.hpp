#pragma once

// ---------------------------------------------------------------------------
// host_runtime -- everything that makes this process a COMMUNITY HOST, in one
// place and independent of any front end.
//
// Before this file, the entire hosting core was three calls trapped inside
// WebViewHost: coordinatorBootstrap.start(host), inventory().connect_backend()
// and the service wiring in update_inventory_service_hosting(). That meant the
// coordinator, the hosted inventory service, matchmaking and Elo -- everything
// remote players depend on -- only existed if a WebView2 browser process and a
// window had been created first, and died when either did (H-H1).
//
// The wiring now lives here and BOTH fronts call it: the windowed host from
// WM_CLIENT_BACKEND_READY, and the headless host from run_headless_host().
// One implementation, so a service can never again be wired in one front end
// and missing from the other -- which is exactly how POST /v1/invsvc/* came to
// answer "This coordinator does not host the inventory service" on a launcher
// that was, in fact, the host.
// ---------------------------------------------------------------------------

#include "csgo_project/coordinator_settings.hpp"

#include <string>

namespace cs {

class AppHost;

// --- headless -------------------------------------------------------------

// True when this process was started with --headless. Set once, in WinMain,
// before anything can ask. Read by every path that would otherwise open a
// modal dialog: on an unattended VPS a MessageBox is a process that stops
// forever with nobody to click OK (H-H1).
bool headless_mode();
void set_headless_mode(bool headless);

// --- host UI --------------------------------------------------------------

// True when this process was started with --host-ui: a community host that
// DOES have a window, but whose window shows only what an operator needs to
// watch -- the diagnostics page and the hosted-service status.
//
// The difference from --headless is who is in the room. Headless is for a VPS
// with no desktop; this is for the machine sitting in the corner that somebody
// occasionally looks at. The hosting work is identical -- same
// install_host_services, same heartbeat -- and only the front end differs, so
// a service can never be wired into one and missing from the other.
//
// The difference from the ordinary windowed launcher is everything a PLAYER
// needs and a host does not: no sign-in, no inventory, shop, trades or
// matchmaking pages, no Rich Presence, no roster or queue polling, and no
// one-second sync with a game this machine is not running. Those are not
// hidden; they are never started.
bool host_ui_mode();
void set_host_ui_mode(bool enabled);

// True once this process has the coordinator's port. A community host does not
// touch the database before that (20 Dec 2026): without the port it reaches no
// players, and another host on this machine may be at work on the same tables.
bool host_has_port();
void set_host_has_port(bool has);

// Reports a fatal startup problem the right way for the mode we are in: a
// dialog when a human is at the screen, a log line and console text when not.
// Never blocks in headless mode.
void report_fatal_startup_error(const std::string& title, const std::string& message);
// One thing said in the console of a headless host, opening it when needed.
void say_in_host_console(const std::string& message);

// --- hosted services ------------------------------------------------------

// True when this instance IS the community host, i.e. it owns the database.
//
// Deliberately NOT InventoryManager::host_mode(), which also requires the
// database to be reachable RIGHT NOW. A MariaDB restart must not tear the
// hosted routes down and put them back: while the database is down the
// handlers stay installed and answer with the database's own error, which is
// the truth. "This coordinator does not host the inventory service" is a lie
// that sends remote clients looking in the wrong place entirely.
//
// And only with the coordinator's port (20 Dec 2026): an admin launcher with
// the database on in its settings, opened beside the real host, would
// otherwise run every timer a second time and could pay cup prizes twice.
bool host_services_should_run(AppHost& host);

// What the admin pages of such a launcher still need, without any of the
// host's jobs: making items, kicking a banned player off the game servers,
// recording links, and deleting a finished case's copies. Switches itself on
// and off; call it whenever the hosting decision is looked at again.
void update_admin_database_helpers(AppHost& host);

// Installs / removes the inventory-service, matchmaking, Elo and
// event-broadcast wiring. Both are idempotent, and install() counts service
// results for the heartbeat.
//
// EVERY hosted service belongs in install_host_services, including its route
// on the LocalCoordinator. A service wired anywhere else is a service one of
// the two front ends does not have -- and because the coordinator holds each
// route in a std::function it checks for null, the symptom is not a crash or
// an error but a polite answer that the service is not running. Matchmaking
// was missing from here once and the only evidence was a finished veto that
// never reached the game server.
void install_host_services(AppHost& host);

// Who may make a /v1/mm request, decided in one place for both handlers that
// serve matchmaking. Returns an empty string when the request may go ahead,
// otherwise the refusal to send back (an "ok=0" body).
//
//   * The four calls only a game server makes (server_ready, match_ended,
//     match_start_failed, match_config) must come from a game server.
//   * Every other request names a player by steamId, and must carry that
//     player's identity token (ptoken) -- otherwise anyone could decline a
//     match, cancel a search, or run an admin action in someone else's name.
//     A request with no token at all is still let through until
//     require_player_token=1 is set in csgo_project_matchmaking.cfg, so
//     launchers older than this change keep working until they update. A
//     WRONG token is always refused, and admin actions always need a token.
std::string matchmaking_request_refusal(AppHost& host, const std::string& action, const std::string& body);
// 7 Oct 2026: one /v1/mm request, start to finish, for both places that serve
// matchmaking (the community host and the embedded coordinator): the identity
// check above, the admin check, the ban check for the whole party, the team
// queue's roster check, then the matchmaking service itself. Returns the reply.
std::string handle_matchmaking_request(AppHost& host, const std::string& action, const std::string& body);
void remove_host_services(AppHost& host);
bool host_services_installed();

// --- heartbeat ------------------------------------------------------------

// The one line an operator watches on a 24/7 host, and the database liveness
// probe behind it. Start it once the services are up; stop() joins.
class HostHeartbeat {
public:
    HostHeartbeat() = default;
    ~HostHeartbeat();

    // Owns a thread and a raw State*; copying one would double-join and
    // double-free. Nothing needs to copy it.
    HostHeartbeat(const HostHeartbeat&) = delete;
    HostHeartbeat& operator=(const HostHeartbeat&) = delete;

    void start(AppHost& host);
    void stop();

    // The current aggregate line, without waiting for the next tick. Used by
    // the headless startup banner.
    static std::string status_line(AppHost& host);

private:
    struct State;
    State* state_ = nullptr;
};

// --- headless entry point -------------------------------------------------

// Runs this process as a headless community host: coordinator, hosted
// inventory service, matchmaking, Elo. No window, no message loop, no
// WebView2, no Steam. Returns a process exit code: 0 for a clean shutdown,
// non-zero when the host could not come up (and it will NOT idle as a
// coordinator-only stub -- a half-host is worse than no host, because clients
// connect to it and fail).
int run_headless_host(const CoordinatorSettings& settings);

}  // namespace cs
