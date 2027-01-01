// The host's own web server: every web address of the host arrives here and is
// sent to the right service. What other files may use from here is listed in
// local_coordinator.hpp.

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <cstdint>
#include <bcrypt.h>

#include "csgo_project/local_coordinator.hpp"
#include "csgo_project/share_page.hpp"
#include "csgo_project/discord_link_tickets.hpp"
#include "csgo_project/coordinator_url_utils.hpp"
#include "csgo_project/launcher_log.hpp"
#include "csgo_project/json.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <exception>
#include <string_view>
#include <thread>
#include <typeinfo>
#include <utility>
#include <unordered_map>
#include <vector>

namespace cs {
namespace {

// H5: this used to be OutputDebugStringA and NOTHING else, so every
// per-connection problem on a 24/7 host -- a refused bind, a reaped
// subscriber, a drained shutdown -- existed only for whoever happened to have
// a debugger attached. On a VPS nobody is attached, ever. The launcher log is
// the file an operator actually has after an incident, so the lines go there
// too; the debugger sink is kept because it costs nothing.
void debug_log(const std::string& message)
{
    OutputDebugStringA(("[LocalCoordinator] " + message + "\n").c_str());
    log_debug("coordinator", message);
}

// Everything below is tuned for an unattended community host, not a desktop.
// Config-free on purpose: these are ceilings that only exist to stop a hostile
// or broken peer, not knobs an operator should have to think about.
//
// kMaxConnections is generous because every signed-in remote launcher holds a
// long-lived /events socket AND makes short REST calls alongside it.
constexpr std::size_t kMaxConnections           = 512;
// While closing: how soon a connection that waits for its client notices, and
// how long a client gets to take the answer it is owed (LocalCoordinator::stop).
constexpr long        kClosingCheckMs           = 200;
constexpr long        kUnreadAnswerMs           = 8000;
// Whole-request deadline, on top of D1's per-recv timeout: a peer that
// trickles one byte inside every 10s window could otherwise hold a thread for
// as long as it liked, up to the 1MB body cap.
constexpr long long   kRequestDeadlineSeconds   = 30;
// M33 (4.4): the request body cap, and the reason it is 4 MB. A save is one
// ITEM line per item, ~190 bytes plain and ~300 with stickers and a name
// tag; the inventory service refuses more than kMaxServiceItems (5,000)
// items, and 5,000 of the wide kind is 1.5 MB. The old 1 MB cap sat BELOW
// that and answered an oversized save by closing the socket -- the launcher
// saw a transport error and retried every push, forever, with nothing in
// either log to say why. Now the cap is above the item cap and an oversized
// body gets a 413 that names the limit.
constexpr std::size_t kMaxRequestBodyBytes      = 4u << 20;
// H3(1): one stalled subscriber must cost one subscriber, not the host. A
// broadcast that cannot push a few hundred bytes to a peer in this long is
// talking to something that is not coming back.
constexpr unsigned long kSubscriberSendTimeoutMs = 5000;
constexpr long long   kMaintenanceIntervalSeconds = 15;
// H3(7): a silently-dropped peer (no RST -- a firewall, a dead VM, a laptop
// lid) is invisible until a broadcast fails against it. A ping on a quiet
// connection finds it instead, and on a host that can go hours between
// broadcasts that is the difference between reaping it now and reaping it
// tomorrow.
constexpr long long   kSubscriberPingSeconds    = 30;
// H3(4): sessions and lobbies here are the coordinator's own REST stub records
// (Phase 0: the MATCHMAKING lobbies are a different set, in
// MatchmakingService, and are already pruned there on their own rules). They
// were inserted and never erased -- every remote sign-in leaked one forever.
constexpr long long   kSessionTtlSeconds        = 24 * 60 * 60;
// 7 Oct 2026: POST /v1/session needs no sign-in, and each call used to store
// a record for a day with a name as long as the whole 4 MB request. A loop of
// them ran the host out of memory. The name and id are now cut to this many
// bytes, and at most this many sessions are kept (the oldest goes first).
constexpr std::size_t kMaxSessionFieldBytes     = 64;
constexpr std::size_t kMaxSessions              = 5000;
// 7 Oct 2026: a reply that cannot be pushed to its client in this long is
// given up on. Without it a client that asked for something and then never
// read the answer held its connection thread (one of 512) for ever.
constexpr unsigned long kReplySendTimeoutMs     = 15000;
// 7 Oct 2026: how many /events push feeds one address may hold at once. They
// need no sign-in and each one keeps a connection slot for as long as it
// likes, so one address could take all 512 and lock every player out. A
// household or a LAN party fits well inside this; this machine itself is not
// limited (the host's own launcher, and a proxy that passes no address on).
constexpr std::size_t kMaxSubscribersPerAddress = 16;
constexpr long long   kLobbyTtlSeconds          = 6 * 60 * 60;

// An exception escaping a std::thread callable calls std::terminate, which
// aborts the whole launcher (0xC0000409 inside ucrtbase.dll). Socket and
// filesystem work throws, so every worker started here runs inside this net.
template <typename Callable>
std::thread spawn_guarded_thread(const char* threadName, Callable&& body)
{
    return std::thread([threadName, body = std::forward<Callable>(body)]() mutable {
        try {
            body();
        } catch (const std::exception& exception) {
            debug_log(std::string("thread '") + threadName + "' stopped: " +
                typeid(exception).name() + ": " + exception.what());
        } catch (...) {
            debug_log(std::string("thread '") + threadName + "' stopped: non-standard exception");
        }
    });
}

// Writes a text so it is safe inside JSON.
std::string json_escape(const std::string& value)
{
    std::string escaped;
    escaped.reserve(value.size() + 8);
    for (unsigned char character : value) {
        switch (character) {
        case '"': escaped += "\\\""; break;
        case '\\': escaped += "\\\\"; break;
        case '\b': escaped += "\\b"; break;
        case '\f': escaped += "\\f"; break;
        case '\n': escaped += "\\n"; break;
        case '\r': escaped += "\\r"; break;
        case '\t': escaped += "\\t"; break;
        default:
            if (character < 0x20) {
                static constexpr char hex[] = "0123456789abcdef";
                escaped += "\\u00";
                escaped.push_back(hex[(character >> 4) & 0x0F]);
                escaped.push_back(hex[character & 0x0F]);
            } else {
                escaped.push_back(static_cast<char>(character));
            }
            break;
        }
    }
    return escaped;
}

// The text cut to at most `maxBytes`, never in the middle of a UTF-8 character.
std::string cut_utf8(std::string text, std::size_t maxBytes)
{
    if (text.size() <= maxBytes) {
        return text;
    }
    std::size_t end = maxBytes;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) {
        --end;
    }
    text.resize(end);
    return text;
}

// Reads one text out of a simple request.
std::optional<std::string> extract_string_field(const std::string& body, const char* key)
{
    const std::string needle = std::string("\"") + key + "\"";
    const std::size_t keyPosition = body.find(needle);
    if (keyPosition == std::string::npos) {
        return std::nullopt;
    }

    std::size_t valuePosition = body.find(':', keyPosition + needle.size());
    if (valuePosition == std::string::npos) {
        return std::nullopt;
    }

    valuePosition = body.find_first_not_of(" \t\r\n", valuePosition + 1);
    if (valuePosition == std::string::npos || body[valuePosition] != '"') {
        return std::nullopt;
    }

    std::string value;
    for (std::size_t index = valuePosition + 1; index < body.size(); ++index) {
        const char character = body[index];
        if (character == '\\' && index + 1 < body.size()) {
            value.push_back(body[++index]);
            continue;
        }
        if (character == '"') {
            return value;
        }
        value.push_back(character);
    }

    return std::nullopt;
}

/**
 * The `Connection` (and `Keep-Alive`) response header, as one string.
 *
 * One helper rather than six literals: the header and the decision to reuse the
 * socket have to agree, and they used to be six independent `"Connection:
 * close\r\n"` spellings. A response that says keep-alive while the server
 * closes -- or the reverse -- is a client that hangs waiting for bytes that
 * will never come, which is the worst way to get this wrong.
 */
std::string keep_alive_header(bool keepAlive)
{
    return keepAlive ? "Connection: keep-alive\r\nKeep-Alive: timeout=5, max=64\r\n"
                     : "Connection: close\r\n";
}
// Reads one line of a request's head.
std::string http_header_value(const std::string& headerBlock, const std::string& headerName)
{
    std::size_t searchStart = 0;
    while (searchStart < headerBlock.size()) {
        const std::size_t lineEnd = headerBlock.find("\r\n", searchStart);
        const std::string line = headerBlock.substr(searchStart, lineEnd == std::string::npos ? std::string::npos : lineEnd - searchStart);
        const std::size_t colon = line.find(':');
        if (colon != std::string::npos) {
            std::string name = line.substr(0, colon);
            std::string value = line.substr(colon + 1);
            while (!name.empty() && (name.back() == ' ')) name.pop_back();
            std::size_t valueStart = value.find_first_not_of(' ');
            value = valueStart == std::string::npos ? std::string() : value.substr(valueStart);
            while (!value.empty() && (value.back() == '\r' || value.back() == ' ')) value.pop_back();

            if (name.size() == headerName.size()) {
                bool matches = true;
                for (std::size_t i = 0; i < name.size(); ++i) {
                    if (std::tolower(static_cast<unsigned char>(name[i])) != std::tolower(static_cast<unsigned char>(headerName[i]))) {
                        matches = false;
                        break;
                    }
                }
                if (matches) {
                    return value;
                }
            }
        }

        if (lineEnd == std::string::npos) {
            break;
        }
        searchStart = lineEnd + 2;
    }
    return std::string();
}

std::string current_iso8601_utc()
{
    SYSTEMTIME utcTime{};
    GetSystemTime(&utcTime);
    char buffer[64]{};
    std::snprintf(buffer, sizeof(buffer), "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",
        utcTime.wYear, utcTime.wMonth, utcTime.wDay, utcTime.wHour, utcTime.wMinute, utcTime.wSecond, utcTime.wMilliseconds);
    return std::string(buffer);
}

long long current_epoch_seconds()
{
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::int64_t current_epoch_millis()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// Makes a random name for a connection.
std::string generate_session_id()
{
    static std::mt19937_64 engine(std::random_device{}());
    std::uniform_int_distribution<int> hexDigit(0, 15);
    static constexpr char hexChars[] = "0123456789abcdef";

    auto appendHex = [&](std::string& out, int count) {
        for (int i = 0; i < count; ++i) {
            out.push_back(hexChars[hexDigit(engine)]);
        }
    };

    std::string id = "sess_";
    appendHex(id, 8);
    id.push_back('-');
    appendHex(id, 4);
    id.push_back('-');
    appendHex(id, 4);
    id.push_back('-');
    appendHex(id, 12);
    return id;
}

// Turns bytes into base64 text.
std::string base64_encode(const unsigned char* data, std::size_t length)
{
    static constexpr char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string output;
    output.reserve(((length + 2) / 3) * 4);

    std::size_t index = 0;
    while (index + 2 < length) {
        const unsigned int chunk = (static_cast<unsigned int>(data[index]) << 16) |
                                    (static_cast<unsigned int>(data[index + 1]) << 8) |
                                    static_cast<unsigned int>(data[index + 2]);
        output.push_back(table[(chunk >> 18) & 0x3F]);
        output.push_back(table[(chunk >> 12) & 0x3F]);
        output.push_back(table[(chunk >> 6) & 0x3F]);
        output.push_back(table[chunk & 0x3F]);
        index += 3;
    }

    const std::size_t remaining = length - index;
    if (remaining == 1) {
        const unsigned int chunk = static_cast<unsigned int>(data[index]) << 16;
        output.push_back(table[(chunk >> 18) & 0x3F]);
        output.push_back(table[(chunk >> 12) & 0x3F]);
        output += "==";
    } else if (remaining == 2) {
        const unsigned int chunk = (static_cast<unsigned int>(data[index]) << 16) | (static_cast<unsigned int>(data[index + 1]) << 8);
        output.push_back(table[(chunk >> 18) & 0x3F]);
        output.push_back(table[(chunk >> 12) & 0x3F]);
        output.push_back(table[(chunk >> 6) & 0x3F]);
        output += "=";
    }

    return output;
}

// The fingerprint (SHA-1) that opening a live connection needs.
bool sha1_hash(const std::string& input, std::array<unsigned char, 20>& outHash)
{
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA1_ALGORITHM, nullptr, 0) != 0) {
        return false;
    }

    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0;
    if (ok) {
        ok = BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(input.data())), static_cast<ULONG>(input.size()), 0) == 0;
    }
    if (ok) {
        ok = BCryptFinishHash(hash, outHash.data(), static_cast<ULONG>(outHash.size()), 0) == 0;
    }
    if (hash) {
        BCryptDestroyHash(hash);
    }
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return ok;
}

std::string compute_websocket_accept(const std::string& clientKey)
{
    static constexpr char kWebSocketGuid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::array<unsigned char, 20> hash{};
    if (!sha1_hash(clientKey + kWebSocketGuid, hash)) {
        return std::string();
    }
    return base64_encode(hash.data(), hash.size());
}

