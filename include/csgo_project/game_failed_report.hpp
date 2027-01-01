#pragma once
// ---------------------------------------------------------------------------
// "My game crashed (or would not start) before I got into this match"
// (23 Dec 2026). The host lets the first one in 7 days off, so it has to hear
// of it, however bad the moment: the report is written to a small file first,
// tried again until the host answers, and carried over to the next start of the
// launcher. After a day it is of no use any more and is dropped.
//
// The rules are here, with no Windows code, for tools/match_start_tests.cpp.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

namespace cs::game_failed_report {

constexpr long long kKeepSeconds = 24 * 3600;

struct Report {
    std::string steamId;
    std::string lobbyId;
    std::string kind;  // "crash" or "launch_failed"
    long long at = 0;
};

// The host opens a match's game this early, so a crash counts from here on.
inline bool phase_counts(const std::string& phase)
{
    return phase == "veto" || phase == "changing_map" || phase == "complete";
}

inline std::string to_text(const std::vector<Report>& reports)
{
    std::string text;
    for (const Report& report : reports) {
        text += report.steamId + '\t' + report.lobbyId + '\t' + report.kind + '\t' + std::to_string(report.at) + '\n';
    }
    return text;
}

// Reads a saved report back.
inline std::vector<Report> from_text(const std::string& text, long long now)
{
    std::vector<Report> reports;
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        std::istringstream cells(line);
        Report report;
        std::string at;
        std::getline(cells, report.steamId, '\t');
        std::getline(cells, report.lobbyId, '\t');
        std::getline(cells, report.kind, '\t');
        std::getline(cells, at, '\t');
        report.at = std::strtoll(at.c_str(), nullptr, 10);
        if (!report.steamId.empty() && !report.lobbyId.empty() &&
            (report.kind == "crash" || report.kind == "launch_failed") && now - report.at <= kKeepSeconds &&
            report.at <= now + 3600) {
            reports.push_back(std::move(report));
        }
    }
    return reports;
}

// One report for each match; a crash is never replaced by a failed start.
inline void add(std::vector<Report>& reports, Report report)
{
    for (Report& known : reports) {
        if (known.steamId == report.steamId && known.lobbyId == report.lobbyId) {
            if (known.kind != "crash") {
                known = std::move(report);
            }
            return;
        }
    }
    reports.push_back(std::move(report));
    if (reports.size() > 5) {
        reports.erase(reports.begin());
    }
}

// Every 10 seconds while the match may still be waiting, then once a minute.
inline long long wait_before_next_try(long long at, long long now)
{
    return now - at < 900 ? 10 : 60;
}

// ---- src/game_failed_report.cpp ----

// Written to the file at once. Never throws.
void note(const std::string& steamId, const std::string& lobbyId, const std::string& kind);
// The next one to send for this account, when it is time to try. Cheap.
bool due(const std::string& steamId, Report& out);
// The host answered (whatever it said), or could not be reached.
void answered(const Report& report);
void not_reached(const Report& report);

}  // namespace cs::game_failed_report
