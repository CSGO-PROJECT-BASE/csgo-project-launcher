// The launcher's end of the line to the running game (csgc.dll). What other
// files may use from here is listed in mint_bridge_host.hpp.

#include "csgo_project/mint_bridge_host.hpp"

#include "csgo_project/launcher_log.hpp"
#include "csgo_project/profile.hpp" // Tracy zones, profiling build only (CS_TRACY)

#include <algorithm>
#include <chrono>
#include <limits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
using SocketHandle = SOCKET;
static const SocketHandle kInvalidSocket = INVALID_SOCKET;
#define CS_CLOSE_SOCKET closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
using SocketHandle = int;
static const SocketHandle kInvalidSocket = -1;
#define CS_CLOSE_SOCKET close
#endif

namespace cs {

namespace {

constexpr const char* kTerminator = "END";

// A mint request is a handful of short lines. Anything larger is not one.
constexpr std::size_t kMaxRequestBytes = 64 * 1024;

// Long enough for a host round trip (the invsvc client's own timeout is 8s)
// plus a database transaction, and short enough that a wedged connection does
// not hold a worker forever.
constexpr int kSocketTimeoutMs = 15000;

std::vector<std::string> split_lines(const std::string& text)
{
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string line = text.substr(start, end - start);
        while (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(std::move(line));
        start = end + 1;
    }
    return lines;
}

std::string generate_secret()
{
    // 32 hex characters. This is a nuisance guard, not a key: see the header.
    static const char* hex = "0123456789abcdef";
    std::random_device source;
    std::string secret;
    secret.reserve(32);
    for (int i = 0; i < 4; ++i) {
        const unsigned int word = source();
        for (int nibble = 7; nibble >= 0; --nibble) {
            secret.push_back(hex[(word >> (nibble * 4)) & 0xF]);
        }
    }
    return secret;
}

void set_socket_timeouts(SocketHandle handle)
{
#if defined(_WIN32)
    DWORD value = static_cast<DWORD>(kSocketTimeoutMs);
    setsockopt(handle, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&value), sizeof(value));
    setsockopt(handle, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&value), sizeof(value));
#else
    timeval value{};
    value.tv_sec = kSocketTimeoutMs / 1000;
    value.tv_usec = (kSocketTimeoutMs % 1000) * 1000;
    setsockopt(handle, SOL_SOCKET, SO_RCVTIMEO, &value, sizeof(value));
    setsockopt(handle, SOL_SOCKET, SO_SNDTIMEO, &value, sizeof(value));
#endif
}

}  // namespace

// Writes port/secret through a temp file and a rename, so a game that reads
// the file at the wrong moment sees the old pairing or the new one, never half
// a line. ("missing or incomplete" is one error message in the GC for a
// reason: a torn read looks exactly like a deleted file.)
bool MintBridgeHost::write_pairing_file(std::string& errorOut) const
{
    if (secretPath_.empty()) {
        errorOut = "the mint bridge has no pairing file path";
        return false;
    }

    std::error_code ec;
    std::filesystem::create_directories(secretPath_.parent_path(), ec);

    std::filesystem::path temporary = secretPath_;
    temporary += ".tmp";
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        if (!file) {
            errorOut = "could not write " + temporary.string();
            return false;
        }
        file << "port=" << port_ << "\n"
             << "secret=" << secret_ << "\n";
        file.flush();
        if (!file) {
            errorOut = "could not write " + temporary.string();
            return false;
        }
    }

    std::filesystem::rename(temporary, secretPath_, ec);
    if (ec) {
        // Windows rename over an existing file can lose to a reader holding it
        // open for a moment; a copy is the fallback, and a torn read there is
        // still recoverable because the game re-reads on a failed connect.
        std::filesystem::copy_file(temporary, secretPath_,
                                   std::filesystem::copy_options::overwrite_existing, ec);
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        if (ec) {
            errorOut = "could not write " + secretPath_.string() + ": " + ec.message();
            return false;
        }
    }
    return true;
}

