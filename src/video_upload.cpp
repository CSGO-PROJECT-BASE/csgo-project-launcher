// Uploads clips to YouTube and TikTok. What other files may use from here is
// listed in video_upload.hpp.

#include "csgo_project/video_upload.hpp"

#include "csgo_project/json.hpp"
#include "csgo_project/launcher_log.hpp"
#include "csgo_project/video_upload_rules.hpp"
#include "csgo_project/sha256.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <fstream>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wincrypt.h>
#include <winhttp.h>
#endif

// See video_upload.hpp for what this does and video_upload_rules.hpp for how
// the pieces fit together.

namespace cs {
namespace video_upload {
namespace {

constexpr int kSignInSeconds = 5 * 60;
// YouTube wants pieces in multiples of 256 KB.
constexpr std::uint64_t kYouTubeChunk = 32ULL * 256 * 1024;  // 8 MB

std::mutex g_mutex;
ConnectStatus g_connect[2];
std::atomic<int> g_connectGeneration[2] = {{0}, {0}};
UploadStatus g_upload;
std::atomic<bool> g_uploading{false};
std::mutex g_fileMutex;

int slot(const std::string& provider)
{
    return provider == "tiktok" ? 1 : 0;
}

void set_connect(const std::string& provider, const std::string& state, const std::string& message)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    g_connect[slot(provider)].state = state;
    g_connect[slot(provider)].message = message;
}

void set_upload(const std::string& state, const std::string& message, int percent, const std::string& url = std::string())
{
    std::lock_guard<std::mutex> lock(g_mutex);
    g_upload.state = state;
    g_upload.message = message;
    g_upload.percent = percent;
    if (!url.empty()) {
        g_upload.url = url;
    }
}

std::string random_text(std::size_t length, const char* alphabet)
{
    std::random_device device;
    const std::size_t size = std::char_traits<char>::length(alphabet);
    std::uniform_int_distribution<std::size_t> pick(0, size - 1);
    std::string out;
    for (std::size_t i = 0; i < length; ++i) {
        out.push_back(alphabet[pick(device)]);
    }
    return out;
}

// What is kept for one site.
struct Account {
    std::string refresh;
    std::string access;
    long long expiresAt = 0;
    std::string name;
    std::string openId;
};

struct Accounts {
    Account site[2];
};

json::Value account_json(const Account& account)
{
    json::Value value = json::Value::object();
    value.set("refresh", account.refresh);
    value.set("access", account.access);
    value.set("expiresAt", account.expiresAt);
    value.set("name", account.name);
    value.set("openId", account.openId);
    return value;
}

Account account_from(const json::Value& value)
{
    Account account;
    if (!value.is_object()) {
        return account;
    }
    account.refresh = value["refresh"].as_string();
    account.access = value["access"].as_string();
    account.expiresAt = value["expiresAt"].as_integer(0);
    account.name = value["name"].as_string();
    account.openId = value["openId"].as_string();
    return account;
}

#ifdef _WIN32

std::wstring wide(const std::string& text)
{
    if (text.empty()) {
        return std::wstring();
    }
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), length);
    return out;
}

std::string narrow(const std::wstring& text)
{
    if (text.empty()) {
        return std::string();
    }
    const int length =
        WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), length, nullptr, nullptr);
    return out;
}

std::filesystem::path accounts_file(unsigned long long steamId)
{
    wchar_t buffer[MAX_PATH] = {};
    const DWORD length = GetEnvironmentVariableW(L"APPDATA", buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH || steamId == 0) {
        return std::filesystem::path();
    }
    return std::filesystem::path(buffer) / L"CsgoProject" /
           (L"video_accounts_" + std::to_wstring(steamId) + L".dat");
}

