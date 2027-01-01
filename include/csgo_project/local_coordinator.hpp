// The host's own web server: every web address of the host arrives here and is
// sent to the right service.

#pragma once

#include "csgo_project/coordinator_settings.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cs {

// A fully self-contained, in-process replacement for the standalone
// "CS:GO Project Game Coordinator" Node.js project. It hosts the same
// REST + WebSocket surface (health, build info, sessions, lobbies,
// inventory, matchmaking stub) directly inside this application, so no
// separate directory or process is ever required.
class LocalCoordinator {
public:
    LocalCoordinator();
    ~LocalCoordinator();

    LocalCoordinator(const LocalCoordinator&) = delete;
    LocalCoordinator& operator=(const LocalCoordinator&) = delete;

    // Starts listening on the host/port encoded in settings.coordinatorUrl.
    // Safe to call even if another instance of this app already owns the
    // port (e.g. a second launcher window) -- in that case this instance
    // simply fails to bind and the existing instance keeps serving everyone.
    bool start(const CoordinatorSettings& settings, std::string& errorMessage);
    // Stops taking requests and waits up to `limit` for the open ones. False
    // when one is still being worked on: then nothing its handler uses may be
    // destroyed before wait_until_idle() has come back.
    bool stop(std::chrono::milliseconds limit);
    void wait_until_idle();
    bool is_running() const;

    // Close all connected csgc.dll WebSocket subscribers so they immediately
    // reconnect and re-read inventory.txt — enabling live inventory hot-reload
    // without restarting CS:GO.
    void trigger_gc_reconnect();

    // Installs the hosted inventory-service handler (POST /v1/invsvc/{action}).
    // The handler receives the action name and raw request body and returns the
    // response body (empty = 404). It is invoked on connection threads and must
    // be thread-safe. Only set when this launcher instance is the database host.
    void set_inventory_service_handler(std::function<std::string(const std::string&, const std::string&)> handler);

    // Installs the hosted matchmaking handler (POST /v1/mm/{action}). Same
    // contract as the inventory-service handler: thread-safe, empty = 404.
    void set_matchmaking_handler(std::function<std::string(const std::string&, const std::string&)> handler);

    // Installs the hosted Elo/skill-rating handler (POST /v1/elo/{action} +
    // GET /v1/elo/profile, /v1/elo/matches, /v1/elo/leaderboard). Same
    // contract: thread-safe, empty = 404. Only set
    // when this launcher instance is the database host.
    void set_elo_handler(std::function<std::string(const std::string&, const std::string&)> handler);
    // POST /v1/drops/{match|staff|check}: a game server's end of match drops
    // (23 Dec 2026, inventory_manager_match_drops.cpp). Cleared like the Elo one.
    void set_drops_handler(std::function<std::string(const std::string&, const std::string&)> handler);

    // The IP address of the client whose request is being handled right now,
    // as text ("203.0.113.7"). Valid only inside a route handler, on the
    // connection's own thread (each connection has one); empty elsewhere.
    // Used to decide whether a match report came from a game server.
    static std::string current_peer_address();
    // The same for the browser's Cookie header, for the launcher's Steam sign-in.
    static std::string current_cookie();


    /**
     * The 5v5 team mode: POST /v1/team/{action} (JSON in, JSON out) and
     * GET /v1/features. Database host only, like the four above.
     *
     * The handler returns (status, body). The status is honoured only as far
     * as "404 or not": a 404 is the RELEASE GATE (TeamService) and is sent
     * as a real 404 with the coordinator's generic not-found body, so a
     * player the gate excludes cannot tell the route from one that does not
     * exist; every other answer travels as 200 with the JSON's own
     * ok/error, which is the inventory service's convention and the only
     * shape the launcher's HTTP client keeps a body for.
     */
    using TeamRouteHandler =
        std::function<std::pair<int, std::string>(const std::string& action, const std::string& body)>;
    void set_team_handler(TeamRouteHandler handler);
    /** The auction house: POST /v1/auction/{action}, served exactly like the team route (10 Oct 2026). */
    void set_auction_handler(TeamRouteHandler handler);
    /** The Weekly Cup: POST /v1/cup/{action}, served exactly like the team route (25 Oct 2026). */
    void set_cup_handler(TeamRouteHandler handler);
    /** Honour duels: POST /v1/duel/{action}, served exactly like the team route (2 Nov 2026). */
    void set_duel_handler(TeamRouteHandler handler);

    using StatsRouteHandler = std::function<std::pair<std::string, std::string>(
        const std::string& method, const std::string& action, const std::string& query,
        const std::string& body, const std::string& peerAddress)>;
    void set_stats_handler(StatsRouteHandler handler);