// Packs a text for a live connection.
std::string encode_ws_text_frame(const std::string& payload)
{
    std::string frame;
    frame.push_back(static_cast<char>(0x81));
    const std::size_t length = payload.size();
    if (length < 126) {
        frame.push_back(static_cast<char>(length));
    } else if (length <= 0xFFFF) {
        frame.push_back(static_cast<char>(126));
        frame.push_back(static_cast<char>((length >> 8) & 0xFF));
        frame.push_back(static_cast<char>(length & 0xFF));
    } else {
        frame.push_back(static_cast<char>(127));
        for (int shift = 7; shift >= 0; --shift) {
            frame.push_back(static_cast<char>((static_cast<unsigned long long>(length) >> (shift * 8)) & 0xFF));
        }
    }
    frame += payload;
    return frame;
}

// An unsolicited WebSocket PING (opcode 0x9), empty payload. A conforming
// client answers with a PONG, which the subscriber loop reads and discards
// like any other inbound frame; what matters here is that the SEND fails on a
// connection that is gone.
std::string encode_ws_ping_frame()
{
    std::string frame;
    frame.push_back(static_cast<char>(0x89));
    frame.push_back(static_cast<char>(0x00));
    return frame;
}

bool send_all(SOCKET socketHandle, const char* data, std::size_t length)
{
    // 7 Oct 2026: handed to the network in pieces of at most 64 KB. Every
    // connection now has a time limit on sending (kReplySendTimeoutMs), and
    // that limit is per call: giving a whole multi-megabyte reply to one call
    // would have cut off a player on a slow line who was still receiving it.
    // In pieces, only a client that takes nothing at all for the full limit
    // is given up on.
    constexpr std::size_t kSendPieceBytes = 64 * 1024;
    std::size_t sent = 0;
    while (sent < length) {
        const std::size_t piece = length - sent < kSendPieceBytes ? length - sent : kSendPieceBytes;
        const int result = send(socketHandle, data + sent, static_cast<int>(piece), 0);
        if (result == SOCKET_ERROR || result == 0) {
            return false;
        }
        sent += static_cast<std::size_t>(result);
    }
    return true;
}

// The header text followed by the body, with the body copied once. Writing a
// large body (an inventory, a match analysis or replay) into the header's
// stream and reading it back out copied it three times.
std::string join_response(const std::ostringstream& header, const std::string& body)
{
    std::string text = header.str();
    text.reserve(text.size() + body.size());
    text += body;
    return text;
}

std::vector<std::string> split_path(const std::string& path)
{
    std::vector<std::string> segments;
    std::size_t start = 0;
    while (start <= path.size()) {
        std::size_t slash = path.find('/', start);
        if (slash == std::string::npos) {
            slash = path.size();
        }
        if (slash > start) {
            segments.push_back(path.substr(start, slash - start));
        }
        start = slash + 1;
    }
    return segments;
}

}  // namespace

LocalCoordinator::LocalCoordinator() = default;

LocalCoordinator::~LocalCoordinator()
{
    stop(std::chrono::milliseconds(0));
    wait_until_idle();
}

// Opens the host's web door.
bool LocalCoordinator::start(const CoordinatorSettings& settings, std::string& errorMessage)
{
    if (running_.load()) {
        return true;
    }

    CoordinatorUrlParseResult parsed;
    if (!try_parse_coordinator_url(settings.coordinatorUrl, parsed, errorMessage)) {
        return false;
    }

    settings_ = settings;
    bindHost_ = settings.listenOnAllAddresses ? std::string("0.0.0.0") : parsed.host;
    bindPort_ = parsed.port;

    WSADATA wsaData{};
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        errorMessage = "WSAStartup failed.";
        return false;
    }

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_PASSIVE;

    addrinfo* addressList = nullptr;
    const std::string portText = std::to_string(bindPort_);
    const std::string hostForBind = (bindHost_ == "0.0.0.0") ? std::string() : bindHost_;
    if (getaddrinfo(hostForBind.empty() ? nullptr : hostForBind.c_str(), portText.c_str(), &hints, &addressList) != 0 || addressList == nullptr) {
        errorMessage = "Failed to resolve bind address " + bindHost_ + ":" + portText + ".";
        WSACleanup();
        return false;
    }

    SOCKET listenSocket = socket(addressList->ai_family, addressList->ai_socktype, addressList->ai_protocol);
    if (listenSocket == INVALID_SOCKET) {
        errorMessage = "Failed to create listen socket.";
        freeaddrinfo(addressList);
        WSACleanup();
        return false;
    }

    // H3(6): SO_REUSEADDR let ANY local process bind this port alongside us
    // and take a share of the connections -- a local port hijack of the
    // community's inventory service. SO_EXCLUSIVEADDRUSE is the Windows answer:
    // nobody else gets this port while we hold it. The cost is that a crashed
    // instance's socket in TIME_WAIT can delay a restart, which is the correct
    // trade for a host: a bind failure says so loudly (see start()'s caller)
    // instead of two coordinators quietly splitting the traffic.
    const BOOL exclusive = TRUE;
    setsockopt(listenSocket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));

    if (bind(listenSocket, addressList->ai_addr, static_cast<int>(addressList->ai_addrlen)) == SOCKET_ERROR) {
        errorMessage = "Coordinator port " + portText + " is already in use (another instance is likely already hosting it).";
        freeaddrinfo(addressList);
        closesocket(listenSocket);
        WSACleanup();
        return false;
    }
    freeaddrinfo(addressList);

    if (listen(listenSocket, SOMAXCONN) == SOCKET_ERROR) {
        errorMessage = "Failed to listen on coordinator socket.";
        closesocket(listenSocket);
        WSACleanup();
        return false;
    }

    listenSocket_ = static_cast<std::uintptr_t>(listenSocket);
    socketsStarted_.store(true);
    running_.store(true);
    acceptThread_ = spawn_guarded_thread("coordinator-accept", [this]() { accept_loop(); });
    maintenanceThread_ = spawn_guarded_thread("coordinator-maintenance", [this]() { maintenance_loop(); });
    debug_log("Listening on " + bindHost_ + ":" + portText);
    return true;
}

// H3(3): the shutdown use-after-free.
//
// The per-connection threads are DETACHED, and each one can be inside a service
// handler -- InventoryManager, EloService, MatchmakingService -- while the host
// closes. Nothing may be taken apart, and WSACleanup may not be called, until
// they have all left.
//
// 23 Dec 2026: this used to give up after 10 seconds and let the services be
// destroyed under whatever was left. Now it never does. stop() takes no new
// requests from its first line on:
//   - a connection that is idle, or still sending its request, is closed. The
//     request was not started, so whoever sent it can send it again.
//   - a request that has been read is finished and answered.
//   - a client that does not take its answer is cut off after a few seconds.
// It returns false when a request is still being worked on after `limit`. Then
// the services may be stopped (they stay whole), but wait_until_idle() has to
// come back before anything is destroyed.
bool LocalCoordinator::stop(std::chrono::milliseconds limit)
{
    if (running_.exchange(false)) {
        if (listenSocket_ != 0) {
            closesocket(static_cast<SOCKET>(listenSocket_));
            listenSocket_ = 0;
        }
        if (acceptThread_.joinable()) {
            acceptThread_.join();
        }
        {
            // So the maintenance thread cannot miss it between its test and its wait.
            std::lock_guard<std::mutex> lock(maintenanceMutex_);
        }
        maintenanceWake_.notify_all();
        if (maintenanceThread_.joinable()) {
            maintenanceThread_.join();
        }

        // Wake the subscriber loops. Their own threads close their own sockets --
        // see the Subscriber comment in the header -- so this only unblocks them.
        // No send lock: a send that is stuck is exactly what has to be woken, and
        // the list lock keeps the socket open (it is only closed once off the list).
        {
            std::lock_guard<std::mutex> lock(subscribersMutex_);
            for (const std::shared_ptr<Subscriber>& subscriber : eventSubscribers_) {
                shutdown(static_cast<SOCKET>(subscriber->socket), SD_BOTH);
            }
        }
    }

    std::unique_lock<std::mutex> lock(connectionsMutex_);
    const auto idle = [this]() { return activeConnections_ == 0; };
    const auto patience = std::min<std::chrono::milliseconds>(limit, std::chrono::milliseconds(kUnreadAnswerMs));
    if (!connectionsIdle_.wait_for(lock, patience, idle)) {
        // A handler that is still working is not touched by this: only its
        // client is gone. What it saves is saved, and a game server that did
        // not get its answer asks again and is told "already have it".
        debug_log("Closing: " + std::to_string(activeConnections_) +
                  " request(s) still open; their connections are cut off, the work itself is finished.");
        for (const std::uintptr_t open : openSockets_) {
            shutdown(static_cast<SOCKET>(open), SD_BOTH);
        }
        if (!connectionsIdle_.wait_for(lock, limit - patience, idle)) {
            debug_log("Closing: " + std::to_string(activeConnections_) + " request(s) are still being worked on.");
            return false;
        }
    }
    lock.unlock();
    clean_up_sockets();
    return true;
}

void LocalCoordinator::wait_until_idle()
{
    {
        std::unique_lock<std::mutex> lock(connectionsMutex_);
        connectionsIdle_.wait(lock, [this]() { return activeConnections_ == 0; });
    }
    clean_up_sockets();
}

void LocalCoordinator::clean_up_sockets()
{
    if (socketsStarted_.exchange(false)) {
        WSACleanup();
    }
}

// The one place a client's socket is closed. Off the list first and under its
// lock, so stop() can never cut off a number Windows has given to someone else.
void LocalCoordinator::close_client(std::uintptr_t clientSocket)
{
    std::lock_guard<std::mutex> lock(connectionsMutex_);
    openSockets_.erase(clientSocket);
    closesocket(static_cast<SOCKET>(clientSocket));
}

// recv(), but over at once (0, as if the client had hung up) when the host is
// closing. -1 when nothing came within `limitMs`.
int LocalCoordinator::receive(std::uintptr_t clientSocket, char* buffer, int size, long limitMs)
{
    const SOCKET socketHandle = static_cast<SOCKET>(clientSocket);
    for (long left = limitMs; left > 0; left -= kClosingCheckMs) {
        if (!running_.load()) {
            return 0;
        }
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(socketHandle, &readable);
        timeval wait{};
        wait.tv_usec = static_cast<long>(std::min<long>(left, kClosingCheckMs)) * 1000;
        const int ready = select(0, &readable, nullptr, nullptr, &wait);
        if (ready == SOCKET_ERROR) {
            return -1;
        }
        if (ready > 0) {
            return recv(socketHandle, buffer, size, 0);
        }
    }
    return -1;
}

bool LocalCoordinator::is_running() const
{
    return running_.load();
}

// Lets new connections in, up to a limit.
void LocalCoordinator::accept_loop()
{
    while (running_.load()) {
        sockaddr_in clientAddress{};
        int clientAddressSize = sizeof(clientAddress);
        const SOCKET clientSocket = accept(static_cast<SOCKET>(listenSocket_), reinterpret_cast<sockaddr*>(&clientAddress), &clientAddressSize);
        if (clientSocket == INVALID_SOCKET) {
            if (!running_.load()) {
                break;
            }
            continue;
        }

        // H3(5): a connection cap. Without one, anything that can open sockets
        // can spawn threads here until the process runs out of stack space.
        {
            std::lock_guard<std::mutex> lock(connectionsMutex_);
            if (activeConnections_ >= kMaxConnections) {
                connectionsRejected_.fetch_add(1);
                closesocket(clientSocket);
                continue;
            }
            ++activeConnections_;
            openSockets_.insert(static_cast<std::uintptr_t>(clientSocket));
        }

        // Speed (28 Sep 2026): replies go out at once. Every reply here is
        // built whole and written with one send, so Nagle's rule has nothing
        // to merge -- but it still held back the LAST part of any reply more
        // than one packet long (an inventory, a trade list, a leaderboard)
        // until the launcher acknowledged the rest, and Windows waits up to
        // 200 ms before acknowledging. The same held back the second of two
        // /events pushes sent close together. Best effort: a socket that
        // refuses this just behaves as before.
        {
            const int noDelay = 1;
            setsockopt(clientSocket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay),
                       sizeof(noDelay));
        }

        try {
            spawn_guarded_thread("coordinator-connection", [this, clientSocket]() {
                // The slot is released by this guard rather than at the end of
                // handle_connection so that an exception escaping into
                // spawn_guarded_thread's catch still releases it -- otherwise
                // one throw would permanently consume a connection slot, and
                // enough of them would wedge the host with the listen socket
                // still open and nothing being served.
                ConnectionSlot slot{this};

                handle_connection(static_cast<std::uintptr_t>(clientSocket));
            }).detach();
        } catch (const std::exception& exception) {
            // std::thread's constructor throws when the process cannot make
            // another thread. Give the slot back and drop the connection; the
            // accept loop stays alive, which is the point.
            close_client(static_cast<std::uintptr_t>(clientSocket));
            {
                std::lock_guard<std::mutex> lock(connectionsMutex_);
                --activeConnections_;
                connectionsIdle_.notify_all();
            }
            connectionsRejected_.fetch_add(1);
            debug_log(std::string("Could not start a connection thread: ") + exception.what());
        }
    }
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool LocalCoordinator::nearly_full() const
{
    std::lock_guard<std::mutex> lock(connectionsMutex_);
    return activeConnections_ >= (kMaxConnections * 3) / 4;
}

