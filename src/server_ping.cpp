// Measures the connection to our game servers. What other files may use from
// here is listed in server_ping.hpp.

#include "csgo_project/server_ping.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <icmpapi.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace cs {
namespace {

const unsigned char kInfoRequest[] = {0xFF, 0xFF, 0xFF, 0xFF, 'T', 'S', 'o', 'u', 'r', 'c', 'e', ' ', 'E', 'n',
                                      'g', 'i', 'n', 'e', ' ', 'Q', 'u', 'e', 'r', 'y', 0x00};

// One round trip, in milliseconds, or -1. `challenge` carries the 4-byte
// challenge between probes to the same server so later probes need one
// packet, not two.
// Throws away anything already waiting on the socket: a late answer to a
// probe that timed out must not be counted as the answer to the next one.
void drain(SOCKET sock)
{
    for (;;) {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(sock, &readable);
        timeval none{};
        if (select(0, &readable, nullptr, nullptr, &none) <= 0) {
            return;
        }
        char scrap[1400];
        if (recv(sock, scrap, sizeof(scrap), 0) == SOCKET_ERROR) {
            return;
        }
    }
}

// Asks one server once and measures how long the answer takes.
int probe_once(SOCKET sock, const sockaddr_in& target, int timeoutMs, unsigned char (&challenge)[4], bool& haveChallenge)
{
    drain(sock);
    unsigned char request[sizeof(kInfoRequest) + 4];
    std::memcpy(request, kInfoRequest, sizeof(kInfoRequest));
    int requestSize = static_cast<int>(sizeof(kInfoRequest));
    if (haveChallenge) {
        std::memcpy(request + sizeof(kInfoRequest), challenge, 4);
        requestSize += 4;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        const auto started = std::chrono::steady_clock::now();
        if (sendto(sock, reinterpret_cast<const char*>(request), requestSize, 0,
                   reinterpret_cast<const sockaddr*>(&target), sizeof(target)) == SOCKET_ERROR) {
            return -1;
        }
        for (;;) {
            const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - started).count();
            if (waited >= timeoutMs) {
                return -1;
            }
            fd_set readable;
            FD_ZERO(&readable);
            FD_SET(sock, &readable);
            timeval wait{};
            const long remaining = static_cast<long>(timeoutMs - waited);
            wait.tv_sec = remaining / 1000;
            wait.tv_usec = (remaining % 1000) * 1000;
            if (select(0, &readable, nullptr, nullptr, &wait) <= 0) {
                return -1;
            }
            unsigned char reply[1400];
            sockaddr_in from{};
            int fromSize = sizeof(from);
            const int got = recvfrom(sock, reinterpret_cast<char*>(reply), sizeof(reply), 0,
                                     reinterpret_cast<sockaddr*>(&from), &fromSize);
            if (got < 5 || from.sin_addr.s_addr != target.sin_addr.s_addr || from.sin_port != target.sin_port) {
                continue;  // not our answer
            }
            const int ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                std::chrono::steady_clock::now() - started).count());
            if (reply[4] == 'A' && got >= 9) {
                // A challenge: the server wants the request again with it.
                // The time to the challenge is itself a full round trip.
                std::memcpy(challenge, reply + 5, 4);
                haveChallenge = true;
                return ms;
            }
            if (reply[4] == 'I') {
                return ms;
            }
        }
    }
    return -1;
}

// An ordinary network ping (ICMP echo, what "ping" in a command window
// sends) to the machine the game servers run on, or -1. Added 29 Sep 2026:
// our game servers do not answer the server query, and the connection probe
// below is refused or dropped for most players, so nearly everyone saw "the
// servers did not answer" on the Play page although their matches connected
// fine. A network ping needs no administrator rights on Windows and is not
// something the game server itself has to answer.
int icmp_probe(const sockaddr_in& target, int timeoutMs)
{
    HANDLE icmp = IcmpCreateFile();
    if (icmp == INVALID_HANDLE_VALUE) {
        return -1;
    }
    char payload[32] = "CS:GO Project ping";
    // Room for the reply header, the echoed payload and an ICMP error.
    unsigned char reply[sizeof(ICMP_ECHO_REPLY) + sizeof(payload) + 8 + 64];
    int ms = -1;
    const DWORD count = IcmpSendEcho(icmp, target.sin_addr.s_addr, payload, static_cast<WORD>(sizeof(payload)), nullptr,
                                     reply, static_cast<DWORD>(sizeof(reply)), static_cast<DWORD>(timeoutMs));
    if (count > 0) {
        const auto* echo = reinterpret_cast<const ICMP_ECHO_REPLY*>(reply);
        if (echo->Status == IP_SUCCESS && echo->Address == target.sin_addr.s_addr) {
            ms = static_cast<int>(echo->RoundTripTime);
        }
    }
    IcmpCloseHandle(icmp);
    return ms;
}

// The time to open a TCP connection to the game port (the remote console
// listens there), or -1. Used when the server query gets no answer: on this
// community's servers the query has been seen to time out on a perfectly
// healthy server, and a connection's round trip measures the route just as
// well. The connection is closed straight away without sending anything.
int tcp_probe(const sockaddr_in& target, int timeoutMs)
{
    SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCKET) {
        return -1;
    }
    u_long nonBlocking = 1;
    ioctlsocket(sock, FIONBIO, &nonBlocking);
    const auto started = std::chrono::steady_clock::now();
    int ms = -1;
    if (connect(sock, reinterpret_cast<const sockaddr*>(&target), sizeof(target)) == 0) {
        ms = 0;
    } else {
        fd_set writable;
        FD_ZERO(&writable);
        FD_SET(sock, &writable);
        fd_set failed;
        FD_ZERO(&failed);
        FD_SET(sock, &failed);
        timeval wait{};
        wait.tv_sec = timeoutMs / 1000;
        wait.tv_usec = (timeoutMs % 1000) * 1000;
        if (select(0, nullptr, &writable, &failed, &wait) > 0 && FD_ISSET(sock, &writable) && !FD_ISSET(sock, &failed)) {
            ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::steady_clock::now() - started).count());
        }
    }
    closesocket(sock);
    return ms;
}

