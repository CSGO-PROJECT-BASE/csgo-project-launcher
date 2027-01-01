// FPS sharing, the launcher's side (23 Dec 2026). See fps_share.hpp.

#include "csgo_project/fps_share.hpp"

#include "csgo_project/sha256.hpp"
#include "csgo_project/fps_share_rules.hpp"
#include "csgo_project/game_launch.hpp"
#include "csgo_project/launcher_activity.hpp"
#include "csgo_project/launcher_log.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

namespace cs {
namespace fps_share {

namespace {

std::atomic<bool> g_allowed{false};
std::mutex g_mutex;
bool g_spoiled = false;           // turned off during this game run: send nothing from it
std::vector<Session> g_sessions;  // this game run's hand-overs
long long g_gameStartedAt = 0;
bool g_battery = false;
long long g_lastBatteryCheck = 0;

long long now_seconds()
{
    return static_cast<long long>(std::time(nullptr));
}

// %LOCALAPPDATA%\CSGO Project, where the launcher keeps its own small files.
std::filesystem::path own_folder()
{
    wchar_t buffer[MAX_PATH] = {};
    const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH);
    if (size == 0 || size >= MAX_PATH) {
        return {};
    }
    return std::filesystem::path(buffer) / L"CSGO Project";
}

std::filesystem::path sent_file()
{
    const std::filesystem::path folder = own_folder();
    return folder.empty() ? folder : folder / L"fps_sent.txt";
}

// The ids already sent, kept across launcher restarts so a line is never
// sent twice. This is the only FPS file the launcher keeps: ids only (when a
// map started), the newest 200, none older than 90 days (kept_sent). No
// results are kept on the PC (23 Dec 2026).
std::vector<long long> read_sent()
{
    std::vector<long long> ids;
    const std::filesystem::path path = sent_file();
    if (path.empty()) {
        return ids;
    }
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line) && ids.size() < 400) {
        const long long id = std::atoll(line.c_str());
        if (id > 0) {
            ids.push_back(id);
        }
    }
    return kept_sent(std::move(ids), now_seconds());
}

void write_sent(std::vector<long long> ids)
{
    const std::filesystem::path path = sent_file();
    if (path.empty()) {
        return;
    }
    ids = kept_sent(std::move(ids), now_seconds());
    std::error_code ec;
    if (ids.empty()) {
        std::filesystem::remove(path, ec);  // nothing left: no file kept
        return;
    }
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::trunc);
    for (const long long id : ids) {
        out << id << '\n';
    }
}

std::filesystem::path report_path(const std::filesystem::path& gameFolder)
{
    return gameFolder / L"csgo_gc" / L"fps_report.txt";
}

std::string gc_fingerprint(const std::filesystem::path& gameFolder)
{
    hashing::Digest digest{};
    if (!hashing::sha256_file(gameFolder / L"csgo_gc" / L"csgc.dll", digest)) {
        return std::string();
    }
    return hashing::to_hex(digest).substr(0, 12);
}

std::filesystem::path game_folder_from_settings()
{
    try {
        const std::string exe = GameLaunchSettings::load().executablePath;
        if (exe.empty()) {
            return {};
        }
        return std::filesystem::u8path(exe).parent_path();
    } catch (...) {
        return {};
    }
}

// Reads the file and sends what is ready. Never throws, never stops anything:
// a missing, empty, cut off or hand-edited file simply sends nothing.
struct Taken {
    std::vector<Session> sessions;
    long long startedAt = 0;
    bool battery = false;
    bool spoiled = false;
};

Taken take_state()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return Taken{g_sessions, g_gameStartedAt, g_battery, g_spoiled};
}

std::filesystem::path off_file()
{
    const std::filesystem::path folder = own_folder();
    return folder.empty() ? folder : folder / L"fps_off_here.txt";
}

// One read at a time, so the match-end read and the close read never send
// the same line twice between them.
std::mutex g_readMutex;