// Locked with Windows (DPAPI): only this Windows account on this PC can read it.
Accounts load_accounts(unsigned long long steamId)
{
    Accounts accounts;
    const std::filesystem::path path = accounts_file(steamId);
    if (path.empty()) {
        return accounts;
    }
    std::lock_guard<std::mutex> lock(g_fileMutex);
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return accounts;
    }
    const std::string sealed((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    DATA_BLOB input{static_cast<DWORD>(sealed.size()), reinterpret_cast<BYTE*>(const_cast<char*>(sealed.data()))};
    DATA_BLOB output{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        log_warn("core", "video upload: the saved accounts could not be opened, so they were ignored");
        return accounts;
    }
    const std::string text(reinterpret_cast<const char*>(output.pbData), output.cbData);
    SecureZeroMemory(output.pbData, output.cbData);
    LocalFree(output.pbData);
    std::string parseError;
    const json::Value root = json::parse(text, parseError);
    if (parseError.empty() && root.is_object()) {
        accounts.site[0] = account_from(root["youtube"]);
        accounts.site[1] = account_from(root["tiktok"]);
    }
    return accounts;
}

// Saves the links to the player's video accounts on this PC.
bool save_accounts(unsigned long long steamId, const Accounts& accounts)
{
    const std::filesystem::path path = accounts_file(steamId);
    if (path.empty()) {
        return false;
    }
    json::Value root = json::Value::object();
    root.set("youtube", account_json(accounts.site[0]));
    root.set("tiktok", account_json(accounts.site[1]));
    const std::string text = root.serialize();
    DATA_BLOB input{static_cast<DWORD>(text.size()), reinterpret_cast<BYTE*>(const_cast<char*>(text.data()))};
    DATA_BLOB output{};
    if (!CryptProtectData(&input, L"CS:GO Project video accounts", nullptr, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_fileMutex);
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(output.pbData), output.cbData);
    LocalFree(output.pbData);
    return static_cast<bool>(out);
}

// -- web requests ---------------------------------------------------------

struct WebReply {
    bool answered = false;
    DWORD status = 0;
    std::string body;
    std::string location;
    std::string range;
    std::string error;
};

HINTERNET web_session()
{
    static HINTERNET session = [] {
        HINTERNET opened = WinHttpOpen(L"CsgoProjectLauncher/uploads", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                       WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (opened == nullptr) {
            opened = WinHttpOpen(L"CsgoProjectLauncher/uploads", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                 WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        }
        return opened;
    }();
    return session;
}

std::string header_value(HINTERNET request, DWORD info, const wchar_t* name)
{
    DWORD size = 0;
    WinHttpQueryHeaders(request, info, name, WINHTTP_NO_OUTPUT_BUFFER, &size, WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0) {
        return std::string();
    }
    std::wstring value(size / sizeof(wchar_t), L'\0');
    if (!WinHttpQueryHeaders(request, info, name, value.data(), &size, WINHTTP_NO_HEADER_INDEX)) {
        return std::string();
    }
    value.resize(size / sizeof(wchar_t));
    return narrow(value);
}

// One request. `headers` is a CRLF-separated block. The body is sent as is.
WebReply web_request(const wchar_t* method, const std::string& url, const std::string& headers, const char* data,
                     std::size_t size, int timeoutMs)
{
    WebReply reply;
    HINTERNET session = web_session();
    if (session == nullptr) {
        reply.error = "Windows could not start a web connection.";
        return reply;
    }
    const std::wstring wideUrl = wide(url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    wchar_t host[256] = {};
    wchar_t path[4096] = {};
    parts.lpszHostName = host;
    parts.dwHostNameLength = 256;
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = 4096;
    wchar_t extra[4096] = {};
    parts.lpszExtraInfo = extra;
    parts.dwExtraInfoLength = 4096;
    if (!WinHttpCrackUrl(wideUrl.c_str(), 0, 0, &parts)) {
        reply.error = "That web address could not be read.";
        return reply;
    }
    const std::wstring target = std::wstring(path, parts.dwUrlPathLength) + std::wstring(extra, parts.dwExtraInfoLength);
    HINTERNET connection = WinHttpConnect(session, std::wstring(host, parts.dwHostNameLength).c_str(), parts.nPort, 0);
    if (connection == nullptr) {
        reply.error = "Could not reach " + narrow(std::wstring(host, parts.dwHostNameLength)) + ".";
        return reply;
    }
    const DWORD flags = parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET request = WinHttpOpenRequest(connection, method, target.c_str(), nullptr, WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (request == nullptr) {
        WinHttpCloseHandle(connection);
        reply.error = "Windows could not make the request.";
        return reply;
    }
    WinHttpSetTimeouts(request, timeoutMs, timeoutMs, timeoutMs, timeoutMs);
    const std::wstring wideHeaders = wide(headers);
    const BOOL sent = WinHttpSendRequest(request, wideHeaders.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : wideHeaders.c_str(),
                                         wideHeaders.empty() ? 0 : static_cast<DWORD>(-1L),
                                         const_cast<char*>(data), static_cast<DWORD>(size), static_cast<DWORD>(size), 0);
    if (!sent || !WinHttpReceiveResponse(request, nullptr)) {
        reply.error = "The connection was lost (Windows error " + std::to_string(GetLastError()) + ").";
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        return reply;
    }
    reply.answered = true;
    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
    reply.status = status;
    reply.location = header_value(request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX);
    reply.range = header_value(request, WINHTTP_QUERY_CUSTOM, L"Range");
    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available) || available == 0) {
            break;
        }
        std::string chunk(available, '\0');
        DWORD read = 0;
        if (!WinHttpReadData(request, chunk.data(), available, &read) || read == 0) {
            break;
        }
        chunk.resize(read);
        reply.body += chunk;
        if (reply.body.size() > 4 * 1024 * 1024) {
            break;  // no answer here is ever this big
        }
    }
    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connection);
    return reply;
}

WebReply web_post(const std::string& url, const std::string& headers, const std::string& body, int timeoutMs = 20000)
{
    return web_request(L"POST", url, headers, body.data(), body.size(), timeoutMs);
}

json::Value parse_json(const std::string& body)
{
    std::string error;
    json::Value value = json::parse(body, error);
    return error.empty() ? value : json::Value();
}

// -- the host -------------------------------------------------------------

struct TokenAnswer {
    bool ok = false;
    std::string access;
    std::string refresh;
    long long expiresIn = 0;
    std::string openId;
    std::string error;
    bool connectAgain = false;
};

// Asks the host to finish the sign-in, because the secret key stays on the host.
TokenAnswer ask_host_for_token(const HostAccess& host, const std::string& provider, const std::string& grant,
                               const std::string& code, const std::string& verifier, const std::string& redirect,
                               const std::string& refresh)
{
    TokenAnswer answer;
    json::Value body = json::Value::object();
    body.set("steamId", std::to_string(host.steamId));
    body.set("token", host.identityToken);
    body.set("provider", provider);
    body.set("grant", grant);
    body.set("code", code);
    body.set("verifier", verifier);
    body.set("redirect", redirect);
    body.set("refresh", refresh);
    const WebReply reply =
        web_post(host.base + "/v1/stats/video_token", "Content-Type: application/json\r\n", body.serialize());
    const json::Value root = parse_json(reply.body);
    if (!reply.answered) {
        answer.error = "Could not reach the CS:GO Project host. " + reply.error;
        return answer;
    }
    if (!root.is_object()) {
        answer.error = reply.status == 404 ? "The CS:GO Project host has not been updated for uploads yet."
                                           : "The CS:GO Project host gave an answer that could not be read.";
        return answer;
    }
    if (!root["ok"].as_bool()) {
        answer.error = root["error"].as_string().empty() ? "The sign-in could not be finished." : root["error"].as_string();
        answer.connectAgain = root["connectAgain"].as_bool();
        return answer;
    }
    answer.ok = true;
    answer.access = root["accessToken"].as_string();
    answer.refresh = root["refreshToken"].as_string();
    answer.expiresIn = root["expiresIn"].as_integer(3600);
    answer.openId = root["openId"].as_string();
    return answer;
}

// A key that is good for at least the next couple of minutes, renewed
// through the host when it has run out. False, with the reason, when the
// account has to be connected again.
bool fresh_access(const HostAccess& host, const std::string& provider, Account& account, std::string& errorOut)
{
    const long long now = static_cast<long long>(std::time(nullptr));
    if (!account.access.empty() && account.expiresAt - 120 > now) {
        return true;
    }
    if (account.refresh.empty()) {
        errorOut = "Connect your account again on the Socials page.";
        return false;
    }
    const TokenAnswer answer = ask_host_for_token(host, provider, "refresh", "", "", "", account.refresh);
    if (!answer.ok) {
        errorOut = answer.connectAgain ? "Your account needs connecting again on the Socials page." : answer.error;
        if (answer.connectAgain) {
            Accounts all = load_accounts(host.steamId);
            all.site[slot(provider)] = Account();
            save_accounts(host.steamId, all);
        }
        return false;
    }
    account.access = answer.access;
    if (!answer.refresh.empty()) {
        account.refresh = answer.refresh;  // TikTok hands out a new one each time
    }
    account.expiresAt = now + answer.expiresIn;
    Accounts all = load_accounts(host.steamId);
    all.site[slot(provider)] = account;
    save_accounts(host.steamId, all);
    return true;
}

// -- signing in -----------------------------------------------------------

const char* kPageDone =
    "<!doctype html><html><head><meta charset=\"utf-8\"><title>CS:GO Project</title></head>"
    "<body style=\"background:#0b0e13;color:#fff;font-family:Segoe UI,Arial,sans-serif;text-align:center;padding-top:15vh\">"
    "<h1 style=\"font-weight:600\">You're connected</h1><p style=\"color:#9aa4b2\">You can close this tab and go back to the "
    "CS:GO Project launcher.</p></body></html>";

const char* kPageFailed =
    "<!doctype html><html><head><meta charset=\"utf-8\"><title>CS:GO Project</title></head>"
    "<body style=\"background:#0b0e13;color:#fff;font-family:Segoe UI,Arial,sans-serif;text-align:center;padding-top:15vh\">"
    "<h1 style=\"font-weight:600\">That didn't work</h1><p style=\"color:#9aa4b2\">Close this tab and press Connect in the "
    "launcher to try again.</p></body></html>";

void answer_browser(SOCKET client, int status, const char* page)
{
    const std::string body = page;
    const std::string head = "HTTP/1.1 " + std::to_string(status) + (status == 200 ? " OK" : " Not Found") +
                             "\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: " +
                             std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n";
    const std::string all = head + body;
    send(client, all.data(), static_cast<int>(all.size()), 0);
}

// Waits on the listening socket for the site to send the player back. Fills
// `query` with what came after "/callback/?". False on time out or when a
// newer connect has started.
bool wait_for_callback(SOCKET listener, const std::string& provider, int generation, std::string& query)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(kSignInSeconds);
    while (std::chrono::steady_clock::now() < deadline) {
        if (g_connectGeneration[slot(provider)].load() != generation) {
            return false;
        }
        fd_set ready;
        FD_ZERO(&ready);
        FD_SET(listener, &ready);
        timeval wait{1, 0};
        if (select(0, &ready, nullptr, nullptr, &wait) <= 0) {
            continue;
        }
        SOCKET client = accept(listener, nullptr, nullptr);
        if (client == INVALID_SOCKET) {
            continue;
        }
        DWORD timeout = 5000;
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        std::string request;
        char buffer[2048];
        while (request.find("\r\n\r\n") == std::string::npos && request.size() < 16384) {
            const int got = recv(client, buffer, sizeof(buffer), 0);
            if (got <= 0) {
                break;
            }
            request.append(buffer, static_cast<std::size_t>(got));
        }
        // "GET /callback/?code=...&state=... HTTP/1.1"
        const std::size_t space = request.find(' ');
        const std::size_t end = space == std::string::npos ? std::string::npos : request.find(' ', space + 1);
        const std::string target =
            space == std::string::npos || end == std::string::npos ? std::string() : request.substr(space + 1, end - space - 1);
        if (target.rfind("/callback/", 0) != 0) {
            answer_browser(client, 404, kPageFailed);  // the browser asking for its icon, say
            closesocket(client);
            continue;
        }
        const std::size_t mark = target.find('?');
        query = mark == std::string::npos ? std::string() : target.substr(mark + 1);
        const bool good = !query_value(query, "code").empty();
        answer_browser(client, 200, good ? kPageDone : kPageFailed);
        closesocket(client);
        return true;
    }
    return false;
}

