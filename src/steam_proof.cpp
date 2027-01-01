// ---------------------------------------------------------------------------
// The launcher's half of "Sign in through Steam". See steam_proof.hpp.
// ---------------------------------------------------------------------------

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include "csgo_project/steam_proof.hpp"

#include "csgo_project/launcher_log.hpp"
#include "csgo_project/host_web_service.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <map>

namespace cs {

namespace {

// Typing a password and a Steam Guard code takes a while. The host allows as long.
constexpr int kWaitSeconds = 15 * 60;

std::string page(const std::string& title, const std::string& text)
{
    return "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\"><title>" + title +
           " | CS:GO Project</title><style>body{margin:0;min-height:100vh;display:flex;align-items:center;"
           "justify-content:center;background:#0b0e13;color:#f2f5f9;font:500 16px/1.5 Georgia,serif}"
           "main{max-width:420px;background:#141a23;border:1px solid #232b36;border-radius:14px;padding:28px}"
           "h1{font-size:22px;margin:0 0 8px}p{color:#a3aebf;margin:0}</style></head><body><main><h1>" + title +
           "</h1><p>" + text + "</p></main></body></html>";
}

void reply(SOCKET client, const char* status, const std::string& body)
{
    const std::string text = std::string("HTTP/1.1 ") + status +
                             "\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\n"
                             "Referrer-Policy: no-referrer\r\nConnection: close\r\nContent-Length: " +
                             std::to_string(body.size()) + "\r\n\r\n" + body;
    std::size_t sent = 0;
    while (sent < text.size()) {
        const int n = send(client, text.data() + sent, static_cast<int>(text.size() - sent), 0);
        if (n <= 0) {
            break;
        }
        sent += static_cast<std::size_t>(n);
    }
}

}  // namespace

SteamProofJob& SteamProofJob::instance()
{
    static SteamProofJob job;
    return job;
}

SteamProofJob::~SteamProofJob()
{
    stop();
}

// The first line of a browser's request to this launcher, read. Public so it can
// be tested. False for anything that is not our own answer.
bool SteamProofJob::read_answer(const std::string& requestLine, const std::string& challenge, std::string& codeOut,
                                std::string& errorOut)
{
    codeOut.clear();
    errorOut.clear();
    // "GET /steam?c=...&code=... HTTP/1.1"
    const std::string start = "GET /steam?";
    if (requestLine.rfind(start, 0) != 0) {
        return false;
    }
    const std::size_t end = requestLine.find(' ', start.size());
    if (end == std::string::npos) {
        return false;
    }
    const std::map<std::string, std::string> query =
        HostWebService::parse_query(requestLine.substr(start.size(), end - start.size()));
    const auto value = [&query](const char* key) {
        const auto found = query.find(key);
        return found == query.end() ? std::string() : found->second;
    };
    // Only the host knows this start's challenge: a web page the player has
    // open cannot end the sign-in for them.
    if (challenge.empty() || value("c") != challenge) {
        return false;
    }
    const std::string code = value("code");
    if (code.size() == 48 && code.find_first_not_of("0123456789abcdef") == std::string::npos) {
        codeOut = code;
        return true;
    }
    errorOut = value("error").substr(0, 300);
    if (errorOut.empty()) {
        errorOut = "The sign-in did not finish. Please try again.";
    }
    return true;
}

// The https:// address, with nothing after the host name, that players' browsers
// can sign in at. Empty when the service address is not one.
std::string steam_proof_origin(const std::string& serviceUrl)
{
    const std::string scheme = "https://";
    if (serviceUrl.rfind(scheme, 0) != 0) {
        return std::string();
    }
    const std::size_t end = serviceUrl.find_first_of("/?#", scheme.size());
    const std::string origin = serviceUrl.substr(0, end);
    const std::string host = origin.substr(scheme.size());
    const bool clean = !host.empty() && std::all_of(host.begin(), host.end(), [](unsigned char c) {
        return std::isalnum(c) || c == '.' || c == '-' || c == ':';
    });
    return clean ? origin : std::string();
}

// Opens Steam's sign-in page and a local address for the answer.
bool SteamProofJob::start(unsigned long long steamId, const std::string& origin, std::string& urlOut,
                          std::string& errorOut)
{
    std::lock_guard<std::mutex> starting(startMutex_);
    urlOut.clear();
    errorOut.clear();
    stop();
    if (steamId == 0) {
        errorOut = "Steam is not running, so the launcher does not know which account this is.";
        return false;
    }
    if (origin.empty() || origin != steam_proof_origin(origin)) {
        errorOut = "The launcher has no safe address for the community server.";
        return false;
    }
    static const bool winsock = [] {
        WSADATA data{};
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    const std::string noWait = "Windows would not let the launcher wait for the browser. Restart the launcher and try "
                               "again.";
    const SOCKET listener = winsock ? socket(AF_INET, SOCK_STREAM, IPPROTO_TCP) : INVALID_SOCKET;
    if (listener == INVALID_SOCKET) {
        errorOut = noWait;
        return false;
    }
    const BOOL exclusive = TRUE;
    setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // this PC only, never the network
    address.sin_port = 0;
    int size = sizeof(address);
    if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 || listen(listener, 8) != 0 ||
        getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size) != 0) {
        closesocket(listener);
        errorOut = noWait;
        return false;
    }
    const std::string verifier = HostWebService::random_hex(32);
    const std::string challenge = HostWebService::sha256_base64url(verifier);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        steamId_ = steamId;
        verifier_ = verifier;
        code_.clear();
        status_ = Status{"waiting", ""};
    }
    stopping_ = false;
    try {
        thread_ = std::thread([this, listener, challenge] {
            // A thread that throws ends the launcher: nothing may escape.
            try {
                listen_loop(static_cast<std::uintptr_t>(listener), challenge);
            } catch (...) {
                std::lock_guard<std::mutex> lock(mutex_);
                status_ = Status{"failed", "The sign-in did not finish. Please try again."};
            }
            closesocket(listener);
        });
    } catch (...) {
        closesocket(listener);
        std::lock_guard<std::mutex> lock(mutex_);
        status_ = Status{};
        errorOut = "The launcher is too busy to do that. Try again in a moment.";
        return false;
    }
    urlOut = origin + "/v1/signin?challenge=" + challenge + "&port=" + std::to_string(ntohs(address.sin_port));
    return true;
}

