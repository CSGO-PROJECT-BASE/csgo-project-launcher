#pragma once

// ---------------------------------------------------------------------------
// CoordinatorEventListener -- the /events WebSocket client, shared by both
// front ends.
//
// This was a 225-line method on GraphicalClient. The loop itself was never
// GDI code: it connects, performs the RFC 6455 handshake, reads frames,
// answers pings, and reconnects with backoff. Only its last step was
// front-end specific -- it posted each frame to a window.
//
// So the loop moved here unchanged and that last step became a callback.
// GraphicalClient supplies a sink that posts WM_COORDINATOR_EVENT exactly as
// before; WebViewHost supplies one that forwards nudges over the bridge. One
// WebSocket client, two consumers, and no second copy of the framing code.
//
// What deliberately did NOT move: handle_coordinator_event(). That function
// mutates view_, lobbyUiState_, calls set_status() and InvalidateRect() -- it
// is a GDI event handler wearing a protocol handler's name, and it stays with
// the client that owns those things.
// ---------------------------------------------------------------------------

#include <atomic>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace cs {

class CoordinatorEventListener {
public:
    struct Endpoint {
        std::string host;
        int port = 0;
        // 7 Oct 2026: true for an https address. The feed is then opened as a
        // secure WebSocket (wss) through WinHTTP instead of as plain text on a
        // bare socket, which an https host simply refuses. Whoever fills this
        // in already has it: CoordinatorUrlParseResult::secure.
        bool secure = false;
    };

    // Resolves where to connect. A provider rather than a fixed value because
    // the original re-resolved on every reconnect, and because each front end
    // already owns a URL parser -- handing them a third would be the kind of
    // near-duplicate that drifts.
    using EndpointProvider = std::function<bool(Endpoint& endpointOut, std::string& errorOut)>;

    // The coordinator session id. Empty stops the listener: without a session
    // there is nothing to subscribe to.
    //
    // Leave it unset for a feed that has no session concept -- the community
    // host's /events subscription is one: it is gated on having a service URL,
    // not on being signed in. An unset provider means no gate, which is a
    // different thing from a provider that returns nothing.
    using SessionProvider = std::function<std::string()>;

    // Optional client-hello frame sent immediately after the handshake.
    using HelloProvider = std::function<std::optional<std::string>()>;

    // Receives one raw text frame. Returns false if it could not be delivered,
    // which drops the connection and triggers a reconnect -- the same
    // behaviour a failed PostMessage produced before.
    using Sink = std::function<bool(std::string frame)>;

    using Logger = std::function<void(const std::string& line)>;

    struct Config {
        EndpointProvider endpoint;
        SessionProvider session;
        HelloProvider hello;
        Sink sink;
        Logger logger;
        std::string path = "/events";

        // Prefix for this listener's log lines, so two of them are tellable
        // apart in csgo_project_debug.log.
        std::string logLabel = "Coordinator";
    };

    CoordinatorEventListener() = default;
    ~CoordinatorEventListener();

    CoordinatorEventListener(const CoordinatorEventListener&) = delete;
    CoordinatorEventListener& operator=(const CoordinatorEventListener&) = delete;

    // Starting twice is a no-op, matching the original's exchange() guard.
    void start(Config config);

    // Signals the loop and joins it. Safe to call when not running.
    void stop();

    bool running() const { return running_.load(); }

private:
    void run();
    // 7 Oct 2026: one secure (wss) connection, from connect to drop. Sets
    // `connectedOut` once the feed was up, and `errorOut` to why it ended.
    void run_secure(const Endpoint& endpoint, std::string& errorOut, bool& connectedOut);
    // The secure feed's open WinHTTP handle (an HINTERNET), so stop() can
    // close it and wake the thread that is waiting on it.
    std::mutex secureMutex_;
    void* secureHandle_ = nullptr;
    std::string label() const;
    void log(const std::string& line) const;

    Config config_;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> running_{false};
};

}  // namespace cs