std::string tiktok_display_name(const std::string& access)
{
    const WebReply reply = web_request(L"GET", "https://open.tiktokapis.com/v2/user/info/?fields=display_name",
                                       "Authorization: Bearer " + access + "\r\n", nullptr, 0, 15000);
    const json::Value root = parse_json(reply.body);
    return root.is_object() ? root["data"]["user"]["display_name"].as_string() : std::string();
}

// Opens the video website's sign-in page and waits for the answer.
void connect_thread(HostAccess host, std::string provider, std::string clientId, SOCKET listener, int port,
                    std::function<bool(const std::string&)> openBrowser, int generation)
{
    const std::string verifier = random_text(64, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~");
    const std::string state = random_text(32, "abcdef0123456789");
    const hashing::Digest digest = hashing::sha256(verifier);
    const std::string challenge =
        provider == "youtube" ? base64url(digest.data(), digest.size()) : hex_lower(digest.data(), digest.size());
    const std::string redirect = redirect_uri(port);
    const std::string address = authorize_url(provider, clientId, redirect, state, challenge);
    if (!openBrowser(address)) {
        closesocket(listener);
        set_connect(provider, "failed", "Your browser could not be opened.");
        return;
    }
    std::string query;
    const bool came = wait_for_callback(listener, provider, generation, query);
    closesocket(listener);
    if (g_connectGeneration[slot(provider)].load() != generation) {
        return;  // a newer connect took over
    }
    if (!came) {
        set_connect(provider, "failed", "The sign-in took too long. Press Connect to try again.");
        return;
    }
    if (query_value(query, "state") != state) {
        set_connect(provider, "failed", "The sign-in did not match. Press Connect to try again.");
        return;
    }
    const std::string code = query_value(query, "code");
    if (code.empty()) {
        const std::string why = query_value(query, "error");
        set_connect(provider, "failed",
                    why == "access_denied" ? "The sign-in was cancelled." : "The sign-in did not finish. Press Connect to try again.");
        return;
    }
    const TokenAnswer answer = ask_host_for_token(host, provider, "code", code, verifier, redirect, "");
    if (!answer.ok) {
        set_connect(provider, "failed", answer.error);
        return;
    }
    Account account;
    account.access = answer.access;
    account.refresh = answer.refresh;
    account.expiresAt = static_cast<long long>(std::time(nullptr)) + answer.expiresIn;
    account.openId = answer.openId;
    if (provider == "tiktok") {
        account.name = tiktok_display_name(account.access);
    }
    Accounts all = load_accounts(host.steamId);
    all.site[slot(provider)] = account;
    if (!save_accounts(host.steamId, all)) {
        set_connect(provider, "failed", "Connected, but it could not be saved on this PC.");
        return;
    }
    log_info("core", "video upload: " + provider + " connected");
    set_connect(provider, "done", "Connected.");
}

// -- uploading ------------------------------------------------------------

bool read_piece(std::ifstream& in, std::uint64_t first, std::uint64_t last, std::string& out)
{
    out.resize(static_cast<std::size_t>(last - first + 1));
    in.clear();
    in.seekg(static_cast<std::streamoff>(first));
    in.read(out.data(), static_cast<std::streamsize>(out.size()));
    return static_cast<std::uint64_t>(in.gcount()) == out.size();
}

std::string google_error(const std::string& body)
{
    const json::Value root = parse_json(body);
    if (!root.is_object()) {
        return std::string();
    }
    const std::string reason = root["error"]["errors"].items().empty()
                                   ? std::string()
                                   : root["error"]["errors"].items().front()["reason"].as_string();
    if (reason == "uploadLimitExceeded" || reason == "quotaExceeded") {
        return "YouTube's daily upload limit has been reached. Try again tomorrow.";
    }
    if (reason == "youtubeSignupRequired") {
        return "That Google account has no YouTube channel yet. Make one on YouTube, then try again.";
    }
    return root["error"]["message"].as_string();
}

void tell_host_clip_uploaded(const HostAccess& host, const char* site)
{
    try {
        json::Value body = json::Value::object();
        body.set("kind", "clip_upload");
        body.set("site", site);
        body.set("steamId", std::to_string(host.steamId));
        web_post(host.base + "/v1/stats/game_event", "Content-Type: application/json\r\n", body.serialize(), 8000);
    } catch (...) {
    }
}

// Sends a clip to YouTube in pieces, and goes on where it stopped.
void upload_youtube(const HostAccess& host, const UploadRequest& request)
{
    Accounts all = load_accounts(host.steamId);
    Account account = all.site[0];
    std::string why;
    if (!fresh_access(host, "youtube", account, why)) {
        set_upload("failed", why, 0);
        return;
    }
    std::error_code ec;
    const std::uint64_t size = std::filesystem::file_size(request.file, ec);
    std::ifstream in(request.file, std::ios::binary);
    if (ec || size == 0 || !in) {
        set_upload("failed", "The clip could not be read.", 0);
        return;
    }
    json::Value snippet = json::Value::object();
    snippet.set("title", youtube_text(request.title.empty() ? std::string("CS:GO Project clip") : request.title, 100));
    snippet.set("description", youtube_text(request.description, 5000));
    snippet.set("categoryId", "20");  // Gaming
    json::Value tags = json::Value::array();
    tags.push_back("CS:GO Project");
    tags.push_back("CS:GO");
    snippet.set("tags", std::move(tags));
    json::Value status = json::Value::object();
    const std::string privacy =
        request.privacy == "unlisted" || request.privacy == "private" ? request.privacy : std::string("public");
    status.set("privacyStatus", privacy);
    status.set("selfDeclaredMadeForKids", false);
    json::Value meta = json::Value::object();
    meta.set("snippet", std::move(snippet));
    meta.set("status", std::move(status));
    const std::string metaText = meta.serialize();

    const auto start_session = [&](WebReply& reply) {
        reply = web_post("https://www.googleapis.com/upload/youtube/v3/videos?uploadType=resumable&part=snippet,status",
                         "Authorization: Bearer " + account.access +
                             "\r\nContent-Type: application/json; charset=UTF-8\r\nX-Upload-Content-Length: " +
                             std::to_string(size) + "\r\nX-Upload-Content-Type: video/mp4\r\n",
                         metaText);
    };
    WebReply session;
    start_session(session);
    if (session.status == 401) {
        account.expiresAt = 0;
        if (!fresh_access(host, "youtube", account, why)) {
            set_upload("failed", why, 0);
            return;
        }
        start_session(session);
    }
    if (!session.answered || session.status != 200 || session.location.empty()) {
        const std::string google = google_error(session.body);
        set_upload("failed", google.empty() ? "YouTube would not start the upload. " + session.error : google, 0);
        return;
    }
    std::uint64_t sent = 0;
    int failures = 0;
    std::string piece;
    while (true) {
        const std::uint64_t last = std::min(size, sent + kYouTubeChunk) - 1;
        if (!read_piece(in, sent, last, piece)) {
            set_upload("failed", "The clip could not be read.", 0);
            return;
        }
        const WebReply reply =
            web_request(L"PUT", session.location,
                        "Content-Type: video/mp4\r\nContent-Range: bytes " + std::to_string(sent) + "-" +
                            std::to_string(last) + "/" + std::to_string(size) + "\r\n",
                        piece.data(), piece.size(), 120000);
        if (reply.status == 200 || reply.status == 201) {
            const json::Value video = parse_json(reply.body);
            const std::string id = video.is_object() ? video["id"].as_string() : std::string();
            const std::string channel = video.is_object() ? video["snippet"]["channelTitle"].as_string() : std::string();
            if (!channel.empty() && channel != account.name) {
                Accounts again = load_accounts(host.steamId);
                again.site[0].name = channel;
                save_accounts(host.steamId, again);
            }
            const std::string shown = video.is_object() ? video["status"]["privacyStatus"].as_string() : privacy;
            set_upload("done",
                       shown == "private" && privacy != "private"
                           ? "Uploaded. YouTube has it as private for now, so only you can see it."
                           : "Uploaded to YouTube.",
                       100, id.empty() ? std::string() : "https://youtu.be/" + id);
            tell_host_clip_uploaded(host, "youtube");
            return;
        }
        if (reply.status == 308) {
            // "Range: bytes=0-N" is what YouTube has. Carry on after it.
            const std::size_t dash = reply.range.rfind('-');
            sent = dash == std::string::npos ? last + 1 : std::stoull(reply.range.substr(dash + 1)) + 1;
            failures = 0;
            set_upload("uploading", "Uploading to YouTube...", static_cast<int>(sent * 100 / size));
            continue;
        }
        if ((!reply.answered || reply.status >= 500) && ++failures <= 5) {
            std::this_thread::sleep_for(std::chrono::seconds(2 * failures));
            continue;  // the same piece again
        }
        const std::string google = google_error(reply.body);
        set_upload("failed", google.empty() ? "The upload to YouTube stopped. " + reply.error : google,
                   static_cast<int>(sent * 100 / size));
        return;
    }
}

std::string tiktok_error(const json::Value& root)
{
    const std::string code = root.is_object() ? root["error"]["code"].as_string() : std::string();
    if (code == "spam_risk_too_many_pending_share") {
        return "You already have 5 clips waiting in your TikTok inbox. Post or delete them in TikTok first.";
    }
    if (code == "spam_risk_user_banned_from_posting") {
        return "TikTok isn't letting this account post at the moment.";
    }
    if (code == "rate_limit_exceeded") {
        return "TikTok says to slow down. Try again in a minute.";
    }
    if (code == "access_token_invalid" || code == "scope_not_authorized") {
        return "Your TikTok needs connecting again on the Socials page.";
    }
    const std::string message = root.is_object() ? root["error"]["message"].as_string() : std::string();
    return message.empty() ? "TikTok would not take the clip." : "TikTok said: " + message;
}

// Sends a clip to TikTok.
void upload_tiktok(const HostAccess& host, const UploadRequest& request)
{
    Accounts all = load_accounts(host.steamId);
    Account account = all.site[1];
    std::string why;
    if (!fresh_access(host, "tiktok", account, why)) {
        set_upload("failed", why, 0);
        return;
    }
    std::error_code ec;
    const std::uint64_t size = std::filesystem::file_size(request.file, ec);
    std::ifstream in(request.file, std::ios::binary);
    if (ec || size == 0 || !in) {
        set_upload("failed", "The clip could not be read.", 0);
        return;
    }
    const ChunkPlan plan = tiktok_chunk_plan(size);
    json::Value source = json::Value::object();
    source.set("source", "FILE_UPLOAD");
    source.set("video_size", static_cast<long long>(size));
    source.set("chunk_size", static_cast<long long>(plan.chunkSize));
    source.set("total_chunk_count", static_cast<long long>(plan.count));
    json::Value body = json::Value::object();
    body.set("source_info", std::move(source));
    const std::string auth = "Authorization: Bearer " + account.access + "\r\n";
    const WebReply init = web_post("https://open.tiktokapis.com/v2/post/publish/inbox/video/init/",
                                   auth + "Content-Type: application/json; charset=UTF-8\r\n", body.serialize());
    const json::Value started = parse_json(init.body);
    const std::string uploadUrl = started.is_object() ? started["data"]["upload_url"].as_string() : std::string();
    const std::string publishId = started.is_object() ? started["data"]["publish_id"].as_string() : std::string();
    if (!init.answered || uploadUrl.empty() || publishId.empty()) {
        set_upload("failed", init.answered ? tiktok_error(started) : "Could not reach TikTok. " + init.error, 0);
        return;
    }
    std::string piece;
    for (std::uint64_t index = 0; index < plan.count; ++index) {
        std::uint64_t first = 0;
        std::uint64_t last = 0;
        tiktok_chunk_range(plan, size, index, first, last);
        if (!read_piece(in, first, last, piece)) {
            set_upload("failed", "The clip could not be read.", 0);
            return;
        }
        WebReply reply;
        for (int attempt = 0; attempt < 4; ++attempt) {
            reply = web_request(L"PUT", uploadUrl,
                                "Content-Type: video/mp4\r\nContent-Range: bytes " + std::to_string(first) + "-" +
                                    std::to_string(last) + "/" + std::to_string(size) + "\r\n",
                                piece.data(), piece.size(), 120000);
            if (reply.answered && reply.status < 500) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::seconds(2 * (attempt + 1)));
        }
        if (reply.status != 206 && reply.status != 201 && reply.status != 200) {
            set_upload("failed",
                       reply.status == 403 ? "The upload to TikTok took too long. Try again."
                                           : "The upload to TikTok stopped. " + reply.error,
                       static_cast<int>(first * 100 / size));
            return;
        }
        set_upload("uploading", "Sending to TikTok...", static_cast<int>((last + 1) * 100 / size));
    }
    set_upload("processing", "TikTok is getting your clip ready...", 100);
    json::Value ask = json::Value::object();
    ask.set("publish_id", publishId);
    const std::string askText = ask.serialize();
    for (int round = 0; round < 100; ++round) {
        std::this_thread::sleep_for(std::chrono::seconds(3));
        const WebReply reply = web_post("https://open.tiktokapis.com/v2/post/publish/status/fetch/",
                                        auth + "Content-Type: application/json; charset=UTF-8\r\n", askText);
        const json::Value root = parse_json(reply.body);
        const std::string status = root.is_object() ? root["data"]["status"].as_string() : std::string();
        if (status == "SEND_TO_USER_INBOX" || status == "PUBLISH_COMPLETE") {
            set_upload("done",
                       "Sent to your TikTok inbox. Open TikTok and tap the notification to add your caption and post it.",
                       100);
            tell_host_clip_uploaded(host, "tiktok");
            return;
        }
        if (status == "FAILED") {
            const std::string reason = root["data"]["fail_reason"].as_string();
            set_upload("failed", reason.empty() ? "TikTok could not use the clip." : "TikTok could not use the clip (" + reason + ").",
                       100);
            return;
        }
    }
    set_upload("done", "Sent to TikTok. It should reach your TikTok inbox shortly.", 100);
    tell_host_clip_uploaded(host, "tiktok");
}

