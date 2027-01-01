// Calls the host's web addresses, with a try-again and kept-open connections.
// What other files may use from here is listed in coordinator_api_client.hpp.

#include "csgo_project/coordinator_api_client.hpp"
#include "csgo_project/coordinator_url_utils.hpp"
#include "csgo_project/http_transport_policy.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/launcher_log.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>

#include <charconv>
#include <chrono>
#include <mutex>
#include <unordered_map>
#include <sstream>
#include <string>
#include <vector>

namespace cs {
namespace {

CoordinatorApiResult<std::string> make_error(const std::string& message, CoordinatorApiErrorCode errorCode = CoordinatorApiErrorCode::Unknown)
{
    CoordinatorApiResult<std::string> result;
    result.ok = false;
    result.errorMessage = message;
    result.errorCode = errorCode;
    return result;
}

std::string trim_copy(const std::string& value)
{
    std::size_t first = 0;
    while (first < value.size() && (value[first] == ' ' || value[first] == '\t' || value[first] == '\r' || value[first] == '\n')) {
        ++first;
    }

    std::size_t last = value.size();
    while (last > first && (value[last - 1] == ' ' || value[last - 1] == '\t' || value[last - 1] == '\r' || value[last - 1] == '\n')) {
        --last;
    }

    return value.substr(first, last - first);
}

std::string request_target(const std::string& path)
{
    if (path.empty()) {
        return "/";
    }
    return path[0] == '/' ? path : "/" + path;
}

std::wstring widen(const std::string& text)
{
    if (text.empty()) {
        return {};
    }
    const int required = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(required), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), required);
    return wide;
}

// HTTPS transport via WinHTTP (native Windows TLS, certificate validation
// included). Used when the configured URL is https:// — e.g. an inventory
// service running behind a Caddy/nginx reverse proxy.
// ---------------------------------------------------------------------------
// Connection reuse for the plain-HTTP transport.
//
// WHY: measured, not assumed. A soak of 19 unboxes against a remote host showed
// a median mint of 193ms, of which ~133ms was transport -- because a request
// that does NO work on that server (a 404) also cost 133ms. That is two round
// trips: one for the TCP handshake, one for the request. Every call paid it,
// because this client connected, sent `Connection: close`, and hung up.
//
// THE SAFETY PROPERTY THAT MATTERS: a socket is pooled only when the SERVER's
// response says `Connection: keep-alive` AND the body was framed by
// Content-Length. Against a server that has not been upgraded -- which answers
// `Connection: close`, as this one did until now -- nothing is ever pooled and
// the behaviour is exactly what it was. So the client can ship before, after,
// or without the server, and the deployment order cannot bite.
//
// The idle bound is deliberately under the server's (5s): reusing a socket the
// server is about to close costs a failed send and a reconnect, which is worse
// than never having pooled it.
// ---------------------------------------------------------------------------

// WSAStartup/WSACleanup are reference-counted and this file pairs them per
// request. A pooled socket outlives a request, so it would be left dangling if
// that count ever reached zero. One permanent reference, taken once, keeps
// Winsock up for the life of the process and leaves the existing pairs alone.
struct WinsockAnchor {
    WinsockAnchor() { WSADATA data{}; WSAStartup(MAKEWORD(2, 2), &data); }
    // deliberately no WSACleanup: this reference is meant to outlive everything
};
const WinsockAnchor& winsock_anchor()
{
    static const WinsockAnchor anchor;
    return anchor;
}

constexpr int         kPooledIdleMs      = 4000;
constexpr std::size_t kPooledPerHost     = 4;

struct PooledConnection {
    SOCKET socket = INVALID_SOCKET;
    std::chrono::steady_clock::time_point idleSince;
};

std::mutex& pool_mutex()
{
    static std::mutex* const mutex = new std::mutex();
    return *mutex;
}

std::unordered_map<std::string, std::vector<PooledConnection>>& connection_pool()
{
    static auto* const pool = new std::unordered_map<std::string, std::vector<PooledConnection>>();
    return *pool;
}

