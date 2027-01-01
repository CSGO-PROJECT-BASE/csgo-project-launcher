#pragma once

// ---------------------------------------------------------------------------
// Talking to a game server: the console connection (RCON), the server query, and reading what they
// answer (status, players, scoreboard).
//
// Split out of matchmaking_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "matchmaking_service_internal.hpp"

namespace cs {
namespace matchmaking_service_detail {

// Free text that is about to be put inside an RCON command line. The engine's
// console reads `;` as "next command", a quote as the end of the argument and
// `//` as the start of a comment, so a ban reason that contained any of them
// could run a second command on the game server. Those characters, control
// characters and anything else the console treats specially become spaces.
inline std::string rcon_safe_text(const std::string& text, std::size_t maxLength)
{
    std::string out;
    out.reserve(std::min(text.size(), maxLength));
    for (const char raw : text) {
        if (out.size() >= maxLength) {
            // Never half a letter: one that does not fit whole is left out.
            const auto middle = [](char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; };
            if (middle(raw)) {
                while (!out.empty() && middle(out.back())) {
                    out.pop_back();
                }
                if (!out.empty() && (static_cast<unsigned char>(out.back()) & 0x80) != 0) {
                    out.pop_back();
                }
            }
            break;
        }
        const unsigned char c = static_cast<unsigned char>(raw);
        const bool unsafe = c < 0x20 || c == 0x7f || c == '"' || c == ';' || c == '\\' || c == '%' ||
                            (c == '/' && !out.empty() && out.back() == '/');
        if (unsafe) {
            if (!out.empty() && out.back() != ' ') {
                out.push_back(' ');
            }
            continue;
        }
        out.push_back(raw);
    }
    return trim(out);
}

inline bool is_steam64_text(const std::string& text)
{
    return text.size() == 17 &&
           std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; });
}

inline constexpr int kRconAnswerMs = 5000;    // the longest wait for the next part of an answer
inline constexpr int kRconConnectMs = 21000;  // what Windows itself waits for a server that is off

// Set on a background worker's own thread (MatchmakingService::spawn_worker):
// true once the host is closing. Every wait below then ends within a quarter
// of a second, so closing never sits through a silent server's time limits.
// Not set on any other thread, where the waits are as they always were.
inline thread_local const std::atomic<bool>* workerStopping = nullptr;

inline bool worker_is_stopping()
{
    return workerStopping != nullptr && workerStopping->load();
}

inline void pause_unless_stopping(int milliseconds)
{
    for (int left = milliseconds; left > 0 && !worker_is_stopping(); left -= 100) {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::min(left, 100)));
    }
}

// Something to read (or a closed connection) within `limitMs`. False when the
// time ran out or the host is closing.
inline bool answer_within(SOCKET socketHandle, int limitMs)
{
    if (workerStopping == nullptr) {
        return true;  // the socket's own time limit does the waiting
    }
    for (int left = limitMs; left > 0; left -= 200) {
        if (worker_is_stopping()) {
            return false;
        }
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(socketHandle, &readable);
        const int slice = std::min(left, 200);
        timeval limit{};
        limit.tv_usec = slice * 1000;
        const int ready = select(static_cast<int>(socketHandle) + 1, &readable, nullptr, nullptr, &limit);
        if (ready != 0) {
            return ready > 0;
        }
    }
    return false;
}

inline bool send_all_bytes(SOCKET socketHandle, const char* data, std::size_t size)
{
    std::size_t sent = 0;
    while (sent < size) {
        const int result = send(socketHandle, data + sent, static_cast<int>(size - sent), 0);
        if (result <= 0) {
            return false;
        }
        sent += static_cast<std::size_t>(result);
    }
    return true;
}

inline bool recv_all_bytes(SOCKET socketHandle, char* data, std::size_t size)
{
    std::size_t received = 0;
    while (received < size) {
        if (!answer_within(socketHandle, kRconAnswerMs)) {
            return false;
        }
        const int result = recv(socketHandle, data + received, static_cast<int>(size - received), 0);
        if (result <= 0) {
            return false;
        }
        received += static_cast<std::size_t>(result);
    }
    return true;
}

// Minimal Source RCON client (little-endian [size][id][type][body\0]\0).
inline bool send_rcon_packet(SOCKET socketHandle, int id, int type, const std::string& body)
{
    const int size = 4 + 4 + static_cast<int>(body.size()) + 2;
    std::string packet;
    packet.reserve(static_cast<std::size_t>(size) + 4);
    const auto appendInt = [&packet](int value) {
        packet.append(reinterpret_cast<const char*>(&value), 4);
    };
    appendInt(size);
    appendInt(id);
    appendInt(type);
    packet += body;
    packet.push_back('\0');
    packet.push_back('\0');
    return send_all_bytes(socketHandle, packet.data(), packet.size());
}