LocalCoordinator::ConnectionSlot::~ConnectionSlot()
{
    // Told while the lock is held: stop() may let the coordinator go the moment
    // the count reaches 0, so nothing of it is touched after the lock (23 Dec 2026).
    std::lock_guard<std::mutex> lock(owner->connectionsMutex_);
    --owner->activeConnections_;
    owner->connectionsIdle_.notify_all();
}

// How many requests one connection may serve before it is closed anyway, and
// how long it may sit idle waiting for the next one.
//
// BOTH ARE DELIBERATELY SMALL. This server is thread-per-connection with a hard
// cap (kMaxConnections), and every signed-in remote launcher ALREADY holds one
// of those slots open for its /events push feed. A keep-alive connection parks
// a second thread per player for as long as it is allowed to idle, so a
// generous timeout would quietly halve how many players the host can hold.
//
// Five seconds is chosen against the traffic that motivated this: a player
// opening cases produces a mint every few seconds, and the launcher's polls run
// at 1s (matchmaking, while something is live) and 10s (social). The bursts get
// reuse; an idle player gives the thread back quickly.
constexpr int  kMaxRequestsPerConnection = 64;
constexpr long kKeepAliveIdleSeconds     = 5;
// And a high-water mark. The launcher pools up to four idle connections per
// host on top of its /events socket, so a hundred players can park five
// hundred threads here -- the cap. Past this many live connections the host
// stops OFFERING keep-alive (it answers Connection: close and the client
// reconnects per request, exactly today's behaviour), so idle pooled sockets
// can never crowd out the /events slot a newly signed-in player needs.
constexpr std::size_t kKeepAliveHighWater  = (kMaxConnections * 3) / 4;

namespace {
// ---- GET /v1/news -----------------------------------------------------------
//
// The launcher's news panel (bridge command news/list, which calls
// CoordinatorApiClient::getNews when the panel loads). The feed is a file the
// host operator edits: csgo_project_news.json beside the host exe -- see
// tools/host_folder_files/csgo_project_news.example.json. No file means no
// news: an empty list, which the panel shows as "no news yet" instead of the
// "no news feed is configured" it showed while this route did not exist.
//
// The file may be {"items":[...]} (other top-level fields, such as a note for
// whoever edits it, are ignored) or a bare [...] list. Each item needs a
// title; summary, url and id are optional; publishedAt is a date written like
// 2026-09-27, or seconds since 1970. Items are served in file order.

// "2026-09-27" as seconds since 1970, at midday UTC so the day the panel
// prints is the same day in the UK. 0 (no date shown) for anything else.
long long news_date_to_epoch(const std::string& text)
{
    int year = 0;
    int month = 0;
    int day = 0;
    if (text.size() < 10 || std::sscanf(text.c_str(), "%4d-%2d-%2d", &year, &month, &day) != 3 || year < 1970 ||
        year > 9999 || month < 1 || month > 12 || day < 1 || day > 31) {
        return 0;
    }
    // Days from the civil date (the well-known proleptic Gregorian formula).
    year -= month <= 2 ? 1 : 0;
    const long long era = year / 400;
    const long long yearOfEra = year - era * 400;
    const long long dayOfYear = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const long long dayOfEra = yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear;
    const long long days = era * 146097 + dayOfEra - 719468;
    return days * 86400 + 12 * 3600;
}

// Reads the news from its file.
json::Value read_news_items(const std::filesystem::path& file)
{
    json::Value items = json::Value::array();
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        return items;
    }
    std::string text;
    char buffer[4096];
    while (in.read(buffer, sizeof(buffer)) || in.gcount() > 0) {
        text.append(buffer, static_cast<std::size_t>(in.gcount()));
        if (text.size() > 256 * 1024) {
            debug_log("News: csgo_project_news.json is over 256 KB; not served.");
            return items;
        }
    }
    // Notepad saves UTF-8 with a byte order mark; the parser does not want it.
    if (text.rfind("\xEF\xBB\xBF", 0) == 0) {
        text.erase(0, 3);
    }
    std::string error;
    const json::Value root = json::parse(text, error);
    if (!error.empty()) {
        debug_log("News: csgo_project_news.json could not be read (" + error + "); serving no news.");
        return items;
    }
    const json::Value& list = root.is_array() ? root : root["items"];
    std::size_t index = 0;
    for (const json::Value& entry : list.items()) {
        ++index;
        const std::string title = entry["title"].as_string();
        if (!entry.is_object() || title.empty()) {
            continue;
        }
        json::Value item = json::Value::object();
        const json::Value& id = entry["id"];
        std::string idText = id.is_number() ? std::to_string(id.as_integer(0)) : id.as_string();
        item.set("id", idText.empty() ? "news-" + std::to_string(index) : std::move(idText));
        item.set("title", title);
        const json::Value& when = entry["publishedAt"];
        item.set("publishedAt", when.is_number() ? when.as_integer(0) : news_date_to_epoch(when.as_string()));
        item.set("summary", entry["summary"].as_string());
        item.set("url", entry["url"].as_string());
        items.push_back(std::move(item));
    }
    return items;
}

// The whole reply. The file is read again only when its time or size
// changed, so a request usually costs two file stats and no read.
std::string news_json(const std::string& query)
{
    int limit = 6;
    const std::size_t at = query.find("limit=");
    if (at != std::string::npos && (at == 0 || query[at - 1] == '&')) {
        limit = std::atoi(query.c_str() + at + 6);
    }
    limit = std::clamp(limit, 1, 25);

    static std::mutex cacheMutex;
    static bool cachedPresent = false;
    static std::filesystem::file_time_type cachedTime{};
    static std::uintmax_t cachedSize = 0;
    static json::Value cachedItems = json::Value::array();

    std::filesystem::path file;
    {
        wchar_t modulePath[MAX_PATH]{};
        const DWORD length = GetModuleFileNameW(nullptr, modulePath, MAX_PATH);
        file = (length == 0 ? std::filesystem::current_path() : std::filesystem::path(modulePath).parent_path()) /
               "csgo_project_news.json";
    }
    std::error_code timeError;
    std::error_code sizeError;
    const auto stamp = std::filesystem::last_write_time(file, timeError);
    const std::uintmax_t size = std::filesystem::file_size(file, sizeError);

    json::Value items;
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        if (timeError || sizeError) {
            cachedPresent = false;
            cachedItems = json::Value::array();
        } else if (!cachedPresent || stamp != cachedTime || size != cachedSize) {
            cachedItems = read_news_items(file);
            cachedPresent = true;
            cachedTime = stamp;
            cachedSize = size;
        }
        items = cachedItems;
    }

    json::Value shown = json::Value::array();
    for (const json::Value& item : items.items()) {
        if (shown.size() >= static_cast<std::size_t>(limit)) {
            break;
        }
        shown.push_back(item);
    }
    json::Value reply = json::Value::object();
    reply.set("ok", true);
    reply.set("items", std::move(shown));
    return reply.serialize();
}

// One connection per thread (see accept_loop), so the peer of the request a
// handler is serving is simply this thread's.
thread_local std::string t_peerAddress;
// The address the TCP connection itself came from. t_peerAddress is worked out
// from it per request -- see serve_one_request.
thread_local std::string t_socketPeerAddress;
thread_local std::string t_cookie;
// Set by handle_events_subscriber once the socket is in eventSubscribers_:
// from then on that function owns the close, and handle_connection must not.
thread_local bool t_socketAdopted = false;

bool is_loopback(const std::string& address)
{
    return address.rfind("127.", 0) == 0 || address == "::1";
}
}  // namespace

std::string LocalCoordinator::current_peer_address()
{
    return t_peerAddress;
}

std::string LocalCoordinator::current_cookie()
{
    return t_cookie;
}

// Takes one request, finds who answers it and sends the answer.
void LocalCoordinator::handle_connection(std::uintptr_t clientSocketHandle)
{
    const SOCKET clientSocket = static_cast<SOCKET>(clientSocketHandle);

    t_peerAddress.clear();
    {
        sockaddr_storage peer{};
        int peerSize = sizeof(peer);
        if (getpeername(clientSocket, reinterpret_cast<sockaddr*>(&peer), &peerSize) == 0) {
            char text[64] = {};
            if (peer.ss_family == AF_INET) {
                const auto* v4 = reinterpret_cast<const sockaddr_in*>(&peer);
                if (inet_ntop(AF_INET, &v4->sin_addr, text, sizeof(text)) != nullptr) {
                    t_peerAddress = text;
                }
            } else if (peer.ss_family == AF_INET6) {
                const auto* v6 = reinterpret_cast<const sockaddr_in6*>(&peer);
                if (inet_ntop(AF_INET6, &v6->sin6_addr, text, sizeof(text)) != nullptr) {
                    t_peerAddress = text;
                }
            }
        }
    }
    t_socketPeerAddress = t_peerAddress;
    t_socketAdopted = false;

    // 7 Oct 2026: a time limit on sending a reply (see kReplySendTimeoutMs).
    // The /events upgrade sets its own, shorter one.
    {
        DWORD replySendTimeoutMs = kReplySendTimeoutMs;
        setsockopt(clientSocket, SOL_SOCKET, SO_SNDTIMEO,
                   reinterpret_cast<const char*>(&replySendTimeoutMs), sizeof(replySendTimeoutMs));
    }

    try {
        for (int served = 0; served < kMaxRequestsPerConnection; ++served) {
            const ConnectionOutcome outcome = serve_one_request(clientSocketHandle, served > 0);
            if (outcome == ConnectionOutcome::Adopted) {
                // The /events upgrade took ownership of the socket; it closes it.
                return;
            }
            if (outcome != ConnectionOutcome::KeepAlive || !running_.load()) {
                break;
            }
        }
    } catch (...) {
        // A handler threw (a bad substr, an allocation). The thread's own net
        // (spawn_guarded_thread) logs it, but only this function knows the
        // socket: without this close every such request leaked one handle
        // and left its client waiting for a reply until its own timeout.
        if (!t_socketAdopted) {
            close_client(clientSocketHandle);
        }
        throw;
    }

    close_client(clientSocketHandle);
}

/**
 * One request/response on `clientSocket`. NEVER closes it -- handle_connection
 * above owns the socket's lifetime, which is what lets a connection serve more
 * than one request.
 *
 * `reused` is true from the second request onward, and only changes how long we
 * are willing to wait for the request line: a client that has connected and
 * gone quiet is idling on a keep-alive and should be let go quickly, whereas
 * the first request on a fresh connection gets the original pre-auth budget.
 */
// Goes out as 503 (serve_one_request), which the game server sends again for.
namespace {
constexpr char kNotReadyYet[] =
    "{\"ok\":false,\"retry\":true,\"error\":\"The host is not ready for this yet. Send it again.\"}";
}  // namespace

