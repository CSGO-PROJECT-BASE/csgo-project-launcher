// The last thing that went wrong with the game, for the page (22 Dec 2026).
// See game_problem.hpp.

#include "csgo_project/game_problem.hpp"

#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

namespace cs {
namespace game_problem {
namespace {

std::mutex g_mutex;
Problem g_problem;
bool g_have = false;
bool g_unannounced = false;
unsigned long g_nextId = 1;

std::filesystem::path tickets_file()
{
    return std::filesystem::path(crash_report_folder()) / L"crash_tickets_opened.txt";
}

std::vector<std::string> read_tickets()
{
    std::vector<std::string> out;
    try {
        std::ifstream in(tickets_file());
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (!line.empty()) {
                out.push_back(line);
            }
        }
    } catch (...) {
    }
    return out;
}

}  // namespace

void set(Problem problem)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    problem.id = g_nextId++;
    g_problem = std::move(problem);
    g_have = true;
    g_unannounced = true;
}

bool take_unannounced()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    const bool was = g_unannounced;
    g_unannounced = false;
    return was;
}

bool current(Problem& out)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_have) {
        return false;
    }
    out = g_problem;
    return true;
}

void dismiss(unsigned long id)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_have && g_problem.id == id) {
        g_have = false;
    }
}

// Crash ids a ticket was opened for from this PC (the bot said "posted"). Kept
// in %LOCALAPPDATA%\CsgoProject\crashes\crash_tickets_opened.txt, the 40 newest.
// Never throws.
bool ticket_opened_before(const std::string& signature)
{
    if (signature.empty()) {
        return false;
    }
    for (const std::string& line : read_tickets()) {
        if (line == signature) {
            return true;
        }
    }
    return false;
}

// Remembers that a ticket was sent for this problem, so it is not sent twice.
void remember_ticket(const std::string& signature)
{
    if (signature.empty() || signature.find('\n') != std::string::npos) {
        return;
    }
    try {
        std::vector<std::string> lines = read_tickets();
        for (const std::string& line : lines) {
            if (line == signature) {
                return;
            }
        }
        lines.push_back(signature);
        std::error_code error;
        std::filesystem::create_directories(tickets_file().parent_path(), error);
        std::ofstream out(tickets_file(), std::ios::trunc);
        const std::size_t start = lines.size() > 40 ? lines.size() - 40 : 0;
        for (std::size_t i = start; i < lines.size(); ++i) {
            out << lines[i] << '\n';
        }
    } catch (...) {
    }
}

}  // namespace game_problem
}  // namespace cs