// Waits for the browser to come back.
void SteamProofJob::listen_loop(std::uintptr_t listenerHandle, const std::string& challenge)
{
    const SOCKET listener = static_cast<SOCKET>(listenerHandle);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(kWaitSeconds);
    while (!stopping_ && std::chrono::steady_clock::now() < until) {
        fd_set ready;
        FD_ZERO(&ready);
        FD_SET(listener, &ready);
        timeval pause{0, 300000};
        if (select(0, &ready, nullptr, nullptr, &pause) <= 0) {
            continue;
        }
        const SOCKET client = accept(listener, nullptr, nullptr);
        if (client == INVALID_SOCKET) {
            continue;
        }
        const DWORD wait = 2000;
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&wait), sizeof(wait));
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&wait), sizeof(wait));
        // The first line is all that is needed.
        std::string text;
        char buffer[1024];
        while (text.size() < 8192 && text.find("\r\n") == std::string::npos) {
            const int n = recv(client, buffer, sizeof(buffer), 0);
            if (n <= 0) {
                break;
            }
            text.append(buffer, static_cast<std::size_t>(n));
        }
        std::string code;
        std::string error;
        const bool ours = read_answer(text.substr(0, text.find("\r\n")), challenge, code, error);
        if (ours) {
            reply(client, "200 OK",
                  code.empty() ? page("Sign-in did not finish", "Go back to the launcher to see why and try again.")
                               : page("Signed in", "Go back to the launcher. You can close this page."));
        } else {
            reply(client, "404 Not Found", page("Nothing here", "Go back to the launcher."));
        }
        shutdown(client, SD_SEND);
        closesocket(client);
        if (ours) {
            std::lock_guard<std::mutex> lock(mutex_);
            code_ = code;
            status_ = code.empty() ? Status{"failed", error} : Status{"ready", ""};
            log_info("identity", code.empty() ? "Signing in through Steam did not finish."
                                              : "Signed in through Steam in the browser.");
            return;
        }
    }
    if (!stopping_) {
        std::lock_guard<std::mutex> lock(mutex_);
        status_ = Status{"failed", "That took too long. Press Sign in through Steam to try again."};
    }
}

void SteamProofJob::stop()
{
    stopping_ = true;
    if (thread_.joinable()) {
        thread_.join();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    status_ = Status{};
    verifier_.clear();
    code_.clear();
    steamId_ = 0;
}

void SteamProofJob::cancel()
{
    std::lock_guard<std::mutex> starting(startMutex_);
    stop();
}

SteamProofJob::Status SteamProofJob::status()
{
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

bool SteamProofJob::proof_for(unsigned long long steamId, std::string& codeOut, std::string& verifierOut)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (code_.empty() || steamId == 0 || steamId != steamId_) {
        return false;
    }
    codeOut = code_;
    verifierOut = verifier_;
    return true;
}

void SteamProofJob::forget()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (code_.empty()) {
        return;  // a new sign-in is waiting for the browser: leave it
    }
    code_.clear();
    verifier_.clear();
    status_ = Status{};
}

}  // namespace cs
