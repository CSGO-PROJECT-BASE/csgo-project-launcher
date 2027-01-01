// ---------------------------------------------------------------------------
// host_runtime -- implementation. See host_runtime.hpp for why it exists.
// ---------------------------------------------------------------------------

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include "csgo_project/ban_answer_rules.hpp"
#include "csgo_project/bot_messages_rules.hpp"
#include "csgo_project/coach_access.hpp"
#include "csgo_project/cup_extras.hpp"
#include "csgo_project/cup_gift_answer.hpp"
#include "csgo_project/cup_rules.hpp"
#include "csgo_project/disk_space.hpp"
#include "csgo_project/database_manager.hpp"
#include "csgo_project/database_settings.hpp"
#include "csgo_project/host_health.hpp"
#include "csgo_project/host_market_prices.hpp"
#include "csgo_project/host_shop_prices.hpp"
#include "csgo_project/host_runtime.hpp"

#include "csgo_project/mint_service.hpp"

#include "csgo_project/app_host.hpp"
#include "csgo_project/coordinator_bootstrap.hpp"
#include "csgo_project/discord_link_host.hpp"
#include "csgo_project/join_bot_line.hpp"
#include "csgo_project/join_launcher_host.hpp"
#include "csgo_project/inventory_repository.hpp"
#include "csgo_project/inventory_pricing.hpp"
#include "csgo_project/launcher_log.hpp"
#include "csgo_project/team_rewards.hpp"
#include "csgo_project/http_client.hpp"
#include "csgo_project/item_images.hpp"
#include "csgo_project/host_web_service.hpp"
#include "csgo_project/skin_database_host.hpp"
#include "csgo_project/web_items.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/video_upload_rules.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <ctime>
#include <unordered_map>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <memory>
#include <mutex>
#include <random>
#include <fstream>
#include <filesystem>
#include <sstream>
#include <thread>
#include <vector>

namespace cs {
namespace {

std::atomic<bool> g_headless{false};
std::atomic<bool> g_hostUi{false};
std::atomic<bool> g_hostHasPort{false};
std::atomic<bool> g_servicesInstalled{false};

// Hosted-service outcome counters. A request that answered "ok=0" is an error
// the CLIENT saw, which is the number that matters: a host whose invsvc_err
// climbs while invsvc_ok does not is broken from where the players stand,
// however healthy it looks from the console.
std::atomic<unsigned long long> g_serviceOk{0};
std::atomic<unsigned long long> g_serviceErr{0};

// Set by the console control handler; the headless main parks on this.
std::mutex g_shutdownMutex;
std::condition_variable g_shutdownWake;
std::atomic<bool> g_shutdownRequested{false};
// The headless host, while it runs: its time for closing starts when it is asked to.
std::mutex g_closingHostMutex;
AppHost* g_closingHost = nullptr;

void console_write(const std::string& line)
{
    std::fputs((line + "\n").c_str(), stdout);
    std::fflush(stdout);
}

// Attaches to the parent console when started from one, otherwise makes a new
// one. A GUI-subsystem binary has no stdio by default, so without this
// --headless would run completely mute -- and "mute" on a VPS is the same as
// "did not start" to whoever is watching.
void ensure_console()
{
    if (!AttachConsole(ATTACH_PARENT_PROCESS) && !AllocConsole()) {
        return;
    }
    FILE* stream = nullptr;
    freopen_s(&stream, "CONOUT$", "w", stdout);
    freopen_s(&stream, "CONOUT$", "w", stderr);
    freopen_s(&stream, "CONIN$", "r", stdin);
}

// Windows wants to stop the host: saves everything first.
BOOL WINAPI console_ctrl_handler(DWORD signal)
{
    switch (signal) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
    case CTRL_CLOSE_EVENT:
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT:
        g_shutdownRequested.store(true);
        {
            // 23 Dec 2026: from here and not from when the main thread notices,
            // which can be after minutes of connecting to the database.
            std::lock_guard<std::mutex> lock(g_closingHostMutex);
            if (g_closingHost != nullptr) {
                g_closingHost->start_closing_limit();
            }
        }
        // 7 Oct 2026: the lock is taken and let go before the wake-up, so it
        // cannot land in the gap between the main thread testing the flag and
        // going to sleep (Ctrl+C would then do nothing until pressed again).
        {
            std::lock_guard<std::mutex> lock(g_shutdownMutex);
        }
        g_shutdownWake.notify_all();
        // TRUE = handled. For CTRL_CLOSE/LOGOFF/SHUTDOWN Windows gives us only
        // a few seconds before it kills the process anyway, which is why the
        // shutdown path below drains rather than doing anything slow.
        return TRUE;
    default:
        return FALSE;
    }
}

}  // namespace

bool headless_mode()
{
    return g_headless.load();
}

void set_headless_mode(bool headless)
{
    g_headless.store(headless);
}

bool host_ui_mode()
{
    return g_hostUi.load();
}

void set_host_ui_mode(bool enabled)
{
    g_hostUi.store(enabled);
}

bool host_has_port()
{
    return g_hostHasPort.load();
}

void set_host_has_port(bool has)
{
    g_hostHasPort.store(has);
}

void say_in_host_console(const std::string& message)
{
    ensure_console();
    console_write(message);
}

void report_fatal_startup_error(const std::string& title, const std::string& message)
{
    log_error("startup", title + ": " + message);
    if (headless_mode()) {
        console_write("ERROR: " + title + " - " + message);
        return;
    }
    MessageBoxA(nullptr, message.c_str(), title.c_str(), MB_OK | MB_ICONERROR);
}

// One "key=value" line out of a matchmaking request body ("" when absent).
// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::string body_line(const std::string& body, const std::string& key)
{
    const std::string needle = key + "=";
    // 7 Oct 2026: whether the key was found at the very start is remembered
    // on its own. It used to be worked out again from the position, which is
    // also 0 when the body BEGINS with an empty line and the key is on the
    // second one, and the value was then read from one character too early.
    const bool atStart = body.rfind(needle, 0) == 0;
    const std::size_t at = atStart ? 0 : body.find("\n" + needle);
    if (at == std::string::npos) {
        return std::string();
    }
    const std::size_t valueStart = (atStart ? 0 : at + 1) + needle.size();
    const std::size_t lineEnd = body.find('\n', valueStart);
    std::string value = body.substr(valueStart, lineEnd == std::string::npos ? std::string::npos : lineEnd - valueStart);
    if (!value.empty() && value.back() == '\r') {
        value.pop_back();
    }
    return value;
}

// The same body with every line whose key is in `keys` removed.
std::string strip_body_lines(const std::string& body, const std::vector<std::string>& keys)
{
    std::string out;
    std::size_t cursor = 0;
    while (cursor < body.size()) {
        const std::size_t lineEnd = body.find('\n', cursor);
        const std::string line = body.substr(cursor, lineEnd == std::string::npos ? std::string::npos : lineEnd - cursor);
        bool drop = false;
        // 7 Oct 2026: the key is compared the way the matchmaking service
        // reads it (parse_kv_lines: spaces, tabs and \r around the key are
        // ignored). Only lines that began exactly "teamId=" were dropped
        // before, so a request with " teamId=5" or "teamId =5" kept its line
        // and the service still read it as a team id: a party of five could
        // queue as any team, with any points, without the roster check.
        std::string lineKey;
        {
            const std::size_t first = line.find_first_not_of(" \t\r");
            const std::size_t equals = line.find('=');
            if (first != std::string::npos && equals != std::string::npos && equals >= first) {
                lineKey = line.substr(first, equals - first);
                while (!lineKey.empty() && (lineKey.back() == ' ' || lineKey.back() == '\t' || lineKey.back() == '\r')) {
                    lineKey.pop_back();
                }
            }
        }
        for (const std::string& key : keys) {
            if (line.rfind(key + "=", 0) == 0 || (!lineKey.empty() && lineKey == key)) {
                drop = true;
            }
        }
        if (!drop && !line.empty()) {
            out += line + "\n";
        }
        if (lineEnd == std::string::npos) {
            break;
        }
        cursor = lineEnd + 1;
    }
    return out;
}

bool host_services_should_run(AppHost& host)
{
    return host_has_port()
           && host.inventory().status().backendMode == InventoryManager::BackendMode::HostDatabase;
}

bool host_services_installed()
{
    return g_servicesInstalled.load();
}

namespace {

std::string body_value(const std::string& body, const std::string& key)
{
    const std::string needle = key + "=";
    std::size_t at = body.rfind(needle, 0) == 0 ? 0 : std::string::npos;
    if (at == std::string::npos) {
        const std::size_t found = body.find("\n" + needle);
        if (found == std::string::npos) {
            return std::string();
        }
        at = found + 1;
    }
    const std::size_t start = at + needle.size();
    const std::size_t end = body.find('\n', start);
    std::string value = body.substr(start, end == std::string::npos ? std::string::npos : end - start);
    while (!value.empty() && (value.back() == '\r' || value.back() == ' ')) {
        value.pop_back();
    }
    return value;
}

// How many lines of a request body the matchmaking service would read as
// `key`. It reads a body with parse_kv_lines (matchmaking_service_internal.hpp): spaces,
// tabs and \r around the key are ignored, lines starting with # are skipped,
// and when a key is there more than once the LAST line wins.
std::size_t service_key_count(const std::string& body, const std::string& key)
{
    std::size_t count = 0;
    std::size_t cursor = 0;
    while (cursor <= body.size()) {
        const std::size_t lineEnd = body.find('\n', cursor);
        const std::string line = body.substr(cursor, lineEnd == std::string::npos ? std::string::npos : lineEnd - cursor);
        const std::size_t first = line.find_first_not_of(" \t\r");
        const std::size_t equals = line.find('=');
        if (first != std::string::npos && line[first] != '#' && equals != std::string::npos && equals >= first) {
            std::string name = line.substr(first, equals - first);
            while (!name.empty() && (name.back() == ' ' || name.back() == '\t' || name.back() == '\r')) {
                name.pop_back();
            }
            if (name == key) {
                ++count;
            }
        }
        if (lineEnd == std::string::npos) {
            break;
        }
        cursor = lineEnd + 1;
    }
    return count;
}

// Verified (steam id, token) pairs, so the once-a-second queue poll does not
// cost a database read per player per second. A wrong token is remembered
// briefly too, so a flood of bad guesses cannot turn into a flood of queries.
struct TokenVerdict {
    std::string token;
    bool valid = false;
    std::time_t checkedAt = 0;
};
std::mutex g_tokenCacheMutex;
std::unordered_map<unsigned long long, TokenVerdict> g_tokenCache;

// 22 Dec 2026: an account's sign-in was reset or replaced. A right answer was
// kept for ten minutes, so the old launcher could go on searching, and an
// admin's could go on using the matchmaking admin actions.
void forget_player_token(unsigned long long steamId)
{
    std::lock_guard<std::mutex> lock(g_tokenCacheMutex);
    g_tokenCache.erase(steamId);
}

bool player_token_is_valid(AppHost& host, unsigned long long steamId, const std::string& token)
{
    const std::time_t now = std::time(nullptr);
    {
        std::lock_guard<std::mutex> lock(g_tokenCacheMutex);
        const auto found = g_tokenCache.find(steamId);
        if (found != g_tokenCache.end() && found->second.token == token &&
            now - found->second.checkedAt < (found->second.valid ? 600 : 30)) {
            return found->second.valid;
        }
    }
    const bool valid = host.inventory().check_player_token(steamId, token);
    std::lock_guard<std::mutex> lock(g_tokenCacheMutex);
    if (g_tokenCache.size() > 20000) {
        g_tokenCache.clear();
    }
    g_tokenCache[steamId] = TokenVerdict{token, valid, now};
    return valid;
}

// ---- the oldest launcher allowed to search (25 Oct 2026) -------------------
//
// Players on very old launchers may still try to start the game in a way that
// no longer works. Every match they were put in waited five minutes
// for them and was then cancelled for the other nine.
//
// min_launcher_version=0.0.1 in csgo_project_matchmaking.cfg (beside the
// host) refuses a search from any launcher older than that, and from a party
// with such a launcher in it. No line, or an empty one, means no minimum.
// The file is read again at most once a minute, so the line takes effect
// without restarting the host.
//
// Launchers send launcher=<version> with every matchmaking
// request. Older ones send nothing, and count as too old once a minimum is
// set. A party member's version is the one their launcher last sent; their
// launcher asks the host for its state every few seconds.
int launcher_version_number(const std::string& text)
{
    int parts[3] = {0, 0, 0};
    int part = 0;
    bool digit = false;
    for (const char c : text) {
        if (c >= '0' && c <= '9') {
            if (parts[part] > 999) {
                return 0;
            }
            parts[part] = parts[part] * 10 + (c - '0');
            digit = true;
        } else if (c == '.' && digit && part < 2) {
            ++part;
            digit = false;
        } else {
            return 0;
        }
    }
    if (!digit || part != 2) {
        return 0;
    }
    return parts[0] * 1000000 + parts[1] * 1000 + parts[2];
}

std::mutex g_launcherVersionMutex;
std::unordered_map<unsigned long long, int> g_launcherVersionByPlayer;
int g_minLauncherVersion = 0;
std::string g_minLauncherVersionText;
std::time_t g_minLauncherVersionReadAt = 0;

// The minimum, 0 when there is none. `text` gets it as written ("0.0.1").
int min_launcher_version(std::string& text)
{
    std::lock_guard<std::mutex> lock(g_launcherVersionMutex);
    const std::time_t now = std::time(nullptr);
    if (g_minLauncherVersionReadAt == 0 || now - g_minLauncherVersionReadAt >= 60) {
        g_minLauncherVersionReadAt = now;
        int minimum = 0;
        std::string written;
        std::ifstream in(module_directory() / "csgo_project_matchmaking.cfg");
        std::string line;
        while (std::getline(in, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
                line.pop_back();
            }
            std::size_t start = 0;
            while (start < line.size() && (line[start] == ' ' || line[start] == '\t')) {
                ++start;
            }
            static const std::string kKey = "min_launcher_version=";
            if (line.compare(start, kKey.size(), kKey) == 0) {
                written = line.substr(start + kKey.size());
                while (!written.empty() && written.front() == ' ') {
                    written.erase(written.begin());
                }
                minimum = launcher_version_number(written);
                if (minimum == 0 && !written.empty()) {
                    debug_log("min_launcher_version=" + written + " in csgo_project_matchmaking.cfg is not a "
                              "version like 0.0.1, so no minimum is applied.");
                }
            }
        }
        if (minimum != g_minLauncherVersion) {
            debug_log(minimum > 0 ? "Matchmaking: launchers older than " + written + " can no longer search."
                                  : std::string("Matchmaking: no oldest launcher version is set; every launcher may search."));
        }
        g_minLauncherVersion = minimum;
        g_minLauncherVersionText = minimum > 0 ? written : std::string();
    }
    text = g_minLauncherVersionText;
    return g_minLauncherVersion;
}

void note_launcher_version(unsigned long long steamId, const std::string& body)
{
    if (steamId == 0) {
        return;
    }
    const int version = launcher_version_number(body_value(body, "launcher"));
    if (version <= 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_launcherVersionMutex);
    if (g_launcherVersionByPlayer.size() > 50000) {
        g_launcherVersionByPlayer.clear();
    }
    g_launcherVersionByPlayer[steamId] = version;
}

// What this player's launcher last said it was; 0 when it never said.
int last_launcher_version(unsigned long long steamId)
{
    std::lock_guard<std::mutex> lock(g_launcherVersionMutex);
    const auto found = g_launcherVersionByPlayer.find(steamId);
    return found == g_launcherVersionByPlayer.end() ? 0 : found->second;
}

}  // namespace