// Takes a server's address apart.
bool parse_address(const std::string& address, sockaddr_in& out)
{
    const std::size_t colon = address.rfind(':');
    if (colon == std::string::npos || colon == 0) {
        return false;
    }
    const std::string host = address.substr(0, colon);
    const int port = std::atoi(address.c_str() + colon + 1);
    if (port <= 0 || port > 65535) {
        return false;
    }
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* result = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &result) != 0 || result == nullptr) {
        return false;
    }
    std::memcpy(&out, result->ai_addr, sizeof(out));
    out.sin_port = htons(static_cast<unsigned short>(port));
    freeaddrinfo(result);
    return true;
}

}  // namespace

// Measures the ping to every game server.
std::vector<ServerPing> ping_game_servers(const std::vector<std::string>& addresses, int probes, int timeoutMs,
                                          bool onlyServerQuery)
{
    std::vector<ServerPing> results(addresses.size());
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
        return results;
    }
    // Several game servers usually share one machine (27015, 27016, ...),
    // and the route to the machine is what a ping measures. So each machine
    // is asked once, all machines at the same time, and every server on a
    // machine gets that machine's figures.
    std::vector<sockaddr_in> targets(addresses.size());
    std::vector<int> firstForHost(addresses.size(), -1);
    std::vector<int> unique;
    for (std::size_t i = 0; i < addresses.size(); ++i) {
        results[i].address = addresses[i];
        if (!parse_address(addresses[i], targets[i])) {
            continue;
        }
        for (const int u : unique) {
            if (targets[static_cast<std::size_t>(u)].sin_addr.s_addr == targets[i].sin_addr.s_addr) {
                firstForHost[i] = u;
                break;
            }
        }
        if (firstForHost[i] < 0) {
            firstForHost[i] = static_cast<int>(i);
            unique.push_back(static_cast<int>(i));
        }
    }
    std::vector<std::thread> workers;
    for (const int u : unique) {
        workers.emplace_back([&results, &targets, u, probes, timeoutMs, onlyServerQuery]() {
            ServerPing& ping = results[static_cast<std::size_t>(u)];
            SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (sock == INVALID_SOCKET) {
                return;
            }
            unsigned char challenge[4] = {0, 0, 0, 0};
            bool haveChallenge = false;
            // Three ways to time the route, tried in this order for each probe:
            //   the server query (the game server itself answering),
            //   a network ping to the machine (added 29 Sep 2026),
            //   opening a connection to the game port.
            // SPEED (28 Sep 2026): a way that gets no answer the first time
            // it is tried is not tried again in this measurement, so a way
            // that never works costs one timeout, not one per probe. A way
            // that has answered once is tried every time, as before.
            static const char* const kWayNames[3] = {"server query", "network ping", "connection"};
            bool answeredBy[3] = {false, false, false};
            bool givenUp[3] = {false, onlyServerQuery, onlyServerQuery};
            int bestWay = -1;
            long long total = 0;
            const sockaddr_in& target = targets[static_cast<std::size_t>(u)];
            for (int i = 0; i < probes; ++i) {
                ++ping.sent;
                int ms = -1;
                int way = 0;
                for (; way < 3 && ms < 0; ++way) {
                    if (givenUp[way]) {
                        continue;
                    }
                    if (way == 0) {
                        ms = probe_once(sock, target, timeoutMs, challenge, haveChallenge);
                    } else if (way == 1) {
                        ms = icmp_probe(target, timeoutMs);
                    } else {
                        ms = tcp_probe(target, timeoutMs);
                    }
                    if (ms >= 0) {
                        answeredBy[way] = true;
                        break;
                    }
                    if (!answeredBy[way] && !onlyServerQuery) {
                        givenUp[way] = true;
                    }
                }
                if (ms >= 0) {
                    ++ping.answered;
                    total += ms;
                    if (ping.bestMs < 0 || ms < ping.bestMs) {
                        ping.bestMs = ms;
                        bestWay = way;
                    }
                }
                if (onlyServerQuery && i == 1 && ping.answered == 0) {
                    break;  // silent twice: the next server is asked sooner
                }
            }
            if (bestWay >= 0) {
                ping.method = kWayNames[bestWay];
            }
            for (int way = 0; way < 3; ++way) {
                if (givenUp[way] && !onlyServerQuery) {
                    ping.silent += (ping.silent.empty() ? "" : ", ") + std::string(kWayNames[way]);
                }
            }
            if (ping.answered > 0) {
                ping.averageMs = static_cast<int>(total / ping.answered);
            }
            closesocket(sock);
        });
    }
    for (std::thread& worker : workers) {
        worker.join();
    }
    for (std::size_t i = 0; i < results.size(); ++i) {
        const int u = firstForHost[i];
        if (u >= 0 && static_cast<std::size_t>(u) != i) {
            const std::string address = results[i].address;
            results[i] = results[static_cast<std::size_t>(u)];
            results[i].address = address;
        }
    }
    WSACleanup();
    return results;
}

}  // namespace cs