/** An idle socket for `key`, or INVALID_SOCKET. Anything too old is closed. */
SOCKET take_pooled_connection(const std::string& key)
{
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(pool_mutex());
    auto entry = connection_pool().find(key);
    if (entry == connection_pool().end()) {
        return INVALID_SOCKET;
    }
    while (!entry->second.empty()) {
        const PooledConnection pooled = entry->second.back();
        entry->second.pop_back();
        const auto idleMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(now - pooled.idleSince).count();
        if (idleMs <= kPooledIdleMs) {
            return pooled.socket;
        }
        closesocket(pooled.socket);  // older than the server will hold it
    }
    return INVALID_SOCKET;
}

void return_pooled_connection(const std::string& key, SOCKET socketHandle)
{
    std::lock_guard<std::mutex> lock(pool_mutex());
    auto& sockets = connection_pool()[key];
    if (sockets.size() >= kPooledPerHost) {
        closesocket(socketHandle);
        return;
    }
    sockets.push_back(PooledConnection{socketHandle, std::chrono::steady_clock::now()});
}

/**
 * Reads one HTTP response.
 *
 * Framed by Content-Length when the server sends one, and read to EOF when it
 * does not. The distinction is the whole reason keep-alive is possible: reading
 * to EOF on a connection the server intends to keep open hangs until the socket
 * times out.
 *
 * `reusableOut` is true only when the response was fully framed AND the server
 * said keep-alive -- the two conditions under which handing this socket back is
 * safe.
 */
bool read_http_response(SOCKET socketHandle, std::string& responseOut, bool& reusableOut)
{
    responseOut.clear();
    reusableOut = false;

    char buffer[4096]{};
    std::size_t headerEnd = std::string::npos;
    while (headerEnd == std::string::npos) {
        const int received = recv(socketHandle, buffer, sizeof(buffer), 0);
        if (received <= 0) {
            // EOF before a complete header block. Always a failure -- including
            // the commonest case by far, a pooled socket the server closed
            // while it was idle, which the caller retries on a fresh one.
            return false;
        }
        responseOut.append(buffer, static_cast<std::size_t>(received));
        headerEnd = responseOut.find("\r\n\r\n");
        if (responseOut.size() > (8u << 20)) {
            return false;
        }
    }

    const std::string headers = responseOut.substr(0, headerEnd);
    const auto header_value = [&headers](const char* name) {
        std::string lowerHeaders = headers;
        for (char& c : lowerHeaders) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        std::string needle = std::string("\r\n") + name + ":";
        for (char& c : needle) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        std::size_t at = lowerHeaders.find(needle);
        if (at == std::string::npos) {
            return std::string();
        }
        at += needle.size();
        const std::size_t end = lowerHeaders.find("\r\n", at);
        std::string value = headers.substr(at, end == std::string::npos ? std::string::npos : end - at);
        const std::size_t first = value.find_first_not_of(" \t");
        const std::size_t last = value.find_last_not_of(" \t");
        return first == std::string::npos ? std::string() : value.substr(first, last - first + 1);
    };

    const std::string lengthText = header_value("content-length");
    std::string connectionValue = header_value("connection");
    for (char& c : connectionValue)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    if (lengthText.empty()) {
        // No framing: the only way to know the body ended is the server closing.
        while (true) {
            const int received = recv(socketHandle, buffer, sizeof(buffer), 0);
            if (received <= 0) {
                break;
            }
            responseOut.append(buffer, static_cast<std::size_t>(received));
        }
        return true;  // reusableOut stays false: an unframed body ends at EOF
    }

    std::size_t contentLength = 0;
    if (std::from_chars(lengthText.data(), lengthText.data() + lengthText.size(), contentLength).ec
        != std::errc{}) {
        return false;
    }
    const std::size_t wanted = headerEnd + 4 + contentLength;
    while (responseOut.size() < wanted) {
        const int received = recv(socketHandle, buffer, sizeof(buffer), 0);
        if (received <= 0) {
            return false;  // truncated: never reuse, and the caller must not trust it
        }
        responseOut.append(buffer, static_cast<std::size_t>(received));
    }

    reusableOut = (connectionValue == "keep-alive");
    return true;
}

