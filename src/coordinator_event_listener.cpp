// windows.h defines min/max as macros unless this is set, which turns
// std::min(a, b) into a syntax error. Same guard matchmaking_service.cpp uses.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "csgo_project/coordinator_event_listener.hpp"

#include "csgo_project/ws_client.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>

#include "csgo_project/http_transport_policy.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <exception>
#include <sstream>
#include <thread>
#include <typeinfo>

namespace cs {

namespace {
// 7 Oct 2026: the most one message from the host may be. Every real one is a
// few hundred bytes. The length used to be taken from the frame as sent, so a
// bad one asked for gigabytes of memory, and the failure ended the listener
// for the rest of the run.
constexpr std::uint64_t kMaxEventFrameBytes = 1024 * 1024;

std::wstring widen_utf8(const std::string& text)
{
    if (text.empty()) {
        return std::wstring();
    }
    const int required = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (required <= 0) {
        return std::wstring();
    }
    std::wstring wide(static_cast<std::size_t>(required), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), required);
    return wide;
}
}  // namespace

CoordinatorEventListener::~CoordinatorEventListener()
{
    stop();
}

// Starts listening for news from the host.
void CoordinatorEventListener::start(Config config)
{
    if (running_.exchange(true)) {
        return;
    }
    config_ = std::move(config);
    stop_.store(false);
    thread_ = std::thread([this]() {
        // The same net GraphicalClient's spawn_guarded_thread provided: a bad
        // frame ends this thread, not the launcher.
        //
        // 7 Oct 2026: and it no longer ends the listener either. An error
        // that got this far used to stop the feed for the rest of the run
        // with nothing to start it again; now it is logged and, two seconds
        // later, the listener carries on (run() returning normally still
        // means "stop").
        while (!stop_.load()) {
            try {
                run();
                return;
            } catch (const std::exception& exception) {
                log(label() + " event listener hit an error and is starting again: "
                    + typeid(exception).name() + ": " + exception.what());
            } catch (...) {
                log(label() + " event listener hit an error and is starting again: non-standard exception");
            }
            for (int waited = 0; waited < 20 && !stop_.load(); ++waited) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
    });
}

void CoordinatorEventListener::stop()
{
    stop_.store(true);
    // A secure feed waits inside WinHTTP; closing its handle is what wakes it.
    {
        std::lock_guard<std::mutex> lock(secureMutex_);
        if (secureHandle_ != nullptr) {
            WinHttpCloseHandle(static_cast<HINTERNET>(secureHandle_));
            secureHandle_ = nullptr;
        }
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    running_.store(false);
}

// 7 Oct 2026: the same feed over a secure WebSocket, for an https host. WinHTTP
// does the TLS, the handshake, the framing and the ping replies; what is left
// here is: connect, send the optional hello, hand each text message to the
// sink, and say why it ended.
void CoordinatorEventListener::run_secure(const Endpoint& endpoint, std::string& errorOut, bool& connectedOut)
{
    connectedOut = false;
    const auto winhttp_error = [](const char* what) {
        return std::string(what) + " (WinHTTP error " + std::to_string(GetLastError()) + ").";
    };

    HINTERNET session = WinHttpOpen(L"CsgoProjectLauncher/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session == nullptr) {
        errorOut = winhttp_error("could not open WinHTTP");
        return;
    }
    apply_fast_address_fallback(session);
    apply_modern_tls_protocols(session);

    HINTERNET connection = WinHttpConnect(session, widen_utf8(endpoint.host).c_str(),
                                          static_cast<INTERNET_PORT>(endpoint.port), 0);
    HINTERNET request = connection == nullptr
        ? nullptr
        : WinHttpOpenRequest(connection, L"GET", widen_utf8(config_.path).c_str(), nullptr, WINHTTP_NO_REFERER,
                             WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    HINTERNET socketHandle = nullptr;
    if (request == nullptr) {
        errorOut = winhttp_error("could not open the secure connection");
    } else {
        // Ten seconds for each step of getting connected.
        WinHttpSetTimeouts(request, 10000, 10000, 10000, 10000);
        apply_current_user_proxy(request);
        if (!WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0) ||
            !WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !WinHttpReceiveResponse(request, nullptr)) {
            errorOut = winhttp_error("secure websocket handshake failed");
        } else {
            // Connected. From here the feed may sit quiet for hours, so the
            // wait for the next message has no time limit (0 = for ever).
            WinHttpSetTimeouts(request, 10000, 10000, 10000, 0);
            socketHandle = WinHttpWebSocketCompleteUpgrade(request, 0);
            if (socketHandle == nullptr) {
                errorOut = winhttp_error("secure websocket handshake rejected");
            }
        }
        WinHttpCloseHandle(request);
    }

    if (socketHandle != nullptr) {
        // Hand the handle to stop(), unless stop() has already been called.
        bool adopted = false;
        {
            std::lock_guard<std::mutex> lock(secureMutex_);
            if (!stop_.load()) {
                secureHandle_ = socketHandle;
                adopted = true;
            }
        }
        if (!adopted) {
            WinHttpCloseHandle(socketHandle);
        } else {
            connectedOut = true;
            log(label() + " event listener connected (secure).");
            try {
                const std::optional<std::string> hello = config_.hello ? config_.hello() : std::nullopt;
                bool usable = true;
                if (hello.has_value() &&
                    WinHttpWebSocketSend(socketHandle, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                                         const_cast<char*>(hello->data()), static_cast<DWORD>(hello->size())) != NO_ERROR) {
                    errorOut = "client hello send failed.";
                    usable = false;
                }
                std::string message;
                std::vector<char> buffer(16 * 1024);
                while (usable && !stop_.load()) {
                    DWORD read = 0;
                    WINHTTP_WEB_SOCKET_BUFFER_TYPE type = WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE;
                    const DWORD result = WinHttpWebSocketReceive(socketHandle, buffer.data(),
                                                                 static_cast<DWORD>(buffer.size()), &read, &type);
                    if (result != NO_ERROR) {
                        if (!stop_.load()) {
                            errorOut = "connection closed (WinHTTP error " + std::to_string(result) + ").";
                        }
                        break;
                    }
                    if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
                        errorOut = "server closed the websocket.";
                        break;
                    }
                    message.append(buffer.data(), read);
                    if (message.size() > kMaxEventFrameBytes) {
                        errorOut = "the host sent a message larger than 1 MB.";
                        break;
                    }
                    if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
                        if (!config_.sink || !config_.sink(std::move(message))) {
                            errorOut = "failed to dispatch coordinator event.";
                            break;
                        }
                        message.clear();
                    } else if (type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE) {
                        message.clear();  // not something this feed carries
                    }
                    // A fragment: the rest of the message follows.
                }
            } catch (const std::exception& exception) {
                errorOut = std::string("error while reading events: ") + exception.what();
            } catch (...) {
                errorOut = "error while reading events.";
            }
            // Closed here unless stop() got to it first.
            std::lock_guard<std::mutex> lock(secureMutex_);
            if (secureHandle_ == socketHandle) {
                WinHttpCloseHandle(socketHandle);
                secureHandle_ = nullptr;
            }
        }
    }
    if (connection != nullptr) {
        WinHttpCloseHandle(connection);
    }
    WinHttpCloseHandle(session);
}