std::string matchmaking_request_refusal(AppHost& host, const std::string& action, const std::string& body)
{
    // 16 Dec 2026: match_left (the ban for leaving a live match, or taking it
    // back) is only ever the game servers' business, never a player's.
    static const char* const kServerActions[] = {"server_ready", "match_ended", "match_start_failed", "match_config",
                                                 "match_left"};
    if (std::any_of(std::begin(kServerActions), std::end(kServerActions),
                    [&action](const char* name) { return action == name; })) {
        // Reached over HTTP from a game server. The peer is empty only for a
        // call made inside this process, which is trusted by definition.
        const std::string peer = LocalCoordinator::current_peer_address();
        if (!peer.empty() && !host.matchmaking().trusts_report_source(peer)) {
            debug_log("Refused matchmaking '" + action + "' from " + peer +
                      ": not a game server in csgo_project_matchmaking.cfg (add it to trusted_report_ips= if it is one).");
            return "ok=0\nerror=Only the game servers may send this.\n";
        }
        return std::string();
    }

    // 7 Oct 2026: a request that names more than one player is refused. The
    // checks here (and the admin and team checks after them) read the FIRST
    // steamId line, while the matchmaking service acts on the LAST one, so a
    // request with the sender's own id and token first and somebody else's id
    // after them passed the identity check and was then carried out as that
    // other player (leave their queue, decline their match, ban their maps).
    // Our launcher only ever sends one.
    if (service_key_count(body, "steamId") > 1) {
        debug_log("Refused matchmaking '" + action + "': the request carried more than one steamId line.");
        return "ok=0\nerror=Your request could not be read. Restart the launcher and try again.\n";
    }
    // 7 Oct 2026: a player id is a Steam id, seventeen digits, and nothing
    // else is taken. Any text at all used to be accepted as "a player" when no
    // token was required, which let made-up players be put in the queue.
    const std::string steamText = body_value(body, "steamId");
    if (steamText.size() != 17 ||
        !std::all_of(steamText.begin(), steamText.end(), [](unsigned char c) { return std::isdigit(c) != 0; })) {
        debug_log("Refused matchmaking '" + action + "': the request did not name a player by Steam id.");
        return "ok=0\nerror=Your sign-in could not be confirmed. Restart the launcher and try again.\n";
    }
    const unsigned long long steamId = std::strtoull(steamText.c_str(), nullptr, 10);
    const std::string token = body_value(body, "ptoken");
    const bool adminAction = action.rfind("admin_", 0) == 0;
    if (token.empty()) {
        if (adminAction) {
            return "ok=0\nerror=Admin access denied. Update the launcher and try again.\n";
        }
        if (action == "game_failed") {  // it can spare somebody a ban, so never on their word alone
            return "ok=0\nerror=Your sign-in could not be confirmed. Restart the launcher and try again.\n";
        }
        if (host.matchmaking().requires_player_token()) {
            return "ok=0\nerror=Please update the launcher to keep playing. Close it and open it again to update.\n";
        }
        return std::string();
    }
    if (steamId == 0 || !player_token_is_valid(host, steamId, token)) {
        debug_log("Refused matchmaking '" + action + "' for " + std::to_string(steamId) +
                  ": the identity token does not match that account.");
        return "ok=0\nerror=Your sign-in could not be confirmed. Restart the launcher and try again.\n";
    }
    return std::string();
}

// 7 Oct 2026: every /v1/mm request, for BOTH places that serve matchmaking:
// the community host (install_host_services below) and whichever launcher owns
// the embedded coordinator (CoordinatorBootstrap::start). Each used to carry
// its own copy of these checks and the two had drifted apart: the host's copy
// had lost the ban check, and the other had never had the team queue's.
//
//   1. Identity (matchmaking_request_refusal, above).
//   2. An "admin_" action is only for an admin who may ban players. The
//      matchmaking service has no database and cannot tell an admin from
//      anyone else, so it is checked here or not at all.
//   3. A search: nobody banned from matchmaking may queue, and that now means
//      everybody in the party, not only whoever pressed the button (a banned
//      player used to get in by having a friend lead the party).
//   4. The team queue. A launcher asks for it with "team=1"; the matchmaking
//      service cannot tell a team from a party, so the roster check happens
//      here, against TeamService, and only the lines written here (teamId=
//      and friends) make a group a team -- whatever the request carried under
//      those keys is dropped first. Refusals carry the sentence the queue
//      button shows.
std::string handle_matchmaking_request(AppHost& host, const std::string& action, const std::string& body)
{
    {
        const std::string refusal = matchmaking_request_refusal(host, action, body);
        if (!refusal.empty()) {
            return refusal;
        }
    }
    // The one player the request names (the refusal above has made sure there
    // is exactly one, and that it is a Steam id). 0 for a game server's call.
    const std::string steamText = body_value(body, "steamId");
    const unsigned long long steamId = std::strtoull(steamText.c_str(), nullptr, 10);
    // Which launcher this is, for the party check below (25 Oct 2026).
    note_launcher_version(steamId, body);

    if (action.rfind("admin_", 0) == 0) {
        if (steamId == 0 || !host.inventory().is_ban_admin(steamId)) {
            return std::string("ok=0\nerror=Admin access denied.\n");
        }
        return host.matchmaking().handle_request(action, body);
    }
    if (action != "search") {
        return host.matchmaking().handle_request(action, body);
    }

    // Leader first; just the player when they are in no party.
    const std::vector<std::string> partyIds = host.matchmaking().party_member_ids(steamText);

    // 25 Oct 2026: launchers too old to start the game are not put in a match
    // nine other people would then wait for. See min_launcher_version above.
    {
        std::string minimumText;
        const int minimum = min_launcher_version(minimumText);
        if (minimum > 0) {
            if (launcher_version_number(body_value(body, "launcher")) < minimum) {
                debug_log("Refused a search from " + steamText + ": launcher older than " + minimumText + ".");
                return "ok=0\nerror=Your launcher is out of date. Close it and open it again to update it to " +
                       minimumText + " or newer (if that does not update it, run the CS:GO Project "
                       "installer), then search again.\n";
            }
            for (const std::string& memberText : partyIds) {
                const unsigned long long member = std::strtoull(memberText.c_str(), nullptr, 10);
                if (member == 0 || member == steamId) {
                    continue;
                }
                if (last_launcher_version(member) < minimum) {
                    debug_log("Refused a search from " + steamText + ": party member " + memberText +
                              " is on a launcher older than " + minimumText + ".");
                    return std::string("ok=0\nerror=Someone in your party is on an out of date launcher. They "
                                       "need to close it and open it again to update before the party can "
                                       "search.\n");
                }
            }
        }
    }
    {
        // 30 Dec 2026: with require_player_token off a search may come without a
        // sign-in. It is refused all the same, but not told of anybody's ban.
        const bool signedIn = !body_value(body, "ptoken").empty();
        const std::string notSignedIn = std::string("ok=0\nerror=") + ban_answer::kSearchNotSignedIn + "\n";
        std::string banReason;
        if (steamId != 0 && host.inventory().is_player_banned(steamId, banReason, BanScope::Matchmaking)) {
            return signedIn ? "ok=0\nerror=" + banReason + "\n" : notSignedIn;
        }
        for (const std::string& memberText : partyIds) {
            const unsigned long long member = std::strtoull(memberText.c_str(), nullptr, 10);
            if (member == 0 || member == steamId) {
                continue;
            }
            std::string memberReason;
            if (host.inventory().is_player_banned(member, memberReason, BanScope::Matchmaking)) {
                if (!signedIn) {
                    return notSignedIn;
                }
                return std::string("ok=0\nerror=A player in your party is banned from matchmaking, so the party "
                                   "cannot search. Remove them from the party to play.\n");
            }
        }
    }

    // 25 Oct 2026: nobody in tonight's Weekly Cup (on a team still in it, or
    // a sub) can search, so nobody is in a ranked game when their cup match
    // is called.
    // 24 Dec 2026: either cup (the 5v5 Weekly Cup or the Wednesday 2v2 cup).
    const auto cup_busy = [&host](const std::string& id, std::string& reason) {
        return host.cup().player_is_busy(id, reason) || host.cup2().player_is_busy(id, reason);
    };
    for (const std::string& memberText : partyIds) {
        std::string cupReason;
        if (cup_busy(memberText.empty() ? steamText : memberText, cupReason)) {
            return "ok=0\nerror=" + (memberText == steamText || memberText.empty()
                                          ? cupReason
                                          : std::string("Someone in your party is playing in tonight's cup, "
                                                        "so the party cannot search until they are out.")) +
                   "\n";
        }
    }
    if (partyIds.empty()) {
        std::string cupReason;
        if (cup_busy(steamText, cupReason)) {
            return "ok=0\nerror=" + cupReason + "\n";
        }
    }

    static const std::vector<std::string> kTeamKeys = {
        "team", "teamId", "teamName", "teamTag", "teamLogo", "teamPoints", "challengeTeamId",
        "winStart", "winStep", "winInterval", "majorKey", "majorBestOf", "majorSeed",
    };
    const bool wantsTeam = body_value(body, "team") == "1";
    std::string forwarded = strip_body_lines(body, kTeamKeys);
    if (wantsTeam) {
        TeamService::TeamQueueInfo info;
        std::string error;
        if (!host.team().validate_team_queue(steamId, partyIds, info, error)) {
            return "ok=0\nerror=" + error + "\n";
        }
        forwarded += "teamId=" + std::to_string(info.teamId) + "\n" +
                     "teamName=" + info.name + "\n" +
                     "teamTag=" + info.tag + "\n" +
                     "teamLogo=" + std::string(info.hasLogo ? "1" : "0") + "\n" +
                     "teamPoints=" + std::to_string(info.points) + "\n" +
                     "challengeTeamId=" + info.challengeTeamId + "\n" +
                     "winStart=" + std::to_string(info.windowStart) + "\n" +
                     "winStep=" + std::to_string(info.windowStep) + "\n" +
                     "winInterval=" + std::to_string(info.windowInterval) + "\n";
        // The Major (10 Nov 2026): only ever written here, from TeamService.
        if (!info.majorKey.empty()) {
            forwarded += "majorKey=" + info.majorKey + "\n" +
                         "majorBestOf=" + std::to_string(info.majorBestOf) + "\n" +
                         "majorSeed=" + std::to_string(info.majorSeed) + "\n";
        }
    }
    return host.matchmaking().handle_request(action, forwarded);
}

namespace {

// 24 Dec 2026: the bot's morning check (host_health.hpp). Made when the host
// services start, dropped when they stop. Its database question uses its own
// connection, with short limits, never one that matches or drops use.
std::mutex g_healthMutex;
std::shared_ptr<host_health::Watch> g_health;

std::shared_ptr<host_health::Watch> make_health_watch()
{
    // The backup folder is in a small file of its own, with no secrets in it,
    // so a .bat can set it without opening the database login. A missing file
    // or line means "could not look".
    std::filesystem::path folder;
    try {
        std::ifstream in(module_directory() / host_health::kSettingsFile);
        std::stringstream text;
        if (in) {
            text << in.rdbuf();
        }
        folder = host_health::folder_from_settings(text.str());
    } catch (...) {
        folder.clear();  // the host still starts; the check says "could not look"
    }
    DatabaseSettings settings = load_database_settings(module_directory() / "csgo_project_db.cfg");
    host_health::DatabaseCheck::Probe probe;  // empty: no database here, answered null
#if HAVE_MARIADB
    if (settings.enabled) {
        settings.connectTimeoutSeconds = 2;
        settings.readTimeoutSeconds = 4;
        auto connection = std::make_shared<DatabaseManager>();
        // Runs only on the check's own thread, one question at a time.
        probe = [connection, settings]() {
            std::vector<DbRow> rows;
            if (connection->is_connected() && connection->query("SELECT 1", {}, rows) && !rows.empty()) {
                return true;
            }
            // Not connected yet, or the connection was dropped while idle: once more, fresh.
            connection->disconnect();
            rows.clear();
            return connection->connect(settings) && connection->query("SELECT 1", {}, rows) && !rows.empty();
        };
    }
#endif
    return std::make_shared<host_health::Watch>(std::move(probe), folder);
}

// The Discord bot's password for POST /v1/invites/for-player, kept in
// csgo_project_bot_invites.cfg beside this exe. Made and written there on
// the first start without one, so the owner only copies it into the bot's
// .env as INVITE_API_TOKEN. Deliberately NOT the dashboard token: this one
// lets its holder into the game, so only the program that needs it has it.
// ---- supporter roles (4 Oct 2026) ------------------------------------
//
// Some launcher extras (a match's best highlight) are for players with a
// Supporter or Supporter+ membership (renamed 5 Oct 2026 from Donator and
// Supporter). The website decides who holds which; underneath it still
// answers "donator" for Supporter and "supporter" for Supporter+. The
// game servers already ask its internal DB API (GET /game/player) for the
// daily drop limit, and the host asks the same question here. The address
// and password are in csgo_project_roles.cfg beside the host: the same
// two values Turn-On-Role-Drops.bat gives the game servers. Until they are
// filled in nobody is treated as a supporter (staff still get the extras).
struct RoleApi {
    std::string url;
    std::string token;
    // 24 Dec 2026: the host's own key (HOST_API_TOKEN on the website) for the
    // cups' extras: who pays (/host/paid) and the memberships won (/host/gift).
    // Empty = no cup extras are paid; the admin Cup page says so.
    std::string hostToken;
};

// Uploading clips to YouTube and TikTok (19 Nov 2026, video_upload_rules.hpp):
// the app keys from csgo_project_video_upload.cfg beside the host. Read
// each time they are needed, so filling them in needs no restart. The file is
// made with empty values the first time.
video_upload::Keys load_video_upload_keys()
{
    const std::filesystem::path path = module_directory() / "csgo_project_video_upload.cfg";
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::ofstream out(path, std::ios::trunc);
        out << video_upload::keys_file_template();
        return video_upload::Keys();
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return video_upload::parse_keys(text);
}

// GET /v1/stats/video_config: which sites are set up. Only the public ids.
std::string video_config_route()
{
    const video_upload::Keys keys = load_video_upload_keys();
    json::Value out = json::Value::object();
    out.set("ok", true);
    out.set("youtube", keys.googleClientSecret.empty() ? std::string() : keys.googleClientId);
    out.set("tiktok", keys.tiktokClientSecret.empty() ? std::string() : keys.tiktokClientKey);
    return out.serialize();
}

std::string video_refusal(const std::string& why, bool connectAgain = false)
{
    json::Value out = json::Value::object();
    out.set("ok", false);
    out.set("error", why);
    out.set("connectAgain", connectAgain);
    return out.serialize();
}

// POST /v1/stats/video_token: swaps a player's one-time sign-in code (or a
// saved renewal key) for a key, with our app's secret. Only for a signed-in
// player (their identity token), at most 30 times an hour each. Nothing the
// site sends back is kept here.
std::string video_token_route(AppHost& host, const std::string& body)
{
    std::string parseError;
    const json::Value request = json::parse(body, parseError);
    if (!parseError.empty() || !request.is_object()) {
        return video_refusal("That request could not be read.");
    }
    const unsigned long long steamId = std::strtoull(request["steamId"].as_string().c_str(), nullptr, 10);
    if (steamId == 0 || !player_token_is_valid(host, steamId, request["token"].as_string())) {
        return video_refusal("Sign in to the launcher again, then try again.");
    }
    {
        static std::mutex limitMutex;
        static std::unordered_map<unsigned long long, std::pair<long long, int>> asked;
        const long long now = static_cast<long long>(std::time(nullptr));
        std::lock_guard<std::mutex> lock(limitMutex);
        if (asked.size() > 20000) {
            asked.clear();
        }
        auto& entry = asked[steamId];
        if (now - entry.first > 3600) {
            entry = {now, 0};
        }
        if (++entry.second > 30) {
            return video_refusal("Too many tries. Wait a while and try again.");
        }
    }
    const std::string provider = request["provider"].as_string();
    if (!video_upload::provider_ok(provider)) {
        return video_refusal("That site can't be connected.");
    }
    const video_upload::Keys keys = load_video_upload_keys();
    const bool setUp = provider == "youtube" ? !keys.googleClientId.empty() && !keys.googleClientSecret.empty()
                                             : !keys.tiktokClientKey.empty() && !keys.tiktokClientSecret.empty();
    if (!setUp) {
        return video_refusal(provider == "youtube" ? "YouTube uploads are not set up yet." : "TikTok uploads are not set up yet.");
    }
    std::string form;
    const std::string grant = request["grant"].as_string();
    if (grant == "code") {
        const std::string redirect = request["redirect"].as_string();
        const bool loopback = redirect.rfind("http://127.0.0.1:", 0) == 0 && redirect.size() > 27 &&
                              redirect.compare(redirect.size() - 10, 10, "/callback/") == 0;
        if (request["code"].as_string().empty() || request["verifier"].as_string().empty() || !loopback) {
            return video_refusal("That sign-in could not be finished.");
        }
        form = video_upload::token_form_for_code(provider, keys, request["code"].as_string(),
                                                 request["verifier"].as_string(), redirect);
    } else if (grant == "refresh") {
        if (request["refresh"].as_string().empty()) {
            return video_refusal("Connect your account again.", true);
        }
        form = video_upload::token_form_for_refresh(provider, keys, request["refresh"].as_string());
    } else {
        return video_refusal("That request could not be read.");
    }
    const HttpResponse response = http_post_url(video_upload::token_url(provider), form, 15000,
                                                "Content-Type: application/x-www-form-urlencoded\r\n");
    const json::Value answer = json::parse(response.body, parseError);
    if (!parseError.empty() || !answer.is_object()) {
        debug_log("Video upload: " + provider + " did not answer a " + grant + " request (HTTP " +
                  std::to_string(response.statusCode) + ").");
        return video_refusal(provider == "youtube" ? "Google could not be reached. Try again." : "TikTok could not be reached. Try again.");
    }
    const std::string access = answer["access_token"].as_string();
    if (access.empty()) {
        const std::string error = answer["error"].as_string();
        debug_log("Video upload: " + provider + " refused a " + grant + " request (" + error + ").");
        return video_refusal(grant == "refresh" ? "Your account needs connecting again." : "The sign-in could not be finished. Try again.",
                             error == "invalid_grant");
    }
    json::Value out = json::Value::object();
    out.set("ok", true);
    out.set("accessToken", access);
    out.set("refreshToken", answer["refresh_token"].as_string());
    out.set("expiresIn", answer["expires_in"].as_integer(3600));
    out.set("openId", answer["open_id"].as_string());
    return out.serialize();
}

// Reads the address and key of the website's membership service.
RoleApi load_role_api(const std::filesystem::path& directory)
{
    const std::filesystem::path path = directory / "csgo_project_roles.cfg";
    RoleApi api;
    bool exists = false;
    {
        std::ifstream in(path);
        exists = static_cast<bool>(in);
        std::string line;
        while (std::getline(in, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
                line.pop_back();
            }
            if (line.rfind("api_url=", 0) == 0) {
                api.url = line.substr(8);
            } else if (line.rfind("api_token=", 0) == 0) {
                api.token = line.substr(10);
            } else if (line.rfind("host_api_token=", 0) == 0) {
                api.hostToken = line.substr(15);
            }
        }
    }
    while (!api.url.empty() && api.url.back() == '/') {
        api.url.pop_back();
    }
    if (!exists) {
        std::ofstream out(path, std::ios::trunc);
        out << "# Where the host asks which players are Supporters or Supporter+.\n"
            << "# These are the same two values Turn-On-Role-Drops.bat gives the game servers:\n"
            << "# the website's internal DB API address and its game password (GAME_API_TOKEN).\n"
            << "# Leave them empty and nobody counts as a supporter in the launcher.\n"
            << "api_url=\n"
            << "api_token=\n"
            << "# The host's own key for the cups' extras (HOST_API_TOKEN on the website).\n"
            << "host_api_token=\n";
    }
    return api;
}

// The cups' extras (24 Dec 2026, cup_extras.hpp; the website side is the
// web-bot's plan version 5). Lines of key=value both ways. The file is read
// on each call, so filling in host_api_token needs no restart. An answer
// that is not plainly ok is never taken for "does not pay".
std::map<std::string, std::string> key_value_lines(const std::string& body)
{
    std::map<std::string, std::string> out;
    std::istringstream lines(body);
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::size_t eq = line.find('=');
        if (eq != std::string::npos && eq > 0) out[line.substr(0, eq)] = line.substr(eq + 1);
    }
    return out;
}