#endif  // _WIN32

}  // namespace

// Which sites the host has app keys for. The ids are public (they appear in the
// sign-in address); empty means that site is not set up yet.
bool host_config(const HostAccess& host, std::string& youtubeIdOut, std::string& tiktokKeyOut, std::string& errorOut)
{
    youtubeIdOut.clear();
    tiktokKeyOut.clear();
    errorOut.clear();
#ifdef _WIN32
    if (host.base.empty()) {
        errorOut = "No CS:GO Project host is set.";
        return false;
    }
    const WebReply reply = web_request(L"GET", host.base + "/v1/stats/video_config", std::string(), nullptr, 0, 8000);
    const json::Value root = parse_json(reply.body);
    if (!reply.answered || !root.is_object()) {
        errorOut = reply.answered ? "The CS:GO Project host has not been updated for uploads yet."
                                  : "Could not reach the CS:GO Project host.";
        return false;
    }
    youtubeIdOut = root["youtube"].as_string();
    tiktokKeyOut = root["tiktok"].as_string();
    return true;
#else
    (void)host;
    errorOut = "Uploads only work on Windows.";
    return false;
#endif
}

AccountInfo account(unsigned long long steamId, const std::string& provider)
{
    AccountInfo info;
#ifdef _WIN32
    const Accounts all = load_accounts(steamId);
    const Account& one = all.site[slot(provider)];
    info.connected = !one.refresh.empty();
    info.name = one.name;
#else
    (void)steamId;
    (void)provider;
#endif
    return info;
}

