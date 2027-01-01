#include "csgo_project/game_state_feed.hpp"

// See the header for what this is and why. The short version: the game posts
// its own score and the player's kills, assists and deaths to this PC, and the
// Discord presence shows them.

#include "csgo_project/fps_share.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/launcher_log.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <mutex>
#include <random>
#include <sstream>
#include <system_error>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using FeedSocket = SOCKET;
static const FeedSocket kNoSocket = INVALID_SOCKET;
#define CS_FEED_CLOSE closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
using FeedSocket = int;
static const FeedSocket kNoSocket = -1;
#define CS_FEED_CLOSE close
#endif

namespace cs {
namespace game_state_feed {

namespace {

// The game sends a heartbeat every 10 seconds (see cfg_text). Three missed
// in a row means it closed, crashed or left the server without saying so.
constexpr auto kSilenceLimit = std::chrono::seconds(35);

// One message from the game is a few kilobytes. Anything this big is not one.
constexpr std::size_t kMaxRequestBytes = 256 * 1024;

// How long one connection may take to send its message.
constexpr int kReceiveTimeoutMs = 2000;

// How often a port that was taken is tried again.
constexpr auto kRetryBind = std::chrono::seconds(10);

// Shown between parts of a line. Written as bytes so the source file's own
// encoding cannot change what Discord receives.
const char* const kDot = " \xE2\x80\xA2 ";

std::mutex g_mutex;
Live g_live;
std::chrono::steady_clock::time_point g_lastHeard{};
std::chrono::steady_clock::time_point g_lastPlaying{};
std::string g_token;
// 22 Dec 2026, for the crash record: kept after the game closes.
std::string g_lastMap;
long long g_matchEndedAt = 0;
bool g_gameOverSeen = false;

std::thread g_thread;
std::atomic<bool> g_running{false};
std::atomic<bool> g_stop{false};
std::mutex g_waitMutex;
std::condition_variable g_wait;

std::string make_token()
{
    static const char* hex = "0123456789abcdef";
    std::random_device source;
    std::string token;
    for (int i = 0; i < 4; ++i) {
        const unsigned int word = source();
        for (int nibble = 7; nibble >= 0; --nibble) {
            token.push_back(hex[(word >> (nibble * 4)) & 0xF]);
        }
    }
    return token;
}

std::string read_whole_file(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::string();
    }
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

std::string lower(std::string text)
{
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

void close_socket(FeedSocket& socketHandle)
{
    if (socketHandle != kNoSocket) {
        CS_FEED_CLOSE(socketHandle);
        socketHandle = kNoSocket;
    }
}

bool sockets_ready()
{
#if defined(_WIN32)
    static const bool ready = [] {
        WSADATA data{};
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return ready;
#else
    return true;
#endif
}

// Opens the local address the game sends its state to.
FeedSocket open_listener()
{
    if (!sockets_ready()) {
        return kNoSocket;
    }
    FeedSocket handle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (handle == kNoSocket) {
        return kNoSocket;
    }
#if !defined(_WIN32)
    // Linux only, for the tests: a port in TIME_WAIT from the last run. On
    // Windows the same option would let another program take the port over.
    int yes = 1;
    setsockopt(handle, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
#endif
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(kPort);
    // This PC only. Nothing outside it has any business posting a score.
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(handle, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
        listen(handle, 4) != 0) {
        close_socket(handle);
        return kNoSocket;
    }
    return handle;
}

void set_receive_timeout(FeedSocket handle)
{
#if defined(_WIN32)
    const DWORD timeout = kReceiveTimeoutMs;
    setsockopt(handle, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
#else
    timeval timeout{};
    timeout.tv_sec = kReceiveTimeoutMs / 1000;
    timeout.tv_usec = (kReceiveTimeoutMs % 1000) * 1000;
    setsockopt(handle, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
#endif
}

/** Reads one HTTP request and returns its body; empty on anything odd. */
std::string read_request_body(FeedSocket client)
{
    std::string data;
    std::size_t headerEnd = std::string::npos;
    std::size_t bodyLength = 0;
    char buffer[4096];
    for (;;) {
        const int got = static_cast<int>(recv(client, buffer, sizeof(buffer), 0));
        if (got <= 0) {
            return std::string();
        }
        data.append(buffer, static_cast<std::size_t>(got));
        if (data.size() > kMaxRequestBytes) {
            return std::string();
        }
        if (headerEnd == std::string::npos) {
            headerEnd = data.find("\r\n\r\n");
            if (headerEnd == std::string::npos) {
                continue;
            }
            const std::string headers = lower(data.substr(0, headerEnd));
            const std::size_t at = headers.find("content-length:");
            if (at == std::string::npos) {
                return std::string();
            }
            bodyLength = static_cast<std::size_t>(
                std::strtoull(headers.c_str() + at + std::strlen("content-length:"), nullptr, 10));
            if (bodyLength == 0 || bodyLength > kMaxRequestBytes) {
                return std::string();
            }
        }
        if (data.size() >= headerEnd + 4 + bodyLength) {
            return data.substr(headerEnd + 4, bodyLength);
        }
    }
}

void answer_ok(FeedSocket client)
{
    // The game waits for an answer before it sends the next update, so this
    // goes back straight away, before anything is parsed.
    static const char reply[] =
        "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    send(client, reply, static_cast<int>(sizeof(reply) - 1), 0);
}

// Takes one message from the game.
void handle_client(FeedSocket client)
{
    set_receive_timeout(client);
    const std::string body = read_request_body(client);
    answer_ok(client);
    if (body.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    if (apply_payload(body, g_token, g_live)) {
        g_lastHeard = std::chrono::steady_clock::now();
        if (g_live.playingAt > g_lastPlaying) {
            g_lastPlaying = g_live.playingAt;
        }
        if (g_live.inMatch && !g_live.mapName.empty()) {
            g_lastMap = g_live.mapName.substr(0, 64);
        }
        // The match result: the first message with the match over.
        const bool over = g_live.inMatch && g_live.phase == "gameover";
        if (over && !g_gameOverSeen) {
            g_matchEndedAt = static_cast<long long>(std::time(nullptr));
            fps_share::match_over();  // FPS sharing: read 20 seconds later (23 Dec 2026)
        }
        g_gameOverSeen = over;
    }
}

void wait_for(std::chrono::milliseconds how_long)
{
    std::unique_lock<std::mutex> lock(g_waitMutex);
    g_wait.wait_for(lock, how_long, [] { return g_stop.load(); });
}

// The thread that waits for those messages.
void listen_loop()
{
    FeedSocket listener = kNoSocket;
    bool warned = false;
    while (!g_stop.load()) {
        if (listener == kNoSocket) {
            listener = open_listener();
            if (listener == kNoSocket) {
                if (!warned) {
                    log_warn("discord", "Live score: port " + std::to_string(kPort) +
                                            " is in use, so Discord will show the map without the "
                                            "score. Trying again every 10 seconds.");
                    warned = true;
                }
                wait_for(std::chrono::duration_cast<std::chrono::milliseconds>(kRetryBind));
                continue;
            }
            log_info("discord", "Live score: listening for the game on 127.0.0.1:" +
                                    std::to_string(kPort) + ".");
            warned = false;
        }

        // Half a second at a time, so stop() is never kept waiting.
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(listener, &readable);
        timeval timeout{};
        timeout.tv_sec = 0;
        timeout.tv_usec = 500 * 1000;
        const int ready = select(static_cast<int>(listener + 1), &readable, nullptr, nullptr, &timeout);
        if (ready < 0) {
            close_socket(listener);
            continue;
        }
        if (ready == 0) {
            continue;
        }
        FeedSocket client = accept(listener, nullptr, nullptr);
        if (client == kNoSocket) {
            continue;
        }
        // Score updates are rare and tiny; one at a time is plenty.
        try {
            handle_client(client);
        } catch (...) {
            // Decoration. Nothing in here may take the launcher down.
        }
        close_socket(client);
    }
    close_socket(listener);
}

/** Writes the cfg when it is missing or different. Returns the token in use. */
std::string write_cfg(const std::filesystem::path& gameRoot, std::string token)
{
    const std::filesystem::path folder = gameRoot / "csgo" / "cfg";
    std::error_code ec;
    if (!std::filesystem::is_directory(folder, ec)) {
        log_warn("discord", "Live score: no csgo\\cfg folder beside the game, so the game "
                            "cannot be told where to send the score.");
        return token;
    }
    const std::filesystem::path file = folder / kCfgName;
    const std::string existing = read_whole_file(file);
    // Keep the token a game that is already running read at its startup.
    const std::string kept = token_from_cfg(existing);
    if (!kept.empty()) {
        token = kept;
    }
    if (token.empty()) {
        token = make_token();
    }
    const std::string text = cfg_text(token);
    if (existing != text) {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << text;
        out.close();
        if (!out) {
            log_warn("discord", "Live score: could not write " + std::string(kCfgName) +
                                    " into the game's cfg folder.");
        } else {
            log_info("discord", "Live score: wrote " + std::string(kCfgName) +
                                    " (the game reads it the next time it starts).");
        }
    }
    return token;
}

}  // namespace

std::string cfg_text(const std::string& token)
{
    // heartbeat: an update at least every 10 s even when nothing changed, so
    //   silence really does mean the game is gone.
    // throttle/buffer: at most one update a second, and changes that land
    //   together (a kill and the round ending) arrive as one.
    // Only the parts the presence shows are asked for.
    return std::string(
               "\"CS:GO Project Discord\"\r\n"
               "{\r\n"
               "    \"uri\"       \"http://127.0.0.1:") +
           std::to_string(kPort) +
           "/\"\r\n"
           "    \"timeout\"   \"5.0\"\r\n"
           "    \"buffer\"    \"0.5\"\r\n"
           "    \"throttle\"  \"1.0\"\r\n"
           "    \"heartbeat\" \"10.0\"\r\n"
           "    \"auth\"\r\n"
           "    {\r\n"
           "        \"token\" \"" +
           token +
           "\"\r\n"
           "    }\r\n"
           "    \"data\"\r\n"
           "    {\r\n"
           "        \"provider\"           \"1\"\r\n"
           "        \"map\"                \"1\"\r\n"
           "        \"round\"              \"1\"\r\n"
           "        \"player_id\"          \"1\"\r\n"
           "        \"player_state\"       \"1\"\r\n"
           "        \"player_match_stats\" \"1\"\r\n"
           "    }\r\n"
           "}\r\n";
}

// The token out of an existing cfg file's text, or empty.
std::string token_from_cfg(const std::string& text)
{
    const std::size_t key = text.find("\"token\"");
    if (key == std::string::npos) {
        return std::string();
    }
    const std::size_t open = text.find('"', key + 7);
    if (open == std::string::npos) {
        return std::string();
    }
    const std::size_t close = text.find('"', open + 1);
    if (close == std::string::npos) {
        return std::string();
    }
    return text.substr(open + 1, close - open - 1);
}

// Folds one message from the game into `live`. False (and `live` untouched) when
// the body is not JSON or its token is wrong.
bool apply_payload(const std::string& body, const std::string& token, Live& live)
{
    std::string error;
    const json::Value root = json::parse(body, error);
    if (!error.empty() || !root.is_object()) {
        return false;
    }
    if (!token.empty() && root["auth"]["token"].as_string() != token) {
        return false;
    }

    // No map block: the player is in the menus. Everything from the last
    // match goes, so the next one starts clean.
    const json::Value& map = root["map"];
    if (!map.is_object()) {
        live = Live{};
        return true;
    }

    const auto now = std::chrono::steady_clock::now();
    const std::string mapName = map["name"].as_string();
    if (!live.inMatch || mapName != live.mapName) {
        // A different match. Last match's kills are not this one's.
        live = Live{};
        live.onMapSince = now;
    }
    live.inMatch = true;
    live.mapName = mapName;
    live.mode = map["mode"].as_string();
    live.phase = map["phase"].as_string();
    live.scoreCt = static_cast<int>(map["team_ct"]["score"].as_integer(0));
    live.scoreT = static_cast<int>(map["team_t"]["score"].as_integer(0));

    const std::string roundPhase = root["round"].is_object() ? root["round"]["phase"].as_string()
                                                             : std::string();
    if (roundPhase == "live" && live.roundPhase != "live") {
        live.roundLiveSince = now;
    }
    live.roundPhase = roundPhase;

    // While the player is dead the game describes whoever they are watching,
    // not them. Only their own block counts; otherwise the last one stands.
    const json::Value& player = root["player"];
    const std::string me = root["provider"]["steamid"].as_string();
    // Being in the match is only taken from a message that names both the
    // account and the player it describes (20 Dec 2026).
    const bool named = player.is_object() && !me.empty() && !player["steamid"].as_string().empty();
    if (player.is_object() && !me.empty() && player["steamid"].as_string() != me) {
        // Watching somebody else: the player is dead, or only spectating.
        live.ownStateKnown = true;
        live.ownAlive = false;
        if (named) {
            live.playingAt = now;
        }
    }
    if (player.is_object() && (me.empty() || player["steamid"].as_string() == me)) {
        live.activity = player["activity"].as_string();
        const json::Value& state = player["state"];
        if (state.is_object()) {
            live.ownStateKnown = true;
            if (named) {
                live.playingAt = now;
            }
            live.ownAlive = state["health"].as_integer(0) > 0;
        }
        const std::string team = player["team"].as_string();
        if (!team.empty()) {
            live.ownTeam = team;
            if (named) {
                live.playingAt = now;
            }
        }
        const json::Value& stats = player["match_stats"];
        if (stats.is_object()) {
            live.kills = static_cast<int>(stats["kills"].as_integer(0));
            live.assists = static_cast<int>(stats["assists"].as_integer(0));
            live.deaths = static_cast<int>(stats["deaths"].as_integer(0));
            live.statsKnown = true;
        }
    }
    return true;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::string score_line(const Live& live)
{
    if (!live.inMatch) {
        return std::string();
    }
    if (live.phase == "warmup") {
        return "Warmup";
    }
    std::string line;
    if (live.ownTeam == "T") {
        line = "T " + std::to_string(live.scoreT) + " - " + std::to_string(live.scoreCt) + " CT";
    } else {
        line = "CT " + std::to_string(live.scoreCt) + " - " + std::to_string(live.scoreT) + " T";
    }
    if (live.phase == "intermission") {
        line += kDot;
        line += "Half time";
    } else if (live.phase == "gameover") {
        line += kDot;
        line += "Final";
    }
    return line;
}

// 19 Nov 2026: the Discord line never says CT or T. Teams are named the way
// the launcher names them ("Team the owner", or a league team's own name), and
// the player's own team always comes first. Sides swap at half time but the
// game always reports the player's current side, so "own score first" stays
// right for the whole match.
std::string score_with_teams(const Live& live, const std::string& mine, const std::string& theirs)
{
    if (!live.inMatch) {
        return std::string();
    }
    if (live.phase == "warmup") {
        return "Warmup";
    }
    std::string line;
    if (live.ownTeam == "T" || live.ownTeam == "CT") {
        const int own = live.ownTeam == "T" ? live.scoreT : live.scoreCt;
        const int other = live.ownTeam == "T" ? live.scoreCt : live.scoreT;
        const std::string score = std::to_string(own) + " - " + std::to_string(other);
        if (!mine.empty() && !theirs.empty()) {
            line = mine + " " + score + " " + theirs;
        } else {
            line = score;
        }
    } else {
        // Which score is ours is not known yet: show the numbers only, so
        // no name is ever put against the wrong score.
        line = std::to_string(live.scoreCt) + " - " + std::to_string(live.scoreT);
    }
    if (live.phase == "intermission") {
        line += kDot;
        line += "Half time";
    } else if (live.phase == "gameover") {
        line += kDot;
        line += "Final";
    }
    return line;
}

std::string kad_line(const Live& live)
{
    if (!live.inMatch || !live.statsKnown || live.phase == "warmup") {
        return std::string();
    }
    return "K/A/D " + std::to_string(live.kills) + " / " + std::to_string(live.assists) + " / " +
           std::to_string(live.deaths);
}

bool start(const std::filesystem::path& gameRoot)
{
    bool ok = true;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_token = write_cfg(gameRoot, g_token);
        ok = !g_token.empty();
    }
    if (!g_running.exchange(true)) {
        g_stop.store(false);
        g_thread = std::thread(listen_loop);
    }
    return ok;
}

void stop()
{
    if (!g_running.exchange(false)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(g_waitMutex);
        g_stop.store(true);
    }
    g_wait.notify_all();
    if (g_thread.joinable()) {
        g_thread.join();
    }
}

Live current()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_lastHeard == std::chrono::steady_clock::time_point{} ||
        std::chrono::steady_clock::now() - g_lastHeard > kSilenceLimit) {
        return Live{};
    }
    return g_live;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool heard_recently()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_lastHeard != std::chrono::steady_clock::time_point{} &&
           std::chrono::steady_clock::now() - g_lastHeard <= kSilenceLimit;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::chrono::steady_clock::time_point last_heard()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_lastHeard;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
LastSeen last_seen()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    LastSeen seen;
    seen.mapName = g_lastMap;
    seen.matchEndedAt = g_matchEndedAt;
    return seen;
}

LastSeen take_last_seen()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    LastSeen seen;
    seen.mapName = g_lastMap;
    seen.matchEndedAt = g_matchEndedAt;
    g_lastMap.clear();
    g_matchEndedAt = 0;
    g_gameOverSeen = false;
    return seen;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::chrono::steady_clock::time_point last_playing()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_lastPlaying;
}

}  // namespace game_state_feed
}  // namespace cs