// One request/response. Never closes the socket; see the .cpp.
LocalCoordinator::ConnectionOutcome LocalCoordinator::serve_one_request(
    std::uintptr_t clientSocketHandle, bool reused)
{
    const SOCKET clientSocket = static_cast<SOCKET>(clientSocketHandle);

    // D1: everything up to here is pre-auth — a peer must not be able to hold
    // a connection thread forever by trickling bytes (the WebSocket path below
    // clears the timeout once the request is upgraded).
    const long recvTimeoutMs = reused ? kKeepAliveIdleSeconds * 1000 : 10000;

    // H3(5): D1's timeout is per-recv, so a peer that sends one byte every
    // nine seconds resets it forever and holds this thread until the 1MB cap.
    // The deadline below is for the WHOLE request; the WebSocket path clears
    // it once the connection is upgraded, because a push feed is meant to be
    // long-lived.
    const std::chrono::steady_clock::time_point requestDeadline =
        std::chrono::steady_clock::now() +
        std::chrono::seconds(reused ? kKeepAliveIdleSeconds : kRequestDeadlineSeconds);
    const auto pastDeadline = [&requestDeadline]() {
        return std::chrono::steady_clock::now() >= requestDeadline;
    };

    std::string requestData;
    char buffer[4096]{};
    std::size_t headerEnd = std::string::npos;
    while (headerEnd == std::string::npos) {
        if (pastDeadline()) {
            requestsTimedOut_.fetch_add(1);
            return ConnectionOutcome::Close;
        }
        const int received = receive(clientSocketHandle, buffer, static_cast<int>(sizeof(buffer)), recvTimeoutMs);
        if (received <= 0) {
            return ConnectionOutcome::Close;
        }
        requestData.append(buffer, static_cast<std::size_t>(received));
        headerEnd = requestData.find("\r\n\r\n");
        if (requestData.size() > kMaxRequestBodyBytes) {
            return ConnectionOutcome::Close;  // headers alone past the cap: not HTTP
        }
    }

    const std::string headerBlock = requestData.substr(0, headerEnd);

    // THE REAL SENDER BEHIND THE HTTPS PROXY (26 Sep 2026). With Caddy in
    // front of the host, every public request arrives from 127.0.0.1 -- and
    // this host trusts 127.0.0.1 as itself, so without this every player on
    // the internet would have been treated as a game server. Caddy is set up
    // (deploy/https) to put the real address in X-CS-Client-IP, overwriting
    // anything the client sent. The header is believed ONLY on a connection
    // that really came from this machine; from anywhere else it is ignored.
    t_peerAddress = t_socketPeerAddress;
    if (is_loopback(t_socketPeerAddress)) {
        std::string forwarded = http_header_value(headerBlock, "X-CS-Client-IP");
        while (!forwarded.empty() && (forwarded.back() == ' ' || forwarded.back() == '\t')) {
            forwarded.pop_back();
        }
        while (!forwarded.empty() && (forwarded.front() == ' ' || forwarded.front() == '\t')) {
            forwarded.erase(forwarded.begin());
        }
        if (!forwarded.empty() && forwarded.size() < 64
            && forwarded.find_first_not_of("0123456789abcdefABCDEF.:") == std::string::npos) {
            t_peerAddress = forwarded;
        }
    }

    // Does the CLIENT want this connection kept open?
    //
    // Explicit opt-in, not the HTTP/1.1 default. The default would be correct
    // by the letter of the spec and wrong for this server: it is
    // thread-per-connection with a hard cap, so keeping a socket open for a
    // client that will never come back costs a thread slot that a player
    // needs. Only a client that says "keep-alive" -- which is to say, our own
    // launcher -- gets one, and every other peer keeps today's behaviour
    // exactly.
    bool clientWantsKeepAlive = [&headerBlock]() {
        std::string value = http_header_value(headerBlock, "Connection");
        for (char& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return value == "keep-alive";
    }();
    if (clientWantsKeepAlive) {
        std::lock_guard<std::mutex> lock(connectionsMutex_);
        if (activeConnections_ >= kKeepAliveHighWater) {
            clientWantsKeepAlive = false;  // near the cap: this socket is not parked
        }
    }
    std::string body = requestData.substr(headerEnd + 4);

    const std::size_t requestLineEnd = headerBlock.find("\r\n");
    const std::string requestLine = headerBlock.substr(0, requestLineEnd);

    std::istringstream requestLineStream(requestLine);
    std::string method;
    std::string fullPath;
    requestLineStream >> method >> fullPath;

    const std::string contentLengthText = http_header_value(headerBlock, "Content-Length");
    if (!contentLengthText.empty()) {
        // D1: parse failure or an oversized declared length is a hard reject —
        // the old code ignored the from_chars result and read with no cap,
        // letting any pre-auth peer OOM the launcher.
        constexpr std::size_t kMaxBodyBytes = kMaxRequestBodyBytes;
        std::size_t contentLength = 0;
        const std::from_chars_result lengthParse = std::from_chars(
            contentLengthText.data(), contentLengthText.data() + contentLengthText.size(), contentLength);
        if (lengthParse.ec != std::errc{}) {
            return ConnectionOutcome::Close;
        }
        if (contentLength > kMaxBodyBytes) {
            // M33: say so, then close -- the launcher logs the status and the
            // sentence instead of a reset it cannot explain. The body is not
            // read (it would be the OOM the cap exists to prevent).
            const std::string responseBody =
                "ok=0\nerror=request body of " + std::to_string(contentLength) + " bytes exceeds this host's limit of " +
                std::to_string(kMaxBodyBytes) + " bytes (about " + std::to_string(kMaxBodyBytes / 300) +
                " items with stickers); the inventory is too large to save\n";
            std::ostringstream response;
            response << "HTTP/1.1 413 Payload Too Large\r\n"
                     << "Content-Type: text/plain\r\n"
                     << "Content-Length: " << responseBody.size() << "\r\n"
                     << "Connection: close\r\n\r\n"
                     << responseBody;
            const std::string responseText = response.str();
            send_all(clientSocket, responseText.data(), responseText.size());
            return ConnectionOutcome::Close;
        }
        body.reserve(contentLength);  // one allocation for a large save, not a dozen
        while (body.size() < contentLength) {
            if (pastDeadline()) {
                requestsTimedOut_.fetch_add(1);
                return ConnectionOutcome::Close;
            }
            const int received = receive(clientSocketHandle, buffer, static_cast<int>(sizeof(buffer)), recvTimeoutMs);
            if (received <= 0) {
                // The peer went away (or timed out) part-way through the
                // body. Serving what arrived would hand a handler a CUT-OFF
                // request -- an inventory save missing its last items reads
                // exactly like one where they were deleted -- so nothing is
                // served and the client's retry sends it whole.
                return ConnectionOutcome::Close;
            }
            body.append(buffer, static_cast<std::size_t>(received));
            if (body.size() > kMaxBodyBytes) {
                return ConnectionOutcome::Close;
            }
        }

        // Anything past Content-Length is the start of a PIPELINED request, and
        // this function does not carry leftovers into the next iteration -- the
        // next one recv()s afresh, so those bytes would simply be lost and the
        // client would wait forever for a response it had already sent the
        // request for. Our launcher never pipelines; a peer that does is served
        // this one response and disconnected, which is correct and is what it
        // would have got before keep-alive existed.
        if (body.size() > contentLength) {
            // Serve THIS request, then close -- returning here would drop a
            // request the client has already sent and is waiting on.
            body.resize(contentLength);
            clientWantsKeepAlive = false;
        }
    }

    const std::string upgradeHeader = http_header_value(headerBlock, "Upgrade");
    std::string lowerUpgrade = upgradeHeader;
    for (char& c : lowerUpgrade) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    const std::size_t queryStart = fullPath.find('?');
    const std::string path = queryStart == std::string::npos ? fullPath : fullPath.substr(0, queryStart);

    // The host's own web pages (signing in through Steam, host_web_service.hpp)
    // and the partner API (partner_service.hpp). The handler decides the status
    // and the redirect; this adds the headers every answer needs.
    const bool partnerRoute = path == "/v1/partner" || path.rfind("/v1/partner/", 0) == 0;
    if (path == "/v1/signin" || path.rfind("/v1/signin/", 0) == 0 || partnerRoute) {
        WebRouteHandler handler;
        {
            std::lock_guard<std::mutex> lock(webMutex_);
            handler = partnerRoute ? partnerHandler_ : webHandler_;
        }
        WebRouteReply answer;
        t_cookie = http_header_value(headerBlock, "Cookie");
        if (handler) {
            answer = handler(method, path, queryStart == std::string::npos ? std::string() : fullPath.substr(queryStart + 1),
                             http_header_value(headerBlock, "Authorization"), body, t_peerAddress);
        } else {
            answer.status = 404;
            answer.body = "{\"ok\":false,\"error\":\"not_found\"}";
        }
        const char* reason = answer.status == 200   ? "OK"
                           : answer.status == 204   ? "No Content"
                           : answer.status == 302   ? "Found"
                           : answer.status == 400   ? "Bad Request"
                           : answer.status == 401   ? "Unauthorized"
                           : answer.status == 403   ? "Forbidden"
                           : answer.status == 409   ? "Conflict"
                           : answer.status == 429   ? "Too Many Requests"
                           : answer.status == 500   ? "Internal Server Error"
                           : answer.status == 503   ? "Service Unavailable"
                                                    : "Not Found";
        const int status = (answer.status == 200 || answer.status == 204 || answer.status == 302 ||
                            answer.status == 400 || answer.status == 401 || answer.status == 403 ||
                            answer.status == 409 || answer.status == 429 || answer.status == 500 ||
                            answer.status == 503)
                               ? answer.status
                               : 404;
        // A header value never carries a line break: the address is built
        // by the handler from escaped parts, and this makes sure of it.
        std::string location = answer.location;
        location.erase(std::remove_if(location.begin(), location.end(), [](char c) { return c == '\r' || c == '\n'; }),
                       location.end());
        const std::string& responseBody = status == 204 ? std::string() : answer.body;
        std::ostringstream response;
        response << "HTTP/1.1 " << status << " " << reason << "\r\n"
                 << "Content-Type: " << (answer.contentType.empty() ? std::string("application/json") : answer.contentType)
                 << "\r\n"
                 << "Content-Length: " << responseBody.size() << "\r\n"
                 << "Cache-Control: " << (answer.cacheControl.empty() ? std::string("no-store") : answer.cacheControl)
                 << "\r\n"
                 << "X-Content-Type-Options: nosniff\r\n"
                 << "Referrer-Policy: no-referrer\r\n"
                 << "Access-Control-Allow-Origin: *\r\n"
                 << "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
                 << "Access-Control-Allow-Headers: Authorization, Content-Type\r\n"
                 << "Access-Control-Max-Age: 600\r\n";
        if (!location.empty() && status == 302) {
            response << "Location: " << location << "\r\n";
        }
        if (!answer.headers.empty()) {
            std::string exposed;
            for (const auto& header : answer.headers) {
                std::string name = header.first;
                std::string value = header.second;
                name.erase(std::remove_if(name.begin(), name.end(),
                                          [](char c) { return c == '\r' || c == '\n' || c == ':' || c == ' '; }),
                           name.end());
                value.erase(std::remove_if(value.begin(), value.end(), [](char c) { return c == '\r' || c == '\n'; }),
                            value.end());
                if (name.empty()) {
                    continue;
                }
                response << name << ": " << value << "\r\n";
                exposed += (exposed.empty() ? "" : ", ") + name;
            }
            if (!exposed.empty()) {
                response << "Access-Control-Expose-Headers: " << exposed << "\r\n";
            }
        }
        response << keep_alive_header(clientWantsKeepAlive) << "\r\n";
        const std::string responseText = join_response(response, responseBody);
        send_all(clientSocket, responseText.data(), responseText.size());
        return clientWantsKeepAlive ? ConnectionOutcome::KeepAlive
                                   : ConnectionOutcome::Close;
    }

    if (method == "GET" && path == "/events" && lowerUpgrade == "websocket") {
        // 7 Oct 2026: one address may hold only so many push feeds at once
        // (see kMaxSubscribersPerAddress). Our launcher keeps one.
        if (!t_peerAddress.empty() && !is_loopback(t_peerAddress)) {
            std::size_t held = 0;
            {
                std::lock_guard<std::mutex> lock(subscribersMutex_);
                for (const std::shared_ptr<Subscriber>& subscriber : eventSubscribers_) {
                    if (subscriber->peer == t_peerAddress && !subscriber->dead.load()) {
                        ++held;
                    }
                }
            }
            if (held >= kMaxSubscribersPerAddress) {
                connectionsRejected_.fetch_add(1);
                static const std::string refusal =
                    "HTTP/1.1 429 Too Many Requests\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                send_all(clientSocket, refusal.data(), refusal.size());
                return ConnectionOutcome::Close;
            }
        }
        const std::string clientKey = http_header_value(headerBlock, "Sec-WebSocket-Key");
        const std::string acceptKey = compute_websocket_accept(clientKey);

        std::ostringstream response;
        response << "HTTP/1.1 101 Switching Protocols\r\n"
                 << "Upgrade: websocket\r\n"
                 << "Connection: Upgrade\r\n"
                 << "Sec-WebSocket-Accept: " << acceptKey << "\r\n\r\n";
        const std::string responseText = response.str();
        if (!send_all(clientSocket, responseText.data(), responseText.size())) {
            return ConnectionOutcome::Close;
        }

        // long-lived push feed: the pre-auth recv deadline no longer applies
        DWORD noTimeout = 0;
        setsockopt(clientSocket, SOL_SOCKET, SO_RCVTIMEO,
                   reinterpret_cast<const char*>(&noTimeout), sizeof(noTimeout));

        // H3(1): the SEND side gets a timeout instead. A subscriber whose TCP
        // window has been full for five seconds is not reading, and without
        // this every broadcast blocks on it indefinitely -- which, while
        // subscribersMutex_ was held across the sends, stalled the entire
        // host: no events for anyone, and no new /events connections either.
        DWORD sendTimeoutMs = kSubscriberSendTimeoutMs;
        setsockopt(clientSocket, SOL_SOCKET, SO_SNDTIMEO,
                   reinterpret_cast<const char*>(&sendTimeoutMs), sizeof(sendTimeoutMs));

        handle_events_subscriber(clientSocketHandle);
        return ConnectionOutcome::Adopted;
    }

    // Match config for the game server's CS:GO Project SourceMod plugin:
    // a plain-text Valve KeyValues document generated live by the matchmaking
    // service. Served here rather than in route_request because it needs the
    // query string, a text/plain content type and a real 404 once the lobby
    // has been garbage-collected.
    if (method == "GET" && path == "/v1/mm/match_config") {
        std::string queryBody = queryStart == std::string::npos ? std::string() : fullPath.substr(queryStart + 1);
        for (char& c : queryBody) {
            if (c == '&') {
                c = '\n';
            }
        }
        std::function<std::string(const std::string&, const std::string&)> handler;
        {
            std::lock_guard<std::mutex> lock(matchmakingMutex_);
            handler = matchmakingHandler_;
        }
        std::string responseBody = handler ? handler("match_config", queryBody) : std::string();
        const bool notFound = responseBody.empty() || responseBody.rfind("ok=0", 0) == 0;
        if (notFound) {
            std::string errorText = "Match config not available.";
            if (const std::size_t errorPos = responseBody.find("error="); errorPos != std::string::npos) {
                const std::size_t lineEnd = responseBody.find('\n', errorPos);
                errorText = responseBody.substr(errorPos + 6,
                                                lineEnd == std::string::npos ? std::string::npos : lineEnd - errorPos - 6);
            }
            responseBody = errorText + "\n";
        }
        std::ostringstream response;
        response << "HTTP/1.1 " << (notFound ? "404 Not Found" : "200 OK") << "\r\n"
                 << "Content-Type: text/plain\r\n"
                 << "Content-Length: " << responseBody.size() << "\r\n"
                 << keep_alive_header(clientWantsKeepAlive) << "\r\n"
                 << responseBody;
        const std::string responseText = response.str();
        send_all(clientSocket, responseText.data(), responseText.size());
        return clientWantsKeepAlive ? ConnectionOutcome::KeepAlive
                                   : ConnectionOutcome::Close;
    }

    // The game server's three pushes, all GET with the details in the query
    // string, all answered 200 or 409 the same way:
    //
    // server_ready: the plugin GETs this the moment it is set up on the
    // decider map so the lobby completes without waiting for the RCON poll.
    //
    // match_start_failed: its 5-minute connect countdown expired without
    // everyone connecting; cancels the lobby so the kicked players are
    // returned to idle in the launcher too.
    //
    // match_ended: the map ended -- played out or surrendered. Releasing the
    // lobby is what takes every player's launcher off the veto page; without
    // it the record survives its own match by fifteen minutes at the very
    // least, because the retention rules are written for "the match might
    // still be running" and nothing was telling them otherwise.
    if (method == "GET" && (path == "/v1/mm/server_ready" || path == "/v1/mm/match_start_failed" ||
                            path == "/v1/mm/match_ended")) {
        const std::string pushAction = path.substr(7);  // after "/v1/mm/"
        std::string queryBody = queryStart == std::string::npos ? std::string() : fullPath.substr(queryStart + 1);
        for (char& c : queryBody) {
            if (c == '&') {
                c = '\n';
            }
        }
        std::function<std::string(const std::string&, const std::string&)> handler;
        {
            std::lock_guard<std::mutex> lock(matchmakingMutex_);
            handler = matchmakingHandler_;
        }
        const std::string responseBody = handler ? handler(pushAction, queryBody) : std::string("ok=0\nerror=Matchmaking is not running.\n");
        const bool rejected = responseBody.empty() || responseBody.rfind("ok=0", 0) == 0;
        std::ostringstream response;
        response << "HTTP/1.1 " << (rejected ? "409 Conflict" : "200 OK") << "\r\n"
                 << "Content-Type: text/plain\r\n"
                 << "Content-Length: " << responseBody.size() << "\r\n"
                 << keep_alive_header(clientWantsKeepAlive) << "\r\n"
                 << responseBody;
        const std::string responseText = response.str();
        send_all(clientSocket, responseText.data(), responseText.size());
        return clientWantsKeepAlive ? ConnectionOutcome::KeepAlive
                                   : ConnectionOutcome::Close;
    }

    // The public page for one played map (the launcher's Share button). The
    // data is the Elo service's own "match" answer, asked WITHOUT a viewer so
    // nobody is marked as "you"; share_page.cpp keeps names and the
    // scoreboard only.
    if (method == "GET" && path == "/v1/share/match") {
        std::string matchId;
        if (queryStart != std::string::npos) {
            const std::string query = fullPath.substr(queryStart + 1);
            std::size_t cursor = 0;
            while (cursor <= query.size()) {
                const std::size_t amp = query.find('&', cursor);
                const std::string pair = query.substr(cursor, amp == std::string::npos ? std::string::npos : amp - cursor);
                if (pair.rfind("matchId=", 0) == 0) {
                    matchId = pair.substr(8);
                }
                if (amp == std::string::npos) {
                    break;
                }
                cursor = amp + 1;
            }
        }
        std::function<std::string(const std::string&, const std::string&)> handler;
        {
            std::lock_guard<std::mutex> lock(eloMutex_);
            handler = eloHandler_;
        }
        const std::string matchJson = handler && !matchId.empty() ? handler("match", "matchId=" + matchId) : std::string();
        const std::string page = build_match_share_page(matchJson);
        std::ostringstream response;
        response << "HTTP/1.1 200 OK\r\n"
                 << "Content-Type: text/html; charset=utf-8\r\n"
                 << "Content-Length: " << page.size() << "\r\n"
                 << "Cache-Control: public, max-age=300\r\n"
                 << keep_alive_header(clientWantsKeepAlive) << "\r\n"
                 << page;
        const std::string responseText = response.str();
        send_all(clientSocket, responseText.data(), responseText.size());
        return clientWantsKeepAlive ? ConnectionOutcome::KeepAlive
                                   : ConnectionOutcome::Close;
    }

    // The launcher's news panel. Public and read-only: a file the host
    // operator writes (see news_json above).
    // 7 Oct 2026: the Discord bot asks whose ticket this is before it links
    // or unlinks anybody (discord_link_tickets.hpp). A ticket works once, so
    // asking about it uses it up. An unknown, used or old ticket answers
    // steamId "0". Nothing here needs a sign-in: the ticket is the proof, and
    // it is 32 random characters that only the right launcher was given.
    if (method == "GET" && path == "/v1/discord/ticket-check") {
        std::string ticket;
        if (queryStart != std::string::npos) {
            const std::string query = fullPath.substr(queryStart + 1);
            std::size_t begin = 0;
            while (begin <= query.size()) {
                const std::size_t amp = query.find('&', begin);
                const std::string pair = query.substr(begin, amp == std::string::npos ? std::string::npos : amp - begin);
                if (pair.rfind("ticket=", 0) == 0) {
                    ticket = pair.substr(7);
                }
                if (amp == std::string::npos) {
                    break;
                }
                begin = amp + 1;
            }
        }
        const unsigned long long owner = discord_link::redeem_ticket(ticket);
        const std::string body = "{\"ok\":true,\"steamId\":\"" + std::to_string(owner) + "\"}";
        std::ostringstream response;
        response << "HTTP/1.1 200 OK\r\n"
                 << "Content-Type: application/json\r\n"
                 << "Cache-Control: no-store\r\n"
                 << "Content-Length: " << body.size() << "\r\n"
                 << keep_alive_header(clientWantsKeepAlive) << "\r\n"
                 << body;
        const std::string responseText = response.str();
        send_all(clientSocket, responseText.data(), responseText.size());
        return clientWantsKeepAlive ? ConnectionOutcome::KeepAlive
                                   : ConnectionOutcome::Close;
    }

    if (method == "GET" && path == "/v1/news") {
        const std::string body = news_json(queryStart == std::string::npos ? std::string() : fullPath.substr(queryStart + 1));
        std::ostringstream response;
        response << "HTTP/1.1 200 OK\r\n"
                 << "Content-Type: application/json\r\n"
                 << "Content-Length: " << body.size() << "\r\n"
                 << keep_alive_header(clientWantsKeepAlive) << "\r\n"
                 << body;
        const std::string responseText = response.str();
        send_all(clientSocket, responseText.data(), responseText.size());
        return clientWantsKeepAlive ? ConnectionOutcome::KeepAlive
                                   : ConnectionOutcome::Close;
    }

    // Skill-rating reads for UIs: served here because they need the query
    // string / a GET verb. Placement-hiding is enforced by the Elo service.
    if (method == "GET" && (path == "/v1/elo/profile" || path == "/v1/elo/leaderboard" ||
                            path == "/v1/elo/matches" || path == "/v1/elo/match" ||
                            path == "/v1/elo/rating_notices")) {
        std::string queryBody = queryStart == std::string::npos ? std::string() : fullPath.substr(queryStart + 1);
        for (char& c : queryBody) {
            if (c == '&') {
                c = '\n';
            }
        }
        std::function<std::string(const std::string&, const std::string&)> handler;
        {
            std::lock_guard<std::mutex> lock(eloMutex_);
            handler = eloHandler_;
        }
        const std::string action = path == "/v1/elo/profile"   ? "profile"
                                 : path == "/v1/elo/matches"   ? "matches"
                                 : path == "/v1/elo/match"     ? "match"
                                 : path == "/v1/elo/rating_notices" ? "rating_notices"
                                                               : "leaderboard";
        std::string responseBody = handler ? handler(action, queryBody) : std::string();
        // 404 means "no such route", and NOTHING else.
        //
        // This used to collapse both failures into 404: no handler, and a
        // handler that answered {"ok":false}. That made a SQL error on the
        // host indistinguishable from an old build with no Elo service, so a
        // launcher looking at a database missing one elo_history column was
        // told "this community host does not serve match history yet" -- a
        // confident, wrong diagnosis that hid the real error, which the host
        // had already written into the body and which was then thrown away.
        //
        // A handler that ran and refused is a 503: the route exists, the
        // service is there, and it could not answer. The body keeps the
        // database's own words either way.
        const bool noService = responseBody.empty();
        const bool serviceError = !noService && responseBody.rfind("{\"ok\":false", 0) == 0;
        if (noService) {
            responseBody = "{\"ok\":false,\"error\":\"This coordinator does not host the Elo service.\"}";
        }
        const char* status = noService      ? "404 Not Found"
                           : serviceError   ? "503 Service Unavailable"
                                            : "200 OK";
        std::ostringstream response;
        response << "HTTP/1.1 " << status << "\r\n"
                 << "Content-Type: application/json\r\n"
                 << "Content-Length: " << responseBody.size() << "\r\n"
                 << keep_alive_header(clientWantsKeepAlive)
                 << "Access-Control-Allow-Origin: *\r\n\r\n";
        const std::string responseText = join_response(response, responseBody);
        send_all(clientSocket, responseText.data(), responseText.size());
        return clientWantsKeepAlive ? ConnectionOutcome::KeepAlive
                                   : ConnectionOutcome::Close;
    }

    // The Discord bot asking for an invite code for a player it has just
    // approved (28 Sep 2026). The password check and the work are both in the
    // handler (host_runtime.cpp); this only carries the Authorization header
    // across and turns its status number into a status line.
    if (path == "/v1/invites/for-player") {
        BotInviteHandler handler;
        {
            std::lock_guard<std::mutex> lock(botInviteMutex_);
            handler = botInviteHandler_;
        }
        std::pair<int, std::string> answer{404, "{\"ok\":false,\"error\":\"not_found\"}"};
        if (handler && method == "POST") {
            answer = handler(http_header_value(headerBlock, "Authorization"), body);
        } else if (handler) {
            answer = {405, "{\"ok\":false,\"error\":\"POST only\"}"};
        }
        const char* status = answer.first == 200   ? "200 OK"
                           : answer.first == 400   ? "400 Bad Request"
                           : answer.first == 401   ? "401 Unauthorized"
                           : answer.first == 405   ? "405 Method Not Allowed"
                           : answer.first == 503   ? "503 Service Unavailable"
                                                   : "404 Not Found";
        std::ostringstream response;
        response << "HTTP/1.1 " << status << "\r\n"
                 << "Content-Type: application/json\r\n"
                 << "Content-Length: " << answer.second.size() << "\r\n"
                 << "Cache-Control: no-store\r\n"
                 << keep_alive_header(clientWantsKeepAlive) << "\r\n"
                 << answer.second;
        const std::string responseText = response.str();
        send_all(clientSocket, responseText.data(), responseText.size());
        return clientWantsKeepAlive ? ConnectionOutcome::KeepAlive
                                   : ConnectionOutcome::Close;
    }

    // The Discord bot's ban list (10 Nov 2026): every permanent launcher ban,
    // so the bot can ban the same player's Discord account. Like the invite
    // route: the password check and the work are in the handler.
    if (path == "/v1/bot/bans") {
        BotBansHandler handler;
        {
            std::lock_guard<std::mutex> lock(botInviteMutex_);
            handler = botBansHandler_;
        }
        std::pair<int, std::string> answer{404, "{\"ok\":false,\"error\":\"not_found\"}"};
        if (handler && method == "GET") {
            answer = handler(http_header_value(headerBlock, "Authorization"));
        } else if (handler) {
            answer = {405, "{\"ok\":false,\"error\":\"GET only\"}"};
        }
        const char* status = answer.first == 200   ? "200 OK"
                           : answer.first == 401   ? "401 Unauthorized"
                           : answer.first == 405   ? "405 Method Not Allowed"
                           : answer.first == 503   ? "503 Service Unavailable"
                                                   : "404 Not Found";
        std::ostringstream response;
        response << "HTTP/1.1 " << status << "\r\n"
                 << "Content-Type: application/json\r\n"
                 << "Content-Length: " << answer.second.size() << "\r\n"
                 << "Cache-Control: no-store\r\n"
                 << keep_alive_header(clientWantsKeepAlive) << "\r\n"
                 << answer.second;
        const std::string responseText = response.str();
        send_all(clientSocket, responseText.data(), responseText.size());
        return clientWantsKeepAlive ? ConnectionOutcome::KeepAlive
                                   : ConnectionOutcome::Close;
    }

    // The Discord bot's other jobs (14 Nov 2026): identity token resets and
    // giveaway payouts. Like the invite route: the password check and the
    // work are in the handler. /v1/bot/bans is answered above.
    if (path.rfind("/v1/bot/", 0) == 0) {
        BotActionsHandler handler;
        {
            std::lock_guard<std::mutex> lock(botInviteMutex_);
            handler = botActionsHandler_;
        }
        std::pair<int, std::string> answer{404, "{\"ok\":false,\"error\":\"not_found\"}"};
        if (handler) {
            answer = handler(method, path.substr(std::string("/v1/bot/").size()),
                             http_header_value(headerBlock, "Authorization"), body);
        }
        const char* status = answer.first == 200   ? "200 OK"
                           : answer.first == 400   ? "400 Bad Request"
                           : answer.first == 401   ? "401 Unauthorized"
                           : answer.first == 403   ? "403 Forbidden"
                           : answer.first == 405   ? "405 Method Not Allowed"
                           : answer.first == 409   ? "409 Conflict"
                           : answer.first == 429   ? "429 Too Many Requests"
                           : answer.first == 503   ? "503 Service Unavailable"
                                                   : "404 Not Found";
        std::ostringstream response;
        response << "HTTP/1.1 " << status << "\r\n"
                 << "Content-Type: application/json\r\n"
                 << "Content-Length: " << answer.second.size() << "\r\n"
                 << "Cache-Control: no-store\r\n"
                 << keep_alive_header(clientWantsKeepAlive) << "\r\n"
                 << answer.second;
        const std::string responseText = response.str();
        send_all(clientSocket, responseText.data(), responseText.size());
        return clientWantsKeepAlive ? ConnectionOutcome::KeepAlive
                                   : ConnectionOutcome::Close;
    }

    // StatsService's routes: the installer's and the launcher's reports, and the
    // bot's feed. Served here because some answers are not JSON.
    if (path.rfind("/v1/stats/", 0) == 0) {
        const std::string statsAction = path.substr(10);
        bool cleanAction = !statsAction.empty();
        for (char c : statsAction) {
            if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_')) {
                cleanAction = false;
            }
        }
        StatsRouteHandler handler;
        {
            std::lock_guard<std::mutex> lock(statsMutex_);
            handler = statsHandler_;
        }
        std::pair<std::string, std::string> answer{"application/json", std::string()};
        if (handler && cleanAction) {
            const std::string query = queryStart == std::string::npos ? std::string() : fullPath.substr(queryStart + 1);
            answer = handler(method, statsAction, query, body, t_peerAddress);
        }
        const bool notFound = answer.second.empty();
        // Moved, not copied: an analysis or a replay can be a few megabytes.
        const std::string responseBody =
            notFound ? std::string("{\"ok\":false,\"error\":\"not_found\"}") : std::move(answer.second);
        std::ostringstream response;
        response << "HTTP/1.1 " << (notFound ? "404 Not Found" : "200 OK")
                 << "\r\n"
                 << "Content-Type: " << (notFound ? std::string("application/json") : answer.first) << "\r\n"
                 << "Content-Length: " << responseBody.size() << "\r\n"
                 << "Cache-Control: no-store\r\n"
                 << keep_alive_header(clientWantsKeepAlive) << "\r\n";
        const std::string responseText = join_response(response, responseBody);
        send_all(clientSocket, responseText.data(), responseText.size());
        return clientWantsKeepAlive ? ConnectionOutcome::KeepAlive
                                   : ConnectionOutcome::Close;
    }

    // The 5v5 team mode: POST /v1/team/{action} with a JSON body, and
    // GET /v1/features?token=&steamId=&ptoken= (the same `features` action,
    // for a curl from the VPS; the launcher POSTs it like everything else).
    // Served here because the handler decides the status: a 404 from it is
    // the release gate and must look exactly like an unknown route.
    {
        std::string teamAction;
        std::string teamBody;
        bool auctionRoute = false;
        bool cupRoute = false;
        bool duelRoute = false;
        if (method == "POST" && path.rfind("/v1/team/", 0) == 0 && path.size() > 9) {
            teamAction = path.substr(9);
            teamBody = body;
        } else if (method == "POST" && path.rfind("/v1/auction/", 0) == 0 && path.size() > 12) {
            // The auction house (10 Oct 2026): same envelope, same 404 rule,
            // its own handler.
            teamAction = path.substr(12);
            teamBody = body;
            auctionRoute = true;
        } else if (method == "POST" && path.rfind("/v1/cup/", 0) == 0 && path.size() > 8) {
            // The Weekly Cup (25 Oct 2026): same envelope, same 404 rule.
            teamAction = path.substr(8);
            teamBody = body;
            cupRoute = true;
        } else if (method == "POST" && path.rfind("/v1/cup2/", 0) == 0 && path.size() > 9) {
            // The Wednesday 2v2 cup (24 Dec 2026): the same handler, its
            // actions marked "two_" so the host hands them to the 2v2 cup
            // (/v1/cup/two_x reaches it too: the same sign-in check applies).
            teamAction = "two_" + path.substr(9);
            teamBody = body;
            cupRoute = true;
        } else if (method == "POST" && path.rfind("/v1/duel/", 0) == 0 && path.size() > 9) {
            // Honour duels (2 Nov 2026): same envelope, same 404 rule.
            teamAction = path.substr(9);
            teamBody = body;
            duelRoute = true;
        } else if (method == "GET" && path == "/v1/features") {
            teamAction = "features";
            // Query string -> the JSON the POST would have carried.
            std::string token;
            std::string steamId;
            std::string ptoken;
            std::string query = queryStart == std::string::npos ? std::string() : fullPath.substr(queryStart + 1);
            std::size_t cursor = 0;
            while (cursor <= query.size()) {
                const std::size_t amp = query.find('&', cursor);
                const std::string pair = query.substr(cursor, amp == std::string::npos ? std::string::npos : amp - cursor);
                const std::size_t eq = pair.find('=');
                const std::string key = eq == std::string::npos ? pair : pair.substr(0, eq);
                const std::string value = eq == std::string::npos ? std::string() : pair.substr(eq + 1);
                if (key == "token") token = value;
                else if (key == "steamId" || key == "steam") steamId = value;
                else if (key == "ptoken") ptoken = value;
                if (amp == std::string::npos) break;
                cursor = amp + 1;
            }
            teamBody = "{\"token\":\"" + json_escape(token) + "\",\"steam\":\"" + json_escape(steamId) +
                       "\",\"ptoken\":\"" + json_escape(ptoken) + "\",\"p\":{}}";
        }
        if (!teamAction.empty()) {
            // The action is a path segment: letters, digits and underscores
            // only, so a handler never sees "../" or a query in its name.
            bool cleanAction = !teamAction.empty();
            for (char c : teamAction) {
                if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_')) {
                    cleanAction = false;
                }
            }
            TeamRouteHandler handler;
            {
                std::lock_guard<std::mutex> lock(teamMutex_);
                handler = duelRoute ? duelHandler_ : cupRoute ? cupHandler_ : auctionRoute ? auctionHandler_ : teamHandler_;
            }
            std::pair<int, std::string> answer{404, std::string()};
            if (handler && cleanAction) {
                answer = handler(teamAction, teamBody);
            }
            const bool notFound = answer.first == 404 || !handler;
            const std::string responseBody = notFound ? std::string("{\"ok\":false,\"error\":\"not_found\"}")
                                                      : std::move(answer.second);
            std::ostringstream response;
            response << "HTTP/1.1 " << (notFound ? "404 Not Found" : "200 OK") << "\r\n"
                     << "Content-Type: application/json\r\n"
                     << "Content-Length: " << responseBody.size() << "\r\n"
                     << keep_alive_header(clientWantsKeepAlive)
                     << "Access-Control-Allow-Origin: *\r\n\r\n";
            const std::string responseText = join_response(response, responseBody);
            send_all(clientSocket, responseText.data(), responseText.size());
            return clientWantsKeepAlive ? ConnectionOutcome::KeepAlive
                                       : ConnectionOutcome::Close;
        }
    }

    bool isWebsocketUpgrade = false;
    std::string unusedKey;
    const std::string responseBody = route_request(method, path, body, isWebsocketUpgrade, unusedKey);

    const bool notFound = responseBody.empty();
    const bool notPlanned = path.find("/v1/matchmaking/") != std::string::npos;
    // 26 Oct 2026: an answer that says "try again" (the Elo ingest when the
    // database had a problem) goes out as 503, the one status the game server
    // plugin sends a result again for. Everything else is as before.
    const bool tryAgain = !notFound && responseBody.rfind("{\"ok\":false,\"retry\":true", 0) == 0;
    // And a match drop sent with a token that is not the right one, as 403: it
    // is kept by the game server, but not sent again.
    const bool refused = !notFound && responseBody.rfind("{\"ok\":false,\"refused\":true", 0) == 0;
    const int statusCode = notFound ? 404 : (notPlanned ? 501 : (tryAgain ? 503 : (refused ? 403 : 200)));
    const char* reason = notFound ? "Not Found" : (notPlanned ? "Not Implemented"
                                                   : (tryAgain ? "Service Unavailable" : (refused ? "Forbidden" : "OK")));
    // A reference: the body can be a whole inventory, and it is not copied here.
    static const std::string notFoundBody = "{\"ok\":false,\"error\":\"not_found\"}";
    const std::string& finalBody = notFound ? notFoundBody : responseBody;

    std::ostringstream response;
    response << "HTTP/1.1 " << statusCode << " " << reason << "\r\n"
             << "Content-Type: application/json\r\n"
             << "Content-Length: " << finalBody.size() << "\r\n"
             << keep_alive_header(clientWantsKeepAlive)
             << "Access-Control-Allow-Origin: *\r\n\r\n";
    const std::string responseText = join_response(response, finalBody);
    send_all(clientSocket, responseText.data(), responseText.size());
    return clientWantsKeepAlive ? ConnectionOutcome::KeepAlive
                               : ConnectionOutcome::Close;
}