/**
 * The one WinHTTP session every HTTPS call to the host shares.
 *
 * Speed, 28 Sep 2026. Each call used to open and close a session of its own,
 * and closing a session throws away its connections, so every request -- the
 * one-second matchmaking poll included -- paid a fresh TCP connect AND a full
 * TLS handshake: two or three extra round trips to the VPS each time. A
 * session that lives for the whole run keeps the connection (and the TLS
 * session) warm, so the next request goes straight out on it. WinHTTP
 * sessions are safe to share between threads; each call still opens its own
 * connection and request handles and closes them when it is done.
 *
 * It also states modern TLS terms, like http_client.cpp does, so a PC whose
 * registry still defaults to TLS 1.0/1.1 can reach an HTTPS host.
 */
HINTERNET shared_secure_session()
{
    // Made on first use and kept. A failed open is NOT kept: the next call
    // tries again, exactly as every call did when each had its own session.
    static std::mutex mutex;
    static HINTERNET session = nullptr;
    std::lock_guard<std::mutex> lock(mutex);
    if (!session) {
        session = WinHttpOpen(L"CsgoProjectLauncher/1.0",
                              WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (session) {
            apply_fast_address_fallback(session);
            apply_modern_tls_protocols(session);
        }
    }
    return session;
}

// Sends one request over a safe connection.
CoordinatorApiResult<std::string> perform_request_secure(const CoordinatorUrlParseResult& parsed,
                                                         const std::string& method,
                                                         const std::string& path,
                                                         const std::string& body,
                                                         int timeoutMs,
                                                         bool& connectionDroppedOut,
                                                         bool& requestSentOut)
{
    connectionDroppedOut = false;
    requestSentOut = false;
    CoordinatorApiResult<std::string> result;
    const int timeout = timeoutMs > 0 ? timeoutMs : 4000;

    HINTERNET session = shared_secure_session();
    if (!session) {
        return make_error("WinHttpOpen failed.", CoordinatorApiErrorCode::Transport);
    }

    HINTERNET connection = WinHttpConnect(session, widen(parsed.host).c_str(), parsed.port, 0);
    if (!connection) {
        return make_error("Failed to connect to " + parsed.host + ".", CoordinatorApiErrorCode::Transport);
    }

    HINTERNET request = WinHttpOpenRequest(connection, widen(method).c_str(),
                                           widen(request_target(path)).c_str(),
                                           nullptr, WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!request) {
        WinHttpCloseHandle(connection);
        return make_error("Failed to open HTTPS request.", CoordinatorApiErrorCode::Transport);
    }
    // Timeouts go on the request, not the shared session: each call keeps
    // its own limit exactly as it did when it had a session of its own.
    WinHttpSetTimeouts(request, timeout, timeout, timeout, timeout);

    const wchar_t* headers = body.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : L"Content-Type: text/plain\r\n";
    const DWORD headerLength = body.empty() ? 0 : static_cast<DWORD>(-1);
    const BOOL sent = WinHttpSendRequest(request, headers, headerLength,
                                         body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()),
                                         static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0);
    requestSentOut = sent != FALSE;
    if (!sent || !WinHttpReceiveResponse(request, nullptr)) {
        const DWORD lastError = GetLastError();
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        // The connection was reset or closed under the request -- the normal
        // fate of a kept-alive connection the server let go while it sat idle.
        connectionDroppedOut = lastError == ERROR_WINHTTP_CONNECTION_ERROR ||
                               lastError == ERROR_WINHTTP_INVALID_SERVER_RESPONSE;
        // 8 Nov 2026: a timeout said in plain words. "HTTPS request failed
        // (WinHTTP error 12002)" was showing on buttons while the host's
        // database was busy, and read like a broken connection.
        if (lastError == ERROR_WINHTTP_TIMEOUT) {
            return make_error("The host did not answer in time. It may be busy; try again in a moment. "
                              "(WinHTTP error 12002)",
                              CoordinatorApiErrorCode::Transport);
        }
        return make_error("HTTPS request failed (WinHTTP error " + std::to_string(lastError) + ").",
                          CoordinatorApiErrorCode::Transport);
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);

    std::string responseBody;
    while (true) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available) || available == 0) {
            break;
        }
        std::vector<char> buffer(available);
        DWORD read = 0;
        if (!WinHttpReadData(request, buffer.data(), available, &read) || read == 0) {
            break;
        }
        responseBody.append(buffer.data(), read);
    }

    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connection);

    if (statusCode >= 200 && statusCode < 300) {
        result.ok = true;
        result.data = trim_copy(responseBody);
        result.errorCode = CoordinatorApiErrorCode::None;
        return result;
    }
    return make_error("HTTPS request failed with HTTP " + std::to_string(statusCode), CoordinatorApiErrorCode::Transport);
}