// Reads the FPS report of the last game and sends it, when the player agreed.
void read_and_send(const std::filesystem::path& gameFolder, bool gameClosed, const Taken& taken)
{
    std::lock_guard<std::mutex> readLock(g_readMutex);
    try {
        if (gameFolder.empty()) {
            return;
        }
        const std::filesystem::path path = report_path(gameFolder);
        std::error_code ec;
        if (!std::filesystem::exists(path, ec) || std::filesystem::file_size(path, ec) > 64 * 1024) {
            return;
        }
        std::vector<Line> lines;
        {
            std::ifstream in(path);
            std::string text;
            while (std::getline(in, text) && lines.size() < 16) {
                if (!text.empty() && text.back() == '\r') {
                    text.pop_back();
                }
                Line line;
                if (parse_line(text, line)) {
                    lines.push_back(line);
                }
            }
        }
        const std::vector<Session>& sessions = taken.sessions;
        const long long startedAt = taken.startedAt;
        const bool battery = taken.battery;
        if (!g_allowed.load() || taken.spoiled || lines.empty() || startedAt == 0) {
            return;
        }
        std::vector<long long> sent = read_sent();
        Report report;
        report.installId = LauncherActivity::get().install_id();
#if defined(CS_VERSION)
        report.version = CS_VERSION;
#endif
        report.gc = gc_fingerprint(gameFolder);
        report.battery = battery;
        bool any = false;
        for (const Line& line : lines) {
            if (!ready_to_send(line, gameClosed, startedAt, sent)) {
                continue;
            }
            const int which = session_for(line, sessions);
            if (which < 0) {
                continue;  // not a game the launcher handed over: never sent
            }
            const std::string& kind = sessions[static_cast<std::size_t>(which)].kind;
            Figures figures;
            if (!pick_figures(line, kind, figures)) {
                sent.push_back(line.id);  // too short: never worth sending later
                any = true;
                continue;
            }
            const std::string body = cs::fps_share::body(report, line, kind, figures);
            LauncherActivity::get().post_event("fps", body);
            sent.push_back(line.id);
            any = true;
            log_info("fps", "sent the FPS of " + line.map + " (" + kind + ", " +
                                std::to_string(figures.seconds) + " s)");
        }
        if (any) {
            write_sent(sent);
        }
    } catch (...) {
    }
}

// Under g_readMutex, so a reading still saving its list finishes first and
// any later reading sees sharing off and stops (23 Dec 2026).
void forget_sent(bool removeReport)
{
    std::lock_guard<std::mutex> readLock(g_readMutex);
    std::error_code ec;
    const std::filesystem::path path = sent_file();
    if (!path.empty()) {
        std::filesystem::remove(path, ec);
    }
    if (removeReport) {
        // The game is not running: the last session's figures go too.
        const std::filesystem::path gameFolder = game_folder_from_settings();
        if (!gameFolder.empty()) {
            std::filesystem::remove(report_path(gameFolder), ec);
        }
    }
}

void tidy_sent()
{
    std::lock_guard<std::mutex> readLock(g_readMutex);
    const std::filesystem::path path = sent_file();
    std::error_code ec;
    if (path.empty() || !std::filesystem::exists(path, ec)) {
        return;
    }
    write_sent(read_sent());
}

bool g_tidied = false;  // the first answer of this launcher run

}  // namespace

// The host's answer for the signed-in player. Turned from yes to no while a game
// runs, nothing from that game run is sent, even if it is turned on again before
// the game closes (review round 1, 23 Dec 2026).
void set_allowed(bool allowed)
{
    bool turnedOff = false;
    bool gameRunning = false;
    bool first = false;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        const bool was = g_allowed.exchange(allowed);
        gameRunning = g_gameStartedAt != 0;
        if (was && !allowed && gameRunning) {
            g_spoiled = true;
        }
        turnedOff = was && !allowed;
        first = !g_tidied;
        g_tidied = true;
    }
    // Off: the list of maps already sent is deleted (and the game's own file
    // too when no game is running). The launcher opening: ids over 90 days
    // old are dropped, or the whole list if sharing is off.
    if (turnedOff) {
        forget_sent(!gameRunning);
    } else if (first && !allowed) {
        forget_sent(false);
    } else if (first) {
        tidy_sent();
    }
}

// Turned off on this PC when the host could not be told (review round 1):
// sharing stays off here until the host has the "off" too. Kept in a small file
// beside the launcher's own files, by Steam account.
bool locally_off(unsigned long long steamId)
{
    const std::filesystem::path path = off_file();
    if (path.empty() || steamId == 0) {
        return false;
    }
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        if (std::strtoull(line.c_str(), nullptr, 10) == steamId) {
            return true;
        }
    }
    return false;
}