// True only when the file on disk names THIS listener's port and secret.
bool MintBridgeHost::pairing_file_is_ours() const
{
    std::ifstream file(secretPath_, std::ios::binary);
    if (!file) {
        return false;
    }
    std::ostringstream contents;
    contents << file.rdbuf();

    unsigned long filePort = 0;
    std::string fileSecret;
    for (const std::string& line : split_lines(contents.str())) {
        if (line.rfind("port=", 0) == 0) {
            filePort = std::strtoul(line.c_str() + 5, nullptr, 10);
        } else if (line.rfind("secret=", 0) == 0) {
            fileSecret = line.substr(7);
        }
    }
    return filePort == port_ && !fileSecret.empty() && fileSecret == secret_;
}

// Rewrites mint_bridge.txt if it has gone missing or been truncated.
void MintBridgeHost::ensure_pairing_file()
{
    if (!running_.load() || secretPath_.empty()) {
        return;
    }

    std::error_code ec;
    if (std::filesystem::exists(secretPath_, ec)) {
        // Present and parseable is good enough, whoever wrote it. Only a file
        // that no game could use gets replaced.
        std::ifstream file(secretPath_, std::ios::binary);
        std::ostringstream contents;
        contents << file.rdbuf();
        const std::string text = contents.str();
        if (text.find("port=") != std::string::npos &&
            text.find("secret=") != std::string::npos) {
            return;
        }
        log_warn("mint", "bridge: " + secretPath_.string() +
                             " is incomplete; rewriting the pairing file");
    } else {
        log_warn("mint", "bridge: " + secretPath_.string() +
                             " disappeared while the bridge was listening; rewriting it");
    }

    std::string error;
    if (!write_pairing_file(error)) {
        log_warn("mint", "bridge: could not restore the pairing file - " + error);
        return;
    }
    log_info("mint", "bridge: pairing file restored (127.0.0.1:" + std::to_string(port_) + ")");
}

MintBridgeHost::~MintBridgeHost()
{
    stop();
}

