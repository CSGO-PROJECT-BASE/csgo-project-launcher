#pragma once

// The game's memory breakdown, picked out of gc_log.txt (20 Dec 2026).
//
// When the game runs short of memory its GC writes one line to gc_log.txt,
//
//   [2026-12-20 21:40:03] memory: breakdown: map de_inferno; 3745 MB in use, ...
//
// and writes it again as memory falls further (GC/client_memory_breakdown.h).
// The launcher sends the last one with the game-closed report and puts it in
// the GAME CRASH log, so a "4 GB was full" crash says who held the memory.
//
// Only text handling here, no files and no Windows calls, so it is built
// into a small test program as well (tools/memory_breakdown_note_tests.cpp).

#include <cstddef>
#include <ctime>
#include <string>

namespace cs {

constexpr std::size_t kMemoryBreakdownMost = 700;  // characters sent and stored at most

// "[YYYY-MM-DD HH:MM:SS]" at the start of a gc_log.txt line, as unix seconds
// (the log is in the PC's own time). 0 when the line does not start that way.
inline long long gc_log_line_time(const std::string& line)
{
    if (line.size() < 21 || line[0] != '[' || line[5] != '-' || line[8] != '-' || line[11] != ' ' || line[14] != ':' ||
        line[17] != ':' || line[20] != ']') {
        return 0;
    }
    const auto number = [&line](std::size_t at, std::size_t count, int& out) {
        out = 0;
        for (std::size_t i = at; i < at + count; ++i) {
            if (line[i] < '0' || line[i] > '9') {
                return false;
            }
            out = out * 10 + (line[i] - '0');
        }
        return true;
    };
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (!number(1, 4, year) || !number(6, 2, month) || !number(9, 2, day) || !number(12, 2, hour) ||
        !number(15, 2, minute) || !number(18, 2, second)) {
        return 0;
    }
    if (year < 2000 || month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60) {
        return 0;
    }
    std::tm local = {};
    local.tm_year = year - 1900;
    local.tm_mon = month - 1;
    local.tm_mday = day;
    local.tm_hour = hour;
    local.tm_min = minute;
    local.tm_sec = second;
    local.tm_isdst = -1;
    const std::time_t at = std::mktime(&local);
    return at == static_cast<std::time_t>(-1) ? 0 : static_cast<long long>(at);
}

// The last breakdown in `logText` (the end of gc_log.txt) that was written in
// the three minutes before the game ended at `exitedAt` (unix seconds), or
// empty. Only the part after "memory: breakdown: " is returned, as plain
// printable characters with nothing that could break the line it is sent in,
// and at most kMemoryBreakdownMost of them. An older line, or one from the
// next start of the game, is never returned.
inline std::string memory_breakdown_from_log(const std::string& logText, long long exitedAt)
{
    static const char kMark[] = "] memory: breakdown: ";
    const std::size_t markLength = sizeof(kMark) - 1;
    std::string found;
    std::size_t lineStart = 0;
    while (lineStart < logText.size()) {
        std::size_t lineEnd = logText.find('\n', lineStart);
        if (lineEnd == std::string::npos) {
            lineEnd = logText.size();
        }
        const std::string line = logText.substr(lineStart, lineEnd - lineStart);
        lineStart = lineEnd + 1;
        // The mark must be the one that ends the time stamp, so a line that
        // only quotes these words further along is not taken for one.
        if (line.size() <= 20 + markLength || line.compare(20, markLength, kMark) != 0) {
            continue;
        }
        const long long writtenAt = gc_log_line_time(line);
        if (writtenAt <= 0 || writtenAt > exitedAt + 30 || exitedAt - writtenAt > 180) {
            continue;
        }
        found = line.substr(20 + markLength);
    }
    while (!found.empty() && (found.back() == '\r' || found.back() == ' ')) {
        found.pop_back();
    }
    std::string out;
    for (const char c : found) {
        if (out.size() >= kMemoryBreakdownMost) {
            break;
        }
        const unsigned char u = static_cast<unsigned char>(c);
        out.push_back((u >= 32 && u < 127 && c != '"' && c != '\\') ? c : '_');
    }
    return out;
}

}  // namespace cs