// Opens the site's sign-in page with `openBrowser` and waits (up to five
// minutes) for the player to finish. False, with the reason, when it could not
// even start.
bool start_connect(const HostAccess& host, const std::string& provider,
                   const std::function<bool(const std::string&)>& openBrowser, std::string& errorOut)
{
    errorOut.clear();
    if (!provider_ok(provider)) {
        errorOut = "That site can't be connected.";
        return false;
    }
#ifdef _WIN32
    if (host.steamId == 0 || host.identityToken.empty()) {
        errorOut = "Still signing in. Try again in a moment.";
        return false;
    }
    std::string youtubeId;
    std::string tiktokKey;
    if (!host_config(host, youtubeId, tiktokKey, errorOut)) {
        return false;
    }
    const std::string clientId = provider == "youtube" ? youtubeId : tiktokKey;
    if (clientId.empty()) {
        errorOut = provider == "youtube" ? "YouTube uploads are not set up yet." : "TikTok uploads are not set up yet.";
        return false;
    }
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) {
        errorOut = "Windows would not let the launcher listen for the sign-in.";
        return false;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    int length = sizeof(address);
    if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 || listen(listener, 4) != 0 ||
        getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
        closesocket(listener);
        errorOut = "Windows would not let the launcher listen for the sign-in.";
        return false;
    }
    const int port = ntohs(address.sin_port);
    const int generation = ++g_connectGeneration[slot(provider)];
    set_connect(provider, "waiting", "Finish signing in in your browser.");
    std::thread(connect_thread, host, provider, clientId, listener, port, openBrowser, generation).detach();
    return true;