// Keeps a live connection open for news to a launcher.
void LocalCoordinator::handle_events_subscriber(std::uintptr_t clientSocketHandle)
{
    const SOCKET clientSocket = static_cast<SOCKET>(clientSocketHandle);

    auto subscriber = std::make_shared<Subscriber>();
    subscriber->socket = clientSocketHandle;
    subscriber->peer = t_peerAddress;

    {
        std::lock_guard<std::mutex> lock(subscribersMutex_);
        eventSubscribers_.push_back(subscriber);
    }
    t_socketAdopted = true;  // the cleanup below closes it, whatever happens

    try {
    std::ostringstream hello;
    hello << "{\"event\":\"coordinator.hello\",\"payload\":{\"service\":\"csgo-project-game-coordinator\",\"build\":" << build_info_json() << "},\"timestamp\":" << current_epoch_millis() << "}";
    send_to_subscriber(subscriber, encode_ws_text_frame(hello.str()));

    while (running_.load() && !subscriber->dead.load()) {
        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(clientSocket, &readSet);
        timeval timeout{};
        timeout.tv_sec = 0;
        timeout.tv_usec = 250000;

        const int ready = select(0, &readSet, nullptr, nullptr, &timeout);
        if (ready == SOCKET_ERROR) {
            break;
        }
        if (ready > 0) {
            char discard[512];
            const int received = recv(clientSocket, discard, sizeof(discard), 0);
            if (received <= 0) {
                break;
            }
        }
    }
    } catch (...) {
        // Fall through to the cleanup: a subscriber left in the list with its
        // handle closed elsewhere is the handle-reuse hazard H3(2) removed.
    }

    // Order matters, and this is the whole of H3(2): OUT of the list first,
    // so no broadcast can pick this subscriber up again, and only then close
    // -- under sendMutex, so a broadcast that is mid-send finishes first. The
    // handle value can be reused by Winsock the instant closesocket returns,
    // and `closed` is what stops a late sender from writing to whatever
    // inherits it.
    {
        std::lock_guard<std::mutex> lock(subscribersMutex_);
        eventSubscribers_.erase(
            std::remove(eventSubscribers_.begin(), eventSubscribers_.end(), subscriber),
            eventSubscribers_.end());
    }
    {
        std::lock_guard<std::mutex> sendLock(subscriber->sendMutex);
        subscriber->closed = true;
        close_client(clientSocketHandle);
    }
}