// Which players in the cup have a membership.
bool cup_paid_levels(long long at, const std::vector<std::string>& steamIds, std::map<std::string, std::string>& levelsOut)
{
    levelsOut.clear();
    const RoleApi api = load_role_api(module_directory());
    if (api.url.empty() || api.hostToken.empty() || steamIds.empty() || steamIds.size() > 50) return false;
    std::string list;
    for (const std::string& id : steamIds) {
        if (id.empty() || id.find_first_not_of("0123456789") != std::string::npos) return false;
        list += (list.empty() ? "" : ",") + id;
    }
    const HttpResponse response = http_get_url(api.url + "/host/paid?at=" + std::to_string(at) + "&steam=" + list, 6000,
                                               "Authorization: Bearer " + api.hostToken + "\r\n");
    if (!response.success || response.statusCode != 200) return false;
    const std::map<std::string, std::string> answer = key_value_lines(response.body);
    const auto ok = answer.find("ok");
    const auto when = answer.find("at");
    if (ok == answer.end() || ok->second != "1" || when == answer.end() || when->second != std::to_string(at)) return false;
    for (const std::string& id : steamIds) {
        const auto level = answer.find(id);
        if (level == answer.end() || cup_extras::level_rank(level->second) < 0) return false;  // all or nothing
        levelsOut[id] = level->second;
    }
    return true;
}

int cup_send_gift(const std::string& ref, const std::string& steamId, const std::string& role, int days, std::string& noteOut)
{
    noteOut.clear();
    const RoleApi api = load_role_api(module_directory());
    if (api.url.empty() || api.hostToken.empty()) return 0;
    const std::string body = "ref=" + ref + "\nsteam=" + steamId + "\nrole=" + role + "\ndays=" + std::to_string(days) + "\n";
    const HttpResponse response = http_post_url(api.url + "/host/gift", body, 6000,
                                                "Authorization: Bearer " + api.hostToken + "\r\nContent-Type: text/plain\r\n");
    // 30 Dec 2026: the answer's number and words, not "success": a refusal is an
    // answer too (cup_gift_answer.hpp).
    return cup_extras::read_gift_answer(static_cast<long>(response.statusCode), key_value_lines(response.body), ref, noteOut);
}

CupService::ExtrasLink cup_extras_link()
{
    CupService::ExtrasLink link;
    link.paid = cup_paid_levels;
    link.gift = cup_send_gift;
    link.ready = [] {
        const RoleApi api = load_role_api(module_directory());
        return !api.url.empty() && !api.hostToken.empty();
    };
    return link;
}

// What the memberships give right now (7 Oct 2026, member_perks.hpp), as the
// owners set it in the admin launcher. Read from the database at most once
// every fifteen seconds, so a change made there is in force everywhere within
// that time without every name colour question costing a database read.
MemberPerks current_member_perks(AppHost& host)
{
    static std::mutex mutex;
    static MemberPerks cached;
    static long long until = 0;
    const long long now = static_cast<long long>(std::time(nullptr));
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (now < until) {
            return cached;
        }
    }
    const MemberPerks fresh = host.inventory().host_member_perks();
    std::lock_guard<std::mutex> lock(mutex);
    cached = fresh;
    until = now + 15;
    return cached;
}

// "donator", "supporter", "player", or "" when it could not be asked.
// Answers are remembered for ten minutes (one minute when the website could
// not be reached), so opening match pages does not hammer the website.
// Every answer also carries the website's daily drop limit, kept here for the
// match drops (-1 until it has answered once).
std::atomic<int> g_websiteDropLimit{-1};

// Which membership a player has.
std::string lookup_supporter_role(const RoleApi& api, const std::string& steamId)
{
    if (api.url.empty() || api.token.empty()) {
        return std::string();
    }
    struct Known {
        std::string role;
        long long until = 0;
    };
    static std::mutex mutex;
    static std::unordered_map<std::string, Known> known;
    const long long now = static_cast<long long>(std::time(nullptr));
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto found = known.find(steamId);
        if (found != known.end() && found->second.until > now) {
            return found->second.role;
        }
        if (known.size() > 20000) {
            known.clear();
        }
    }
    const HttpResponse response = http_get_url(api.url + "/game/player?steam=" + steamId, 4000,
                                               "Authorization: Bearer " + api.token + "\r\n");
    std::string role;
    bool answered = false;
    if (response.success && response.statusCode == 200) {
        std::istringstream lines(response.body);
        std::string line;
        while (std::getline(lines, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.rfind("role=", 0) == 0) {
                role = line.substr(5);
                answered = true;
            } else if (line.rfind("limit=", 0) == 0 && line.size() > 6 && line.size() < 11 &&
                       line.find_first_not_of("0123456789", 6) == std::string::npos) {
                g_websiteDropLimit = std::atoi(line.c_str() + 6);
            }
        }
    }
    std::lock_guard<std::mutex> lock(mutex);
    known[steamId] = Known{role, now + (answered ? 600 : 60)};
    return role;
}

// POST /v1/stats/montage_demos (28 Nov 2026, the Montage Maker).
//
//   { steamId, token }          the list: { ok, demos: [{ file, map, playedAt }] }
//   { steamId, token, file }    a link:   { ok, url }  (good for 30 minutes)
//
//   { steamId, token, matchId }       that player's coach for one map
//   { steamId, token }                their newest map's coach (the game's stats screen)
//   { steamId, token, role: true, mode }  their own role and the coach's suggestion
//
// the owner: "supporter or above only as its a paid thing". The Steam ID comes
// only from a checked sign-in token, so nobody gets another player's
// coaching. Access is decided here from the host's own staff list and the
// website's membership answer: open, locked (not a member), or unknown (the
// website could not be asked: no coaching, the launcher says try again).
std::string coach_route(AppHost& host, const RoleApi& roleApi, const std::string& body)
{
    std::string parseError;
    const json::Value request = json::parse(body, parseError);
    if (!parseError.empty() || !request.is_object()) {
        return "{\"ok\":false,\"error\":\"That request could not be read.\"}";
    }
    const unsigned long long steamId = std::strtoull(request["steamId"].as_string().c_str(), nullptr, 10);
    if (steamId == 0 || !player_token_is_valid(host, steamId, request["token"].as_string())) {
        return "{\"ok\":false,\"error\":\"Sign in to the launcher again, then try again.\"}";
    }
    const bool staff = host.inventory().is_staff(steamId);
    // 23 Dec 2026, Your 2026: { steamId, token, yearCard: true, event } for
    // everyone (not a paid thing), before the membership is asked for. Their
    // own card only: the Steam ID is the checked token's.
    if (request["yearCard"].as_bool()) {
        return host.yearCard().answer(steamId, staff, request["event"].as_string(), request["years"].as_bool());
    }
    const coach_access::Access access =
        coach_access::decide(staff, staff ? std::string() : lookup_supporter_role(roleApi, std::to_string(steamId)));
    // 22 Dec 2026, the Sunday session: { steamId, token, sessions: true, opened }
    // for the Coaching page, { steamId, token, peek: true } for the dot on Stats.
    // The same access as the coach; old sessions stay readable when locked.
    // 22 Dec 2026, the screen after the first 5 matches: one free praise
    // line, for everyone, on the host's word (first_coach_line).
    if (request["first"].as_bool()) {
        return host.stats().first_coach_line(steamId, request["matchId"].as_string());
    }
    if (request.has("useful") && request["week"].is_number()) {
        // Their own session only: the Steam ID is the checked token's.
        return host.sunday().set_useful(steamId, request["week"].as_integer(0), request["useful"].as_bool())
                   ? "{\"ok\":true}"
                   : "{\"ok\":false,\"error\":\"That could not be saved. Try again in a moment.\"}";
    }
    if (request["sessions"].as_bool() || request["peek"].as_bool()) {
        return host.sunday().answer(steamId, access, request["peek"].as_bool(), request["opened"].as_bool());
    }
    const std::string modeText = request["mode"].as_string();
    const int mode = modeText == "wingman" ? 2 : modeText == "5v5" ? 1 : 0;
    return host.stats().coach_answer(steamId, access, request["matchId"].as_string(), request["role"].as_bool(), mode);
}

// Gives the Montage Maker the recordings of a player's matches.
std::string montage_demos_route(AppHost& host, const RoleApi& roleApi, const std::string& body)
{
    const auto refusal = [](const std::string& why) {
        json::Value out = json::Value::object();
        out.set("ok", false);
        out.set("error", why);
        return out.serialize();
    };
    std::string parseError;
    const json::Value request = json::parse(body, parseError);
    if (!parseError.empty() || !request.is_object()) {
        return refusal("That request could not be read.");
    }
    const unsigned long long steamId = std::strtoull(request["steamId"].as_string().c_str(), nullptr, 10);
    if (steamId == 0 || !player_token_is_valid(host, steamId, request["token"].as_string())) {
        return refusal("Sign in to the launcher again, then try again.");
    }
    const bool staff = host.inventory().is_staff(steamId);
    if (!staff) {
        const std::string role = lookup_supporter_role(roleApi, std::to_string(steamId));
        if (role != "donator" && role != "supporter") {
            return refusal("Server recordings for the Montage Maker come with the Supporter and Supporter+ "
                           "memberships.");
        }
    }
    const std::string file = request["file"].as_string();
    if (file.empty()) {
        std::vector<InventoryManager::PlayerMatchDemo> demos;
        if (!host.inventory().player_match_demos(steamId, 15, demos)) {
            return refusal("Your matches could not be looked up. Try again in a moment.");
        }
        json::Value list = json::Value::array();
        for (const InventoryManager::PlayerMatchDemo& demo : demos) {
            json::Value row = json::Value::object();
            row.set("file", demo.file);
            row.set("map", demo.map);
            row.set("playedAt", demo.playedAt);
            list.push_back(std::move(row));
        }
        json::Value out = json::Value::object();
        out.set("ok", true);
        out.set("demos", std::move(list));
        return out.serialize();
    }
    if (!staff) {
        static std::mutex limitMutex;
        static std::unordered_map<unsigned long long, std::pair<long long, int>> asked;
        const long long now = static_cast<long long>(std::time(nullptr));
        std::lock_guard<std::mutex> lock(limitMutex);
        if (asked.size() > 20000) {
            asked.clear();
        }
        auto& entry = asked[steamId];
        if (now - entry.first > 86400) {
            entry = {now, 0};
        }
        if (++entry.second > 8) {
            return refusal("You have downloaded 8 server recordings today. Try again tomorrow.");
        }
    }
    std::string url;
    std::string error;
    if (!host.inventory().player_match_demo_link(steamId, file, url, error)) {
        return refusal(error.empty() ? std::string("That recording could not be found.") : error);
    }
    debug_log("Montage Maker: a download link for the server recording " + file + " was given to " +
              std::to_string(steamId) + ".");
    json::Value out = json::Value::object();
    out.set("ok", true);
    out.set("url", url);
    return out.serialize();
}