    // The Discord bot's invite codes: POST /v1/invites/for-player. The handler
    // gets the request's Authorization header and body and returns
    // {HTTP status, JSON body}. Unbound, the route is a 404 like any other.
    using BotInviteHandler = std::function<std::pair<int, std::string>(
        const std::string& authorization, const std::string& body)>;
    void set_bot_invite_handler(BotInviteHandler handler);

    // The Discord bot's ban list (10 Nov 2026): GET /v1/bot/bans. The handler
    // gets the Authorization header and returns {HTTP status, JSON body}.
    // Unbound, the route is a 404 like any other.
    using BotBansHandler = std::function<std::pair<int, std::string>(const std::string& authorization)>;
    void set_bot_bans_handler(BotBansHandler handler);

    // The Discord bot's other jobs (14 Nov 2026): every route under /v1/bot/
    // except /v1/bot/bans -- identity token resets (/v1/bot/identity/...)
    // and giveaway payouts (/v1/bot/payout). The handler gets the method,
    // the rest of the path after /v1/bot/, the Authorization header and the
    // body, and returns {HTTP status, JSON body}. Unbound, these are a 404.
    using BotActionsHandler = std::function<std::pair<int, std::string>(
        const std::string& method, const std::string& action, const std::string& authorization,
        const std::string& body)>;
    void set_bot_actions_handler(BotActionsHandler handler);


    // The host's own web pages under /v1/signin (host_web_service.hpp). The
    // handler gets the method, the path, the raw query string, the Authorization
    // header, the body and the caller's address, and returns the whole answer.
    // This side adds the headers. Unbound, the routes are a 404 like any other.
    struct WebRouteReply {
        int status = 404;
        std::string contentType = "application/json";
        std::string location;
        std::string body;
        // empty = no-store
        std::string cacheControl;
        // 22 Nov 2026: extra response headers (the partner API's rate limit
        // ones). Line breaks and colons in names are stripped before sending.
        std::vector<std::pair<std::string, std::string>> headers;
    };
    using WebRouteHandler = std::function<WebRouteReply(
        const std::string& method, const std::string& path, const std::string& query,
        const std::string& authorization, const std::string& body, const std::string& peerAddress)>;
    void set_web_handler(WebRouteHandler handler);

    // The partner API (22 Nov 2026): every route under /v1/partner/, for
    // sites such as cstracker.gg. Same shape of handler and answer as the
    // web routes above. See partner_service.hpp.
    void set_partner_handler(WebRouteHandler handler);

    // Broadcasts an event to every /events WebSocket subscriber. Used by the
    // matchmaking service to push state-change nudges to connected clients.
    void broadcast(const std::string& eventName, const std::string& payloadJson);

    // H3/H5: one glance at what the coordinator is carrying. Read by the host
    // heartbeat line and by /health; cheap enough to call every few seconds.
    struct Stats {
        std::size_t subscribers = 0;
        std::size_t sessions = 0;
        std::size_t lobbies = 0;
        std::size_t activeConnections = 0;
        unsigned long long broadcastsDropped = 0;
        unsigned long long connectionsRejected = 0;
        unsigned long long requestsTimedOut = 0;
        unsigned long long subscribersReaped = 0;
    };
    Stats stats() const;
    /** 29 Dec 2026: over three quarters of the connections in use; 3D files stop first. */
    bool nearly_full() const;

private:
    // One connected /events subscriber.
    //
    // H3(2): the socket has exactly ONE owner -- the connection thread that
    // accepted it. A failed broadcast may only MARK it (dead) and shutdown()
    // it to wake that thread; it must never closesocket(), because Windows
    // reuses handle values and the second close lands on whatever unrelated
    // socket inherited the number.
    //
    // sendMutex serialises the sends themselves and pairs with `closed`: the
    // owner takes it to set `closed` and close the handle, so a broadcast can
    // never be inside send() on a handle that is being closed, and never sends
    // on one that already was.
    // RAII release of one connection slot. A nested type rather than a local
    // struct inside accept_loop's lambda so that its access to the counter is
    // beyond argument: it is a member of this class.
    struct ConnectionSlot {
        LocalCoordinator* owner = nullptr;
        ~ConnectionSlot();
    };

    struct Subscriber {
        std::uintptr_t socket = 0;
        // 7 Oct 2026: the address this push feed came from, so one address
        // cannot hold every connection slot (see kMaxSubscribersPerAddress).
        std::string peer;
        std::mutex sendMutex;
        bool closed = false;
        std::atomic<bool> dead{false};
    };
    struct SessionRecord {
        std::string sessionId;
        std::string playerName;
        std::string steamId;
        std::string createdAt;
        // H3(4): epoch seconds, refreshed whenever the session is used. The
        // ISO string above is what the wire wants; this is what the pruner
        // needs, and parsing the string back every sweep is not it.
        long long lastSeenAt = 0;
    };

    struct LobbyRecord {
        int lobbyId = 0;
        std::string hostSessionId;
        std::string mode = "casual";
        std::string region = "auto";
        std::string createdAt;
        std::vector<std::string> memberSessionIds;
        long long lastSeenAt = 0;
    };

