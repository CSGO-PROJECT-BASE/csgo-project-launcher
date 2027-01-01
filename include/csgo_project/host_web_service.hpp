#pragma once

// ---------------------------------------------------------------------------
// The host's own web pages: signing in through Steam for the launcher, and the
// question to the website's skin database.
//
// Signing in: the launcher opens /v1/signin in the player's browser with a
// challenge and the port it listens on. Steam proves which account it is, and
// the browser takes a short code back to the launcher on this PC only. The
// launcher shows the code and the secret behind the challenge to the host
// (check_launcher_proof), so a code somebody else sees is worth nothing.
// ---------------------------------------------------------------------------

#include "csgo_project/join_waiting_room.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/steam_question_pace.hpp"

#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cs {

struct WebRequest {
    std::string method;
    std::string path;
    std::string query;   // without the '?'
    std::string peer;    // the caller's address, for the sign-in limit
    std::string cookie;  // the Cookie header
};

struct WebReply {
    int status = 200;
    std::string contentType = "application/json";
    std::string location;  // set: a redirect (302) to this address
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
};

// What this service needs from the rest of the host.
class WebBackend {
public:
    virtual ~WebBackend() = default;
    // Steam's check_authentication. False when Steam did not answer; retryable
    // when asking once more makes sense.
    virtual bool steam_check_authentication(const std::string& url, const std::string& formBody, std::string& bodyOut,
                                            bool& retryable) = 0;
    virtual void website_get(const std::string& url, const std::string& headers, int& statusOut,
                             std::string& bodyOut) = 0;
};

class HostWebService {
public:
    using Logger = std::function<void(const std::string&)>;

    HostWebService() = default;
    HostWebService(const HostWebService&) = delete;
    HostWebService& operator=(const HostWebService&) = delete;

    // Reads csgo_project_web.cfg, and writes one with empty settings when there is none.
    void configure(const std::filesystem::path& configDirectory);
    void set_logger(Logger logger);
    // nullptr when the host services stop.
    void set_backend(std::shared_ptr<WebBackend> backend);
    WebReply handle(const WebRequest& request);

    enum class LauncherProof { Good, Expired, WrongAccount };
    // `use` spends the code; without it the code can be shown again for a while.
    LauncherProof check_launcher_proof(unsigned long long steamId, const std::string& code,
                                       const std::string& verifier, bool use);

    struct Settings {
        std::string publicUrl;
        std::string steamOpenIdUrl = "https://steamcommunity.com/openid/login";
        std::string websiteUrl;
        std::string gatewayToken;
    };
    Settings settings() const;

    static std::string sha256_hex(const std::string& data);
    static std::string base64url(const std::string& bytes);
    static std::string sha256_base64url(const std::string& data);
    static std::string url_encode(const std::string& value);
    static std::string url_decode(const std::string& value);
    static std::map<std::string, std::string> parse_query(const std::string& query);
    static bool is_valid_challenge(const std::string& text);
    static std::string random_hex(std::size_t bytes);

    static bool is_webdb_path(const std::string& path);
    struct WebDatabaseAnswer {
        std::string code;   // empty: it worked
        std::string error;
        json::Value data;
    };
    WebDatabaseAnswer ask_website_database(unsigned long long steamId, const std::string& path,
                                           const json::Value& query, long long now);

private:
    struct PendingSignIn {
        std::string challenge;
        long long createdAt = 0;
        int launcherPort = 0;
        std::string base;     // the address Steam sends this browser back to
        std::string browser;  // only the browser that saw our page may finish it
    };
    struct IssuedCode {
        unsigned long long steamId = 0;
        std::string challenge;
        long long createdAt = 0;
        long long shownAt = 0;  // when it was first brought back
    };

    WebReply route_signin_start(const WebRequest& request);
    WebReply route_signin_return(const WebRequest& request);
    WebReply finish_launcher_signin(const std::map<std::string, std::string>& query, const std::string& state,
                                    const std::string& base, const std::string& challenge, const std::string& peer,
                                    int port, long long now);
    bool steam_form_right(const std::map<std::string, std::string>& query, const std::string& state,
                          const std::string& base, unsigned long long& steamIdOut, std::string& errorOut);
    bool steam_assertion_valid(const std::map<std::string, std::string>& query, const std::string& state,
                               const std::string& base, const std::string& peer, unsigned long long& steamIdOut,
                               std::string& errorOut);
    bool allow_signin_from(const std::string& peer, long long now);
    void log(const std::string& line) const;

    steam_question::Pace steamPace_;
    join_waiting_room::Crowd steamCrowd_;

    mutable std::mutex mutex_;  // everything down to signinRate_
    Settings settings_;
    Logger logger_;
    std::unordered_map<std::string, PendingSignIn> pending_;  // by state
    std::deque<std::string> pendingOrder_;
    std::unordered_map<std::string, std::pair<long long, int>> signinRate_;  // peer -> window start, count
    std::mutex launcherCodesMutex_;
    std::unordered_map<std::string, IssuedCode> launcherCodes_;

    mutable std::mutex backendMutex_;
    std::shared_ptr<WebBackend> backend_;

    struct WebAnswer {
        long long until = 0;
        std::string body;
    };
    std::mutex webMutex_;
    std::unordered_map<std::string, WebAnswer> webCache_;
    std::size_t webCacheBytes_ = 0;
    std::unordered_map<unsigned long long, long long> webAllowedUntil_;
    void keep_web_answer_locked(const std::string& key, long long until, const std::string& body, long long now);
    struct WebWaits {
        std::mutex mutex;
        std::condition_variable wake;
        bool closing = false;
        int running = 0;
    };
    std::shared_ptr<WebWaits> webWaits_ = std::make_shared<WebWaits>();
    bool ask_website(const std::shared_ptr<WebBackend>& backend, const std::string& url, const std::string& headers,
                     int& statusOut, std::string& bodyOut);
};

}  // namespace cs
