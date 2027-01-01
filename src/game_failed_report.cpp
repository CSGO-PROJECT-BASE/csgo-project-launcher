// See include/csgo_project/game_failed_report.hpp.
#include "csgo_project/game_failed_report.hpp"

#include "csgo_project/launcher_log.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>

namespace cs::game_failed_report {

namespace {

std::mutex g_mutex;
bool g_loaded = false;
std::vector<Report> g_reports;
long long g_nextTry = 0;

long long now_seconds()
{
    return static_cast<long long>(std::time(nullptr));
}

std::filesystem::path file_path()
{
    wchar_t buffer[MAX_PATH] = {};
    const DWORD length = GetEnvironmentVariableW(L"APPDATA", buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return {};
    }
    return std::filesystem::path(buffer) / L"CsgoProject" / L"game_failed_waiting.tsv";
}

void load_locked()
{
    if (g_loaded) {
        return;
    }
    g_loaded = true;
    std::ifstream file(file_path(), std::ios::binary);
    if (file.is_open()) {
        g_reports = from_text(std::string(std::istreambuf_iterator<char>(file), {}), now_seconds());
    }
}

// Saves the waiting report to disk.
void save_locked()
{
    const std::filesystem::path path = file_path();
    if (path.empty()) {
        return;
    }
    std::error_code ignored;
    if (g_reports.empty()) {
        std::filesystem::remove(path, ignored);
        return;
    }
    std::filesystem::path temporary = path;
    temporary += L".new";
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file << to_text(g_reports);
        if (!file.flush()) {
            return;
        }
    }
    std::filesystem::rename(temporary, path, ignored);
}

}  // namespace

// Written to the file at once. Never throws.
void note(const std::string& steamId, const std::string& lobbyId, const std::string& kind)
{
    if (steamId.empty() || lobbyId.empty()) {
        return;
    }
    try {
        std::lock_guard<std::mutex> lock(g_mutex);
        load_locked();
        add(g_reports, {steamId, lobbyId, kind, now_seconds()});
        g_nextTry = 0;
        save_locked();
    } catch (...) {
    }
}

// The next one to send for this account, when it is time to try. Cheap.
bool due(const std::string& steamId, Report& out)
{
    try {
        std::lock_guard<std::mutex> lock(g_mutex);
        load_locked();
        if (g_reports.empty() || steamId.empty()) {
            return false;
        }
        const long long now = now_seconds();
        const std::size_t before = g_reports.size();
        g_reports.erase(std::remove_if(g_reports.begin(), g_reports.end(),
                                       [now](const Report& report) { return now - report.at > kKeepSeconds; }),
                        g_reports.end());
        if (g_reports.size() != before) {
            save_locked();
        }
        if (now < g_nextTry) {
            return false;
        }
        for (const Report& report : g_reports) {
            if (report.steamId == steamId) {
                out = report;
                return true;
            }
        }
    } catch (...) {
    }
    return false;
}

void answered(const Report& sent)
{
    try {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_reports.erase(std::remove_if(g_reports.begin(), g_reports.end(),
                                       [&sent](const Report& report) {
                                           return report.steamId == sent.steamId && report.lobbyId == sent.lobbyId &&
                                                  report.kind == sent.kind;
                                       }),
                        g_reports.end());
        save_locked();
        log_info("matchmaking", "the host has heard that the game " +
                                    std::string(sent.kind == "crash" ? "crashed" : "would not start") + " before the match");
    } catch (...) {
    }
}

void not_reached(const Report& sent)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    g_nextTry = now_seconds() + wait_before_next_try(sent.at, now_seconds());
}

}  // namespace cs::game_failed_report