// Reads the key of the Discord bot.
std::string load_bot_invite_token(const std::filesystem::path& directory)
{
    const std::filesystem::path path = directory / "csgo_project_bot_invites.cfg";
    std::string token;
    {
        std::ifstream in(path);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.rfind("token=", 0) == 0) {
                token = line.substr(6);
            }
        }
    }
    if (token.size() >= 16) {
        return token;
    }
    static const char hex[] = "0123456789abcdef";
    std::random_device device;
    token.clear();
    for (int i = 0; i < 40; ++i) {
        token.push_back(hex[device() % 16]);
    }
    std::ofstream out(path, std::ios::trunc);
    out << "# The Discord bot's password for making invite codes.\n"
        << "# In the bot's .env on your bot host put:\n"
        << "#   INVITE_API_URL=http://<this host's address>:3100/v1/invites/for-player\n"
        << "#   INVITE_API_TOKEN=<the token below>\n"
        << "token=" << token << "\n";
    out.flush();
    if (!out) {
        debug_log("Could not write " + path.string() + "; the Discord bot's invite route stays shut until it can.");
        return std::string();
    }
    debug_log("Made a new Discord bot invite password in " + path.string() + ".");
    return token;
}


bool same_secret(const std::string& a, const std::string& b)
{
    if (a.size() != b.size()) {
        return false;
    }
    unsigned char difference = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        difference |= static_cast<unsigned char>(a[i] ^ b[i]);
    }
    return difference == 0;
}

/**
 * TeamRewardGranter over InventoryManager (team_rewards.hpp): the inventory
 * half of a League payout. Nothing here reads team state; the
 * team service passes who and what, this does the rolling, the spawning
 * and the idempotent wallet credit through the Solo league's own paths.
 */
class HostTeamRewardGranter : public TeamRewardGranter {
public:
    explicit HostTeamRewardGranter(AppHost& host) : host_(host) {}

    bool check_item(const std::string& name, std::string& errorOut) override
    {
        return host_.inventory().team_reward_check_item(name, errorOut);
    }
    bool roll_cases(int cheap, int medium, int expensive, std::vector<std::string>& casesOut,
                    std::string& errorOut) override
    {
        return host_.inventory().team_reward_roll_cases(cheap, medium, expensive, casesOut, errorOut);
    }
    bool grant_items(unsigned long long steamId, const std::vector<std::string>& cases,
                     const std::vector<TeamRewardItem>& items, std::string& errorOut) override
    {
        return host_.inventory().team_reward_grant_items(steamId, cases, items, errorOut);
    }
    bool grant_cases_once(unsigned long long steamId, const std::vector<std::string>& cases, const std::string& uidStem,
                          bool& alreadyOut, std::string& errorOut) override
    {
        return host_.inventory().team_reward_grant_cases_once(steamId, cases, uidStem, alreadyOut, errorOut);
    }
    bool credit(unsigned long long steamId, long long cents, const std::string& refKey, const std::string& note,
                std::string& errorOut) override
    {
        return host_.inventory().team_reward_credit(steamId, cents, refKey, note, errorOut);
    }
    bool pool_balance(long long& centsOut, std::string& errorOut) override
    {
        return host_.auction().pool_balance(centsOut, errorOut);
    }
    bool pool_add(long long deltaCents, const std::string& ref, unsigned long long actor, const std::string& note,
                  bool& alreadyOut, std::string& errorOut) override
    {
        return host_.auction().pool_add(deltaCents, "payout", ref, actor, note, alreadyOut, errorOut);
    }
    bool credit_stars(unsigned long long steamId, long long stars, const std::string& refKey, const std::string& note,
                      std::string& errorOut) override
    {
        return host_.inventory().team_reward_stars(steamId, stars, refKey, note, errorOut);
    }

private:
    AppHost& host_;
};

/**
 * AuctionInventory over InventoryManager (auction_service.hpp): judging and
 * describing an item for a listing, and the "inv.update" poke that makes a
 * player's launcher re-read after a sale, a refund or a return.
 */
class HostAuctionInventory : public AuctionInventory {
public:
    explicit HostAuctionInventory(AppHost& host) : host_(host) {}

    bool check_listable(unsigned long long owner, long long dbItemId, InventoryItem& itemOut,
                        std::string& errorOut) override
    {
        return host_.inventory().auction_check_listable(owner, dbItemId, itemOut, errorOut);
    }
    void check_listable_many(unsigned long long owner, const std::vector<long long>& dbItemIds,
                             std::vector<InventoryItem>& itemsOut, std::vector<std::string>& errorsOut) override
    {
        host_.inventory().auction_check_listable_many(owner, dbItemIds, itemsOut, errorsOut);
    }
    std::string encode_item(const InventoryItem& item) override
    {
        return InventoryManager::encode_service_item_line(item);
    }
    void inventory_changed(unsigned long long steamId) override
    {
        host_.local_coordinator().broadcast("inv.update", "{\"steamId\":\"" + std::to_string(steamId) + "\"}");
    }
    /**
     * Quick sell (10 Oct 2026): the price sheet value of one item, the way
     * the inventory grid values a sheet-priced item -- pattern premium or
     * sheet price, then stickers, StatTrak and souvenir on top. Its own copy
     * of the tables, read once from the host's assets folder on first use,
     * so it shares nothing with the window's pricing.
     */
    long long quick_sell_value_cents(const InventoryItem& item) override
    {
        std::lock_guard<std::mutex> lock(pricingMutex_);
        if (!pricingLoaded_) {
            std::filesystem::path assetDir = module_directory() / "assets";
            if (!std::filesystem::exists(assetDir / "price_sheet.tsv")) {
                assetDir = module_directory() / ".." / "assets";
            }
            pricing_.load(assetDir, [](const std::string& line) { log_info("quicksell", line); });
            pricingLoaded_ = true;
            if (!pricing_.loaded()) {
                log_info("quicksell", "No price sheet found next to the host, so nothing can be quick sold.");
            }
        }
        // 20 Dec 2026: CSFloat first through the host's one list, the sheet
        // when CSFloat has none: the price the launchers show.
        const long long value = HostMarketPrices::instance().value_cents(pricing_, item);
        // 20 Dec 2026 (weekly shop prices): never more than the house sells it
        // for, so nothing bought can be quick sold for a profit. A case is held
        // to the lowest shop price now (this week's, or a running flash
        // round's); a loose sticker to the sticker studio's price.
        if (!HostMarketPrices::instance().configured()) {
            return value;
        }
        // (cap_house_value only touches names the shop sells.)
        if (HostShopPrices::instance().sells(item.itemName)) {
            return HostShopPrices::instance().cap_house_value(item.itemName, value,
                                                              static_cast<long long>(std::time(nullptr)));
        }
        if (effective_item_type(item) == InventoryItemType::Sticker && value > 0) {
            // The studio's weekly price (the owner, "24 - b"), and the old studio
            // price while old launchers can still buy at it.
            return HostShopPrices::instance().cap_sticker_value(item.itemName, value);
        }
        return value;
    }

    bool quick_sell_being_priced(const InventoryItem& item) override
    {
        return HostMarketPrices::instance().being_priced(item);
    }

    bool quick_sell_is_skin(const InventoryItem& item) override
    {
        // A vanilla knife has no finish but does have a price (11 Nov 2026);
        // a stock gun with a sticker on it has neither, so it stays out.
        return item.itemName != "Storage Unit" && effective_item_type(item) == InventoryItemType::Skin &&
               !is_base_weapon(item) &&
               (!is_vanilla_item_name(item.itemName) || is_vanilla_knife_name(item.itemName));
    }

    // Stickers (12 Oct 2026): a sticker on its own in the inventory. The
    // price sheet has a row for every sticker by its plain name, which is
    // what quick_sell_value_cents above looks up for one.
    bool quick_sell_is_sticker(const InventoryItem& item) override
    {
        return effective_item_type(item) == InventoryItemType::Sticker;
    }

    // Cases (6 Dec 2026, the owner's choice: cases can be quick sold
    // everywhere): a case or capsule on its own, by the launcher's reading of
    // the type.
    bool quick_sell_is_case(const InventoryItem& item) override
    {
        return effective_item_type(item) == InventoryItemType::Case;
    }

    // The inventory limit (6 Dec 2026, item_limits.hpp).
    bool main_inventory_count(unsigned long long steamId, long long& countOut, std::string& errorOut) override
    {
        return host_.inventory().main_inventory_count(steamId, countOut, errorOut);
    }

    bool for_each_quick_sell_candidate(unsigned long long steamId, const QuickSellCandidateFn& each,
                                       std::string& errorOut) override
    {
        return host_.inventory().for_each_quick_sell_candidate(
            steamId,
            [&](const InventoryItem& item) {
                const char kind = quick_sell_is_skin(item)      ? 's'
                                  : quick_sell_is_sticker(item) ? 't'
                                  : quick_sell_is_case(item)    ? 'c'
                                                                : '\0';
                if (kind == '\0') {
                    return;
                }
                const long long value = quick_sell_value_cents(item);
                if (value > 0) {
                    each(item.dbItemId, value, kind);
                }
            },
            errorOut);
    }

private:
    AppHost& host_;
    std::mutex pricingMutex_;
    bool pricingLoaded_ = false;
    InventoryPricing pricing_;
};

/**
 * What HostWebService (host_web_service.hpp) needs from the rest of the host:
 * Steam's sign-in check, and the web calls to the website.
 */
class HostWebBackend : public WebBackend {
public:
    bool steam_check_authentication(const std::string& url, const std::string& formBody, std::string& bodyOut,
                                    bool& retryable) override
    {
        const HttpResponse response =
            http_post_url(url, formBody, 8000, "Content-Type: application/x-www-form-urlencoded\r\n");
        if (response.success) {
            bodyOut = response.body;
            retryable = false;
            return true;
        }
        retryable = response.statusCode == 0 || response.statusCode >= 500;
        return false;
    }
    void website_get(const std::string& url, const std::string& headers, int& statusOut, std::string& bodyOut) override
    {
        const HttpResponse response = http_get_url(url, 12000, headers);
        statusOut = static_cast<int>(response.statusCode);
        bodyOut = response.body;
    }
};



}  // namespace

namespace {

// Used by the host and by an admin launcher on the database beside it.
std::function<void(unsigned long long, bool, const std::string&)> ban_enforcer_for(AppHost& host)
{
    return [&host](unsigned long long steamId64, bool banned, const std::string& reason) {
        if (banned) {
            host.matchmaking().enforce_community_ban(std::to_string(steamId64), reason);
        } else {
            host.matchmaking().lift_community_ban(std::to_string(steamId64));
        }
    };
}

void delete_watch_copies(const std::vector<std::string>& urls)
{
    std::thread([urls] {
        for (const std::string& url : urls) {
            const HttpResponse response = http_get_url(url, 15000);
            if (!response.success || response.statusCode != 200) {
                log_warn("watch", "The game server box did not delete a Case Watch copy (" +
                                      std::to_string(response.statusCode) + " " + response.errorMessage + ").");
            }
        }
    }).detach();

}

void load_item_schema()
{
    // ---- the roll ----------------------------------------------------
    //
    // A host that cannot roll is a host with no economy: unboxing, contracts,
    // store purchases and gifts all fail. So it is loaded HERE, once, when the
    // machine becomes a host, and a failure is shouted rather than logged at
    // debug -- the operator needs to know before a player does.
    //
    // The two data files ship with the host build in assets/gc/. They are NOT
    // read out of a CS:GO directory: a headless VPS has no game installed, and
    // a host whose odds depended on a file some game folder happened to
    // contain would be exactly the configurable-odds path the source audit
    // exists to prevent.
    {
        // WHERE THE SCHEMA IS LOOKED FOR, in order.
        //
        // A community host is very often a VPS with no CS:GO installed, so
        // "next to the exe" has to work -- that is where somebody who was
        // handed two files will put them. A host that DOES have the game
        // already has items_game.txt in its natural place and should not have
        // to copy 6 MB of it, which is why the two files are resolved
        // independently (MintService::load_from).
        //
        // CS_MINT_SCHEMA_DIR is first so an operator can put them anywhere
        // without a rebuild.
        std::vector<std::filesystem::path> searchDirectories;
        if (const char* override = std::getenv("CS_MINT_SCHEMA_DIR")) {
            if (*override) {
                searchDirectories.emplace_back(override);
            }
        }
        const std::filesystem::path launcherDirectory = module_directory();
        searchDirectories.push_back(launcherDirectory / "assets" / "gc");
        searchDirectories.push_back(launcherDirectory);
        searchDirectories.push_back(launcherDirectory / "csgo_gc");
        // A game tree beside or under the launcher: items_game.txt lives here.
        searchDirectories.push_back(launcherDirectory / "csgo" / "scripts" / "items");
        searchDirectories.push_back(launcherDirectory.parent_path() / "csgo" / "scripts" / "items");

        std::string mintError;
        if (!MintService::instance().load_from(searchDirectories, mintError)) {
            // load_from has already logged the detail, including every folder
            // it looked in. This line is the consequence, said plainly.
            log_error("mint",
                      "THIS HOST CANNOT MINT ITEMS. Unboxing, contracts, store purchases and "
                      "gifts will be refused for every player until the item schema is in place. "
                      "See the lines above for where it was looked for.");
        }
    }
}

bool g_adminHelpersOn = false;  // the window's thread only

}  // namespace

// What the admin pages of such a launcher still need, without any of the host's
// jobs: making items, kicking a banned player off the game servers, recording
// links, and deleting a finished case's copies.
void update_admin_database_helpers(AppHost& host)
{
    const bool wanted = host.inventory().status().backendMode == InventoryManager::BackendMode::HostDatabase
                        && !host_has_port();
    if (wanted == g_adminHelpersOn) {
        return;
    }
    g_adminHelpersOn = wanted;
    if (!wanted) {
        host.inventory().set_ban_enforcer(nullptr);
        host.inventory().set_demo_url_provider(nullptr);
        host.inventory().set_watch_copy_deleter(nullptr);
        return;
    }
    log_info("host", "This launcher uses the database but does not have the host's port, so it leaves the host's "
                     "jobs (matchmaking, cups, auctions, rewards, clear-outs) to the host. The admin pages work.");
    load_item_schema();
    // Read, never started: the list of game servers is needed for kicks and
    // the address of the recordings for their links.
    host.matchmaking().set_logger([](const std::string& line) { debug_log(line); });
    host.matchmaking().configure(module_directory());
    host.matchmaking().allow_community_bans_without_start();
    host.inventory().set_ban_enforcer(ban_enforcer_for(host));
    host.inventory().set_demo_url_provider([&host] { return host.matchmaking().demo_base_url(); });
    host.inventory().set_watch_copy_deleter(delete_watch_copies);
}