std::string CoordinatorEventListener::label() const
{
    return config_.logLabel.empty() ? std::string("Coordinator") : config_.logLabel;
}

void CoordinatorEventListener::log(const std::string& line) const
{
    if (config_.logger) {
        config_.logger(line);
    }
}

// Body moved verbatim from GraphicalClient::coordinator_event_loop(); the only
// changes are the substitutions listed in the header.
void CoordinatorEventListener::run()
{
    std::chrono::milliseconds backoff(500);

    while (!stop_.load()) {
        std::string errorMessage;
        // Only gated when a provider was supplied; see SessionProvider.
        if (config_.session && config_.session().empty()) {
            log(label() + " event listener stopped: no session id available.");
            break;
        }

        Endpoint endpoint;
        if (!config_.endpoint || !config_.endpoint(endpoint, errorMessage)) {
            log(label() + " event listener connection failed: " + errorMessage);
            if (stop_.load()) {
                break;
            }
            std::this_thread::sleep_for(backoff);
            backoff = std::min(backoff * 2, std::chrono::milliseconds(8000));
            continue;
        }

        // 7 Oct 2026: an https host gets a secure WebSocket (run_secure); the
        // plain-socket code below is for http only and could never connect
        // to one.
        if (endpoint.secure) {
            bool connected = false;
            run_secure(endpoint, errorMessage, connected);
            if (connected) {
                backoff = std::chrono::milliseconds(500);
            }
            if (!errorMessage.empty()) {
                log(label() + (connected ? " event connection dropped: " : " event listener connection failed: ") +
                    errorMessage);
            }
            if (stop_.load()) {
                break;
            }
            std::this_thread::sleep_for(backoff);
            backoff = std::min(backoff * 2, std::chrono::milliseconds(8000));
            continue;
        }

                const std::string hostHeader = endpoint.host + ":" + std::to_string(endpoint.port);

        WSADATA wsaData{};
        if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
            log("Coordinator event listener connection failed: WSAStartup failed.");
            std::this_thread::sleep_for(backoff);
            backoff = std::min(backoff * 2, std::chrono::milliseconds(8000));
            continue;
        }

        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_protocol = IPPROTO_TCP;

        const std::string portText = std::to_string(endpoint.port);

        addrinfo* addressList = nullptr;
        const std::string hostLookup = endpoint.host;
        if (getaddrinfo(hostLookup.c_str(), portText.c_str(), &hints, &addressList) != 0 || addressList == nullptr) {
            log("Coordinator event listener connection failed: getaddrinfo failed.");
            WSACleanup();
            std::this_thread::sleep_for(backoff);
            backoff = std::min(backoff * 2, std::chrono::milliseconds(8000));
            continue;
        }

        SOCKET socketHandle = INVALID_SOCKET;
        for (addrinfo* address = addressList; address != nullptr; address = address->ai_next) {
            socketHandle = socket(address->ai_family, address->ai_socktype, address->ai_protocol);
            if (socketHandle == INVALID_SOCKET) {
                continue;
            }

            if (connect(socketHandle, address->ai_addr, static_cast<int>(address->ai_addrlen)) == SOCKET_ERROR) {
                closesocket(socketHandle);
                socketHandle = INVALID_SOCKET;
                continue;
            }

            break;
        }

        freeaddrinfo(addressList);

        if (socketHandle == INVALID_SOCKET) {
            log("Coordinator event listener connection failed: socket connect failed.");
            WSACleanup();
            std::this_thread::sleep_for(backoff);
            backoff = std::min(backoff * 2, std::chrono::milliseconds(8000));
            continue;
        }

        const std::string requestKey = random_websocket_key();
            const std::string requestPath = config_.path;
            std::ostringstream request;
            request << "GET " << requestPath << " HTTP/1.1\r\n"
                << "Host: " << hostHeader << "\r\n"
                << "Upgrade: websocket\r\n"
                << "Connection: Upgrade\r\n"
                << "Sec-WebSocket-Key: " << requestKey << "\r\n"
                << "Sec-WebSocket-Version: 13\r\n\r\n";

            const std::string requestText = request.str();
            if (!send_all(socketHandle, requestText.data(), requestText.size())) {
            log("Coordinator event listener connection failed: websocket handshake send failed.");
            closesocket(socketHandle);
            WSACleanup();
            std::this_thread::sleep_for(backoff);
            backoff = std::min(backoff * 2, std::chrono::milliseconds(8000));
            continue;
        }

        // Anything the handshake read past the blank line is the start of the
        // first frame. Keep it; see recv_http_header_block's comment.
        std::string pending;
        const std::string handshakeResponse = recv_http_header_block(socketHandle, &pending);
        if (handshakeResponse.find("101") == std::string::npos) {
            log("Coordinator event listener connection failed: websocket handshake rejected.");
            closesocket(socketHandle);
            WSACleanup();
            std::this_thread::sleep_for(backoff);
            backoff = std::min(backoff * 2, std::chrono::milliseconds(8000));
            continue;
        }

        backoff = std::chrono::milliseconds(500);
        log(label() + " event listener connected.");

        const std::optional<std::string> helloTemplate = config_.hello ? config_.hello() : std::nullopt;
        if (helloTemplate.has_value()) {
            if (!send_websocket_text_frame(socketHandle, *helloTemplate)) {
                log("Coordinator event listener connection failed: client hello send failed.");
                closesocket(socketHandle);
                WSACleanup();
                std::this_thread::sleep_for(backoff);
                backoff = std::min(backoff * 2, std::chrono::milliseconds(8000));
                continue;
            }
        }

        // Serves buffered bytes before the socket, so the frame reader cannot
        // tell the difference between what arrived with the handshake and what
        // arrives later.
        const auto read_exact = [&](void* out, std::size_t length) {
            char* destination = static_cast<char*>(out);
            std::size_t taken = 0;
            if (!pending.empty()) {
                taken = pending.size() < length ? pending.size() : length;
                std::memcpy(destination, pending.data(), taken);
                pending.erase(0, taken);
            }
            if (taken == length) {
                return true;
            }
            return recv_all(socketHandle, destination + taken, length - taken);
        };

        // 7 Oct 2026: anything thrown while reading (the sink, an allocation)
        // now ends THIS connection -- the socket below is closed and the loop
        // connects again -- instead of escaping with the socket left open.
        try {
        while (!stop_.load()) {
            // Do not wait on the socket while buffered bytes are unread: the
            // whole frame may already be in hand, and select() would block for
            // a frame that has already arrived.
            if (pending.empty()) {
                fd_set readSet;
                FD_ZERO(&readSet);
                FD_SET(socketHandle, &readSet);

                timeval timeout{};
                timeout.tv_sec = 0;
                timeout.tv_usec = 250000;

                const int ready = select(0, &readSet, nullptr, nullptr, &timeout);
                if (ready == 0) {
                    continue;
                }
                if (ready == SOCKET_ERROR) {
                    errorMessage = "select failed.";
                    break;
                }
            }

            unsigned char header[2]{};
            if (!read_exact(header, sizeof(header))) {
                errorMessage = "connection closed.";
                break;
            }

            const unsigned char opcode = header[0] & 0x0F;
            const bool fin = (header[0] & 0x80) != 0;
            const bool masked = (header[1] & 0x80) != 0;
            std::uint64_t payloadLength = header[1] & 0x7F;
            if (payloadLength == 126) {
                unsigned char extended[2]{};
                if (!read_exact(extended, sizeof(extended))) {
                    errorMessage = "connection closed.";
                    break;
                }
                payloadLength = (static_cast<std::uint64_t>(extended[0]) << 8U) | extended[1];
            } else if (payloadLength == 127) {
                unsigned char extended[8]{};
                if (!read_exact(extended, sizeof(extended))) {
                    errorMessage = "connection closed.";
                    break;
                }
                payloadLength = 0;
                for (unsigned char byte : extended) {
                    payloadLength = (payloadLength << 8U) | byte;
                }
            }

            std::array<unsigned char, 4> mask{};
            if (masked && !read_exact(mask.data(), mask.size())) {
                errorMessage = "connection closed.";
                break;
            }

            // 7 Oct 2026: see kMaxEventFrameBytes. The connection is dropped
            // and made again rather than trusted.
            if (payloadLength > kMaxEventFrameBytes) {
                errorMessage = "the host sent a message larger than 1 MB.";
                break;
            }

            std::string payload(static_cast<std::size_t>(payloadLength), '\0');
            if (payloadLength > 0 && !read_exact(payload.data(), static_cast<std::size_t>(payloadLength))) {
                errorMessage = "connection closed.";
                break;
            }

            if (masked) {
                for (std::size_t index = 0; index < payload.size(); ++index) {
                    payload[index] = static_cast<char>(payload[index] ^ mask[index % 4]);
                }
            }

            if (!fin) {
                errorMessage = "fragmented websocket message not supported.";
                break;
            }

            if (opcode == 0x1) {
                // The sink decides whether delivery succeeded. The GDI client
                // posts to its window, and a failed post means the window is
                // gone -- which must end the loop exactly as it did before.
                if (!config_.sink || !config_.sink(std::move(payload))) {
                    errorMessage = "failed to dispatch coordinator event.";
                    break;
                }
            } else if (opcode == 0x8) {
                errorMessage = payload.empty() ? "server closed the websocket." : payload;
                break;
            } else if (opcode == 0x9) {
                if (!send_websocket_pong(socketHandle, payload)) {
                    errorMessage = "failed to respond to websocket ping.";
                    break;
                }
            }
        }
        } catch (const std::exception& exception) {
            errorMessage = std::string("error while reading events: ") + exception.what();
        } catch (...) {
            errorMessage = "error while reading events.";
        }

        closesocket(socketHandle);
        WSACleanup();

        if (!errorMessage.empty()) {
            log(label() + " event connection dropped: " + errorMessage);
        }

        if (stop_.load()) {
            break;
        }

        std::this_thread::sleep_for(backoff);
        backoff = std::min(backoff * 2, std::chrono::milliseconds(8000));
    }
}

}  // namespace cs