#else
    (void)host;
    (void)openBrowser;
    errorOut = "Uploads only work on Windows.";
    return false;
#endif
}

ConnectStatus connect_status(const std::string& provider)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_connect[slot(provider)];
}

// Forgets the key on this PC (and tells Google to drop it).
void disconnect(unsigned long long steamId, const std::string& provider)
{
#ifdef _WIN32
    Accounts all = load_accounts(steamId);
    Account& one = all.site[slot(provider)];
    if (provider == "youtube" && !one.refresh.empty()) {
        const std::string token = one.refresh;
        std::thread([token] {
            web_post("https://oauth2.googleapis.com/revoke", "Content-Type: application/x-www-form-urlencoded\r\n",
                     "token=" + url_encode(token), 10000);
        }).detach();
    }
    one = Account();
    save_accounts(steamId, all);
    set_connect(provider, "idle", std::string());
#else
    (void)steamId;
    (void)provider;
#endif
}

// Starts sending a clip.
bool start_upload(const HostAccess& host, const UploadRequest& request, std::string& errorOut)
{
    errorOut.clear();
    if (!provider_ok(request.provider)) {
        errorOut = "That site can't be uploaded to.";
        return false;
    }
#ifdef _WIN32
    if (!account(host.steamId, request.provider).connected) {
        errorOut = "Connect your account on the Socials page first.";
        return false;
    }
    if (g_uploading.exchange(true)) {
        errorOut = "Another clip is uploading. Wait for it to finish.";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_upload = UploadStatus();
        g_upload.state = "uploading";
        g_upload.provider = request.provider;
        g_upload.file = request.file.filename().u8string();
        g_upload.message = request.provider == "youtube" ? "Uploading to YouTube..." : "Sending to TikTok...";
    }
    std::thread([host, request] {
        try {
            if (request.provider == "youtube") {
                upload_youtube(host, request);
            } else {
                upload_tiktok(host, request);
            }
        } catch (...) {
            set_upload("failed", "Something went wrong during the upload.", 0);
        }
        g_uploading = false;
    }).detach();
    return true;
#else
    (void)host;
    errorOut = "Uploads only work on Windows.";
    return false;
#endif
}

UploadStatus upload_status()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_upload;
}

}  // namespace video_upload
}  // namespace cs