// Sends one already-framed WebSocket payload to one subscriber, taking its
// sendMutex. Returns false (and marks it dead) when the send fails.
bool LocalCoordinator::send_to_subscriber(const std::shared_ptr<Subscriber>& subscriber, const std::string& frame)
{
    std::lock_guard<std::mutex> sendLock(subscriber->sendMutex);
    if (subscriber->closed) {
        return false;
    }
    if (send_all(static_cast<SOCKET>(subscriber->socket), frame.data(), frame.size())) {
        return true;
    }
    // Mark, do not close: the owning connection thread closes. shutdown()
    // is what wakes it out of select() so it does that promptly.
    subscriber->dead.store(true);
    shutdown(static_cast<SOCKET>(subscriber->socket), SD_BOTH);
    return false;
}

void LocalCoordinator::drop_dead_subscribers()
{
    std::lock_guard<std::mutex> lock(subscribersMutex_);
    eventSubscribers_.erase(
        std::remove_if(eventSubscribers_.begin(), eventSubscribers_.end(),
                       [](const std::shared_ptr<Subscriber>& subscriber) { return subscriber->dead.load(); }),
        eventSubscribers_.end());
}

// H3(1): sends happen on a SNAPSHOT, outside subscribersMutex_.
//
// The old version held that mutex across a blocking send to every subscriber.
// One peer that stopped reading (a firewalled client, a suspended laptop --
// no RST, so the socket looks alive) blocked the send, which held the mutex,
// which blocked every other broadcast AND every /events connect and
// disconnect, because those take the same mutex. One dead subscriber stalled
// the whole community's push feed. Now it costs exactly itself: the send
// times out (SO_SNDTIMEO, set at upgrade), it is marked dead and shut down,
// and everyone else already got their frame.
void LocalCoordinator::broadcast_event(const std::string& eventName, const std::string& payloadJson)
{
    std::ostringstream message;
    message << "{\"event\":\"" << json_escape(eventName) << "\",\"payload\":" << payloadJson << ",\"timestamp\":" << current_epoch_millis() << "}";
    const std::string frame = encode_ws_text_frame(message.str());

    std::vector<std::shared_ptr<Subscriber>> snapshot;
    {
        std::lock_guard<std::mutex> lock(subscribersMutex_);
        snapshot = eventSubscribers_;
    }

    for (const std::shared_ptr<Subscriber>& subscriber : snapshot) {
        if (!send_to_subscriber(subscriber, frame)) {
            broadcastsDropped_.fetch_add(1);
        }
    }

    drop_dead_subscribers();
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void LocalCoordinator::trigger_gc_reconnect()
{
    if (!running_.load()) return;

    // DEPRECATED (A3) -- nothing calls this any more, and the premise it was
    // written on was false.
    //
    // "csgc.dll's GC websocket" does not exist and never did: the GC has no
    // socket, WebSocket or HTTP-client code of any kind, and picks up
    // inventory.txt through an mtime poll on its own worker. So this only ever
    // dropped REAL subscribers -- this launcher's own event listener and, on a
    // community host, every connected client's -- each of which then
    // reconnected after a 500ms-8s backoff with no event replay. Any
    // inv.update or player.banned broadcast inside that window was lost.
    //
    // Kept, not deleted, because it is the only tool for "make every
    // subscriber re-handshake" and a future deployment may want it
    // deliberately. Do not re-wire it to inventory writes.
    //
    // This previously stopped and restarted the entire coordinator on a detached
    // thread (closing the listen socket, joining the accept thread and calling
    // WSACleanup). That raced with the accept thread, the detached per-connection
    // handler threads and the app's own event-listener thread, corrupting the
    // process heap (ntdll access violation 0xc0000005). Overlapping inventory
    // writes could even spawn several concurrent restarts at once.
    //
    // Using shutdown() only unblocks each subscriber's select()/recv() loop, so
    // the owning handler thread exits, removes itself from eventSubscribers_ and
    // closes its own socket -- no double close, no server teardown, no Winsock
    // churn, and no cross-thread lifecycle race.
    std::lock_guard<std::mutex> lock(subscribersMutex_);
    for (const std::shared_ptr<Subscriber>& subscriber : eventSubscribers_) {
        std::lock_guard<std::mutex> sendLock(subscriber->sendMutex);
        if (!subscriber->closed) {
            shutdown(static_cast<SOCKET>(subscriber->socket), SD_BOTH);
        }
    }
}

void LocalCoordinator::set_inventory_service_handler(std::function<std::string(const std::string&, const std::string&)> handler)
{
    std::lock_guard<std::mutex> lock(inventoryServiceMutex_);
    inventoryServiceHandler_ = std::move(handler);
}

void LocalCoordinator::set_matchmaking_handler(std::function<std::string(const std::string&, const std::string&)> handler)
{
    std::lock_guard<std::mutex> lock(matchmakingMutex_);
    matchmakingHandler_ = std::move(handler);
}


void LocalCoordinator::set_elo_handler(std::function<std::string(const std::string&, const std::string&)> handler)
{
    std::lock_guard<std::mutex> lock(eloMutex_);
    eloHandler_ = std::move(handler);
}

void LocalCoordinator::set_drops_handler(std::function<std::string(const std::string&, const std::string&)> handler)
{
    std::lock_guard<std::mutex> lock(eloMutex_);
    dropsHandler_ = std::move(handler);
}

void LocalCoordinator::set_team_handler(TeamRouteHandler handler)
{
    std::lock_guard<std::mutex> lock(teamMutex_);
    teamHandler_ = std::move(handler);
}

void LocalCoordinator::set_auction_handler(TeamRouteHandler handler)
{
    std::lock_guard<std::mutex> lock(teamMutex_);
    auctionHandler_ = std::move(handler);
}

void LocalCoordinator::set_duel_handler(TeamRouteHandler handler)
{
    std::lock_guard<std::mutex> lock(teamMutex_);
    duelHandler_ = std::move(handler);
}

void LocalCoordinator::set_cup_handler(TeamRouteHandler handler)
{
    std::lock_guard<std::mutex> lock(teamMutex_);
    cupHandler_ = std::move(handler);
}

void LocalCoordinator::set_web_handler(WebRouteHandler handler)
{
    std::lock_guard<std::mutex> lock(webMutex_);
    webHandler_ = std::move(handler);
}

void LocalCoordinator::set_partner_handler(WebRouteHandler handler)
{
    std::lock_guard<std::mutex> lock(webMutex_);
    partnerHandler_ = std::move(handler);
}

void LocalCoordinator::set_stats_handler(StatsRouteHandler handler)
{
    std::lock_guard<std::mutex> lock(statsMutex_);
    statsHandler_ = std::move(handler);
}

void LocalCoordinator::set_bot_invite_handler(BotInviteHandler handler)
{
    std::lock_guard<std::mutex> lock(botInviteMutex_);
    botInviteHandler_ = std::move(handler);
}

void LocalCoordinator::set_bot_bans_handler(BotBansHandler handler)
{
    std::lock_guard<std::mutex> lock(botInviteMutex_);
    botBansHandler_ = std::move(handler);
}


void LocalCoordinator::set_bot_actions_handler(BotActionsHandler handler)
{
    std::lock_guard<std::mutex> lock(botInviteMutex_);
    botActionsHandler_ = std::move(handler);
}

void LocalCoordinator::broadcast(const std::string& eventName, const std::string& payloadJson)
{
    if (!running_.load()) {
        return;
    }
    broadcast_event(eventName, payloadJson);
}

// H3(4)/H3(7): one slow, quiet thread doing the housekeeping a 24/7 host
// needs and a desktop launcher never noticed the lack of.
void LocalCoordinator::maintenance_loop()
{
    long long lastPingAt = current_epoch_seconds();

    while (running_.load()) {
        {
            std::unique_lock<std::mutex> lock(maintenanceMutex_);
            maintenanceWake_.wait_for(lock, std::chrono::seconds(kMaintenanceIntervalSeconds),
                                      [this]() { return !running_.load(); });
        }
        if (!running_.load()) {
            break;
        }

        const long long now = current_epoch_seconds();
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            prune_state_locked(now);
        }

        if (now - lastPingAt >= kSubscriberPingSeconds) {
            lastPingAt = now;
            ping_subscribers();
        }
    }
}