// Installs / removes the inventory-service, matchmaking, Elo and event-broadcast
// wiring. Both are idempotent, and install() counts service results for the
// heartbeat.
void install_host_services(AppHost& host)
{
    host.set_community_host();
    if (g_servicesInstalled.exchange(true)) {
        return;
    }

    host.local_coordinator().set_inventory_service_handler(
        [&host](const std::string& action, const std::string& body) {
            // 11 Nov 2026: a player's Discord link (discord_link_host.cpp).
            // Answered here, outside the host lock, because it waits for the
            // Discord bot; it makes the same identity checks itself.
            // 19 Dec 2026: the same for the Skin Database page, which waits for
            // the website (skin_database_host.cpp).
            const std::string response =
                action == "discord_status"  ? discord_link_host::handle_service_request(host, body)
                : action == "skin_database" ? skin_database_host::handle_service_request(host, body)
                // 27 Dec 2026: join in the launcher, no code (join_launcher_host.cpp).
                : join_launcher_host::handles(action) ? join_launcher_host::handle_service_request(host, action, body)
                                                           : host.inventory().handle_service_request(action, body);
            if (response.rfind("ok=0", 0) == 0 || response.empty()) {
                g_serviceErr.fetch_add(1);
            } else {
                g_serviceOk.fetch_add(1);
            }
            return response;
        });

    // Live nudges for admin spawns, bans and hosted-service saves. Clients
    // still converge without it on their ten-second poll -- this only removes
    // the wait, which is the design (MIGRATION section 30).
    host.inventory().set_event_broadcaster(
        [&host](const std::string& name, const std::string& payload) {
            host.local_coordinator().broadcast(ban_answer::event_for_everybody(name), payload);
        });

    // A ban takes the player out of the match they are in, at once: the
    // matchmaking service tells every game server over RCON, and the plugin
    // kicks them and keeps them out. Lifting a ban tells the servers to let
    // them back in. Both return immediately (the RCON is on a worker).
    host.inventory().set_ban_enforcer(ban_enforcer_for(host));


    // 19 Dec 2026: a saved name change reaches the party, queue, lobby and
    // match the player is in, not only their next search.
    host.inventory().set_name_changed_handler([&host](unsigned long long steamId64, const std::string& name) {
        host.matchmaking().player_renamed(std::to_string(steamId64), name);
    });

    load_item_schema();

    // Same database file the inventory backend reads; configured once.
    host.elo().configure(module_directory());
    host.elo().set_logger([](const std::string& line) { debug_log(line); });
    // The game server plugin already tells this host every time a map ends --
    // it POSTs the Elo result, and that payload's "matchid" is the matchmaking
    // lobby id. This is the wire between the two: the only notification the
    // host gets that a match is OVER, connected to the only thing that can act
    // on it. Without it a finished or surrendered match left every player's
    // launcher on the veto page until a presence sweep worked it out fifteen
    // minutes later.
    //
    // Bound before the matchmaking block below so it cannot be reached before
    // matchmaking exists; MatchmakingService::handle_request takes its own
    // lock and answers ok=1 for a lobby that is already gone.
    // The plugin's series_cancelled and match_abandoned events come through
    // here too, with their own reason; a cancelled series is not "completed",
    // so the player's launcher words it as a disbanded lobby.
    host.elo().set_match_ended_handler([&host](const std::string& matchId, const std::string& reason, bool completed) {
        host.matchmaking().handle_request(
            "match_ended", "lobbyId=" + matchId + "\nreason=" + (reason.empty() ? std::string("your match finished") : reason) +
                               (completed ? std::string() : std::string("\ncompleted=0")));
    });
    // 16 Dec 2026: a player left a live match and did not come back (or the
    // game server took that back): matchmaking gives or lifts the ban for
    // leaving a match. Called outside the Elo lock.
    host.elo().set_match_left_handler([&host](const std::string& matchId, const std::string& steamId,
                                              const std::string& name, bool undo) {
        host.matchmaking().handle_request(
            "match_left", "lobbyId=" + matchId + "\nsteamId=" + steamId + "\nname=" + name +
                              (undo ? std::string("\nundo=1") : std::string()));
    });
    // ---- team mode ---------------------------------------------------
    //
    // The 5v5 team mode's host half (TeamService): its own database
    // connection, its own /v1/team route, and a maintenance tick for season
    // rollover and expiries. Configured, wired and started here, cleared in
    // remove_host_services below -- tools/host_wiring_check.py reads both.
    // The release gate is inside the service (team_config), not here.
    host.team().set_logger([](const std::string& line) { debug_log(line); });
    host.team().configure(module_directory());
    host.team().set_broadcaster(
        [&host](const std::string& name, const std::string& payload) {
            host.local_coordinator().broadcast(name, payload);
        });
    host.local_coordinator().set_team_handler(
        [&host](const std::string& action, const std::string& body) {
            const TeamHttpReply reply = host.team().handle(action, body);
            return std::make_pair(reply.status, reply.body);
        });
    // The match pipeline, both directions: matchmaking tells the team
    // service which two teams formed a lobby; the Elo ingest hands it every
    // applied map result (scored as a team match when the lobby was one).
    host.matchmaking().set_team_lobby_handler(
        [&host](const std::string& lobbyId, const std::string& teamA, const std::string& teamB,
                const std::vector<std::string>& playersA, const std::vector<std::string>& playersB) {
            host.team().on_team_lobby(lobbyId, teamA, teamB, playersA, playersB);
        });
    // 10 Nov 2026: a Major lobby that fell through (or was played) -- the
    // Major opens the match again, or waits for its series result.
    host.matchmaking().set_major_lobby_ended_handler(
        [&host](const std::string& lobbyId, const std::string& state, const std::string& reason) {
            host.team().on_major_lobby_ended(lobbyId, state, reason);
        });
    host.elo().set_match_result_handler([&host](const EloMatchReport& report) {
        // 20 Dec 2026: how a normal 5v5 match ended, for the new 
        // League. Nothing is scored here. False only when neither the database
        // nor the waiting file took it: the game server then sends it again.
        const bool leagueNoted = host.team().note_league_result(report);
        const bool leagueSaved = host.team().on_match_result(report) && leagueNoted;
        // The friend-code reward: a player who has just finished their fifth
        // match (and the player whose code it was) gets the reward now, not
        // the next time one of them happens to open the Friends page.
        for (const EloMatchReport::PlayerLine& player : report.players) {
            if (player.steamId != 0 && !player.disconnected) {
                host.inventory().pay_due_referrals(player.steamId);
            }
        }
        bool extrasSaved = true;
        const bool fresh = static_cast<long long>(std::time(nullptr)) - report.timestamp < 24 * 60 * 60;
        // League night (29 Dec 2026, league_night.hpp): before the XP, which is written
        // once and can't be added to later. After a day of waiting the XP goes without.
        std::map<unsigned long long, InventoryManager::LeagueNightXp> nightXp;
        const InventoryManager::LeagueNightStep night =
            host.inventory().store_league_night(host.team().league_record(), report, nightXp);
        const bool nightWaits = night == InventoryManager::LeagueNightStep::TryAgain && fresh;
        // XP for the map (2 Nov 2026): each player's team rounds won, CS2's
        // numbers. Once per player per map, however often the result arrives.
        {
            std::vector<InventoryManager::MatchXpLine> lines;
            for (const EloMatchReport::PlayerLine& player : report.players) {
                InventoryManager::MatchXpLine line;
                line.steamId = player.steamId;
                line.teamRoundsWon = (player.team == 0 || player.team == 1) ? report.teamRounds[player.team] : 0;
                line.disconnected = player.disconnected;
                if (const auto extra = nightXp.find(player.steamId); extra != nightXp.end()) line.leagueNight = extra->second;
                lines.push_back(line);
            }
            extrasSaved = !nightWaits && host.inventory().grant_match_xp(report.matchId + "#m" + std::to_string(report.mapNumber), report.mode,
                                            lines, report.timestamp);
        }
        if (night == InventoryManager::LeagueNightStep::Stored) {
            host.inventory().give_league_night(report.matchId + "#m" + std::to_string(report.mapNumber));
        }
        // Match bonuses (4 Nov 2026, src/inventory_bonuses.cpp): first win of
        // the day, the 7 day streak, the party bonus and welcome back. Party:
        // the player's party (as matchmaking holds it now) has at least one
        // other member who played this map.
        {
            std::set<unsigned long long> inMatch;
            for (const EloMatchReport::PlayerLine& player : report.players) {
                if (player.steamId != 0) inMatch.insert(player.steamId);
            }
            std::vector<InventoryManager::MatchBonusLine> lines;
            for (const EloMatchReport::PlayerLine& player : report.players) {
                InventoryManager::MatchBonusLine line;
                line.steamId = player.steamId;
                line.won = report.winnerTeam >= 0 && player.team == report.winnerTeam;
                line.disconnected = player.disconnected;
                // 18 Nov 2026: searched from the "come and play" pop-up.
                line.comeAndPlay = !player.disconnected &&
                                   host.matchmaking().came_from_idle_nudge(std::to_string(player.steamId),
                                                                           report.matchId);
                for (const std::string& member : host.matchmaking().party_member_ids(std::to_string(player.steamId))) {
                    const unsigned long long memberId = std::strtoull(member.c_str(), nullptr, 10);
                    if (memberId != 0 && memberId != player.steamId && inMatch.count(memberId) != 0) {
                        line.inParty = true;
                        break;
                    }
                }
                lines.push_back(line);
            }
            extrasSaved = host.inventory().grant_match_bonuses(report.matchId,
                                                 report.matchId + "#m" + std::to_string(report.mapNumber),
                                                 report.timestamp, lines) && extrasSaved;
        }
        // 23 Dec 2026: XP and bonuses the database did not take are asked for
        // again too (nobody gets either twice), but only for a day: a fault that
        // never goes away must not keep a result, and with it the game server's
        // restarts, waiting for a week.
        return leagueSaved && (extrasSaved || !fresh);
    });
    host.team().set_map_pool_provider([&host] { return host.matchmaking().map_pool(); });
    host.team().set_teams_searching_provider([&host] { return host.matchmaking().teams_searching(); });
    // The Major (10 Nov 2026, round 2): is a "Playing now" match really being
    // played, and switching a team already searching over to its open match.
    host.team().set_major_live_provider([&host] {
        const MatchmakingService::MajorLiveView from = host.matchmaking().major_live_view();
        TeamService::MajorLiveView view;
        view.majorLobbyIds = from.majorLobbyIds;
        view.onServers = from.onServers;
        view.serversChecked = from.serversChecked;
        view.searchingTeams = from.searchingTeams;
        return view;
    });
    host.team().set_major_retag_handler([&host](const std::string& teamId, const std::string& opponentTeamId,
                                                const std::string& majorKey, int bestOf, int seed) {
        return host.matchmaking().retag_major_search(teamId, opponentTeamId, majorKey, bestOf, seed);
    });
    // The League's prizes (8 Oct 2026): the team service decides
    // who placed where; the inventory rolls, spawns and credits. Each call
    // takes the inventory's own lock and nothing of the team service's.
    host.team().set_reward_granter(std::make_shared<HostTeamRewardGranter>(host));
    host.team().start();

    // The auction house's host half (10 Oct 2026): same database file, same
    // broadcast, its own route and tick. The prize pool it feeds is what the
    // team service's granter above pays the Major from.
    host.auction().set_logger([](const std::string& line) { debug_log(line); });
    host.auction().configure(module_directory());
    host.auction().set_broadcaster(
        [&host](const std::string& name, const std::string& payload) {
            host.local_coordinator().broadcast(name, payload);
        });
    host.auction().set_inventory(std::make_shared<HostAuctionInventory>(host));
    host.local_coordinator().set_auction_handler(
        [&host](const std::string& action, const std::string& body) {
            const TeamHttpReply reply = host.auction().handle(action, body);
            return std::make_pair(reply.status, reply.body);
        });
    host.auction().start();
    // ---- the Weekly Cup (25 Oct 2026) ---------------------------------
    //
    // Its own /v1/cup route and tick. It starts cup matches in matchmaking,
    // and the Elo ingest hands it the end of every cup series.
    host.cup().set_logger([](const std::string& line) { debug_log(line); });
    host.cup().configure(module_directory());
    host.cup().set_broadcaster(
        [&host](const std::string& name, const std::string& payload) {
            host.local_coordinator().broadcast(name, payload);
        });
    host.cup().set_matchmaking(&host.matchmaking());
    // The prize cases: rolled and given the way the League's are.
    host.cup().set_reward_granter(std::make_shared<HostTeamRewardGranter>(host));
    // ---- the Wednesday 2v2 cup (24 Dec 2026) ---------------------------
    //
    // The same service a second time: cup_events_2v2, settings row 2,
    // /v1/cup2 (actions marked "two_"), event "cup2.update". Its ids start at
    // 1,000,000, so a "cup-<id>-..." series result goes to the cup that owns
    // the id. It starts switched off (Settings::two_v_two).
    host.cup2().set_logger([](const std::string& line) { debug_log("2v2 " + line); });
    host.cup2().configure(module_directory());
    host.cup2().set_broadcaster(
        [&host](const std::string& name, const std::string& payload) {
            host.local_coordinator().broadcast(name, payload);
        });
    host.cup2().set_matchmaking(&host.matchmaking());
    host.cup2().set_reward_granter(std::make_shared<HostTeamRewardGranter>(host));
    host.cup().set_other_cup_busy(
        [&host](const std::string& id, std::string& reason) { return host.cup2().player_is_busy(id, reason); });
    host.cup().set_extras_link(cup_extras_link());
    host.cup2().set_extras_link(cup_extras_link());
    host.cup2().set_other_cup_busy(
        [&host](const std::string& id, std::string& reason) { return host.cup().player_is_busy(id, reason); });
    host.local_coordinator().set_cup_handler(
        [&host](const std::string& action, const std::string& body) {
            const bool two = action.rfind("two_", 0) == 0;
            const TeamHttpReply reply = two ? host.cup2().handle(action.substr(4), body) : host.cup().handle(action, body);
            return std::make_pair(reply.status, reply.body);
        });
    // A series result moves the Weekly Cup ("cup-...") or the Major ("major-...") on.
    host.elo().set_series_result_handler([&host](const EloSeriesResult& result) {
        if (result.matchId.rfind("major-", 0) == 0) {
            return host.team().on_major_series_result(result);
        }
        unsigned long long cupId = 0;
        if (std::sscanf(result.matchId.c_str(), "cup-%llu-", &cupId) == 1 && cupId >= cup::kFirst2v2CupId) {
            return host.cup2().on_series_result(result);
        }
        return host.cup().on_series_result(result);
    });
    host.cup().start();
    host.cup2().start();

    // ---- honour duels (2 Nov 2026) --------------------------------------
    //
    // Its own /v1/duel route, timer and UDP log listener. Settings in
    // csgo_project_duels.cfg; without it duels are simply off.
    host.duels().set_logger([](const std::string& line) { debug_log(line); });
    host.duels().configure(module_directory());
    // 22 Dec 2026: nobody searches for a match while they are in one (duel_gate.hpp).
    {
        duel_gate::Gate gate;
        gate.hold = [&host](const std::vector<duel_gate::Player>& players, const std::string& asker, bool agreed,
                            std::string& inMatch) {
            return host.matchmaking().hold_for_duel(players, asker, agreed, inMatch);
        };
        gate.sync = [&host](const std::vector<duel_gate::Player>& players) { host.matchmaking().sync_duels(players); };
        gate.inMatch = [&host](const std::string& playerId) { return host.matchmaking().is_in_match(playerId); };
        gate.matchDue = [&host](const std::string& playerId, long long now, long long within) {
            std::string reason = host.cup().match_due(playerId, now, within);
            if (reason.empty()) reason = host.cup2().match_due(playerId, now, within);
            return reason.empty() ? host.team().match_due(std::strtoull(playerId.c_str(), nullptr, 10), now, within)
                                  : reason;
        };
        host.duels().set_gate(std::move(gate));
    }
    host.duels().set_broadcaster(
        [&host](const std::string& name, const std::string& payload) {
            host.local_coordinator().broadcast(name, payload);
        });
    host.local_coordinator().set_duel_handler(
        [&host](const std::string& action, const std::string& body) {
            const TeamHttpReply reply = host.duels().handle(action, body);
            return std::make_pair(reply.status, reply.body);
        });
    host.duels().start();

    // ---- the host's own web pages --------------------------------------
    //
    // Signing in through Steam, and the website's skin database
    // (host_web_service.hpp). Cleared in remove_host_services below.
    host.web().set_logger([](const std::string& line) { debug_log(line); });
    host.web().configure(module_directory());
    host.web().set_backend(std::make_shared<HostWebBackend>());
    // 22 Dec 2026: the launcher's "Sign in through Steam", and forgetting an
    // account whose sign-in ended (account_claim_rules.hpp).
    host.inventory().set_steam_proof_checker([&host](unsigned long long steamId, const std::string& code,
                                                     const std::string& verifier, bool use) {
        switch (host.web().check_launcher_proof(steamId, code, verifier, use)) {
            case HostWebService::LauncherProof::Good: return InventoryManager::SteamProofAnswer::Good;
            case HostWebService::LauncherProof::WrongAccount: return InventoryManager::SteamProofAnswer::WrongAccount;
            case HostWebService::LauncherProof::Expired: break;
        }
        return InventoryManager::SteamProofAnswer::Expired;
    });
    host.inventory().set_sign_in_ended_handler([&host](unsigned long long steamId) {
        forget_player_token(steamId);
        host.auction().forget_caller(steamId);
    });
    host.local_coordinator().set_web_handler(
        [&host](const std::string& method, const std::string& path, const std::string& query,
                const std::string& /*authorization*/, const std::string& /*body*/, const std::string& peer) {
            WebRequest request;
            request.method = method;
            request.path = path;
            request.query = query;
            request.peer = peer;
            request.cookie = LocalCoordinator::current_cookie();
            WebReply reply = host.web().handle(request);
            LocalCoordinator::WebRouteReply answer;
            answer.status = reply.status;
            answer.contentType = reply.contentType;
            answer.location = reply.location;
            answer.body = std::move(reply.body);
            answer.headers = reply.headers;
            return answer;
        });

    // ---- the partner API (22 Nov 2026) ---------------------------------
    //
    // Read-only routes under /v1/partner/ for sites such as cstracker.gg,
    // behind partner keys kept in csgo_project_partners.cfg (made on
    // first start). Its own database connection. Cleared in
    // remove_host_services below.
    host.partner().set_logger([](const std::string& line) { debug_log(line); });
    host.partner().configure(module_directory());
    host.local_coordinator().set_partner_handler(
        [&host](const std::string& method, const std::string& path, const std::string& query,
                const std::string& authorization, const std::string& /*body*/, const std::string& peer) {
            PartnerRequest request;
            request.method = method;
            request.path = path;
            request.query = query;
            request.authorization = authorization;
            request.peer = peer;
            const PartnerReply reply = host.partner().handle(request);
            LocalCoordinator::WebRouteReply answer;
            answer.status = reply.status;
            answer.body = reply.body;
            answer.cacheControl = reply.cacheControl;
            answer.headers = reply.headers;
            return answer;
        });

    // ---- the numbers -----------------------------------------------
    //
    // Matchmaking hands over each minute's counts and every ended search;
    // StatsService stores them and serves /v1/stats/. Cleared in
    // remove_host_services below.
    host.stats().set_logger([](const std::string& line) { debug_log(line); });
    host.stats().configure(module_directory());
    host.matchmaking().set_stats_sink(
        [&host](const StatsMinute& minute, const std::vector<StatsSearchEnd>& searches) {
            host.stats().record(minute, searches);
        });
    // Each match config carries the end of match drops the memberships give,
    // as they are set at that moment (Admin, Donator perks).
    host.matchmaking().set_match_cvars_provider(
        [&host] { return member_perks_match_cvars(current_member_perks(host)); });
    const RoleApi roleApi = load_role_api(module_directory());
    // 25 Oct 2026: Supporter and Supporter+ lose less when they sell -- a
    // lower auction tax and a few points more on quick sells, as set in
    // Admin, Donator perks. The role is the website's answer (remembered for
    // ten minutes by lookup_supporter_role); no answer means no member rate.
    // 22 Dec 2026: the Sunday coaching session. Its own thread and database
    // connection, so matchmaking never waits for it; switched on in
    // csgo_project_sunday.cfg (off by default). Membership with the coach's rule.
    host.sunday().set_logger([](const std::string& line) { debug_log(line); });
    host.sunday().configure(module_directory());
    host.sunday().set_access_check([&host, roleApi](unsigned long long steamId) {
        const bool staff = host.inventory().is_staff(steamId);
        return coach_access::decide(staff, staff ? std::string() : lookup_supporter_role(roleApi, std::to_string(steamId)));
    });
    host.sunday().start();
    // 23 Dec 2026: Your 2026. Its own thread and database connection; the job
    // and who sees a card are switched in csgo_project_yearcard.cfg
    // (show=off and job=stop by default, read again every 30 seconds).
    host.yearCard().set_logger([](const std::string& line) { debug_log(line); });
    host.yearCard().configure(module_directory());
    host.yearCard().start();
    host.auction().set_member_sale_terms([&host, roleApi](unsigned long long steamId, int houseTaxPercent) {
        AuctionService::MemberSaleTerms terms;
        const std::string role = lookup_supporter_role(roleApi, std::to_string(steamId));
        terms.tier = role == "supporter" ? 2 : role == "donator" ? 1 : 0;
        if (terms.tier == 0) {
            return terms;
        }
        const MemberPerks perks = current_member_perks(host);
        terms.auctionTaxPercent = member_auction_tax_percent(perks, terms.tier, houseTaxPercent);
        terms.quickSellBonusPercent = member_quick_sell_bonus(perks, terms.tier);
        return terms;
    });
    // ---- the website's item reads (11 Nov 2026) ------------------------
    //
    // POST /v1/stats/web_items: the website asks here for a player's
    // inventory and for item prices, so it shows exactly what the launcher
    // shows -- the host's own read of the items and the launcher's own
    // pricing (web_items.hpp). Its own password, csgo_project_web_items.cfg
    // beside the host, and only from this machine unless that file says
    // otherwise. Answered inside the stats route below, so no new route is
    // wired and nothing new has to be cleared in remove_host_services.
    const std::shared_ptr<WebItemsService> webItems = std::make_shared<WebItemsService>();
    webItems->set_logger([](const std::string& line) { debug_log(line); });
    webItems->configure(module_directory());
    {
        const std::shared_ptr<ItemImageResolver> pictures = std::make_shared<ItemImageResolver>();
        webItems->set_sources(
            [&host](unsigned long long steamId, std::vector<InventoryItem>& items, std::string& error) {
                return host.inventory().web_inventory(steamId, items, error);
            },
            [&host](const std::vector<unsigned long long>& ids, std::vector<InventoryItem>& items,
                    std::string& error) { return host.inventory().web_items(ids, items, error); },
            [pictures](const InventoryItem& item) { return pictures->url_for(item); });
    }
    const LocalCoordinator::StatsRouteHandler statsRoute =
        [&host, roleApi, webItems](const std::string& method, const std::string& action, const std::string& query,
                                   const std::string& body, const std::string& peer) {
            // The website's item reads (11 Nov 2026): password and limits are
            // checked by the service itself.
            if (action == "web_items") {
                return std::make_pair(std::string("application/json"), webItems->handle(method, body, peer));
            }
            // 19 Nov 2026: uploading clips to YouTube and TikTok.
            if (action == "video_config" && method == "GET") {
                return std::make_pair(std::string("application/json"), video_config_route());
            }
            if (action == "video_token" && method == "POST") {
                return std::make_pair(std::string("application/json"), video_token_route(host, body));
            }
            // 28 Nov 2026, the Montage Maker: a member's own matches' server
            // recordings (the list, or a signed link to one).
            if (action == "montage_demos" && method == "POST") {
                return std::make_pair(std::string("application/json"), montage_demos_route(host, roleApi, body));
            }
            // 22 Dec 2026: the personal coach, for the signed-in player only.
            if (action == "coach" && method == "POST") {
                return std::make_pair(std::string("application/json"), coach_route(host, roleApi, body));
            }
            // Which supporter role a player holds, for the launcher's extras.
            // Asked of the website, not the database, so it is answered here
            // and never touches StatsService.
            if (action == "perks" && method == "GET") {
                // 7 Oct 2026: the owners' switches. Name colours off means
                // nobody is answered as a member in the list for colouring
                // names; "clips" says who may make highlight clips.
                const MemberPerks memberPerks = current_member_perks(host);
                // 5 Oct 2026: several players at once (steamIds=a,b,c), for
                // colouring names in the launcher: which membership each one
                // holds and whether they are staff. Staff is read from the
                // admin whitelist and remembered for five minutes.
                const std::size_t many = query.find("steamIds=");
                if (many != std::string::npos && (many == 0 || query[many - 1] == '&')) {
                    const std::size_t end = query.find('&', many);
                    const std::string list = query.substr(
                        many + 9, end == std::string::npos ? std::string::npos : end - many - 9);
                    struct StaffKnown {
                        bool staff = false;
                        long long until = 0;
                    };
                    static std::mutex staffMutex;
                    static std::unordered_map<std::string, StaffKnown> staffKnown;
                    const long long now = static_cast<long long>(std::time(nullptr));
                    std::string out = "{\"ok\":true,\"players\":[";
                    std::size_t count = 0;
                    bool roleApiDown = false;
                    std::size_t from = 0;
                    while (from <= list.size() && count < 64) {
                        std::size_t to = list.find(',', from);
                        if (to == std::string::npos) {
                            to = list.size();
                        }
                        const std::string id = list.substr(from, to - from);
                        from = to + 1;
                        const bool digits = !id.empty() && id.size() <= 20 &&
                                            std::all_of(id.begin(), id.end(),
                                                        [](unsigned char c) { return std::isdigit(c) != 0; });
                        if (!digits) {
                            continue;
                        }
                        bool staff = false;
                        bool staffCached = false;
                        {
                            std::lock_guard<std::mutex> lock(staffMutex);
                            const auto found = staffKnown.find(id);
                            if (found != staffKnown.end() && found->second.until > now) {
                                staff = found->second.staff;
                                staffCached = true;
                            }
                        }
                        if (!staffCached) {
                            staff = host.inventory().is_staff(std::strtoull(id.c_str(), nullptr, 10));
                            std::lock_guard<std::mutex> lock(staffMutex);
                            if (staffKnown.size() > 20000) {
                                staffKnown.clear();
                            }
                            staffKnown[id] = StaffKnown{staff, now + 300};
                        }
                        // One player the website could not answer for means
                        // it is not set up or not reachable: stop asking for
                        // the rest of this list rather than wait on each.
                        std::string role;
                        if (!roleApiDown) {
                            role = lookup_supporter_role(roleApi, id);
                            if (role.empty()) {
                                roleApiDown = true;
                            }
                        }
                        const bool member = memberPerks.nameColours && (role == "donator" || role == "supporter");
                        out += std::string(count == 0 ? "" : ",") + "{\"steamId\":\"" + id + "\",\"role\":\"" +
                               (member ? role : std::string("player")) + "\",\"staff\":" +
                               (staff ? "true" : "false") + "}";
                        ++count;
                    }
                    out += "],\"clips\":\"" + memberPerks.clips + "\"}";
                    return std::make_pair(std::string("application/json"), out);
                }
                std::string steamId;
                const std::size_t at = query.find("steamId=");
                if (at != std::string::npos && (at == 0 || query[at - 1] == '&')) {
                    steamId = query.substr(at + 8, query.find('&', at) == std::string::npos
                                                       ? std::string::npos
                                                       : query.find('&', at) - at - 8);
                }
                const bool digits = !steamId.empty() && steamId.size() <= 20 &&
                                    std::all_of(steamId.begin(), steamId.end(),
                                                [](unsigned char c) { return std::isdigit(c) != 0; });
                const std::string role = digits ? lookup_supporter_role(roleApi, steamId) : std::string();
                const bool supporter = role == "donator" || role == "supporter";
                // 19 Nov 2026: the free and paid limits, for the launcher to
                // lock what players without a membership do not get.
                const std::string limits =
                    std::string(",\"limits\":{\"freeClips\":") + std::to_string(memberPerks.freeClipsPerDay) +
                    ",\"replay\":" + (memberPerks.lockReplay ? "true" : "false") +
                    ",\"replayHours\":" + std::to_string(memberPerks.freeReplayHours) +
                    ",\"stats\":" + (memberPerks.lockStats ? "true" : "false") +
                    ",\"coach\":" + (memberPerks.lockCoach ? "true" : "false") + "}";
                return std::make_pair(std::string("application/json"),
                                      std::string("{\"ok\":true,\"role\":\"") +
                                          (supporter ? role : std::string("player")) + "\",\"supporter\":" +
                                          (supporter ? "true" : "false") + ",\"clips\":\"" + memberPerks.clips +
                                          "\"" + limits + "}");
            }
            // Match analysis is only taken from the game servers.
            if ((action == "analysis" || action == "analysis_replay" || action == "analysis_baselines") &&
                method == "POST" &&
                !host.matchmaking().trusts_report_source(peer)) {
                debug_log("Refused a match analysis from " + (peer.empty() ? std::string("an unknown address") : peer) +
                          ": it is not a game server in csgo_project_matchmaking.cfg (add it to trusted_report_ips= if it is one).");
                return std::make_pair(std::string("application/json"),
                                      std::string("{\"ok\":false,\"error\":\"Only game servers may send an analysis.\"}"));
            }
            return host.stats().handle(method, action, query, body, peer);
        };
    // 19 Nov 2026: make csgo_project_video_upload.cfg (empty) at start,
    // so the owner finds it beside the host to fill in.
    load_video_upload_keys();
    host.local_coordinator().set_stats_handler(statsRoute);
    // And the busiest hours back the other way, for every launcher's news panel.
    host.stats().set_busy_window_sink([&host](int fromHour, int toHour) {
        host.matchmaking().set_busy_window(fromHour, toHour);
    });
    // The league teams searching right now, for the Discord bot's feed.
    host.stats().set_team_search_provider([&host] { return host.matchmaking().teams_searching_list(); });
    // 4 Nov 2026: the bot's daily post shows yesterday's best drops too.
    host.stats().set_top_drops_provider(
        [&host](long long from, long long to) { return host.inventory().top_drops_between(from, to, 5); });
    host.stats().start();

    // ---- host upkeep (8 Nov 2026) --------------------------------------
    //
    // Float medals worked out in the background, and items quick sold or
    // deleted more than csgo_project_upkeep.cfg's dead_item_days ago
    // cleared out with their history. Its own database connection and
    // thread. Stopped in remove_host_services below.
    host.upkeep().set_logger([](const std::string& line) { debug_log(line); });
    host.upkeep().configure(module_directory());
    // Friend and creator code rewards that had to wait or were left half done,
    // and taking unopened cases back after a cheating ban (20 Dec 2026).
    host.upkeep().set_two_minute_job([&host] {
        host.inventory().referral_upkeep();
        host.inventory().account_claim_upkeep();
        host.inventory().match_drops_upkeep();
        host.inventory().league_night_upkeep();
    });
    host.upkeep().start();

    // ---- the Discord bot's invite codes ------------------------------
    //
    // POST /v1/invites/for-player: the bot asks for a code when it approves
    // a player through the Discord join check, and DMs it to them. Its own
    // password (see load_bot_invite_token above); cleared in
    // remove_host_services below.
    {
        const std::string inviteToken = load_bot_invite_token(module_directory());
        host.local_coordinator().set_bot_invite_handler(
            [&host, inviteToken](const std::string& authorization, const std::string& body) {
                const std::string prefix = "Bearer ";
                const std::string presented = authorization.rfind(prefix, 0) == 0
                                                  ? authorization.substr(prefix.size())
                                                  : std::string();
                if (inviteToken.empty() || !same_secret(presented, inviteToken)) {
                    const std::string peer = LocalCoordinator::current_peer_address();
                    debug_log("Refused a Discord bot invite request from " +
                              (peer.empty() ? std::string("an unknown address") : peer) +
                              ": wrong or missing password.");
                    return std::make_pair(401, std::string("{\"ok\":false,\"error\":\"unauthorised\"}"));
                }
                return host.inventory().handle_bot_invite(body);
            });
        // The daily copy of every proven Discord link into player_discord
        // (11 Nov 2026, discord_link_host.cpp). Stopped in remove_host_services.
        discord_link_host::start_daily_copy(host);
        // GET /v1/bot/bans (10 Nov 2026): every permanent launcher ban, so the
        // bot bans the same player on Discord. Same password, checked the same way.
        host.local_coordinator().set_bot_bans_handler([&host, inviteToken](const std::string& authorization) {
            const std::string prefix = "Bearer ";
            const std::string presented =
                authorization.rfind(prefix, 0) == 0 ? authorization.substr(prefix.size()) : std::string();
            if (inviteToken.empty() || !same_secret(presented, inviteToken)) {
                const std::string peer = LocalCoordinator::current_peer_address();
                debug_log("Refused a Discord bot ban list request from " +
                          (peer.empty() ? std::string("an unknown address") : peer) +
                          ": wrong or missing password.");
                return std::make_pair(401, std::string("{\"ok\":false,\"error\":\"unauthorised\"}"));
            }
            return host.inventory().handle_bot_bans();
        });
        // /v1/bot/identity/... and /v1/bot/payout (14 Nov 2026): identity
        // token resets a moderator asks for, and giveaway payouts of launcher
        // balance and Stars. Same password, checked the same way.
        host.local_coordinator().set_bot_actions_handler(
            [&host, inviteToken](const std::string& method, const std::string& action,
                                 const std::string& authorization, const std::string& body) {
                const std::string prefix = "Bearer ";
                const std::string presented =
                    authorization.rfind(prefix, 0) == 0 ? authorization.substr(prefix.size()) : std::string();
                if (inviteToken.empty() || !same_secret(presented, inviteToken)) {
                    const std::string peer = LocalCoordinator::current_peer_address();
                    debug_log("Refused a Discord bot request (" + action + ") from " +
                              (peer.empty() ? std::string("an unknown address") : peer) +
                              ": wrong or missing password.");
                    return std::make_pair(401, std::string("{\"ok\":false,\"error\":\"unauthorised\"}"));
                }
                if (action.rfind("identity/", 0) == 0) {
                    return host.inventory().handle_bot_identity(method, action.substr(9), body);
                }
                // /v1/bot/crash/feed and /v1/bot/crash/done (22 Dec 2026): the
                // launcher's crash ticket button (crash_tickets.hpp).
                if (action.rfind("crash/", 0) == 0) {
                    return host.inventory().handle_bot_crash(method, action.substr(6), body);
                }
                // 23 Dec 2026: the website's Messages page, unread counts only
                // (inventory_manager_messages.cpp).
                if (action.rfind("messages/", 0) == 0) {
                    return host.inventory().handle_bot_messages(method, action.substr(9), body);
                }
                // 23 Dec 2026: the "verified on our website" mark added to an
                // account that already exists (inventory_manager_messages.cpp).
                if (action == "web-verified") {
                    return host.inventory().handle_bot_web_verified(method, body);
                }
                // 27 Dec 2026: POST /v1/bot/join-approved, the Discord bot's yes for
                // join in the launcher (inventory_manager_join.cpp).
                if (action == "join-approved") {
                    return host.inventory().handle_bot_join_approved(method, body);
                }
                // 29 Dec 2026: the Discord bot fetches waiting join questions and
                // answers them, so nothing goes over the open line (join_bot_line.hpp).
                if (action == "join-line") {
                    return join_bot_line::handle(method, body, host.inventory().join_in_launcher_on());
                }
                // 23 Dec 2026: GET /v1/bot/features, the host's clear sign of
                // what it understands, so the bot never has to guess from
                // another route (it used to take the crash feed as the sign).
                //   invite_check_state  "state" and "retryAt" on POST /v1/invites/for-player
                //   invite_via_web      "via": "web" on the same route
                //   messages_unread     POST /v1/bot/messages/unread
                //   player_names        POST /v1/bot/messages/names (launcher names
                //                       for players with no Discord)
                //   web_verified_later  POST /v1/bot/web-verified (the mark added
                //                       later, with the account's own code as proof)
                //   disk_space          GET /v1/bot/disk (free space, read in memory)
                //   health_look         GET /v1/bot/health (database answering, newest backup)
                // A host without this route answers 404: the bot then sends none of them.
                if (action == "features") {
                    if (method != "GET") {
                        return std::make_pair(405, std::string("{\"ok\":false,\"error\":\"GET only\"}"));
                    }
                    // join_in_launcher only while the host's setting is on (27 Dec 2026).
                    return std::make_pair(200, bot_messages::features_json(host.inventory().join_in_launcher_on()));
                }
                // 23 Dec 2026: free space on the drives, for the bot's private
                // low disk warning to the owner (disk_space.hpp). Memory only, so
                // it still answers when the disk is full. Never deletes anything.
                if (action == "disk") {
                    if (method != "GET") {
                        return std::make_pair(405, std::string("{\"ok\":false,\"error\":\"GET only\"}"));
                    }
                    return std::make_pair(200, disk_space::host_watch().answer(static_cast<long long>(std::time(nullptr))));
                }
                // 24 Dec 2026: the bot's morning check: is the database
                // answering, and the newest backup's time and size
                // (host_health.hpp). Waits at most 5 seconds, also when the
                // database hangs. Never opens a backup, never names a folder.
                if (action == "health") {
                    if (method != "GET") {
                        return std::make_pair(405, std::string("{\"ok\":false,\"error\":\"GET only\"}"));
                    }
                    std::shared_ptr<host_health::Watch> health;
                    {
                        std::lock_guard<std::mutex> lock(g_healthMutex);
                        health = g_health;
                    }
                    if (!health) {
                        return std::make_pair(200, host_health::answer_json(-1, host_health::BackupLook{}));
                    }
                    return std::make_pair(200, health->answer());
                }
                if (action == "payout") {
                    if (method != "POST") {
                        return std::make_pair(405, std::string("{\"ok\":false,\"error\":\"POST only\"}"));
                    }
                    return host.inventory().handle_bot_payout(body);
                }
                // A ban appeal accepted on Discord lifts the ban (16 Dec 2026).
                if (action == "appeal-lift") {
                    if (method != "POST") {
                        return std::make_pair(405, std::string("{\"ok\":false,\"error\":\"POST only\"}"));
                    }
                    return host.inventory().handle_bot_appeal_lift(body);
                }
                // 22 Dec 2026: before Accept, the bot asks whether a ban newer
                // than the appeal is active. Never lifts anything.
                if (action == "appeal-lift/check") {
                    if (method != "POST") {
                        return std::make_pair(405, std::string("{\"ok\":false,\"error\":\"POST only\"}"));
                    }
                    return host.inventory().handle_bot_appeal_lift(body, true);
                }
                // The social post reward's cases (18 Nov 2026), and taking
                // them back when staff remove a claimed post.
                if (action == "social-reward" || action == "social-reward/take-back") {
                    if (method != "POST") {
                        return std::make_pair(405, std::string("{\"ok\":false,\"error\":\"POST only\"}"));
                    }
                    return action == "social-reward" ? host.inventory().handle_bot_social_reward(body)
                                                     : host.inventory().handle_bot_social_take_back(body);
                }
                return std::make_pair(404, std::string("{\"ok\":false,\"error\":\"not_found\"}"));
            });
    }

    // The other direction: matchmaking asks the Elo history for each roster
    // player's recent form when a lobby forms, which is what the veto page
    // shows for the anonymous opposing team. Player ids are steam64 strings.
    host.matchmaking().set_form_lookup([&host](const std::string& playerId, int limit) {
        return host.elo().recent_form(std::strtoull(playerId.c_str(), nullptr, 10), limit);
    });
    // And each roster player's rank tier, which travels in the match config
    // so the game server plugin can put it next to their name ("a player | C1").
    // Empty while a player is still in placements -- the same rule the
    // profile API applies, so a hidden rating stays hidden in-game too.
    // A Wingman lobby gets the Wingman tier: Wingman has its own rating.
    host.matchmaking().set_rank_lookup([&host](const std::string& playerId, const std::string& mode) {
        return host.elo().rank_tier(std::strtoull(playerId.c_str(), nullptr, 10), mode);
    });
    // And each searcher's current name as the database has it, which is the
    // name the game server forces on them in the match. The name a launcher
    // sends can be an old one (8 Oct 2026: renamed players kept their old
    // name in game while Discord already showed the new one).
    // 6 Dec 2026: who queued together in each lobby, so a cheater's ban can
    // take back what their party won with them (cheat_refunds.hpp).
    host.matchmaking().set_party_recorder(
        [&host](const std::string& lobbyId, const std::vector<std::pair<std::string, std::string>>& parties) {
            std::vector<std::pair<unsigned long long, std::string>> players;
            for (const auto& entry : parties) {
                players.emplace_back(std::strtoull(entry.first.c_str(), nullptr, 10), entry.second);
            }
            host.elo().record_parties(lobbyId, players);
        });
    // 20 Dec 2026: every normal 5v5 lobby, for the new League. The
    // note itself is all that happens here; LeagueRecord saves it.
    host.matchmaking().set_roster_recorder(
        [&host](const std::string& lobbyId, long long formedAt,
                const std::array<std::vector<std::pair<std::string, std::string>>, 2>& sides) {
            LeagueLobby lobby;
            lobby.lobbyId = lobbyId;
            lobby.formedAt = formedAt;
            for (std::size_t side = 0; side < 2; ++side) {
                for (const auto& player : sides[side]) {
                    lobby.sides[side].push_back(
                        LeagueSeat{std::strtoull(player.first.c_str(), nullptr, 10), player.second});
                }
            }
            host.team().league_record().note_lobby(std::move(lobby));
        });
    // 24 Dec 2026: and when one ends without being played, so the league
    // points do not wait for it.
    host.matchmaking().set_lobby_end_recorder([&host](const std::string& lobbyId, const std::string& outcome) {
        host.team().league_record().note_lobby_end(lobbyId, outcome);
    });
    host.matchmaking().set_ban_lookup([&host](const std::string& playerId, std::string& message) {
        return host.inventory().is_player_banned(std::strtoull(playerId.c_str(), nullptr, 10), message,
                                                 BanScope::Matchmaking);
    });
    host.matchmaking().set_name_lookup([&host](const std::string& playerId) {
        return host.elo().shown_name(std::strtoull(playerId.c_str(), nullptr, 10));
    });
    // 9 Dec 2026: the launcher's veto team chat, kept 7 days for abusive chat
    // reports (report_chat.hpp), beside what players type in game.
    host.matchmaking().set_chat_recorder([&host](const std::string& lobbyId, const std::string& playerId,
                                                 const std::string& playerName, const std::string& text) {
        EloService::ChatLine line;
        line.steamId = std::strtoull(playerId.c_str(), nullptr, 10);
        line.name = playerName;
        line.teamOnly = true;
        line.text = text;
        host.elo().record_chat("lobby", lobbyId, std::string(), std::string(), {line});
    });
    // And each searcher's rating, so a formed match is split into two fair
    // teams rather than dealt in queue order.
    // A Wingman search is balanced on the Wingman rating.
    host.matchmaking().set_rating_lookup([&host](const std::string& playerId, const std::string& mode) {
        return host.elo().matchmaking_rating(std::strtoull(playerId.c_str(), nullptr, 10), mode);
    });
    // 6 Dec 2026: the rating lost for breaking up a full lobby (cfg
    // leave_elo_penalty); Wingman rating for a Wingman lobby. Saved once per
    // player per lobby.
    host.matchmaking().set_leave_penalty_handler([&host](const std::string& playerId, int amount,
                                                         const std::string& key, const std::string& mode) {
        if (amount < 0) {  // given back (23 Dec 2026)
            return host.elo().return_leave_penalty(std::strtoull(playerId.c_str(), nullptr, 10), key, mode);
        }
        return host.elo().apply_leave_penalty(std::strtoull(playerId.c_str(), nullptr, 10), amount, key, mode);
    });
    // And how many matches each searcher has played, so a new player's first
    // games keep them away from the highest rated players where possible.
    // Where match demos are uploaded, for the links in the admin report list.
    host.inventory().set_demo_url_provider([&host] { return host.matchmaking().demo_base_url(); });
    // 8 Dec 2026: deleting Case Watch's anonymous copies on the game
    // server box once a case is done (inventory_progression.cpp). On a thread
    // of its own, so the database lock is never held over the network. The
    // box also deletes anything older than three weeks, so a missed one is
    // still cleaned up.
    host.inventory().set_watch_copy_deleter(delete_watch_copies);
    // 5 Dec 2026: every match the player has ever finished, not this season's
    // placements (those went back to 0 for everyone at each season reset, so
    // every returning player counted as new for their first matches).
    host.matchmaking().set_matches_lookup([&host](const std::string& playerId) {
        return host.elo().matches_played_ever(std::strtoull(playerId.c_str(), nullptr, 10), 50);
    });
    // And each searcher's usual role (AWPer, entry and so on) from their
    // analysed maps, so the roles are shared out fairly between the teams
    // and the lobby screen can show them (2 Nov 2026).
    host.matchmaking().set_role_lookup([&host](const std::string& playerId) {
        return host.stats().player_role(playerId);
    });

    // ---- matchmaking ------------------------------------------------------
    //
    // THIS BLOCK WAS LOST when the hosting core moved out of WebViewHost, and
    // losing it is why a finished veto stopped reaching the game server. None
    // of it failed loudly: LocalCoordinator holds the matchmaking handler in a
    // std::function that simply stayed EMPTY, and every /v1/mm route checks it
    // for null and answers politely.
    //
    // So GET /v1/mm/match_config returned an empty body -- the SourceMod plugin
    // fetched nothing, whitelisted nobody and never changed map -- and GET
    // /v1/mm/server_ready answered "Matchmaking is not running.", so the lobby
    // sat in "changing_map" and CONNECT never unlocked. A null callback is not
    // an error anywhere, which is exactly what made this quiet.
    //
    // AppHost::stop_services() still stopped the service, so the teardown half
    // survived the move while the startup half did not. That asymmetry is the
    // tell, and it is worth remembering: a service whose stop() is called from
    // a destructor and whose start() is called from a front end will look fine
    // in every place except the one that matters.
    // The logger goes on FIRST, before anything that has something to say.
    // configure() logs the one line that settles where the config was read
    // from and how many game servers came out of it -- and it was called one
    // line above this, into a std::function that was still empty, so that line
    // went nowhere. Every launcher log in the repo shows "MM: matchmaking
    // service started." and no "MM: configured ...", which reads exactly like
    // a config file that was never found whether or not one was.
    host.matchmaking().set_logger([](const std::string& line) { debug_log(line); });
    host.matchmaking().configure(module_directory());
    // The fallback for public_base_url. The cfg's own value wins where it is
    // set; this is what makes a same-machine game server work without one, and
    // without it a host with no public_base_url cannot push a config at all.
    host.matchmaking().set_default_public_base_url(host.settings().coordinatorUrl);
    host.matchmaking().set_broadcast(
        [&host](const std::string& name, const std::string& payload) {
            host.local_coordinator().broadcast(name, payload);
        });
    host.local_coordinator().set_matchmaking_handler(
        [&host](const std::string& action, const std::string& body) {
            // 7 Oct 2026: the checks that used to be written out here (and,
            // slightly differently, in CoordinatorBootstrap) are now one
            // function both places call: handle_matchmaking_request, above.
            return handle_matchmaking_request(host, action, body);
        });
    // Server-authoritative presence: queue membership, a live lobby and the
    // RCON player probe all beat the client heartbeat. Consulted per player,
    // and -1 means "no opinion", so an unwired provider looked identical to a
    // service with nothing to say -- the second silent failure in this block.
    host.inventory().set_presence_override_provider(
        [&host](unsigned long long steamId64) {
            return host.matchmaking().presence_code_for(std::to_string(steamId64));
        });
    // 23 Dec 2026: the first free space reading, at start (disk_space.hpp).
    disk_space::host_watch().refresh(static_cast<long long>(std::time(nullptr)));
    // 24 Dec 2026: the bot's morning check (host_health.hpp).
    {
        std::shared_ptr<host_health::Watch> health = make_health_watch();
        std::lock_guard<std::mutex> lock(g_healthMutex);
        g_health = std::move(health);
    }

    // Last, and only after the handlers exist: start() spawns the 1 Hz timer
    // that expires ban turns and ready checks, and it can reach the broadcast
    // and the coordinator the moment it is running.
    host.matchmaking().start();

    // ---- match drops (23 Dec 2026) -------------------------------------
    //
    // POST /v1/drops/...: a game server says who earned drops, and the host
    // rolls and gives them. Only from a game server (or this machine), by the
    // same check as the match results below: port 3100 is open to everybody,
    // and a report from anywhere else would be free items.
    {
        const RoleApi roleApi = load_role_api(module_directory());
        host.local_coordinator().set_drops_handler([&host, roleApi](const std::string& action, const std::string& body) {
            const std::string peer = LocalCoordinator::current_peer_address();
            if (!host.matchmaking().trusts_report_source(peer)) {
                debug_log("Refused a match drops report from " + (peer.empty() ? std::string("an unknown address") : peer) +
                          ": it is not a game server in csgo_project_matchmaking.cfg. If it is a real game "
                          "server, add its address to trusted_report_ips= in that file.");
                host.inventory().note_drops_turned_away(peer.empty() ? std::string("unknown") : peer);
                return std::string("{\"ok\":false,\"refused\":true,\"error\":\"Match drops are only accepted from the game servers.\"}");
            }
            return host.inventory().match_drops_request(
                action, body,
                [&roleApi](unsigned long long steamId) { return lookup_supporter_role(roleApi, std::to_string(steamId)); },
                [] { return g_websiteDropLimit.load(); });
        });
    }

    // LAST OF ALL (23 Dec 2026): the door the match results come in by. It used
    // to open before the League, the cups, XP and the leave bans were connected
    // to it, so a result sent in that moment was stored without them and the
    // game server was told all was well. Until now it is told to send it again.
    host.local_coordinator().set_elo_handler(
        [&host](const std::string& action, const std::string& body) {
            // A match report moves ratings, writes match history and so pays
            // missions. Port 3100 is open to every player, so only a game
            // server (or this machine) may send one. The read-only Elo routes
            // are GETs and never come through here.
            std::string peer;
            if (action == "event") {
                peer = LocalCoordinator::current_peer_address();
                if (!host.matchmaking().trusts_report_source(peer)) {
                    debug_log("Refused a match report from " + (peer.empty() ? std::string("an unknown address") : peer) +
                              ": it is not a game server in csgo_project_matchmaking.cfg. If it is a real game "
                              "server, add its address to trusted_report_ips= in that file.");
                    return std::string("{\"ok\":false,\"error\":\"Match reports are only accepted from the game servers.\"}");
                }
            }
            return host.elo().handle_request(action, body, peer);
        });

    debug_log("Hosting the inventory, event, Elo, matchmaking and team services for this community.");
    log_info("host", "Hosted services installed: inventory service, events, Elo, matchmaking and team mode.");
}

