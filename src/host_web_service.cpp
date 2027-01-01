// The host's half of signing in through Steam, and its line to the website's
// skin database. See host_web_service.hpp.

#include "csgo_project/host_web_service.hpp"

#include "csgo_project/database_settings.hpp"
#include "csgo_project/sign_up_limits.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <fstream>
#include <iterator>
#include <optional>
#include <random>
#include <sstream>
#include <system_error>
#include <thread>

namespace cs {

namespace {

long long now_seconds()
{
    return static_cast<long long>(std::time(nullptr));
}

std::string trim(std::string value)
{
    const auto notSpace = [](unsigned char c) { return !std::isspace(c); };
    value.erase(value.begin(), std::find_if(value.begin(), value.end(), notSpace));
    value.erase(std::find_if(value.rbegin(), value.rend(), notSpace).base(), value.end());
    return value;
}

bool all_digits(const std::string& text, std::size_t from, std::size_t to)
{
    return to > from && std::all_of(text.begin() + static_cast<std::ptrdiff_t>(from), text.begin() + static_cast<std::ptrdiff_t>(to),
                                    [](unsigned char c) { return std::isdigit(c) != 0; });
}

bool all_digits(const std::string& text, std::size_t maxLength)
{
    return !text.empty() && text.size() <= maxLength &&
           std::all_of(text.begin(), text.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

bool same_secret(const std::string& a, const std::string& b)
{
    if (a.size() != b.size()) {
        return false;
    }
    unsigned char diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    }
    return diff == 0;
}

std::string id_text(unsigned long long id)
{
    return std::to_string(id);
}

std::string html_escape(const std::string& text)
{
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&#39;"; break;
            default: out.push_back(c);
        }
    }
    return out;
}

// A small web page with a title and a message.
std::string browser_page(const std::string& title, const std::string& message, const std::string& link,
                         const std::string& linkText)
{
    std::string page =
        "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
        "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
        "<title>" + html_escape(title) + " | CS:GO Project</title>"
        "<style>body{margin:0;min-height:100vh;display:flex;align-items:center;justify-content:center;"
        "background:#0b0e13;color:#f2f5f9;font:500 16px/1.5 Georgia,serif;padding:24px;box-sizing:border-box}"
        "main{max-width:420px;background:#141a23;border:1px solid #232b36;border-radius:14px;padding:28px}"
        "h1{font-size:22px;margin:0 0 8px}p{color:#a3aebf;margin:0 0 20px}"
        "a{display:inline-block;background:#4e82ff;color:#fff;text-decoration:none;font-weight:700;"
        "padding:12px 20px;border-radius:10px}</style></head><body><main>"
        "<h1>" + html_escape(title) + "</h1><p>" + html_escape(message) + "</p>";
    if (!link.empty()) {
        page += "<a href=\"" + html_escape(link) + "\">" + html_escape(linkText) + "</a>";
    }
    page += "</main></body></html>";
    return page;
}

WebReply html_reply(int status, const std::string& title, const std::string& message)
{
    WebReply reply;
    reply.status = status;
    reply.contentType = "text/html; charset=utf-8";
    reply.body = browser_page(title, message, std::string(), std::string());
    return reply;
}

struct Sha256 {
    std::array<std::uint32_t, 8> h{0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                                   0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    std::array<unsigned char, 64> block{};
    std::size_t used = 0;
    std::uint64_t bits = 0;

    static std::uint32_t rotr(std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

    void compress()
    {
        static const std::uint32_t k[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) | (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
                   (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) | static_cast<std::uint32_t>(block[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const std::uint32_t ch = (e & f) ^ (~e & g);
            const std::uint32_t t1 = hh + s1 + ch + k[i] + w[i];
            const std::uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t t2 = s0 + maj;
            hh = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    void update(const unsigned char* data, std::size_t size)
    {
        for (std::size_t i = 0; i < size; ++i) {
            block[used++] = data[i];
            bits += 8;
            if (used == 64) {
                compress();
                used = 0;
            }
        }
    }

    std::string finish()
    {
        const std::uint64_t totalBits = bits;
        const unsigned char one = 0x80;
        update(&one, 1);
        const unsigned char zero = 0;
        while (used != 56) {
            update(&zero, 1);
        }
        unsigned char length[8];
        for (int i = 0; i < 8; ++i) {
            length[i] = static_cast<unsigned char>(totalBits >> (56 - 8 * i));
        }
        update(length, 8);
        std::string digest(32, '\0');
        for (int i = 0; i < 8; ++i) {
            digest[i * 4] = static_cast<char>(h[i] >> 24);
            digest[i * 4 + 1] = static_cast<char>(h[i] >> 16);
            digest[i * 4 + 2] = static_cast<char>(h[i] >> 8);
            digest[i * 4 + 3] = static_cast<char>(h[i]);
        }
        return digest;
    }
};

std::string sha256_raw(const std::string& data)
{
    Sha256 hasher;
    hasher.update(reinterpret_cast<const unsigned char*>(data.data()), data.size());
    return hasher.finish();
}

std::string hex_of(const std::string& bytes)
{
    static const char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (const unsigned char c : bytes) {
        out.push_back(digits[c >> 4]);
        out.push_back(digits[c & 15]);
    }
    return out;
}


constexpr long long kPendingTtlSeconds = 15 * 60;   // browser at Steam: typing a password, a Steam Guard code
constexpr std::size_t kPendingMax = sign_up_limits::kUnfinishedSignIns;
constexpr std::size_t kCodesMax = 5000;
// A launcher's code (22 Dec 2026). The launcher brings it back within seconds,
// so it dies after two minutes: somebody who was talked into sending on the
// address of the page it was in has almost no time to be robbed with it. Once
// the launcher that started it has brought it back, it lasts long enough to
// type an invitation code.
constexpr long long kLauncherCodeTtlSeconds = 2 * 60;
constexpr long long kLauncherCodeShownSeconds = 15 * 60;
constexpr const char* kBrowserCookie = "cs_launcher_signin";
constexpr const char* kNotConfirmed = "Steam could not confirm the sign-in. Please try again.";

bool launcher_code_over(long long createdAt, long long shownAt, long long now)
{
    return shownAt != 0 ? now - shownAt >= kLauncherCodeShownSeconds : now - createdAt >= kLauncherCodeTtlSeconds;
}

std::string cookie_value(const std::string& header, const std::string& name)
{
    std::istringstream parts(header);
    std::string part;
    while (std::getline(parts, part, ';')) {
        part = trim(part);
        if (part.compare(0, name.size() + 1, name + "=") == 0) {
            return part.substr(name.size() + 1);
        }
    }
    return std::string();
}

// How long an answer is kept, by what it is: the filter choices barely
// change, results a little, one item's owners and history a little more.
long long webdb_keep_seconds(const std::string& path)
{
    const std::size_t slash = path.rfind('/');
    const std::string last = slash == std::string::npos ? path : path.substr(slash + 1);
    if (last == "collections" || last == "sources" || last == "tournaments" || last == "stickers" || last == "weapons") {
        return 600;
    }
    if (last == "owners" || last == "history") {
        return 30;
    }
    return 20;
}

// How much of the website's answers is kept. A page of results is about 50 KB
// and the longest list of choices a few hundred, so this is plenty.
constexpr std::size_t kWebCacheBytes = 16 * 1024 * 1024;
constexpr std::size_t kWebCacheAnswers = 2000;

// How long a request waits for the website: less than the ten seconds the
// host gives its requests to finish when it closes.
constexpr auto kWebsiteWait = std::chrono::seconds(9);
// Threads asking the website at once, the ones nobody waits for any more
// included. They end by themselves when the website's own time is up.
constexpr int kMaxWebsiteThreads = 32;


}  // namespace

std::string HostWebService::sha256_hex(const std::string& data)
{
    return hex_of(sha256_raw(data));
}

// Turns bytes into the base64 form used in web addresses.
std::string HostWebService::base64url(const std::string& bytes)
{
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    std::size_t i = 0;
    while (i + 3 <= bytes.size()) {
        const std::uint32_t n = (static_cast<unsigned char>(bytes[i]) << 16) |
                                (static_cast<unsigned char>(bytes[i + 1]) << 8) |
                                static_cast<unsigned char>(bytes[i + 2]);
        out.push_back(alphabet[(n >> 18) & 63]);
        out.push_back(alphabet[(n >> 12) & 63]);
        out.push_back(alphabet[(n >> 6) & 63]);
        out.push_back(alphabet[n & 63]);
        i += 3;
    }
    const std::size_t rest = bytes.size() - i;
    if (rest == 1) {
        const std::uint32_t n = static_cast<unsigned char>(bytes[i]) << 16;
        out.push_back(alphabet[(n >> 18) & 63]);
        out.push_back(alphabet[(n >> 12) & 63]);
    } else if (rest == 2) {
        const std::uint32_t n = (static_cast<unsigned char>(bytes[i]) << 16) |
                                (static_cast<unsigned char>(bytes[i + 1]) << 8);
        out.push_back(alphabet[(n >> 18) & 63]);
        out.push_back(alphabet[(n >> 12) & 63]);
        out.push_back(alphabet[(n >> 6) & 63]);
    }
    return out;  // no '=' padding, as PKCE has it
}

std::string HostWebService::sha256_base64url(const std::string& data)
{
    return base64url(sha256_raw(data));
}

std::string HostWebService::url_encode(const std::string& value)
{
    static const char digits[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size() * 3);
    for (const unsigned char c : value) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(digits[c >> 4]);
            out.push_back(digits[c & 15]);
        }
    }
    return out;
}

// Turns a web address' special signs back into letters.
std::string HostWebService::url_decode(const std::string& value)
{
    const auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    out.reserve(value.size());
    for (std::size_t i = 0; i < value.size(); ++i) {
        const char c = value[i];
        if (c == '+') {
            out.push_back(' ');
        } else if (c == '%' && i + 2 < value.size() && hex(value[i + 1]) >= 0 && hex(value[i + 2]) >= 0) {
            out.push_back(static_cast<char>(hex(value[i + 1]) * 16 + hex(value[i + 2])));
            i += 2;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

// Reads what comes after the question mark of a web address.
std::map<std::string, std::string> HostWebService::parse_query(const std::string& query)
{
    std::map<std::string, std::string> values;
    std::size_t start = 0;
    while (start <= query.size()) {
        std::size_t end = query.find('&', start);
        if (end == std::string::npos) {
            end = query.size();
        }
        const std::string pair = query.substr(start, end - start);
        if (!pair.empty()) {
            const std::size_t eq = pair.find('=');
            const std::string key = url_decode(eq == std::string::npos ? pair : pair.substr(0, eq));
            const std::string value = eq == std::string::npos ? std::string() : url_decode(pair.substr(eq + 1));
            values.emplace(key, value);  // the first one wins
        }
        if (end >= query.size()) {
            break;
        }
        start = end + 1;
    }
    return values;
}

bool HostWebService::is_valid_challenge(const std::string& text)
{
    // base64url of a sha256 is 43 characters; accept the PKCE range.
    return text.size() >= 43 && text.size() <= 128 &&
           std::all_of(text.begin(), text.end(), [](unsigned char c) {
               return std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~';
           });
}

std::string HostWebService::random_hex(std::size_t bytes)
{
    // std::random_device is the operating system's own randomness on every
    // compiler this is built with (rand_s on Windows, /dev/urandom or the
    // CPU's instruction on Linux) -- the same source the launcher's identity
    // tokens come from.
    std::random_device device;
    std::string raw;
    raw.reserve(bytes);
    while (raw.size() < bytes) {
        const unsigned int word = device();
        for (int i = 0; i < 4 && raw.size() < bytes; ++i) {
            raw.push_back(static_cast<char>((word >> (8 * i)) & 0xFF));
        }
    }
    return hex_of(raw);
}

// Reads the settings of the host's web door.
void HostWebService::configure(const std::filesystem::path& configDirectory)
{
    Settings settings;
    const std::filesystem::path file = configDirectory / "csgo_project_web.cfg";
    std::error_code ignored;
    if (!std::filesystem::exists(file, ignored)) {
        std::ofstream out(file, std::ios::binary);
        if (out) {
            out << "# How players' browsers reach this host, and where the website is.\n"
                   "#\n"
                   "# public_url is where players reach this host over HTTPS. Steam sends the\n"
                   "# browser back there after signing in. No slash at the end.\n"
                   "# website_url is the website, for the Skin Database page in the launcher.\n"
                   "# gateway_token is a secret of your own, 32 letters and digits or more. Put\n"
                   "# the same one in the website's .env as GATEWAY_TOKEN.\n"
                   "public_url=\n"
                   "website_url=\n"
                   "gateway_token=\n";
        }
    }
    std::ifstream in(file, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        const std::size_t eq = line.find('=');
        if (line.empty() || line[0] == '#' || eq == std::string::npos) {
            continue;
        }
        const std::string key = trim(line.substr(0, eq));
        std::string value = trim(line.substr(eq + 1));
        if (key == "gateway_token") {
            settings.gatewayToken = value.size() >= 32 && value.size() <= 200 ? value : std::string();
            continue;
        }
        while (!value.empty() && value.back() == '/') {
            value.pop_back();
        }
        if (key == "public_url") {
            settings.publicUrl = value;
        } else if (key == "website_url" && value.rfind("https://", 0) == 0) {
            settings.websiteUrl = value;
        }
    }
    bool safe = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        settings_ = settings;
        safe = settings_.publicUrl.rfind("https://", 0) == 0;
    }
    if (!safe) {
        log("public_url in csgo_project_web.cfg is not an https:// address, so nobody can sign in through Steam yet.");
    }
}

void HostWebService::set_logger(Logger logger)
{
    std::lock_guard<std::mutex> lock(mutex_);
    logger_ = std::move(logger);
}

void HostWebService::set_backend(std::shared_ptr<WebBackend> backend)
{
    // No backend means the host is closing: nothing waits for the website then.
    {
        std::lock_guard<std::mutex> lock(webWaits_->mutex);
        webWaits_->closing = backend == nullptr;
    }
    webWaits_->wake.notify_all();
    std::lock_guard<std::mutex> lock(backendMutex_);
    backend_ = std::move(backend);
}

HostWebService::Settings HostWebService::settings() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return settings_;
}

void HostWebService::log(const std::string& line) const
{
    if (logger_) {
        logger_("[mobile] " + line);
    }
}

// Every web request comes in here and goes to the right page.
WebReply HostWebService::handle(const WebRequest& request)
{
    try {
        {
            std::lock_guard<std::mutex> lock(backendMutex_);
            if (!backend_) {
                return html_reply(503, "Not ready", "The host is still starting. Try again in a moment.");
            }
        }
        if (request.path == "/v1/signin" && request.method == "GET") {
            return route_signin_start(request);
        }
        if (request.path == "/v1/signin/return" && request.method == "GET") {
            return route_signin_return(request);
        }
        return html_reply(404, "Not found", "There is nothing at this address.");
    } catch (const std::exception& error) {
        log(std::string("request failed: ") + error.what());
    } catch (...) {
        log("request failed with an unknown error");
    }
    return html_reply(500, "Something went wrong", "Something went wrong on the host. Please try again.");
}

bool HostWebService::allow_signin_from(const std::string& peer, long long now)
{
    // Entered with mutex_ held.
    if (signinRate_.size() > 20000) {
        signinRate_.clear();
    }
    auto& entry = signinRate_[peer];
    if (now - entry.first >= sign_up_limits::kSteamWindowSeconds) {
        entry = {now, 0};
    }
    ++entry.second;
    return entry.second <= sign_up_limits::kLauncherSignIns;
}

// Sends the browser to Steam to sign in.
WebReply HostWebService::route_signin_start(const WebRequest& request)
{
    const std::map<std::string, std::string> query = parse_query(request.query);
    const auto challenge = query.find("challenge");
    if (challenge == query.end() || !is_valid_challenge(challenge->second)) {
        return html_reply(400, "Sign-in link not recognised",
                          "Go back to the launcher and press Sign in through Steam again.");
    }
    // 22 Dec 2026: a port means the launcher started it, and the browser goes
    // back to that port on the player's own PC. Never to any other address.
    int launcherPort = 0;
    const auto port = query.find("port");
    {
        const std::string text = port == query.end() ? std::string() : port->second;
        const bool number = !text.empty() && text.size() <= 5 && text.find_first_not_of("0123456789") == std::string::npos;
        launcherPort = number ? std::atoi(text.c_str()) : 0;
        if (launcherPort < 1024 || launcherPort > 65535) {
            return html_reply(400, "Sign-in link not recognised",
                              "Go back to the launcher and press Sign in through Steam again.");
        }
    }
    const long long now = now_seconds();
    std::string state;
    std::string base;
    std::string browser;
    Settings current;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        current = settings_;
        if (!allow_signin_from(request.peer, now)) {
            return html_reply(429, "Too many sign-ins",
                              "There have been a lot of sign-ins from this connection. Wait ten minutes and try again.");
        }
        // Old unfinished sign-ins go first, then the oldest if it is still full.
        while (!pendingOrder_.empty()) {
            const auto oldest = pending_.find(pendingOrder_.front());
            if (oldest == pending_.end()) {
                pendingOrder_.pop_front();
                continue;
            }
            if (now - oldest->second.createdAt < kPendingTtlSeconds && pending_.size() < kPendingMax) {
                break;
            }
            pending_.erase(oldest);
            pendingOrder_.pop_front();
        }
        state = random_hex(24);
        // Only ever one of our own two addresses, never one the link names.
        base = current.publicUrl;
        browser = random_hex(24);
        pending_[state] = PendingSignIn{challenge->second, now, launcherPort, base, browser};
        pendingOrder_.push_back(state);
    }

    // The realm is the address's origin: scheme, host and port.
    std::string realm = base;
    const std::size_t schemeEnd = realm.find("://");
    if (schemeEnd != std::string::npos) {
        const std::size_t pathStart = realm.find('/', schemeEnd + 3);
        if (pathStart != std::string::npos) {
            realm = realm.substr(0, pathStart);
        }
    }
    const std::string returnTo = base + "/v1/signin/return?state=" + state;
    const std::string steamUrl = current.steamOpenIdUrl + "?openid.ns=" + url_encode("http://specs.openid.net/auth/2.0") +
                                 "&openid.mode=checkid_setup" + "&openid.return_to=" + url_encode(returnTo) +
                                 "&openid.realm=" + url_encode(realm) +
                                 "&openid.identity=" + url_encode("http://specs.openid.net/auth/2.0/identifier_select") +
                                 "&openid.claimed_id=" + url_encode("http://specs.openid.net/auth/2.0/identifier_select");
    // The launcher's stops here first. A link to this page can be sent to
    // anybody, and the person who presses the button is about to open THEIR
    // account to whoever made the link, if they then pass on what they see. The
    // cookie makes sure nobody is sent straight to Steam past this page.
    WebReply page;
    page.contentType = "text/html; charset=utf-8";
    page.body = browser_page(
        "Did you press Sign in through Steam?",
        "Only go on if you just pressed that button in your own CS:GO Project launcher, on this PC. If "
        "somebody sent you this link, close this page: they are trying to take your account. Never send anybody "
        "the address of a page you see after this one, whoever they say they are.",
        steamUrl, "Yes, continue to Steam");
    page.headers.emplace_back("Set-Cookie", std::string(kBrowserCookie) + "=" + browser +
                                                "; Path=/v1/signin; Max-Age=" +
                                                std::to_string(kPendingTtlSeconds) +
                                                "; HttpOnly; Secure; SameSite=Lax");
    page.headers.emplace_back("X-Frame-Options", "DENY");
    return page;
}

// Checks that Steam's answer was made for us and for this sign-in.
bool HostWebService::steam_form_right(const std::map<std::string, std::string>& query, const std::string& state,
                                     const std::string& base, unsigned long long& steamIdOut, std::string& errorOut)
{
    steamIdOut = 0;
    const auto value = [&query](const char* key) -> std::string {
        const auto found = query.find(key);
        return found == query.end() ? std::string() : found->second;
    };
    const std::string notConfirmed = kNotConfirmed;
    if (value("openid.mode") == "cancel") {
        errorOut = "The sign-in was cancelled.";
        return false;
    }
    if (value("openid.mode") != "id_res") {
        errorOut = notConfirmed;
        return false;
    }
    const Settings current = settings();

    // The answer must be one Steam made for THIS address and THIS sign-in:
    // Steam signs openid.return_to, and will happily confirm an answer it
    // made for some other website (the website's 7 Oct 2026 fix, here too).
    std::vector<std::string> signedFields;
    {
        std::string field;
        std::istringstream list(value("openid.signed"));
        while (std::getline(list, field, ',')) {
            signedFields.push_back(field);
        }
    }
    const auto isSigned = [&signedFields](const char* field) {
        return std::find(signedFields.begin(), signedFields.end(), field) != signedFields.end();
    };
    if (!isSigned("return_to") || !isSigned("claimed_id") || !isSigned("op_endpoint")) {
        errorOut = notConfirmed;
        return false;
    }
    if (value("openid.op_endpoint") != current.steamOpenIdUrl) {
        errorOut = notConfirmed;
        return false;
    }
    const std::string returnTo = value("openid.return_to");
    const std::string expectedBase = base + "/v1/signin/return";
    const std::size_t question = returnTo.find('?');
    if (question == std::string::npos || returnTo.substr(0, question) != expectedBase) {
        errorOut = notConfirmed;
        return false;
    }
    const std::map<std::string, std::string> returnQuery = parse_query(returnTo.substr(question + 1));
    const auto returnState = returnQuery.find("state");
    if (returnState == returnQuery.end() || !same_secret(returnState->second, state)) {
        errorOut = notConfirmed;
        return false;
    }
    const std::string claimed = value("openid.claimed_id");
    const std::string prefix = "https://steamcommunity.com/openid/id/";
    if (claimed.rfind(prefix, 0) != 0 || claimed.size() != prefix.size() + 17 ||
        !all_digits(claimed.substr(prefix.size()), 17)) {
        errorOut = notConfirmed;
        return false;
    }
    const std::string identity = value("openid.identity");
    if (!identity.empty() && identity != claimed) {
        errorOut = notConfirmed;
        return false;
    }

    if (!steam_question::looks_right(query)) {
        errorOut = notConfirmed;
        return false;
    }
    steamIdOut = std::strtoull(claimed.substr(prefix.size()).c_str(), nullptr, 10);
    return steamIdOut != 0;
}

// Asks Steam itself whether the answer is real.
bool HostWebService::steam_assertion_valid(const std::map<std::string, std::string>& query, const std::string& state,
                                          const std::string& base, const std::string& peer,
                                          unsigned long long& steamIdOut, std::string& errorOut)
{
    unsigned long long steamId = 0;
    steamIdOut = 0;
    if (!steam_form_right(query, state, base, steamId, errorOut)) {
        return false;
    }
    const Settings current = settings();
    // Steam confirms it (check_authentication). One retry when Steam did not
    // answer or answered with a server error; a clear "no" is never retried.
    std::string form;
    for (const auto& entry : query) {
        if (entry.first.rfind("openid.", 0) != 0) {
            continue;
        }
        if (!form.empty()) {
            form.push_back('&');
        }
        form += url_encode(entry.first) + "=" +
                url_encode(entry.first == "openid.mode" ? std::string("check_authentication") : entry.second);
    }
    std::shared_ptr<WebBackend> backend;
    {
        std::lock_guard<std::mutex> lock(backendMutex_);
        backend = backend_;
    }
    std::string answer;
    bool confirmed = false;
    for (int attempt = 1; attempt <= 2 && backend; ++attempt) {
        bool retryable = false;
        answer.clear();
        if (backend->steam_check_authentication(current.steamOpenIdUrl, form, answer, retryable)) {
            confirmed = true;
            break;
        }
        if (!retryable) {
            break;
        }
    }
    if (!confirmed) {
        errorOut = "Steam did not answer. Please try again in a moment.";
        return false;
    }
    // "is_valid:true", allowing spaces the way the website's check does.
    bool valid = false;
    {
        std::istringstream lines(answer);
        std::string line;
        while (std::getline(lines, line)) {
            std::string compact;
            for (const char c : line) {
                if (!std::isspace(static_cast<unsigned char>(c))) {
                    compact.push_back(c);
                }
            }
            if (compact == "is_valid:true") {
                valid = true;
            }
        }
    }
    if (!valid) {
        steamPace_.said_no(peer, steam_question::Pace::clock_ms());
        errorOut = kNotConfirmed;
        return false;
    }
    steamIdOut = steamId;
    return true;
}

// The browser comes back from Steam.
WebReply HostWebService::route_signin_return(const WebRequest& request)
{
    const std::map<std::string, std::string> query = parse_query(request.query);
    const auto stateEntry = query.find("state");
    const std::string state = stateEntry == query.end() ? std::string() : stateEntry->second;
    const long long now = now_seconds();
    std::string challenge;
    std::string base;
    std::string browser;
    int launcherPort = 0;
    // 30 Dec 2026: many at once wait for their turn to be asked about at Steam
    // (steam_question_pace.hpp). Only an answer that belongs to an open
    // sign-in, in the browser that started it, and has the right form takes a
    // turn. The page comes back by itself, and until then nothing is used up.
    bool asksSteam = false;
    {
        PendingSignIn open;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto pending = pending_.find(state);
            if (pending != pending_.end() && now - pending->second.createdAt < kPendingTtlSeconds) {
                open = pending->second;
            }
        }
        unsigned long long ignoredId = 0;
        std::string ignoredError;
        asksSteam = !open.challenge.empty() &&
                    !open.browser.empty() && same_secret(cookie_value(request.cookie, kBrowserCookie), open.browser) &&
                    steam_form_right(query, state, open.base, ignoredId, ignoredError);
    }
    std::optional<steam_question::Pace::Turn> turn;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto pending = pending_.find(state);
        if (pending != pending_.end() && asksSteam) {
            turn.emplace(steamPace_, request.peer, steam_question::Pace::clock_ms());
            if (!turn->in()) {
                WebReply page = html_reply(200, "Many people are signing in",
                                              "You are in line. Leave this page open, it goes on by itself in a moment.");
                page.headers.emplace_back("Refresh", std::to_string(steamCrowd_.turned_away(now) + 1));
                return page;
            }
        }
        if (pending != pending_.end()) {
            // One use, whatever happens next.
            if (now - pending->second.createdAt < kPendingTtlSeconds) {
                challenge = pending->second.challenge;
            }
            launcherPort = pending->second.launcherPort;
            base = pending->second.base;
            browser = pending->second.browser;
            pending_.erase(pending);
        }
    }
    if (browser.empty() || !same_secret(cookie_value(request.cookie, kBrowserCookie), browser)) {
        return html_reply(400, "This sign-in was not started here",
                          "If somebody sent you a link, close this page: they were trying to take your account. If "
                          "you pressed Sign in through Steam in your own launcher, press it again and let your "
                          "browser keep cookies for this site.");
    }
    return finish_launcher_signin(query, state, base, challenge, request.peer, launcherPort, now);
}

// Finishes a sign-in that the launcher started.
WebReply HostWebService::finish_launcher_signin(const std::map<std::string, std::string>& query,
                                                  const std::string& state, const std::string& base,
                                                  const std::string& challenge, const std::string& peer, int port,
                                                  long long now)
{
    if (challenge.empty()) {
        return html_reply(400, "That took too long", "Go back to the launcher and press Sign in through Steam again.");
    }
    const auto back = [port, &challenge](const std::string& rest, const std::string& title, const std::string& text) {
        WebReply reply;
        reply.status = 302;
        reply.location = "http://127.0.0.1:" + std::to_string(port) + "/steam?c=" + url_encode(challenge) + rest;
        reply.contentType = "text/html; charset=utf-8";
        reply.body = browser_page(title, text, std::string(), std::string());
        return reply;
    };
    unsigned long long steamId = 0;
    std::string error;
    if (!steam_assertion_valid(query, state, base, peer, steamId, error)) {
        return back("&error=" + url_encode(error), "Sign-in did not finish", "Go back to the launcher and try again.");
    }
    std::string code;
    {
        std::lock_guard<std::mutex> lock(launcherCodesMutex_);
        for (auto it = launcherCodes_.begin(); it != launcherCodes_.end();) {
            it = launcher_code_over(it->second.createdAt, it->second.shownAt, now) ? launcherCodes_.erase(it)
                                                                                   : std::next(it);
        }
        if (launcherCodes_.size() < kCodesMax) {
            code = random_hex(24);
            launcherCodes_[code] = IssuedCode{steamId, challenge, now};
        }
    }
    if (code.empty()) {
        return back("&error=" + url_encode("The server is busy. Please try again in a minute."), "The server is busy",
                    "Go back to the launcher and try again in a minute.");
    }
    log("launcher sign-in through Steam for " + id_text(steamId));
    return back("&code=" + code, "Signed in", "Go back to the launcher.");
}

// `use` spends the code; without it the code can be shown again for a while.
HostWebService::LauncherProof HostWebService::check_launcher_proof(unsigned long long steamId, const std::string& code,
                                                                 const std::string& verifier, bool use)
{
    const long long now = now_seconds();
    std::lock_guard<std::mutex> lock(launcherCodesMutex_);
    const auto found = launcherCodes_.find(code);
    if (code.empty() || found == launcherCodes_.end()) {
        return LauncherProof::Expired;
    }
    const IssuedCode issued = found->second;
    LauncherProof answer = LauncherProof::Good;
    if (launcher_code_over(issued.createdAt, issued.shownAt, now) || verifier.size() < 43 || verifier.size() > 128 ||
        !same_secret(sha256_base64url(verifier), issued.challenge)) {
        answer = LauncherProof::Expired;
    } else if (steamId == 0 || issued.steamId != steamId) {
        answer = LauncherProof::WrongAccount;
    }
    if (use || answer != LauncherProof::Good) {
        launcherCodes_.erase(code);
    } else if (issued.shownAt == 0) {
        found->second.shownAt = now;
    }
    return answer;
}

// Asks the website something without making everybody wait.
bool HostWebService::ask_website(const std::shared_ptr<WebBackend>& backend, const std::string& url,
                                const std::string& headers, int& statusOut, std::string& bodyOut)
{
    struct Answer {
        bool ready = false;
        int status = 0;
        std::string body;
    };
    const std::shared_ptr<WebWaits> waits = webWaits_;
    const auto answer = std::make_shared<Answer>();  // guarded by waits->mutex
    std::unique_lock<std::mutex> lock(waits->mutex);
    if (waits->closing || waits->running >= kMaxWebsiteThreads) {
        return false;
    }
    ++waits->running;
    try {
        std::thread([waits, answer, backend, url, headers]() {
            int status = 0;
            std::string body;
            try {
                backend->website_get(url, headers, status, body);
            } catch (...) {
                status = 0;
                body.clear();
            }
            {
                std::lock_guard<std::mutex> done(waits->mutex);
                answer->ready = true;
                answer->status = status;
                answer->body = std::move(body);
                --waits->running;
            }
            waits->wake.notify_all();
        }).detach();
    } catch (const std::system_error&) {
        --waits->running;
        return false;
    }
    waits->wake.wait_for(lock, kWebsiteWait, [&]() { return answer->ready || waits->closing; });
    if (!answer->ready) {
        return false;
    }
    statusOut = answer->status;
    bodyOut = std::move(answer->body);
    return true;
}

// Keeps an answer for a moment, so the same question is not asked twice.
void HostWebService::keep_web_answer_locked(const std::string& key, long long until, const std::string& body,
                                           long long now)
{
    const auto drop = [this](std::unordered_map<std::string, WebAnswer>::iterator at) {
        webCacheBytes_ -= at->first.size() + at->second.body.size();
        return webCache_.erase(at);
    };
    const std::size_t size = key.size() + body.size();
    if (const auto old = webCache_.find(key); old != webCache_.end()) {
        drop(old);
    }
    if (size > kWebCacheBytes / 4) {
        return;  // one answer must not push out all the others
    }
    const auto full = [&]() {
        return webCacheBytes_ + size > kWebCacheBytes || webCache_.size() >= kWebCacheAnswers;
    };
    if (full()) {
        for (auto it = webCache_.begin(); it != webCache_.end();) {
            it = it->second.until <= now ? drop(it) : std::next(it);
        }
    }
    while (full()) {  // still too much: the ones that run out soonest go
        drop(std::min_element(webCache_.begin(), webCache_.end(), [](const auto& left, const auto& right) {
            return left.second.until < right.second.until;
        }));
    }
    webCache_[key] = WebAnswer{until, body};
    webCacheBytes_ += size;
}

// True when this address may be asked of the website.
bool HostWebService::is_webdb_path(const std::string& path)
{
    static const std::set<std::string> fixed = {
        "skins",           "skins/collections",    "skins/sources",        "skins/tournaments", "skins/stickers",
        "exchange",        "exchange/collections", "exchange/sources",     "exchange/tournaments",
        "exchange/stickers", "exchange/weapons",
    };
    if (fixed.count(path) > 0) {
        return true;
    }
    // skins/<item id>/history
    const std::string skinsStart = "skins/";
    const std::string historyEnd = "/history";
    if (path.size() > skinsStart.size() + historyEnd.size() && path.rfind(skinsStart, 0) == 0 &&
        path.compare(path.size() - historyEnd.size(), historyEnd.size(), historyEnd) == 0 &&
        all_digits(path, skinsStart.size(), path.size() - historyEnd.size())) {
        return true;
    }
    // exchange/definitions/<definition id>/owners
    const std::string ownersStart = "exchange/definitions/";
    const std::string ownersEnd = "/owners";
    return path.size() > ownersStart.size() + ownersEnd.size() && path.rfind(ownersStart, 0) == 0 &&
           path.compare(path.size() - ownersEnd.size(), ownersEnd.size(), ownersEnd) == 0 &&
           all_digits(path, ownersStart.size(), path.size() - ownersEnd.size());
}

// Asks the website's database program for the Skin Database page.
HostWebService::WebDatabaseAnswer HostWebService::ask_website_database(unsigned long long steamId, const std::string& path,
                                                                     const json::Value& wanted, long long askedAt)
{
    const auto fail = [](const char* code, const char* message) {
        WebDatabaseAnswer failed;
        failed.code = code;
        failed.error = message;
        return failed;
    };
    if (!is_webdb_path(path)) {
        return fail("failed", "not_found");
    }
    // The search: short names and short values only, in a fixed order so the
    // same search is the same kept answer.
    std::map<std::string, std::string> query;
    for (const auto& [key, value] : wanted.members()) {
        if (key.empty() || key.size() > 24 || query.size() >= 30 ||
            !std::all_of(key.begin(), key.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; })) {
            continue;
        }
        std::string text;
        if (value.is_string()) {
            text = value.as_string();
        } else if (value.is_number()) {
            text = value.serialize();
        } else if (value.is_bool()) {
            text = value.as_bool() ? "true" : "false";
        } else {
            continue;
        }
        if (text.size() > 200) {
            continue;
        }
        query[key] = text;
    }
    std::string search;
    for (const auto& [key, value] : query) {
        if (value.empty()) {
            continue;
        }
        search += (search.empty() ? "?" : "&") + url_encode(key) + "=" + url_encode(value);
    }