    void accept_loop();
    /**
     * What should happen to a connection after one request has been served.
     *
     * `Adopted` is the /events upgrade: that path hands the socket to
     * handle_events_subscriber, which owns it from then on and closes it
     * itself. Returning Close for it would shut a live push feed.
     */
    enum class ConnectionOutcome {
        Close,      // done with this socket; handle_connection closes it
        KeepAlive,  // the client asked to reuse it and the response said so
        Adopted,    // ownership passed to the push feed; do not close
    };

    void handle_connection(std::uintptr_t clientSocket);

    /** One request/response. Never closes the socket; see the .cpp. */
    ConnectionOutcome serve_one_request(std::uintptr_t clientSocket, bool reused);
    void handle_events_subscriber(std::uintptr_t clientSocket);
    void maintenance_loop();
    void prune_state_locked(long long now);
    void ping_subscribers();

    // Sends one already-framed WebSocket payload to one subscriber, taking its
    // sendMutex. Returns false (and marks it dead) when the send fails.
    bool send_to_subscriber(const std::shared_ptr<Subscriber>& subscriber, const std::string& frame);
    void drop_dead_subscribers();

    std::string route_request(const std::string& method, const std::string& path, const std::string& body, bool& isWebsocketUpgrade, std::string& websocketKey);

    std::string health_json() const;
    std::string build_info_json() const;
    std::string client_hello_template_json(const std::string& requestBody) const;
    std::string config_json() const;
    std::string create_session_json(const std::string& requestBody);
    std::string create_lobby_json(const std::string& sessionId, const std::string& requestBody);
    std::string join_lobby_json(const std::string& sessionId, const std::string& lobbyIdText);
    std::string not_planned_matchmaking_json() const;
    std::string inventory_json(const std::string& steamId);

    void broadcast_event(const std::string& eventName, const std::string& payloadJson);

    CoordinatorSettings settings_;
    std::string bindHost_;
    std::uint16_t bindPort_ = 0;

    std::atomic<bool> running_{false};
    std::uintptr_t listenSocket_ = 0;
    std::thread acceptThread_;
    std::thread maintenanceThread_;
    std::condition_variable maintenanceWake_;
    std::mutex maintenanceMutex_;

    // H3(3): connection threads are detached, so `stop()` cannot join them --
    // but it MUST NOT return while one is still inside a service handler, or
    // AppHost destroys the InventoryManager under its feet. This counter is
    // what stop() waits on.
    mutable std::mutex connectionsMutex_;
    std::condition_variable connectionsIdle_;
    std::size_t activeConnections_ = 0;
    std::unordered_set<std::uintptr_t> openSockets_;  // guarded by connectionsMutex_
    std::atomic<bool> socketsStarted_{false};         // WSAStartup is owed its WSACleanup

    void close_client(std::uintptr_t clientSocket);
    int receive(std::uintptr_t clientSocket, char* buffer, int size, long limitMs);
    void clean_up_sockets();

    std::atomic<unsigned long long> broadcastsDropped_{0};
    std::atomic<unsigned long long> connectionsRejected_{0};
    std::atomic<unsigned long long> requestsTimedOut_{0};
    std::atomic<unsigned long long> subscribersReaped_{0};

    mutable std::mutex stateMutex_;
    std::unordered_map<std::string, SessionRecord> sessions_;
    std::unordered_map<int, LobbyRecord> lobbies_;
    int nextLobbyId_ = 1;

    mutable std::mutex subscribersMutex_;
    std::vector<std::shared_ptr<Subscriber>> eventSubscribers_;

    mutable std::mutex inventoryServiceMutex_;
    std::function<std::string(const std::string&, const std::string&)> inventoryServiceHandler_;

    mutable std::mutex matchmakingMutex_;
    std::function<std::string(const std::string&, const std::string&)> matchmakingHandler_;

    mutable std::mutex eloMutex_;
    std::function<std::string(const std::string&, const std::string&)> eloHandler_;
    std::function<std::string(const std::string&, const std::string&)> dropsHandler_;          mutable std::mutex teamMutex_;
    TeamRouteHandler teamHandler_;
    TeamRouteHandler auctionHandler_;
    TeamRouteHandler cupHandler_;
    TeamRouteHandler duelHandler_;
    mutable std::mutex statsMutex_;
    StatsRouteHandler statsHandler_;
    mutable std::mutex botInviteMutex_;
    BotInviteHandler botInviteHandler_;
    BotActionsHandler botActionsHandler_;  // guarded by botInviteMutex_
    BotBansHandler botBansHandler_;      // guarded by botInviteMutex_
    mutable std::mutex webMutex_;
    WebRouteHandler webHandler_;
    WebRouteHandler partnerHandler_;  // guarded by webMutex_
};

}  // namespace cs