// Stops the host's services one after the other.
void remove_host_services(AppHost& host)
{
    if (!g_servicesInstalled.exchange(false)) {
        return;
    }
    host.local_coordinator().set_inventory_service_handler(nullptr);
    // 24 Dec 2026: the morning check's own thread ends with the last request
    // that still holds it (shared, so a request in progress is never cut off).
    // Moved out first, so the lock is not held while a hanging question ends
    // (up to about 20 seconds, host_health.hpp DatabaseCheck::stop).
    {
        std::shared_ptr<host_health::Watch> leaving;
        {
            std::lock_guard<std::mutex> lock(g_healthMutex);
            leaving = std::move(g_health);
        }
        leaving.reset();
    }
    host.local_coordinator().set_elo_handler(nullptr);
    host.local_coordinator().set_drops_handler(nullptr);
    host.elo().set_match_ended_handler(nullptr);
    host.elo().set_match_left_handler(nullptr);
    host.matchmaking().set_form_lookup(nullptr);
    host.matchmaking().set_party_recorder(nullptr);
    host.matchmaking().set_roster_recorder(nullptr);
    host.matchmaking().set_lobby_end_recorder(nullptr);
    host.matchmaking().set_chat_recorder(nullptr);
    host.matchmaking().set_match_cvars_provider(nullptr);
    host.matchmaking().set_rating_lookup(nullptr);
    host.matchmaking().set_leave_penalty_handler(nullptr);
    host.matchmaking().set_matches_lookup(nullptr);
    host.matchmaking().set_role_lookup(nullptr);
    host.matchmaking().set_rank_lookup(nullptr);
    host.matchmaking().set_name_lookup(nullptr);
    host.matchmaking().set_ban_lookup(nullptr);
    host.local_coordinator().set_matchmaking_handler(nullptr);
    host.inventory().set_event_broadcaster(nullptr);
    host.inventory().set_ban_enforcer(nullptr);
    host.inventory().set_name_changed_handler(nullptr);
    host.inventory().set_presence_override_provider(nullptr);
    host.inventory().set_demo_url_provider(nullptr);
    host.inventory().set_watch_copy_deleter(nullptr);
    host.local_coordinator().set_team_handler(nullptr);
    host.local_coordinator().set_auction_handler(nullptr);
    host.local_coordinator().set_stats_handler(nullptr);
    host.local_coordinator().set_bot_invite_handler(nullptr);
    host.local_coordinator().set_bot_bans_handler(nullptr);
    host.local_coordinator().set_bot_actions_handler(nullptr);
    discord_link_host::stop_daily_copy();
    host.local_coordinator().set_web_handler(nullptr);
    host.local_coordinator().set_partner_handler(nullptr);
    host.inventory().set_steam_proof_checker(nullptr);
    host.inventory().set_sign_in_ended_handler(nullptr);
    host.web().set_backend(nullptr);
    host.sunday().stop();
    host.yearCard().stop();
    host.sunday().set_access_check(nullptr);
    host.matchmaking().set_stats_sink(nullptr);
    host.stats().set_busy_window_sink(nullptr);
    host.stats().set_team_search_provider(nullptr);
    host.stats().set_top_drops_provider(nullptr);
    host.team().set_broadcaster(nullptr);
    host.matchmaking().set_team_lobby_handler(nullptr);
    host.matchmaking().set_major_lobby_ended_handler(nullptr);
    host.elo().set_match_result_handler(nullptr);
    host.team().set_map_pool_provider(nullptr);
    host.team().set_teams_searching_provider(nullptr);
    host.team().set_major_live_provider(nullptr);
    host.team().set_major_retag_handler(nullptr);
    host.team().set_reward_granter(nullptr);
    host.auction().set_broadcaster(nullptr);
    host.auction().set_inventory(nullptr);
    host.auction().set_member_sale_terms(nullptr);
    host.auction().stop();
    host.local_coordinator().set_cup_handler(nullptr);
    host.local_coordinator().set_duel_handler(nullptr);
    host.duels().set_broadcaster(nullptr);
    host.duels().stop();
    host.duels().set_gate({});
    host.matchmaking().sync_duels({});
    host.elo().set_series_result_handler(nullptr);
    host.cup().set_matchmaking(nullptr);
    host.cup().set_reward_granter(nullptr);
    host.cup().set_other_cup_busy(nullptr);
    host.cup().set_extras_link({});
    host.cup().stop();
    host.cup2().set_matchmaking(nullptr);
    host.cup2().set_reward_granter(nullptr);
    host.cup2().set_other_cup_busy(nullptr);
    host.cup2().set_extras_link({});
    host.cup2().stop();
    // Unlike the matchmaking timer (see below), the team tick has no detached
    // workers and joins in well under a second, so it is stopped here.
    host.team().stop();
    // The numbers recorder: flushes what it holds and joins in well under a
    // second, like the team tick.
    host.stats().stop();
    // Host upkeep: a clear-out batch in flight finishes or rolls back first.
    host.upkeep().stop();

    // The matchmaking TIMER is deliberately left running, and this is not an
    // oversight to tidy up later.
    //
    // MatchmakingService::stop() joins its timer thread and then waits, with
    // no time limit, until every background worker has finished what it is
    // saving. This function is called from the front end's hosting-lifecycle
    // check, which on the windowed host is the UI thread; a wait there on a
    // slow database is a launcher that looks hung.
    //
    // Unbinding the handler above is what actually removes the service from a
    // client's reach: no new request can enter. The timer keeps ticking over
    // whatever lobbies were live and expires them on their own rules, which is
    // a better end for them than being abandoned mid-veto. The real stop
    // happens in AppHost::stop_services() at shutdown, where blocking is
    // correct and expected.
    debug_log("Hosted services torn down: this launcher is no longer the database host.");
    log_info("host", "Hosted services removed.");
}