// Reads one answer of a game server's remote console.
inline bool read_rcon_packet(SOCKET socketHandle, int& idOut, int& typeOut, std::string* bodyOut = nullptr)
{
    char header[4]{};
    if (!recv_all_bytes(socketHandle, header, sizeof(header))) {
        return false;
    }
    int size = 0;
    std::memcpy(&size, header, 4);
    if (size < 10 || size > 8192) {
        return false;
    }
    std::string payload(static_cast<std::size_t>(size), '\0');
    if (!recv_all_bytes(socketHandle, payload.data(), payload.size())) {
        return false;
    }
    std::memcpy(&idOut, payload.data(), 4);
    std::memcpy(&typeOut, payload.data() + 4, 4);
    if (bodyOut != nullptr && size > 10) {
        *bodyOut = payload.substr(8, static_cast<std::size_t>(size) - 10);
    }
    return true;
}

// connect(), given up on after `limitMs`. Windows itself waits about 21 seconds
// for a server that is switched off.
inline bool connect_within(SOCKET socketHandle, const sockaddr* address, int addressLength, int limitMs)
{
    u_long waiting = 1;
    if (ioctlsocket(socketHandle, FIONBIO, &waiting) != 0) {
        return false;
    }
    if (connect(socketHandle, address, addressLength) == SOCKET_ERROR) {
        if (WSAGetLastError() != WSAEWOULDBLOCK) {
            return false;
        }
        fd_set connected;
        fd_set failed;
        int ready = 0;
        for (int left = limitMs; ready == 0 && left > 0 && !worker_is_stopping(); left -= 200) {
            FD_ZERO(&connected);
            FD_ZERO(&failed);
            FD_SET(socketHandle, &connected);
            FD_SET(socketHandle, &failed);
            timeval limit{};
            limit.tv_usec = std::min(left, 200) * 1000;
            ready = select(static_cast<int>(socketHandle) + 1, nullptr, &connected, &failed, &limit);
        }
        if (ready <= 0 || !FD_ISSET(socketHandle, &connected)) {
            return false;
        }
    }
    waiting = 0;
    return ioctlsocket(socketHandle, FIONBIO, &waiting) == 0;
}