/**
 * One attempt at a plain-HTTP request.
 *
 * `allowPooled` false forces a brand-new connection; `usedPooledOut` says
 * whether this attempt actually reused one, which is what lets the caller retry
 * exactly once and only when a retry could possibly help.
 */
CoordinatorApiResult<std::string> perform_request_plain(const CoordinatorUrlParseResult& parsed,
                                                        const std::string& method,
                                                        const std::string& path,
                                                        const std::string& body,
                                                        int timeoutMs,
                                                        bool allowPooled,
                                                        bool& usedPooledOut,
                                                        bool& requestSentOut)
{
    usedPooledOut = false;
    requestSentOut = false;
    CoordinatorApiResult<std::string> result;
    // 7 Oct 2026: Winsock is started once for the whole run (winsock_anchor)
    // rather than started and stopped around every request, and the name is
    // only looked up when a NEW connection is needed. Both used to happen on
    // every call -- once a second for the matchmaking poll -- even when an
    // open connection was about to be reused.
    static_cast<void>(winsock_anchor());
    const std::string portText = std::to_string(parsed.port);
    const int timeoutValue = timeoutMs > 0 ? timeoutMs : 2500;

    // One idle socket to this host, if there is one. `pooled` is remembered so
    // a failure on a REUSED connection can be retried once on a fresh one --
    // the server may have closed it between our checkout and our send, which is
    // normal and must not surface as a request failure.
    //
    // 7 Oct 2026: a pooled socket the server has already closed (or that has
    // unexpected bytes waiting) is noticed HERE, before anything is sent on
    // it, and thrown away. That is what makes it safe to stop re-sending
    // POSTs after a failure (see perform_request).
    const std::string poolKey = parsed.host + ":" + portText;
    SOCKET socketHandle = INVALID_SOCKET;
    while (allowPooled) {
        socketHandle = take_pooled_connection(poolKey);
        if (socketHandle == INVALID_SOCKET) {
            break;
        }
        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(socketHandle, &readSet);
        timeval noWait{0, 0};
        if (select(0, &readSet, nullptr, nullptr, &noWait) == 0) {
            break;  // quiet and open: use it
        }
        closesocket(socketHandle);  // closed by the server, or not in a clean state
        socketHandle = INVALID_SOCKET;
    }
    const bool pooled = socketHandle != INVALID_SOCKET;
    usedPooledOut = pooled;

    if (!pooled) {
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_protocol = IPPROTO_TCP;

        addrinfo* addressList = nullptr;
        if (getaddrinfo(parsed.host.c_str(), portText.c_str(), &hints, &addressList) != 0 || addressList == nullptr) {
            return make_error("Failed to resolve coordinator host.", CoordinatorApiErrorCode::Transport);
        }
        // SO_SNDTIMEO does not bound connect(); a blocking connect to a dead host
        // sits in TCP SYN retries for ~21s. Connect non-blocking and wait at most
        // timeoutValue ourselves, then restore blocking mode for send/recv.
        //
        // 7 Oct 2026: every address the name gives is tried in turn. Only the
        // first one used to be, so a name that answers with an IPv6 address
        // first could not reach a host that listens on IPv4 only (ours does).
        for (addrinfo* entry = addressList; entry != nullptr && socketHandle == INVALID_SOCKET; entry = entry->ai_next) {
            const SOCKET candidate = socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol);
            if (candidate == INVALID_SOCKET) {
                continue;
            }
            u_long nonBlocking = 1;
            ioctlsocket(candidate, FIONBIO, &nonBlocking);
            bool connected = connect(candidate, entry->ai_addr, static_cast<int>(entry->ai_addrlen)) != SOCKET_ERROR;
            if (!connected && WSAGetLastError() == WSAEWOULDBLOCK) {
                fd_set writeSet;
                FD_ZERO(&writeSet);
                FD_SET(candidate, &writeSet);
                fd_set exceptSet;
                FD_ZERO(&exceptSet);
                FD_SET(candidate, &exceptSet);
                timeval waitTime{timeoutValue / 1000, (timeoutValue % 1000) * 1000};
                if (select(0, nullptr, &writeSet, &exceptSet, &waitTime) > 0 && FD_ISSET(candidate, &writeSet)) {
                    connected = true;
                }
            }
            if (!connected) {
                closesocket(candidate);
                continue;
            }
            u_long blocking = 0;
            ioctlsocket(candidate, FIONBIO, &blocking);
            socketHandle = candidate;
        }
        freeaddrinfo(addressList);
        if (socketHandle == INVALID_SOCKET) {
            return make_error("Failed to connect to coordinator.", CoordinatorApiErrorCode::Transport);
        }
    }

    setsockopt(socketHandle, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutValue), sizeof(timeoutValue));
    setsockopt(socketHandle, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeoutValue), sizeof(timeoutValue));
    // Send each request the moment it is written (speed, 28 Sep 2026). With
    // Nagle's rule on, the tail of a request bigger than one packet -- an
    // inventory save -- could sit waiting for the host's acknowledgement,
    // which Windows can hold back for up to 200 ms. Best effort: a socket
    // that refuses it just behaves as before.
    {
        const BOOL noDelay = TRUE;
        setsockopt(socketHandle, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
    }

    std::ostringstream request;
    request << method << " " << request_target(path) << " HTTP/1.1\r\n"
            << "Host: " << parsed.host << "\r\n"
            << "Accept: */*\r\n"
            // Ask. A server that does not offer it answers "Connection: close"
            // and nothing below pools the socket -- see the pool's note.
            << "Connection: keep-alive\r\n"
            << "User-Agent: CsgoProjectLauncher/1.0\r\n";
    if (!body.empty()) {
        request << "Content-Type: application/json\r\n"
                << "Content-Length: " << body.size() << "\r\n";
    }
    request << "\r\n";
    if (!body.empty()) {
        request << body;
    }

    const std::string requestText = request.str();
    if (send(socketHandle, requestText.data(), static_cast<int>(requestText.size()), 0) == SOCKET_ERROR) {
        closesocket(socketHandle);
        return make_error("Failed to send coordinator request.", CoordinatorApiErrorCode::Transport);
    }
    requestSentOut = true;

    std::string response;
    bool reusable = false;
    const bool readOk = read_http_response(socketHandle, response, reusable);

    // Hand the socket back ONLY when the server said keep-alive and the body
    // was framed. Anything else -- a close, an unframed body, a truncated read
    // -- and it is closed, which is exactly what this client did before any of
    // this existed.
    //
    // The debug line is the answer to "did keep-alive actually happen?" --
    // which a timing number alone cannot say, and which is the first thing to
    // check when a host has been upgraded and the mint time has not moved.
    if (readOk && reusable) {
        log_debug("net", (pooled ? "reused" : "opened") + std::string(" keep-alive connection to ") +
                             poolKey + " for " + method + " " + path);
        return_pooled_connection(poolKey, socketHandle);
    } else {
        if (readOk && pooled) {
            log_debug("net", "pooled connection to " + poolKey + " was not offered keep-alive; closed");
        }
        closesocket(socketHandle);
    }

    if (!readOk) {
        return make_error("Coordinator response was incomplete.",
                          CoordinatorApiErrorCode::Transport);
    }

    // An answer arrived, so there is nothing a retry could fix -- and this is
    // what stops a plain HTTP 404 (which sets ok = false further down) being
    // mistaken for a dead pooled socket and sent a second time.
    usedPooledOut = false;

    const std::size_t headerSeparator = response.find("\r\n\r\n");
    std::string bodyText;
    if (headerSeparator != std::string::npos) {
        bodyText = response.substr(headerSeparator + 4);
    } else {
        bodyText = response;
    }

    const std::size_t statusLineEnd = response.find("\r\n");
    std::string statusLine = response.substr(0, statusLineEnd == std::string::npos ? response.size() : statusLineEnd);
    const std::size_t firstSpace = statusLine.find(' ');
    const std::size_t secondSpace = firstSpace == std::string::npos ? std::string::npos : statusLine.find(' ', firstSpace + 1);
    int statusCode = 0;
    if (firstSpace != std::string::npos && secondSpace != std::string::npos) {
        const std::string codeText = statusLine.substr(firstSpace + 1, secondSpace - firstSpace - 1);
        std::from_chars(codeText.data(), codeText.data() + codeText.size(), statusCode);
    }

    if (statusCode >= 200 && statusCode < 300) {
        result.ok = true;
        result.data = trim_copy(bodyText);
        result.errorCode = CoordinatorApiErrorCode::None;
        return result;
    }

    result.ok = false;
    result.errorCode = CoordinatorApiErrorCode::Transport;
    result.errorMessage = "Coordinator request failed with HTTP " + std::to_string(statusCode);
    return result;
}

} // namespace