// ---------------------------------------------------------------------------
// Heartbeat
// ---------------------------------------------------------------------------

struct HostHeartbeat::State {
    std::thread thread;
    std::atomic<bool> stop{false};
    std::mutex mutex;
    std::condition_variable wake;
};

// The current aggregate line, without waiting for the next tick. Used by the
// headless startup banner.
std::string HostHeartbeat::status_line(AppHost& host)
{
    const LocalCoordinator::Stats stats = host.local_coordinator().stats();
    const bool databaseUp = host.inventory().status().databaseConnected;

    std::ostringstream line;
    line << "host: subscribers=" << stats.subscribers
         << " sessions=" << stats.sessions
         << " lobbies=" << stats.lobbies
         << " conns=" << stats.activeConnections
         << " invsvc_ok=" << g_serviceOk.load()
         << " invsvc_err=" << g_serviceErr.load()
         << " db=" << (databaseUp ? "up" : "down")
         << " broadcasts_dropped=" << stats.broadcastsDropped
         << " reaped=" << stats.subscribersReaped
         << " rejected=" << stats.connectionsRejected
         << " timeouts=" << stats.requestsTimedOut
         << " audit_fail=" << admin_audit_failure_count();
    return line.str();
}

HostHeartbeat::~HostHeartbeat()
{
    stop();
}