// Caller holds stateMutex_.
void LocalCoordinator::prune_state_locked(long long now)
{
    std::size_t droppedSessions = 0;
    std::size_t droppedLobbies = 0;

    for (auto it = lobbies_.begin(); it != lobbies_.end();) {
        const long long stamp = it->second.lastSeenAt;
        if (stamp != 0 && now - stamp > kLobbyTtlSeconds) {
            it = lobbies_.erase(it);
            ++droppedLobbies;
        } else {
            ++it;
        }
    }

    for (auto it = sessions_.begin(); it != sessions_.end();) {
        const long long stamp = it->second.lastSeenAt;
        if (stamp != 0 && now - stamp > kSessionTtlSeconds) {
            // A session that is still named by a live lobby is kept whatever
            // its age -- the lobby is the proof of use that the stub protocol
            // otherwise gives us no way to observe.
            bool referenced = false;
            for (const auto& lobby : lobbies_) {
                const auto& members = lobby.second.memberSessionIds;
                if (std::find(members.begin(), members.end(), it->first) != members.end()) {
                    referenced = true;
                    break;
                }
            }
            if (!referenced) {
                it = sessions_.erase(it);
                ++droppedSessions;
                continue;
            }
        }
        ++it;
    }

    if (droppedSessions > 0 || droppedLobbies > 0) {
        debug_log("Pruned " + std::to_string(droppedSessions) + " idle session(s) and " +
                  std::to_string(droppedLobbies) + " stale lobby record(s).");
    }
}

// Checks that live connections are still there, and closes those that are not.
void LocalCoordinator::ping_subscribers()
{
    std::vector<std::shared_ptr<Subscriber>> snapshot;
    {
        std::lock_guard<std::mutex> lock(subscribersMutex_);
        snapshot = eventSubscribers_;
    }
    if (snapshot.empty()) {
        return;
    }

    const std::string frame = encode_ws_ping_frame();
    std::size_t reaped = 0;
    for (const std::shared_ptr<Subscriber>& subscriber : snapshot) {
        if (!send_to_subscriber(subscriber, frame)) {
            ++reaped;
        }
    }

    if (reaped > 0) {
        subscribersReaped_.fetch_add(reaped);
        debug_log("Reaped " + std::to_string(reaped) + " silent /events subscriber(s).");
        drop_dead_subscribers();
    }
}

// Numbers about the web door: connections, requests.
LocalCoordinator::Stats LocalCoordinator::stats() const
{
    Stats stats;
    {
        std::lock_guard<std::mutex> lock(subscribersMutex_);
        stats.subscribers = eventSubscribers_.size();
    }
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        stats.sessions = sessions_.size();
        stats.lobbies = lobbies_.size();
    }
    {
        std::lock_guard<std::mutex> lock(connectionsMutex_);
        stats.activeConnections = activeConnections_;
    }
    stats.broadcastsDropped = broadcastsDropped_.load();
    stats.connectionsRejected = connectionsRejected_.load();
    stats.requestsTimedOut = requestsTimedOut_.load();
    stats.subscribersReaped = subscribersReaped_.load();
    return stats;
}

// THE LAUNCHER'S ROUTE CHECK (9 Dec 2026). See network_route.hpp. Many
std::string LocalCoordinator::route_request(const std::string& method, const std::string& path, const std::string& body, bool& isWebsocketUpgrade, std::string& websocketKey)
{
    isWebsocketUpgrade = false;
    websocketKey.clear();

    if (method == "GET" && path == "/health") {
        return health_json();
    }
    if (method == "GET" && path == "/v1/build") {
        return build_info_json();
    }
    if (method == "POST" && path == "/v1/gc/client-hello-template") {
        return client_hello_template_json(body);
    }
    if (method == "GET" && path == "/v1/config") {
        return config_json();
    }
    if (method == "POST" && path == "/v1/session") {
        return create_session_json(body);
    }

    const std::vector<std::string> segments = split_path(path);

    // 7 Oct 2026: the old stub routes POST /v1/lobbies/... (create and join)
    // and GET /v1/inventory/{id} are no longer served. Nothing in the
    // launcher, the game coordinator, the plugin, the bot or the website calls
    // them, they needed no sign-in, and the inventory one read a file beside
    // the host and fell back to "the first player in it". Both now answer
    // 404 like any unknown route. (create_lobby_json, join_lobby_json and
    // inventory_json below are left in place, unused.)
    if (method == "POST" && segments.size() == 4 && segments[0] == "v1" && segments[1] == "matchmaking" &&
        (segments[3] == "queue" || segments[3] == "cancel")) {
        return not_planned_matchmaking_json();
    }

    // Hosted inventory service (database host only): POST /v1/invsvc/{action}.
    if (method == "POST" && segments.size() == 3 && segments[0] == "v1" && segments[1] == "invsvc") {
        std::function<std::string(const std::string&, const std::string&)> handler;
        {
            std::lock_guard<std::mutex> lock(inventoryServiceMutex_);
            handler = inventoryServiceHandler_;
        }
        if (handler) {
            return handler(segments[2], body);
        }
        // 23 Dec 2026: a match drop. The game server keeps it and sends it
        // again, but only for a 503; any 200 made it throw its copy away.
        if (segments[2] == "spawn" && body.find("\nref=") != std::string::npos) {
            return std::string(kNotReadyYet);
        }
        return std::string("ok=0\nerror=This coordinator does not host the inventory service.\n");
    }

    // Hosted matchmaking service: POST /v1/mm/{search|cancel|ban|state}.
    if (method == "POST" && segments.size() == 3 && segments[0] == "v1" && segments[1] == "mm") {
        std::function<std::string(const std::string&, const std::string&)> handler;
        {
            std::lock_guard<std::mutex> lock(matchmakingMutex_);
            handler = matchmakingHandler_;
        }
        if (handler) {
            return handler(segments[2], body);
        }
        return std::string("ok=0\nerror=This coordinator does not host matchmaking.\n");
    }

    // Hosted Elo/skill-rating service (database host only): the game server
    // plugin POSTs its JSON event stream to /v1/elo/event
    // (csgop_remote_log_url points here).
    if (method == "POST" && segments.size() == 3 && segments[0] == "v1" && segments[1] == "elo") {
        std::function<std::string(const std::string&, const std::string&)> handler;
        {
            std::lock_guard<std::mutex> lock(eloMutex_);
            handler = eloHandler_;
        }
        if (handler) {
            return handler(segments[2], body);
        }
        // 23 Dec 2026: the host is starting (the port opens before the database
        // is connected, which can take minutes) or going. This was answered
        // with 200, which the game server reads as "arrived": it threw its copy
        // of the match result away and the result was lost for good.
        return std::string(kNotReadyYet);
    }

    // End of match drops (database host only): the game server says who earned
    // them, the host gives them. Not ready yet: it keeps the report and asks again.
    if (method == "POST" && segments.size() == 3 && segments[0] == "v1" && segments[1] == "drops") {
        std::function<std::string(const std::string&, const std::string&)> handler;
        {
            std::lock_guard<std::mutex> lock(eloMutex_);
            handler = dropsHandler_;
        }
        return handler ? handler(segments[2], body) : std::string(kNotReadyYet);
    }

    return std::string();
}