CoordinatorApiClient::CoordinatorApiClient(const CoordinatorSettings& settings)
    : settings_(settings)
{
}

// Sends one request, and once more when the connection was dropped.
CoordinatorApiResult<std::string> CoordinatorApiClient::perform_request(const std::string& method,
                                                                       const std::string& path,
                                                                       const std::string& body,
                                                                       int timeoutMs) const
{
    CoordinatorApiResult<std::string> result;

    CoordinatorUrlParseResult parsed;
    std::string parseError;
    if (!try_parse_coordinator_url(settings_.coordinatorUrl, parsed, parseError)) {
        return make_error(parseError.empty() ? "Coordinator URL is invalid." : parseError, CoordinatorApiErrorCode::InvalidUrl);
    }

    // 7 Oct 2026: a request that failed on a dropped connection is tried once
    // more, as before -- except a POST that had already gone out. The host may
    // have acted on that one (declined the match, sent the chat line), and
    // sending it again would do it twice, so it is reported as failed instead.
    const bool isGet = method == "GET";
    if (parsed.secure) {
        // The same ONE retry the plain path below allows, for the same reason:
        // HTTPS connections are now kept alive between requests (see
        // shared_secure_session), and one the server closed while idle fails
        // the first request sent on it. A second attempt goes out on a new
        // connection. Any other failure is reported as-is.
        bool connectionDropped = false;
        bool requestSent = false;
        CoordinatorApiResult<std::string> attempt =
            perform_request_secure(parsed, method, path, body, timeoutMs, connectionDropped, requestSent);
        if (!attempt.ok && connectionDropped && (isGet || !requestSent)) {
            attempt = perform_request_secure(parsed, method, path, body, timeoutMs, connectionDropped, requestSent);
        }
        return attempt;
    }

    // ONE retry, and only for a reused connection.
    //
    // A pooled socket can be closed by the server between our checkout and our
    // send -- that is normal keep-alive behaviour, not an error, and it must
    // not surface to the caller as a failed request. A fresh connection that
    // fails has failed for a real reason, so it is reported as-is.
    //
    // 7 Oct 2026: same rule as the secure path above for a POST that had
    // already gone out. A reused connection the server has closed is now
    // spotted before anything is sent on it (see perform_request_plain), so
    // this is rarely reached.
    bool usedPooled = false;
    bool requestSent = false;
    CoordinatorApiResult<std::string> attempt =
        perform_request_plain(parsed, method, path, body, timeoutMs, true, usedPooled, requestSent);
    if (!attempt.ok && usedPooled && (isGet || !requestSent)) {
        bool ignoredPooled = false;
        bool ignoredSent = false;
        attempt = perform_request_plain(parsed, method, path, body, timeoutMs, false, ignoredPooled, ignoredSent);
    }
    return attempt;
}