// Authenticates and runs one command against a Source RCON endpoint
// ("ip[:port]", default port 27015). Blocking with a 5s receive timeout —
// only ever called from a detached worker thread. When responseOut is given
// the first response packet's body is captured (enough for `status`).
// connectLimitMs is the longest wait to connect, 0 for Windows' own.
inline bool rcon_execute(const std::string& address, const std::string& password,
                  const std::string& command, std::string* responseOut, std::string& errorOut,
                  bool* answeredOut = nullptr, int connectLimitMs = 0)
{
    std::string host = address;
    std::string port = "27015";
    if (const std::size_t colon = address.rfind(':'); colon != std::string::npos) {
        host = address.substr(0, colon);
        port = address.substr(colon + 1);
    }

    WSADATA wsaData{};
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        errorOut = "WSAStartup failed.";
        return false;
    }

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* addressList = nullptr;
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &addressList) != 0 || addressList == nullptr) {
        WSACleanup();
        errorOut = "Could not resolve " + address + ".";
        return false;
    }

    // A worker waits just as long, but in short steps it can stop between.
    if (connectLimitMs == 0 && workerStopping != nullptr) {
        connectLimitMs = kRconConnectMs;
    }
    SOCKET socketHandle = INVALID_SOCKET;
    for (addrinfo* entry = addressList; entry != nullptr; entry = entry->ai_next) {
        socketHandle = socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol);
        if (socketHandle == INVALID_SOCKET) {
            continue;
        }
        const int addressLength = static_cast<int>(entry->ai_addrlen);
        if (connectLimitMs > 0 ? !connect_within(socketHandle, entry->ai_addr, addressLength, connectLimitMs)
                               : connect(socketHandle, entry->ai_addr, addressLength) == SOCKET_ERROR) {
            closesocket(socketHandle);
            socketHandle = INVALID_SOCKET;
            continue;
        }
        break;
    }
    freeaddrinfo(addressList);
    if (socketHandle == INVALID_SOCKET) {
        WSACleanup();
        errorOut = "Could not connect to " + address + ".";
        return false;
    }

    const DWORD receiveTimeoutMs = kRconAnswerMs;
    setsockopt(socketHandle, SOL_SOCKET, SO_RCVTIMEO,
               reinterpret_cast<const char*>(&receiveTimeoutMs), sizeof(receiveTimeoutMs));

    bool ok = false;
    do {
        // SERVERDATA_AUTH = 3; response is SERVERDATA_AUTH_RESPONSE (type 2),
        // possibly preceded by an empty SERVERDATA_RESPONSE_VALUE (type 0).
        if (!send_rcon_packet(socketHandle, 1, 3, password)) {
            errorOut = "RCON auth send failed.";
            break;
        }
        int id = 0;
        int type = -1;
        bool authAnswered = false;
        for (int i = 0; i < 4; ++i) {
            if (!read_rcon_packet(socketHandle, id, type)) {
                break;
            }
            if (type == 2) {
                authAnswered = true;
                break;
            }
        }
        if (!authAnswered) {
            errorOut = "No RCON auth response from " + address + ".";
            break;
        }
        if (id == -1) {
            errorOut = "RCON password rejected by " + address + ".";
            break;
        }
        // SERVERDATA_EXECCOMMAND = 2. Replies (e.g. `status`) may span several
        // packets and can be preceded by empty ones, so chase the command with
        // an empty RESPONSE_VALUE request (id 3): the server answers it strictly
        // after the real response, marking the end of the body.
        if (!send_rcon_packet(socketHandle, 2, 2, command)) {
            errorOut = "RCON command send failed.";
            break;
        }
        send_rcon_packet(socketHandle, 3, 0, std::string());
        std::string response;
        for (int i = 0; i < 32; ++i) {
            std::string body;
            if (!read_rcon_packet(socketHandle, id, type, &body)) {
                break;
            }
            if (id == 3) {
                if (answeredOut != nullptr) {
                    *answeredOut = true;  // the whole answer is here, even an empty one
                }
                break;
            }
            response += body;
        }
        if (responseOut != nullptr) {
            *responseOut = response;
        }
        ok = true;
    } while (false);

    closesocket(socketHandle);
    WSACleanup();
    return ok;
}

inline bool send_rcon_command(const std::string& address, const std::string& password,
                       const std::string& command, std::string& errorOut)
{
    return rcon_execute(address, password, command, nullptr, errorOut);
}

inline bool send_rcon_query(const std::string& address, const std::string& password,
                     const std::string& command, std::string& responseOut, std::string& errorOut)
{
    return rcon_execute(address, password, command, &responseOut, errorOut);
}

// Converts an RCON `status` uniqueid token to steam64 text. Handles both
// "[U:1:Z]" (Steam3) and "STEAM_X:Y:Z" (Steam2); bots ("BOT") yield empty.
inline std::string status_uniqueid_to_steam64(const std::string& token)
{
    constexpr unsigned long long kSteam64Base = 76561197960265728ULL;
    if (token.size() > 6 && token.rfind("[U:1:", 0) == 0 && token.back() == ']') {
        const unsigned long long z =
            std::strtoull(token.substr(5, token.size() - 6).c_str(), nullptr, 10);
        return z != 0 ? std::to_string(kSteam64Base + z) : std::string();
    }
    if (token.rfind("STEAM_", 0) == 0) {
        const std::size_t firstColon = token.find(':', 6);
        const std::size_t secondColon =
            firstColon == std::string::npos ? std::string::npos : token.find(':', firstColon + 1);
        if (secondColon != std::string::npos) {
            const unsigned long long y =
                std::strtoull(token.substr(firstColon + 1, secondColon - firstColon - 1).c_str(), nullptr, 10);
            const unsigned long long z = std::strtoull(token.substr(secondColon + 1).c_str(), nullptr, 10);
            if (y <= 1 && (z != 0 || y != 0)) {
                return std::to_string(kSteam64Base + z * 2 + y);
            }
        }
    }
    return std::string();
}

// Tabs and newlines are the kv wire's own syntax, so a player name that
// contains either would split a row into fields that are not there. Replaced
// rather than stripped: a name is being shown to a person, and losing the gap
// between two words is worse than losing the exact whitespace.
inline std::string one_line(const std::string& text)
{
    std::string result = text;
    for (char& c : result) {
        if (c == '\t' || c == '\n' || c == '\r') {
            c = ' ';
        }
    }
    return result;
}

}  // namespace matchmaking_service_detail
}  // namespace cs