    std::string websiteUrl;
    std::string token;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        websiteUrl = settings_.websiteUrl;
        token = settings_.gatewayToken;
    }
    if (websiteUrl.empty() || token.empty()) {
        return fail("not_set_up", "The skin database is not set up on the server yet.");
    }
    const std::string cacheKey = path + search;
    const long long now = askedAt > 0 ? askedAt : static_cast<long long>(std::time(nullptr));

    std::string body;
    {
        std::lock_guard<std::mutex> lock(webMutex_);
        const auto allowed = webAllowedUntil_.find(steamId);
        const auto kept = webCache_.find(cacheKey);
        if (allowed != webAllowedUntil_.end() && allowed->second > now && kept != webCache_.end() &&
            kept->second.until > now) {
            body = kept->second.body;
        }
    }
    if (body.empty()) {
        std::shared_ptr<WebBackend> backend;
        {
            std::lock_guard<std::mutex> lock(backendMutex_);
            backend = backend_;
        }
        if (!backend) {
            return fail("offline", "The skin database could not be reached. Try again in a moment.");
        }
        int status = 0;
        std::string answer;
        ask_website(backend, websiteUrl + "/api/gateway/" + path + search,
                    "Authorization: Bearer " + token + "\r\nX-CS-Steam-Id: " + std::to_string(steamId) +
                        "\r\nAccept: application/json\r\n",
                    status, answer);  // no answer in time leaves status 0: offline, below
        if (status == 401) {
            log("the website refused the skin database secret. gateway_token in "
                "csgo_project_web.cfg and GATEWAY_TOKEN in the website's .env must be the same.");
            return fail("not_set_up", "The skin database is not set up on the server yet.");
        }
        if (status == 403) {
            return fail("not_listed", "Your account is not on the website's player list yet, so the skin database is closed to it.");
        }
        if (status == 404) {
            const bool oneItem = path.size() > 8 && (path.compare(path.size() - 7, 7, "/owners") == 0 ||
                                                     path.compare(path.size() - 8, 8, "/history") == 0);
            return oneItem ? fail("gone", "That item was not found.")
                           : fail("not_set_up", "The skin database is not set up on the server yet.");
        }
        if (status == 429) {
            return fail("busy", "That is a lot of searching. Wait a minute, then try again.");
        }
        if (status != 200 || answer.empty() || answer.size() > 4 * 1024 * 1024) {
            if (status != 0) {
                log("skin database: the website answered with " + std::to_string(status) + " for " + path);
            }
            return fail("offline", "The skin database could not be reached. Try again in a moment.");
        }
        body = std::move(answer);
        std::lock_guard<std::mutex> lock(webMutex_);
        webAllowedUntil_[steamId] = now + 3600;
        keep_web_answer_locked(cacheKey, now + webdb_keep_seconds(path), body, now);
    }
    std::string parseError;
    json::Value data = json::parse(body, parseError);
    if (!parseError.empty() || !data.is_object()) {
        return fail("offline", "The skin database could not be reached. Try again in a moment.");
    }
    WebDatabaseAnswer result;
    result.data = std::move(data);
    return result;
}

}  // namespace cs