// Starts every service of the host, each on its own thread.
void HostHeartbeat::start(AppHost& host)
{
    if (state_ != nullptr) {
        return;
    }
    state_ = new State();
    State* state = state_;
    AppHost* hostPointer = &host;

    // Guarded like every other worker in this codebase: a throw out of a bare
    // std::thread callable is std::terminate, and a heartbeat is the last
    // thread that should be able to kill the host it is reporting on (H-H6).
    state->thread = std::thread([state, hostPointer]() {
        try {
            // Probe the database more often than we report, so `db=down`
            // appears on the first line after an outage rather than up to a
            // minute later.
            constexpr int kProbeSeconds = 15;
            constexpr int kReportSeconds = 60;
            int sinceReport = 0;

            // Trades overhaul: the expiry sweep rides on this thread rather
            // than a third one -- same guard, same cadence as the report
            // line, and one place to stop. Once at start, then every minute;
            // tlist and accept flip lazily in between, so this is what
            // releases an item nobody has looked at.
            hostPointer->inventory().sweep_expired_trades();

            while (!state->stop.load()) {
                {
                    std::unique_lock<std::mutex> lock(state->mutex);
                    state->wake.wait_for(lock, std::chrono::seconds(kProbeSeconds),
                                         [state]() { return state->stop.load(); });
                }
                if (state->stop.load()) {
                    break;
                }

                hostPointer->inventory().refresh_database_health();

                sinceReport += kProbeSeconds;
                if (sinceReport >= kReportSeconds) {
                    sinceReport = 0;
                    hostPointer->inventory().sweep_expired_trades();
                    const std::string line = status_line(*hostPointer);
                    log_info("host", line);
                    if (headless_mode()) {
                        console_write(line);
                    }
                }
            }
        } catch (const std::exception& exception) {
            log_error("host", std::string("Heartbeat stopped: ") + exception.what());
        } catch (...) {
            log_error("host", "Heartbeat stopped: non-standard exception");
        }
    });
}

void HostHeartbeat::stop()
{
    if (state_ == nullptr) {
        return;
    }
    state_->stop.store(true);
    // 7 Oct 2026: lock, then wake, for the same reason as the shutdown flag
    // above: a wake-up sent in the gap before the heartbeat thread goes to
    // sleep was lost, and stopping then waited out the full 15 seconds.
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
    }
    state_->wake.notify_all();
    if (state_->thread.joinable()) {
        state_->thread.join();
    }
    delete state_;
    state_ = nullptr;
}

// ---------------------------------------------------------------------------
// Headless host
// ---------------------------------------------------------------------------

// Runs this process as a headless community host: coordinator, hosted inventory
// service, matchmaking, Elo. No window, no message loop, no WebView2, no Steam.
int run_headless_host(const CoordinatorSettings& settings)
{
    set_headless_mode(true);
    ensure_console();
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);

    console_write("CS:GO Project -- headless community host");
    log_info("startup", "Starting in headless host mode.");

#ifndef CS_ADMIN_BUILD
    (void)settings;
    // The hosted inventory service is compiled out of player builds
    // (handle_service_request returns "This launcher build cannot host"), so a
    // headless player build would come up, bind the port, and answer every
    // remote request with a refusal. Refuse at the door instead.
    report_fatal_startup_error("CS:GO Project - cannot host",
                               "This is a player build. A community host must be built with "
                               "CS_ADMIN_BUILD.");
    return 4;
#else
    AppHost host(settings);
    host.set_community_host();
    struct ClosingHost {
        explicit ClosingHost(AppHost* host) { set(host); }
        ~ClosingHost() { set(nullptr); }
        static void set(AppHost* host)
        {
            std::lock_guard<std::mutex> lock(g_closingHostMutex);
            g_closingHost = host;
        }
    } closingHost{&host};
    CoordinatorBootstrap coordinatorBootstrap;

    // 1. The coordinator. Everything else is served through it.
    coordinatorBootstrap.start(host);
    if (!coordinatorBootstrap.hosting()) {
        // Phase 0 correction: CoordinatorBootstrap logs and returns quietly
        // when another process owns the bootstrap mutex -- correct for a
        // second launcher window on a player's PC, catastrophic here. A
        // headless host that did not get the port is not a host; it would sit
        // there forever while the previous (possibly HUNG) instance owns the
        // socket, and nobody would know which one players were failing
        // against.
        report_fatal_startup_error(
            "CS:GO Project - cannot host",
            "The embedded coordinator did not start: another process on this machine already "
            "owns the coordinator port or the bootstrap mutex. Stop it and try again.");
        return 2;
    }
    console_write("Coordinator listening at " + settings.coordinatorUrl);

    // 2. Local identity and config. Never touches the network; on a VPS with
    //    no Steam client this simply reports no local player, which is exactly
    //    what a host is.
    host.inventory().initialize_local(module_directory());

    // 3. The database. Blocking here is fine -- there is no message pump to
    //    starve, which is the whole point of this path.
    host.inventory().connect_backend();
    if (g_shutdownRequested.load()) {
        log_info("shutdown", "Asked to close while the database was connecting; closing without hosting.");
        host.stop_services();
        return 0;
    }

    if (!host_services_should_run(host)) {
        report_fatal_startup_error(
            "CS:GO Project - cannot host",
            "This machine is not configured as the database host, or the database could not be "
            "reached: " + host.inventory().status().message);
        host.stop_services();
        return 3;
    }

    // 4. The services themselves -- the same wiring the windowed host uses.
    install_host_services(host);

    console_write("Hosting: " + host.inventory().status().message);
    console_write(HostHeartbeat::status_line(host));
    console_write("Press Ctrl+C to stop.");
    log_info("host", "Headless host is up: " + host.inventory().status().message);

    HostHeartbeat heartbeat;
    heartbeat.start(host);

    // 5. Park. No message loop, no polling -- the worker threads are doing the
    //    work and this thread exists only to own the shutdown.
    {
        std::unique_lock<std::mutex> lock(g_shutdownMutex);
        g_shutdownWake.wait(lock, []() { return g_shutdownRequested.load(); });
    }

    console_write("Shutting down...");
    log_info("shutdown", "Headless host shutdown requested.");

    // Ordered, and BEFORE AppHost's members start destructing. The requests
    // first and the unwiring last (23 Dec 2026): it was the other way round, so
    // a match result that came in while closing found nobody to save it.
    host.close_requests();
    heartbeat.stop();
    host.stop_services();
    remove_host_services(host);

    console_write("Stopped.");
    log_info("shutdown", "Headless host stopped cleanly.");
    return 0;
#endif
}

}  // namespace cs