std::string LocalCoordinator::health_json() const
{
    return "{\"ok\":true,\"service\":\"csgo-project-game-coordinator\",\"steam\":{\"enabled\":false,\"connected\":false,\"lastError\":null}}";
}

// Which version this host is.
std::string LocalCoordinator::build_info_json() const
{
    std::ostringstream out;
    out << "{"
        << "\"appId\":" << settings_.appId << ","
        << "\"depots\":{"
        << "\"client\":" << settings_.depotClient << ","
        << "\"server\":" << settings_.depotServer << ","
        << "\"platformWindows\":" << settings_.depotWindows << ","
        << "\"platformLinux\":" << settings_.depotLinux << ","
        << "\"common\":" << settings_.depotCommon
        << "},"
        << "\"manifests\":{"
        << "\"client\":\"" << settings_.manifestClient << "\","
        << "\"server\":\"" << settings_.manifestServer << "\","
        << "\"platformWindows\":\"" << settings_.manifestWindows << "\","
        << "\"platformLinux\":\"" << settings_.manifestLinux << "\","
        << "\"common\":\"" << settings_.manifestCommon << "\""
        << "},"
        << "\"releaseDate\":\"" << json_escape(settings_.releaseDate) << "\","
        << "\"gcProtocol\":{"
        << "\"requiredAppIdVersion\":" << settings_.requiredAppIdVersion << ","
        << "\"requiredAppIdVersion2\":" << settings_.requiredAppIdVersion2 << ","
        << "\"matchmakingOnlinePlayers\":0,"
        << "\"matchmakingSearchingPlayers\":0,"
        << "\"matchmakingOnlineServers\":0,"
        << "\"matchmakingAvailableServers\":0,"
        << "\"matchmakingOngoingMatches\":0,"
        << "\"matchmakingSearchTimeAvg\":0,"
        << "\"pricesheetVersion\":" << settings_.priceSheetVersion
        << "}"
        << "}";
    return out.str();
}

std::string LocalCoordinator::client_hello_template_json(const std::string& requestBody) const
{
    // 7 Oct 2026: both go into the reply as bare JSON, so only a number and
    // true/false are let through (they used to be copied in as sent).
    std::string accountId = extract_string_field(requestBody, "accountId").value_or("0");
    if (accountId.empty() || accountId.size() > 20 ||
        accountId.find_first_not_of("0123456789") != std::string::npos) {
        accountId = "0";
    }
    const std::string vacBanned =
        extract_string_field(requestBody, "vacBanned").value_or("false") == "true" ? "true" : "false";

    std::ostringstream out;
    out << "{"
        << "\"accountId\":" << accountId << ","
        << "\"globalStats\":{"
        << "\"playersOnline\":0,\"playersSearching\":0,\"serversOnline\":0,\"serversAvailable\":0,"
        << "\"ongoingMatches\":0,\"searchTimeAvg\":0,"
        << "\"requiredAppIdVersion\":" << settings_.requiredAppIdVersion << ","
        << "\"requiredAppIdVersion2\":" << settings_.requiredAppIdVersion2 << ","
        << "\"pricesheetVersion\":" << settings_.priceSheetVersion
        << "},"
        << "\"player\":{"
        << "\"vacBanned\":" << vacBanned << ","
        << "\"commendation\":{\"friendly\":0,\"teaching\":0,\"leader\":0},"
        << "\"level\":0,\"xp\":0"
        << "}"
        << "}";
    return out.str();
}

std::string LocalCoordinator::config_json() const
{
    std::ostringstream out;
    out << "{"
        << "\"coordinator\":{\"host\":\"" << json_escape(bindHost_) << "\",\"port\":" << bindPort_ << "},"
        << "\"steam\":{\"accountName\":\"missing\",\"password\":\"missing\",\"sharedSecret\":\"missing\",\"identitySecret\":\"missing\"}"
        << "}";
    return out.str();
}

std::string LocalCoordinator::create_session_json(const std::string& requestBody)
{
    SessionRecord record;
    record.sessionId = generate_session_id();
    // 7 Oct 2026: both cut to kMaxSessionFieldBytes (see there).
    record.playerName =
        cut_utf8(extract_string_field(requestBody, "playerName").value_or("Player"), kMaxSessionFieldBytes);
    record.steamId =
        cut_utf8(extract_string_field(requestBody, "steamId").value_or("offline-local"), kMaxSessionFieldBytes);
    record.createdAt = current_iso8601_utc();
    record.lastSeenAt = current_epoch_seconds();

    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        // 7 Oct 2026: never more than kMaxSessions; the one unused for the
        // longest makes room.
        if (sessions_.size() >= kMaxSessions) {
            auto oldest = sessions_.begin();
            for (auto it = sessions_.begin(); it != sessions_.end(); ++it) {
                if (it->second.lastSeenAt < oldest->second.lastSeenAt) {
                    oldest = it;
                }
            }
            sessions_.erase(oldest);
        }
        sessions_[record.sessionId] = record;
    }

    std::ostringstream out;
    out << "{"
        << "\"sessionId\":\"" << json_escape(record.sessionId) << "\","
        << "\"createdAt\":\"" << json_escape(record.createdAt) << "\","
        << "\"playerName\":\"" << json_escape(record.playerName) << "\","
        << "\"steamId\":\"" << json_escape(record.steamId) << "\","
        << "\"build\":" << build_info_json() << ","
        << "\"coordinatorVersion\":\"0.0.0\""
        << "}";
    const std::string payload = out.str();
    // 7 Oct 2026: every connected launcher is still told THAT a session was
    // made (the Diagnostics page counts these), but no longer who made it:
    // the player's name and id used to go out to everybody listening.
    broadcast_event("session.created", "{\"sessionId\":\"" + json_escape(record.sessionId) + "\"}");
    return payload;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::string LocalCoordinator::create_lobby_json(const std::string& sessionId, const std::string& requestBody)
{
    std::lock_guard<std::mutex> lock(stateMutex_);
    const auto session = sessions_.find(sessionId);
    if (session == sessions_.end()) {
        return "{\"ok\":false,\"error\":\"Unknown sessionId\"}";
    }
    session->second.lastSeenAt = current_epoch_seconds();

    LobbyRecord lobby;
    lobby.lobbyId = nextLobbyId_++;
    lobby.hostSessionId = sessionId;
    lobby.mode = extract_string_field(requestBody, "mode").value_or("casual");
    lobby.region = extract_string_field(requestBody, "region").value_or("auto");
    lobby.createdAt = current_iso8601_utc();
    lobby.lastSeenAt = current_epoch_seconds();
    lobby.memberSessionIds.push_back(sessionId);
    lobbies_[lobby.lobbyId] = lobby;

    std::ostringstream out;
    out << "{"
        << "\"ok\":true,\"status\":\"lobby_created\","
        << "\"lobbyId\":" << lobby.lobbyId << ","
        << "\"mode\":\"" << json_escape(lobby.mode) << "\","
        << "\"region\":\"" << json_escape(lobby.region) << "\","
        << "\"memberCount\":" << lobby.memberSessionIds.size()
        << "}";
    const std::string payload = out.str();
    broadcast_event("lobby.created", payload);
    return payload;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::string LocalCoordinator::join_lobby_json(const std::string& sessionId, const std::string& lobbyIdText)
{
    int lobbyId = 0;
    const auto parseResult = std::from_chars(lobbyIdText.data(), lobbyIdText.data() + lobbyIdText.size(), lobbyId);
    if (parseResult.ec != std::errc{}) {
        return "{\"ok\":false,\"error\":\"Unknown lobbyId\"}";
    }

    std::lock_guard<std::mutex> lock(stateMutex_);
    const auto session = sessions_.find(sessionId);
    if (session == sessions_.end()) {
        return "{\"ok\":false,\"error\":\"Unknown sessionId\"}";
    }
    session->second.lastSeenAt = current_epoch_seconds();

    const auto lobbySearch = lobbies_.find(lobbyId);
    if (lobbySearch == lobbies_.end()) {
        return "{\"ok\":false,\"error\":\"Unknown lobbyId\"}";
    }

    LobbyRecord& lobby = lobbySearch->second;
    lobby.lastSeenAt = current_epoch_seconds();
    if (std::find(lobby.memberSessionIds.begin(), lobby.memberSessionIds.end(), sessionId) == lobby.memberSessionIds.end()) {
        lobby.memberSessionIds.push_back(sessionId);
    }

    std::ostringstream out;
    out << "{"
        << "\"ok\":true,\"status\":\"joined\","
        << "\"lobbyId\":" << lobby.lobbyId << ","
        << "\"mode\":\"" << json_escape(lobby.mode) << "\","
        << "\"region\":\"" << json_escape(lobby.region) << "\","
        << "\"memberCount\":" << lobby.memberSessionIds.size()
        << "}";
    const std::string payload = out.str();
    broadcast_event("lobby.joined", payload);
    return payload;
}

std::string LocalCoordinator::not_planned_matchmaking_json() const
{
    return "{\"ok\":false,\"status\":\"not_planned\",\"reason\":\"Centralized matchmaking is not planned for local csgo_gc-compatible coordinators. Use lobby flow instead.\"}";
}

std::filesystem::path coordinator_state_path()
{
    wchar_t buffer[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    std::filesystem::path dir = (length > 0)
        ? std::filesystem::path(buffer).parent_path()
        : std::filesystem::current_path();
    return dir / "csgo_project_state.tsv";
}

// Split a tab-delimited line into fields.
static std::vector<std::string> split_tsv(const std::string& line)
{
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t tab = line.find('\t', start);
        if (tab == std::string::npos) {
            parts.push_back(line.substr(start));
            break;
        }
        parts.push_back(line.substr(start, tab - start));
        start = tab + 1;
    }
    return parts;
}

// Decode the storage escaping used in the TSV (<empty> → "").
static std::string decode_tsv_field(const std::string& value)
{
    return (value == "<empty>") ? std::string() : value;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::string LocalCoordinator::inventory_json(const std::string& steamId)
{
    // Resolve the player name for this steamId from our session table.
    std::string playerName;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        for (const auto& kv : sessions_) {
            if (kv.second.steamId == steamId) {
                playerName = kv.second.playerName;
                break;
            }
        }
    }

    // Read the TSV and collect items.
    // PLAYER rows: [0]=PLAYER [1]=id [2]=email [3]=password [4]=username ...
    // ITEM rows:   [0]=ITEM [1]=playerId [2]=itemId [3]=name [4]=acquiredAt
    //              [5]=floatValue [6]=rarity [7]=collectionName
    const std::filesystem::path statePath = coordinator_state_path();
    std::ifstream file(statePath);

    std::ostringstream items;
    bool firstItem = true;

    if (file.is_open()) {
        // First pass: build playerId → username map and find the target id.
        std::unordered_map<int, std::string> usernameById;
        std::vector<std::string> itemLines;
        std::string line;
        while (std::getline(file, line)) {
            if (line.empty()) continue;
            const std::vector<std::string> parts = split_tsv(line);
            if (parts[0] == "PLAYER" && parts.size() >= 5) {
                int id = 0;
                std::from_chars(parts[1].data(), parts[1].data() + parts[1].size(), id);
                usernameById[id] = decode_tsv_field(parts[4]);
            } else if (parts[0] == "ITEM") {
                itemLines.push_back(line);
            }
        }

        // Determine which playerId to serve.
        // If we matched a session playerName use that, otherwise use the first player.
        int targetPlayerId = -1;
        if (!playerName.empty()) {
            for (const auto& kv : usernameById) {
                if (kv.second == playerName) {
                    targetPlayerId = kv.first;
                    break;
                }
            }
        }
        if (targetPlayerId == -1 && !usernameById.empty()) {
            targetPlayerId = usernameById.begin()->first;
        }

        // Second pass: emit items for the target player.
        for (const std::string& itemLine : itemLines) {
            const std::vector<std::string> parts = split_tsv(itemLine);
            if (parts.size() < 8) continue;
            int ownerId = 0;
            std::from_chars(parts[1].data(), parts[1].data() + parts[1].size(), ownerId);
            if (ownerId != targetPlayerId) continue;

            int itemId = 0;
            std::from_chars(parts[2].data(), parts[2].data() + parts[2].size(), itemId);
            const std::string name = decode_tsv_field(parts[3]);
            long long acquiredAt = 0;
            std::from_chars(parts[4].data(), parts[4].data() + parts[4].size(), acquiredAt);
            // floatValue parsed as string for simplicity
            const std::string floatStr = parts[5];
            int rarity = 0;
            std::from_chars(parts[6].data(), parts[6].data() + parts[6].size(), rarity);
            const std::string collection = decode_tsv_field(parts[7]);

            if (!firstItem) items << ',';
            firstItem = false;
            items << '{'
                  << "\"itemId\":" << itemId << ','
                  << "\"name\":\"" << json_escape(name) << "\","
                  << "\"rarity\":" << rarity << ','
                  << "\"collection\":\"" << json_escape(collection) << "\","
                  << "\"floatValue\":" << floatStr << ','
                  << "\"acquiredAt\":" << acquiredAt
                  << '}';
        }
    }

    std::ostringstream out;
    out << "{\"steamId\":\"" << json_escape(steamId) << "\","
        << "\"items\":[" << items.str() << "],"
        << "\"updatedAt\":\"" << json_escape(current_iso8601_utc()) << "\"}";
    return out.str();
}

}  // namespace cs