// Remembers on this PC that the player does not want to share it.
void set_locally_off(unsigned long long steamId, bool off)
{
    const std::filesystem::path path = off_file();
    if (path.empty() || steamId == 0) {
        return;
    }
    std::vector<unsigned long long> ids;
    {
        std::ifstream in(path);
        std::string line;
        while (std::getline(in, line) && ids.size() < 50) {
            const unsigned long long id = std::strtoull(line.c_str(), nullptr, 10);
            if (id != 0 && id != steamId) {
                ids.push_back(id);
            }
        }
    }
    if (off) {
        ids.push_back(steamId);
    }
    std::error_code ec;
    if (ids.empty()) {
        std::filesystem::remove(path, ec);
        return;
    }
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::trunc);
    for (const unsigned long long id : ids) {
        out << id << '\n';
    }
}

bool allowed()
{
    return g_allowed.load();
}

bool share_for_start(bool movieFilming)
{
    return g_allowed.load() && !movieFilming;
}

void game_started()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    g_gameStartedAt = now_seconds();
    g_spoiled = false;
    // A hand-over noted just before this start (a match that had to start
    // the game) belongs to it; anything older does not.
    const long long oldest = g_gameStartedAt - 600;
    g_sessions.erase(std::remove_if(g_sessions.begin(), g_sessions.end(),
                                    [oldest](const Session& s) { return s.startedAt < oldest; }),
                     g_sessions.end());
    g_battery = false;
    g_lastBatteryCheck = 0;
}

// The launcher handed the game something. Only a 5v5 or Wingman match is ever
// sent (23 Dec 2026): kind "5v5" or "wingman" with its map.
void handed_over(const std::string& kind, const std::string& map)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    const long long now = now_seconds();
    for (Session& session : g_sessions) {
        if (session.endedAt == 0) {
            session.endedAt = now;
        }
    }
    Session session;
    session.kind = kind;
    session.map = clean_map(map) ? map : std::string();
    session.startedAt = now;
    g_sessions.push_back(session);
    if (g_sessions.size() > 20) {
        g_sessions.erase(g_sessions.begin());
    }
}

void handed_over_join()
{
    handed_over("other", std::string());  // server list and duels: never sent
}

// The match is over (the game said so): the file is read 20 seconds later.
void match_over()
{
    if (!g_allowed.load()) {
        return;
    }
    std::thread([]() {
        std::this_thread::sleep_for(std::chrono::seconds(20));
        const Taken taken = take_state();
        if (taken.startedAt != 0) {  // not if the game closed meanwhile (that read covers it)
            read_and_send(game_folder_from_settings(), false, taken);
        }
    }).detach();
}

void game_closed()
{
    // What this run handed over is taken now, so a game started straight
    // after never mixes with it; the reading happens off the window's thread.
    Taken taken;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        taken = Taken{g_sessions, g_gameStartedAt, g_battery, g_spoiled};
        g_sessions.clear();
        g_gameStartedAt = 0;
    }
    const bool allowedNow = g_allowed.load();
    std::thread([taken, allowedNow]() {
        const std::filesystem::path gameFolder = game_folder_from_settings();
        if (allowedNow && !taken.spoiled) {
            read_and_send(gameFolder, true, taken);
        } else if (!gameFolder.empty()) {
            // Turned off while the game ran (even if on again since): the
            // game could not be told, so what it measured is thrown away unsent.
            std::error_code ec;
            std::filesystem::remove(report_path(gameFolder), ec);
        }
    }).detach();
}

void tick()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_gameStartedAt == 0 || g_sessions.empty() || !g_allowed.load()) {
        return;
    }
    const long long now = now_seconds();
    if (now - g_lastBatteryCheck < 60) {
        return;
    }
    g_lastBatteryCheck = now;
    SYSTEM_POWER_STATUS power{};
    if (GetSystemPowerStatus(&power) && power.ACLineStatus == 0) {
        g_battery = true;
    }
}

}  // namespace fps_share
}  // namespace cs