CoordinatorApiResult<std::string> CoordinatorApiClient::getHealth(int timeoutMs) const
{
    return perform_request("GET", "/health", std::string(), timeoutMs);
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
CoordinatorApiResult<std::string> CoordinatorApiClient::getBuild(int timeoutMs) const
{
    return perform_request("GET", "/v1/build", std::string(), timeoutMs);
}

CoordinatorApiResult<std::string> CoordinatorApiClient::getClientHelloTemplate(int timeoutMs) const
{
    return perform_request("POST", "/v1/gc/client-hello-template", std::string(), timeoutMs);
}

CoordinatorApiResult<std::string> CoordinatorApiClient::getNews(int limit, int timeoutMs) const
{
    const int clamped = limit < 1 ? 1 : (limit > 25 ? 25 : limit);
    return perform_request("GET", "/v1/news?limit=" + std::to_string(clamped), std::string(), timeoutMs);
}

CoordinatorApiResult<std::string> CoordinatorApiClient::createSession(const std::string& playerName,
                                                                      const std::string& steamId,
                                                                      int timeoutMs) const
{
    std::ostringstream body;
    // 7 Oct 2026: both escaped. A name with a quote or a backslash in it used
    // to break the JSON, and the session was made under a cut-off name.
    body << "{\"playerName\":\"" << json::escape(playerName) << "\",\"steamId\":\"" << json::escape(steamId)
         << "\"}";
    return perform_request("POST", "/v1/session", body.str(), timeoutMs);
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
CoordinatorApiResult<std::string> CoordinatorApiClient::createLobby(const std::string& sessionId,
                                                                    const std::string& region,
                                                                    const std::string& payload,
                                                                    int timeoutMs) const
{
    std::ostringstream body;
    body << "{\"sessionId\":\"" << sessionId << "\",\"region\":\"" << region << "\",\"payload\":" << payload << "}";
    return perform_request("POST", "/v1/lobbies/" + sessionId + "/create", body.str(), timeoutMs);
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
CoordinatorApiResult<std::string> CoordinatorApiClient::joinLobby(const std::string& sessionId,
                                                                  int lobbyId,
                                                                  const std::string& region,
                                                                  const std::string& payload,
                                                                  int timeoutMs) const
{
    std::ostringstream body;
    body << "{\"sessionId\":\"" << sessionId << "\",\"lobbyId\":" << lobbyId << ",\"region\":\"" << region << "\",\"payload\":" << payload << "}";
    return perform_request("POST", "/v1/lobbies/" + sessionId + "/join/" + std::to_string(lobbyId), body.str(), timeoutMs);
}

CoordinatorApiResult<std::string> CoordinatorApiClient::post(const std::string& path,
                                                             const std::string& body,
                                                             int timeoutMs) const
{
    return perform_request("POST", path, body, timeoutMs);
}

} // namespace cs