// Opens the line the game talks to. Only this PC can reach it.
bool MintBridgeHost::start(MintForwarder forwarder, const std::filesystem::path& gcFolder,
                           std::string& errorOut)
{
    errorOut.clear();
    if (running_.load()) {
        ensure_pairing_file();  // already up; the file may still have gone
        return true;
    }
    if (!forwarder) {
        errorOut = "no mint forwarder was installed";
        return false;
    }

#if defined(_WIN32)
    {
        WSADATA wsaData{};
        static const bool ready = (WSAStartup(MAKEWORD(2, 2), &wsaData) == 0);
        if (!ready) {
            errorOut = "Winsock is unavailable";
            return false;
        }
    }
#endif

    SocketHandle handle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (handle == kInvalidSocket) {
        errorOut = "could not create the mint bridge socket";
        return false;
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    // LOOPBACK ONLY. Not INADDR_ANY, not a config option: a mint bridge
    // reachable from the network would let anyone on the LAN spend this
    // player's cases through this player's identity token.
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;  // an ephemeral port; the game reads it from the file

    if (bind(handle, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
        listen(handle, 8) != 0) {
        CS_CLOSE_SOCKET(handle);
        errorOut = "could not bind the mint bridge to 127.0.0.1";
        return false;
    }

    sockaddr_in bound{};
#if defined(_WIN32)
    int boundSize = static_cast<int>(sizeof(bound));
#else
    socklen_t boundSize = sizeof(bound);
#endif
    if (getsockname(handle, reinterpret_cast<sockaddr*>(&bound), &boundSize) != 0) {
        CS_CLOSE_SOCKET(handle);
        errorOut = "could not read the mint bridge port";
        return false;
    }
    port_ = ntohs(bound.sin_port);
    secret_ = generate_secret();

    // The game reads this file at startup and re-reads it when a connect
    // fails, so a launcher restart does not require a game restart.
    secretPath_ = gcFolder / "mint_bridge.txt";
    if (!write_pairing_file(errorOut)) {
        CS_CLOSE_SOCKET(handle);
        return false;
    }

    listenSocket_ = static_cast<long long>(handle);
    forwarder_ = std::move(forwarder);
    stopping_.store(false);
    running_.store(true);
    acceptThread_ = std::thread(&MintBridgeHost::accept_loop, this);

    log_info("mint", "bridge listening on 127.0.0.1:" + std::to_string(port_) + " (" +
                         secretPath_.string() + ")");
    return true;
}

// Closes it.
void MintBridgeHost::stop()
{
    if (!running_.exchange(false)) {
        return;
    }
    stopping_.store(true);

    // 7 Oct 2026: taken and cleared in one step, so the accept thread sees
    // either the live socket or "none", never a number that is being closed.
    const long long listening = listenSocket_.exchange(-1);
    if (listening >= 0) {
        CS_CLOSE_SOCKET(static_cast<SocketHandle>(listening));
    }
    if (acceptThread_.joinable()) {
        acceptThread_.join();
    }
    {
        // Bounded by the socket timeout each request thread already has; a
        // forwarder that outlives even that is logged rather than waited on.
        std::unique_lock<std::mutex> lock(servingMutex_);
        if (!servingIdle_.wait_for(lock, std::chrono::milliseconds(kSocketTimeoutMs + 5000),
                                   [this]() { return serving_ == 0; })) {
            log_warn("mint", "bridge stopped with " + std::to_string(serving_) + " request(s) still running");
        }
    }

    // Removed rather than left behind: a stale port in this file is a game
    // that connects to whatever else has taken it.
    //
    // But ONLY when the file still names this listener. Two launchers pointed
    // at the same game folder (player + admin, or a second copy started by
    // accident) each write this file; the second one to start owns it, and the
    // first one to exit used to delete it out from under the live bridge. That
    // is the "mint_bridge.txt randomly disappeared" report: nothing deleted it
    // at random, the other instance closed.
    if (!secretPath_.empty() && pairing_file_is_ours()) {
        std::error_code ec;
        std::filesystem::remove(secretPath_, ec);
    }
    secret_.clear();
    port_ = 0;
    log_info("mint", "bridge stopped");
}

// Takes the game's questions one by one.
void MintBridgeHost::accept_loop()
{
    while (!stopping_.load()) {
        const long long listening = listenSocket_.load();
        if (listening < 0) {
            break;
        }
        const SocketHandle listener = static_cast<SocketHandle>(listening);

        SocketHandle client = accept(listener, nullptr, nullptr);
        if (client == kInvalidSocket) {
            if (stopping_.load()) {
                break;
            }
            continue;
        }

        // One short-lived thread per request. The game sends at most one mint
        // at a time (its own pending map is keyed per request and the player
        // can only click one thing), so this never becomes a pool.
        {
            std::lock_guard<std::mutex> lock(servingMutex_);
            ++serving_;
        }
        const auto done = [this]() {
            {
                std::lock_guard<std::mutex> lock(servingMutex_);
                --serving_;
            }
            servingIdle_.notify_all();
        };
        try {
            std::thread([this, client, done]() {
                // A throw out of a bare std::thread is std::terminate: the
                // whole launcher, and the game the player is in with it.
                try {
                    serve(static_cast<long long>(client));
                } catch (const std::exception& exception) {
                    log_warn("mint", std::string("bridge: a request failed: ") + exception.what());
                } catch (...) {
                    log_warn("mint", "bridge: a request failed");
                }
                done();
            }).detach();
        } catch (...) {
            // No thread could be made: drop this connection, keep listening.
            CS_CLOSE_SOCKET(client);
            done();
        }
    }
}

// Answers `responder` from a fresh cached reply. True when it did.
void MintBridgeHost::serve(long long clientSocket)
{
    CS_ZONE("launcher.mintbridge.Serve"); // profiling build only: one game request, host call included
    const SocketHandle handle = static_cast<SocketHandle>(clientSocket);
    // 7 Oct 2026: the connection is closed however this function is left.
    // It was closed only by the answer below, so anything that threw before
    // an answer was sent (out of memory while reading or forwarding) left the
    // game's connection open until the launcher closed.
    struct ConnectionCloser {
        SocketHandle socket;
        bool closed = false;
        void close_now()
        {
            if (!closed) {
                closed = true;
                CS_CLOSE_SOCKET(socket);
            }
        }
        ~ConnectionCloser() { close_now(); }
    } connection{handle};
    set_socket_timeouts(handle);

    std::string received;
    char buffer[1024];
    const std::string terminator = std::string("\n") + kTerminator + "\n";
    for (;;) {
        const int got = static_cast<int>(recv(handle, buffer, sizeof(buffer), 0));
        if (got <= 0) {
            break;
        }
        received.append(buffer, static_cast<std::size_t>(got));
        if (received.size() >= terminator.size() &&
            received.compare(received.size() - terminator.size(), terminator.size(), terminator) == 0) {
            received.resize(received.size() - terminator.size() + 1);
            break;
        }
        if (received.size() > kMaxRequestBytes) {
            log_warn("mint", "bridge: oversized request, dropping the connection");
            return;  // `connection` closes it
        }
    }

    const auto answer = [handle, &connection](const std::string& body) {
        const std::string message = body + kTerminator + "\n";
        std::size_t sent = 0;
        while (sent < message.size()) {
            const int wrote = static_cast<int>(
                send(handle, message.data() + sent, static_cast<int>(message.size() - sent), 0));
            if (wrote <= 0) {
                break;
            }
            sent += static_cast<std::size_t>(wrote);
        }
        connection.close_now();
    };

    const std::vector<std::string> lines = split_lines(received);
    if (lines.empty() || lines.front().rfind("MINTREQ\t", 0) != 0) {
        answer("ok=0\nerror=malformed mint request\n");
        return;
    }

    // MINTREQ<TAB>requestId<TAB>action
    std::string requestId;
    std::string action;
    {
        const std::string& header = lines.front();
        const std::size_t first = header.find('\t');
        const std::size_t second = header.find('\t', first + 1);
        if (second == std::string::npos) {
            answer("ok=0\nerror=malformed mint request\n");
            return;
        }
        requestId = header.substr(first + 1, second - first - 1);
        action = header.substr(second + 1);
    }

    std::string presentedSecret;
    std::string body;
    for (std::size_t i = 1; i < lines.size(); ++i) {
        if (lines[i].rfind("secret=", 0) == 0) {
            presentedSecret = lines[i].substr(7);
            continue;
        }
        if (lines[i].empty()) {
            continue;
        }
        body += lines[i];
        body += '\n';
    }

    if (secret_.empty() || presentedSecret != secret_) {
        log_warn("mint", "bridge: a connection presented the wrong secret; refusing");
        answer("ok=0\nerror=this game is not paired with the launcher\n");
        return;
    }

    // M24: a paired game just spoke. Recorded before the forwarder so a slow
    // host cannot make a live game look absent.
    lastGameRequestAt_.store(std::chrono::duration_cast<std::chrono::seconds>(
                                 std::chrono::steady_clock::now().time_since_epoch())
                                 .count());

    std::vector<std::string> responseLines;
    std::string error;
    bool forwarded = false;
    try {
        forwarded = forwarder_(action, body, responseLines, error);
    } catch (const std::exception& exception) {
        error = std::string("the launcher could not forward the request: ") + exception.what();
    } catch (...) {
        error = "the launcher could not forward the request";
    }
    if (!forwarded) {
        std::string escaped = error.empty() ? std::string("the host refused the request") : error;
        // 10 Nov 2026: the forwarder marks a request the host never answered
        // (an Armory buy or a pass claim whose connection failed) with this
        // prefix. It may still have gone through, so the game is told the
        // outcome is unknown (unknown=1, csgo_gc's FailMint) and says "taking
        // longer than usual" rather than "nothing was redeemed".
        static const std::string kOutcomeUnknownPrefix = "outcome-unknown: ";
        const bool outcomeUnknown = escaped.compare(0, kOutcomeUnknownPrefix.size(), kOutcomeUnknownPrefix) == 0;
        if (outcomeUnknown) {
            escaped.erase(0, kOutcomeUnknownPrefix.size());
        }
        // The game prints this straight into a chat message; newlines and tabs
        // in it would corrupt the line protocol.
        std::replace(escaped.begin(), escaped.end(), '\n', ' ');
        std::replace(escaped.begin(), escaped.end(), '\t', ' ');
        answer(std::string("ok=0\n") + (outcomeUnknown ? "unknown=1\n" : "") + "error=" + escaped + "\n");
        return;
    }

    // Only what the GAME needs goes back: the GCITEM lines and the version.
    // The launcher-form ITEM lines were consumed by the forwarder (it adopted
    // them into ClientState) and the game has no use for a catalog name.
    std::ostringstream response;
    response << "ok=1\n";
    // "game_stats" (4 Oct 2026) is the in-game stats screen asking for the
    // player's match analysis. Its answer is lines starting P, M, H or E and
    // a tab; they only go back for that action.
    const bool statsAnswer = action == "game_stats";
    // XP, ranks, reports, commends and Case Watch (2 Nov 2026): the
    // host's whole answer goes back. It is the GC's own small protocol
    // (key=value lines and "R" rows), and none of it is an item.
    // Looking to Play (2 Nov 2026) the same way: "L" rows for lfp_search.
    const bool progressAnswer = action == "xp" || action == "profile_of" || action == "ratings" ||
                                action == "ingame_report" || action == "ingame_commend" ||
                                action == "watch_get" || action == "watch_verdict" || action == "watch_progress" ||
                                action == "lfp_register" || action == "lfp_unregister" ||
                                action == "lfp_search" || action == "lfp_invite" ||
                                // Honour duels from the scoreboard (2 Nov 2026).
                                action == "duel_out" || action == "duel_poll" ||
                                // The Watch tab's Your Matches list (10 Dec 2026:
                                // left out when it was added on the 8th, so the
                                // game was told "ok" and never got the list).
                                action == "demo_list" || action == "demo_play";
    if (progressAnswer) {
        for (const auto& line : responseLines) {
            if (!line.empty() && line.rfind("ok=", 0) != 0) {
                response << line << '\n';
            }
        }
        answer(response.str());
        return;
    }
    // The Season Pass (6 Nov 2026): a pass drop claimed in game and an
    // Armory buy also send the pass as the host now has it -- the Stars, the
    // lap and its claimed tiers -- so the GC can show the new balance and tick
    // the tier before inventory.txt catches up, and the host's sentence.
    const bool passAnswer = action == "mint_pass_claim" || action == "mint_op_redeem";
    for (const auto& line : responseLines) {
        if (line.rfind("GCITEM\t", 0) == 0 || line.rfind("version=", 0) == 0 ||
            line.rfind("replay=", 0) == 0) {
            response << line << '\n';
        } else if (passAnswer &&
                   (line.rfind("balance=", 0) == 0 || line.rfind("earned=", 0) == 0 ||
                    line.rfind("lap=", 0) == 0 || line.rfind("claimed=", 0) == 0 ||
                    line.rfind("already=", 0) == 0 || line.rfind("message=", 0) == 0)) {
            response << line << '\n';
        } else if (statsAnswer && line.size() > 2 && line[1] == '\t' &&
                   (line[0] == 'P' || line[0] == 'M' || line[0] == 'H' || line[0] == 'E' ||
                    line[0] == 'Q')) {  // Q: the after-match coach (2 Nov 2026)
            response << line << '\n';
        }
    }
    answer(response.str());
}

// Seconds since a paired game last spoke to this listener (any action, including
// the `ping` a GC sends at start and every ~30 s), or a very large number if
// none has.
long long MintBridgeHost::seconds_since_game_spoke() const
{
    const long long at = lastGameRequestAt_.load();
    if (at == 0) {
        // Parenthesised: <windows.h> defines a `max` macro that otherwise
        // swallows the call (C2589 in the MSVC build).
        return (std::numeric_limits<long long>::max)() / 2;
    }
    const long long now = std::chrono::duration_cast<std::chrono::seconds>(
                              std::chrono::steady_clock::now().time_since_epoch())
                              .count();
    return now - at;
}

}  // namespace cs
