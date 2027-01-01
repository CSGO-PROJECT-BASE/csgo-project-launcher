#pragma once

// ---------------------------------------------------------------------------
// The launcher's end of the mint bridge.
//
// A loopback-only TCP listener that the game's csgc.dll connects to (see
// csgo_gc/mint_bridge.cpp). It is the ONLY thing standing between the game and
// the community host, and that is the design: the GC asks the launcher, the
// launcher asks the host with its own identity token, and the answer comes
// back. The game never holds a token and never learns a database id.
//
// SECURITY, stated plainly. The listener binds 127.0.0.1 and requires a
// per-launch secret written into the game folder next to inventory.txt. That
// is the same trust level as inventory.txt, and it is the RIGHT level: another
// process on the same machine, running as the same user, could read that file
// -- and the worst it could then do is send its own mint requests through its
// own launcher, which the host authorises as that user. Which is what pressing
// the button already does. The secret is there to stop an unrelated program on
// another port from stumbling into the socket, not to defend against the
// machine's owner.
//
// THREADS. One accept thread, one short-lived worker per connection. Neither
// touches ClientState: the forwarder callback marshals onto the state thread
// itself (web_view_host installs one that does).
// ---------------------------------------------------------------------------

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace cs {

class MintBridgeHost {
public:
    /**
     * Forwards one request to the host and returns its response lines.
     *
     * Called on a connection worker thread. The implementation is expected to
     * (1) call InventoryManager::mint_request, (2) marshal the resulting ITEM
     * lines onto the state thread so the launcher adopts the minted items
     * before the game writes its file, and (3) return.
     */
    using MintForwarder = std::function<bool(const std::string& action, const std::string& body,
                                             std::vector<std::string>& responseLines,
                                             std::string& error)>;

    MintBridgeHost() = default;
    ~MintBridgeHost();

    MintBridgeHost(const MintBridgeHost&) = delete;
    MintBridgeHost& operator=(const MintBridgeHost&) = delete;

    /**
     * Binds an ephemeral loopback port and writes gcFolder/mint_bridge.txt.
     *
     * `gcFolder` is the game's csgo_gc directory -- the same folder the
     * launcher already writes inventory.txt into. Returns false and fills
     * errorOut when the socket or the file cannot be created; the launcher
     * logs that and carries on, and every mint then fails visibly in the game.
     */
    bool start(MintForwarder forwarder, const std::filesystem::path& gcFolder,
               std::string& errorOut);

    /** Stops the listener and removes mint_bridge.txt. Safe to call twice. */
    void stop();

    /**
     * Rewrites mint_bridge.txt if it has gone missing or been truncated.
     *
     * Cheap enough to call once a second, and that is how it is called: the
     * file lives in the game folder, where antivirus sweeps, game updaters and
     * a second launcher instance shutting down can all take it away while this
     * listener is still bound and still answering. Without this, the socket
     * stays up and every unbox fails until the launcher is restarted.
     *
     * A file that already parses as somebody ELSE's live pairing is left
     * alone; two instances rewriting each other in a loop is worse than one of
     * them losing.
     */
    void ensure_pairing_file();

    bool running() const { return running_.load(); }
    unsigned short port() const { return port_; }

    /**
     * Seconds since a paired game last spoke to this listener (any action,
     * including the `ping` a GC sends at start and every ~30 s), or a very
     * large number if none has. M24: this is how the launcher knows a game
     * holds its own copy of the inventory -- the process handle only knew
     * about a game this launcher had started, so a launcher restarted under a
     * running game wrote every host-minted row a second time.
     */
    long long seconds_since_game_spoke() const;

private:
    void accept_loop();
    void serve(long long clientSocket);
    bool write_pairing_file(std::string& errorOut) const;
    bool pairing_file_is_ours() const;

    MintForwarder forwarder_;
    std::filesystem::path secretPath_;
    std::string secret_;
    unsigned short port_ = 0;

    // 7 Oct 2026: atomic. stop() closes and clears it on one thread while the
    // accept thread is reading it on another.
    std::atomic<long long> listenSocket_{-1};
    std::atomic<long long> lastGameRequestAt_{0};  // steady-clock seconds; 0 = never
    std::thread acceptThread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stopping_{false};
    // Request threads still running. They are detached and use this object
    // (secret_, forwarder_), so stop() waits for them before it clears those
    // or returns -- start() replacing forwarder_, or the destructor, while one
    // is inside it was a race on a live std::function.
    std::mutex servingMutex_;
    std::condition_variable servingIdle_;
    int serving_ = 0;
};

}  // namespace cs
