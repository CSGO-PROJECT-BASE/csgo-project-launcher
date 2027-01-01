#include "csgo_project/skin_database_host.hpp"

#include "csgo_project/app_host.hpp"
#include "csgo_project/inventory_manager.hpp"
#include "csgo_project/host_web_service.hpp"

#include <ctime>
#include <exception>
#include <map>
#include <mutex>

// The community host's side of the launcher's Skin Database page (19 Dec 2026).
// See skin_database_host.hpp.

namespace cs::skin_database_host {
namespace {

// How many launcher questions may be waiting on the website at once. Each one
// holds one of the host's connections while it waits (up to twelve seconds on
// a bad day), and those connections also carry matchmaking and inventories.
// Past this the launcher is told to try again instead, so a slow website can
// never slow a match down.
constexpr int kMaxWaiting = 12;
// One launcher asks for a page and perhaps a filter's choices at once. More
// than this at the same moment is not the page, and must not take everybody
// else's places.
constexpr int kMaxWaitingEach = 3;
std::mutex g_waitingMutex;
int g_waiting = 0;
std::map<unsigned long long, int> g_waitingEach;  // only players with a question waiting

struct WaitingSlot {
    const unsigned long long player;
    bool taken = false;
    explicit WaitingSlot(unsigned long long steamId) : player(steamId)
    {
        std::lock_guard<std::mutex> lock(g_waitingMutex);
        const auto each = g_waitingEach.find(player);
        if (g_waiting >= kMaxWaiting || (each != g_waitingEach.end() && each->second >= kMaxWaitingEach)) {
            return;
        }
        ++g_waiting;
        ++g_waitingEach[player];
        taken = true;
    }
    ~WaitingSlot()
    {
        if (!taken) {
            return;
        }
        std::lock_guard<std::mutex> lock(g_waitingMutex);
        --g_waiting;
        const auto each = g_waitingEach.find(player);
        if (--each->second == 0) {
            g_waitingEach.erase(each);
        }
    }
    WaitingSlot(const WaitingSlot&) = delete;
    WaitingSlot& operator=(const WaitingSlot&) = delete;
};

std::string line_of(const std::string& body, const std::string& key)
{
    const std::string text = "\n" + body;
    const std::size_t at = text.find("\n" + key + "=");
    if (at == std::string::npos) {
        return std::string();
    }
    const std::size_t start = at + key.size() + 2;
    const std::size_t end = text.find('\n', start);
    std::string value = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
    while (!value.empty() && value.back() == '\r') {
        value.pop_back();
    }
    return value;
}

std::string answer_lines(const HostWebService::WebDatabaseAnswer& answer)
{
    if (answer.code.empty()) {
        // One line: serialize() escapes every line break inside the JSON.
        return "ok=1\ncode=\ndata=" + answer.data.serialize() + "\n";
    }
    return "ok=1\ncode=" + answer.code + "\n";
}

}  // namespace

bool is_launcher_path(const std::string& path)
{
    return (path == "skins" || path.rfind("skins/", 0) == 0) && HostWebService::is_webdb_path(path);
}

// Passes a question of the Skin Database page on.
std::string ask(AppHost& host, unsigned long long steamId, const std::string& path, const std::string& queryJson)
{
    HostWebService::WebDatabaseAnswer refused;
    refused.code = "failed";
    if (!is_launcher_path(path) || queryJson.size() > 4096) {
        return answer_lines(refused);
    }
    json::Value query;
    if (!queryJson.empty()) {
        std::string parseError;
        query = json::parse(queryJson, parseError);
        if (!parseError.empty() || !query.is_object()) {
            return answer_lines(refused);
        }
    }
    const WaitingSlot slot(steamId);
    if (!slot.taken) {
        refused.code = "busy";
        return answer_lines(refused);
    }
    return answer_lines(host.web().ask_website_database(steamId, path, query, static_cast<long long>(std::time(nullptr))));
}

std::string handle_service_request(AppHost& host, const std::string& body)
{
    unsigned long long asker = 0;
    std::string error;
    if (!host.inventory().verify_service_sender(body, asker, error)) {
        return "ok=0\nerror=" + error + "\n";
    }
    try {
        return ask(host, asker, line_of(body, "path"), line_of(body, "query"));
    } catch (const std::exception&) {
        HostWebService::WebDatabaseAnswer failed;
        failed.code = "offline";
        return answer_lines(failed);
    }
}

}  // namespace cs::skin_database_host
