#pragma once

// ---------------------------------------------------------------------------
// Constants and small helpers shared by stats_service.cpp and the files in
// src/stats_service. Not for anyone else to include.
//
// Split out of stats_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "csgo_project/stats_service.hpp"

#include "csgo_project/match_analysis.hpp"

#include "csgo_project/json.hpp"
#include "csgo_project/web_brand.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <exception>
#include <fstream>
#include <map>
#include <optional>
#include <limits>
#include <random>
#include <set>
#include <sstream>

namespace cs {
namespace stats_service_detail {

inline constexpr long long kDay = 24LL * 3600;

inline long long now_seconds()
{
    return static_cast<long long>(std::time(nullptr));
}

inline long long to_ll(const std::optional<std::string>& column, long long fallback = 0)
{
    if (!column || column->empty()) {
        return fallback;
    }
    try {
        return std::stoll(*column);
    } catch (...) {
        return fallback;
    }
}

inline double to_double(const std::optional<std::string>& column)
{
    if (!column || column->empty()) {
        return 0.0;
    }
    try {
        return std::stod(*column);
    } catch (...) {
        return 0.0;
    }
}

inline std::string text_of(const std::optional<std::string>& column)
{
    return column ? *column : std::string();
}

// Keeps a free-text field to a safe, short, printable form.
inline std::string clean_field(const std::string& value, std::size_t maxLength)
{
    std::string out;
    for (const char c : value) {
        if (out.size() >= maxLength) {
            break;
        }
        const unsigned char u = static_cast<unsigned char>(c);
        if (std::isalnum(u) || c == '.' || c == '-' || c == '_' || c == ' ' || c == ':' || c == '/') {
            out.push_back(c);
        }
    }
    return out;
}

// Median and 90th percentile of a list of waits, in seconds.
inline std::pair<int, int> median_and_p90(std::vector<int> waits)
{
    if (waits.empty()) {
        return {0, 0};
    }
    std::sort(waits.begin(), waits.end());
    const auto at = [&waits](double fraction) {
        const std::size_t index = static_cast<std::size_t>(fraction * static_cast<double>(waits.size() - 1) + 0.5);
        return waits[std::min(index, waits.size() - 1)];
    };
    return {at(0.5), at(0.9)};
}

// The states the launcher reports while the player is in the launcher itself.
inline bool is_launcher_state(const std::string& state)
{
    return state == "active" || state == "away" || state == "background" || state == "minimised";
}

// The launcher screen only means something while the player is in the
// launcher, so it is kept only for those states.
inline std::string screen_for_state(const std::string& state, const std::string& screen)
{
    return is_launcher_state(state) ? screen : std::string();
}

// Every state, in the order the dashboard shows them. The play session table
// has one minutes column for each, in this same order.
inline const char* const kActivityStates[] = {"in_match", "loading",   "searching", "game",   "active",
                                       "background", "minimised", "away",      "unknown"};
inline constexpr std::size_t kActivityStateCount = sizeof(kActivityStates) / sizeof(kActivityStates[0]);

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
inline long long uk_day_of(long long utcSeconds)
{
    return (utcSeconds + StatsService::uk_offset_seconds(utcSeconds)) / kDay;
}

// ---------------------------------------------------------------------------
// Reports added 27 Sep 2026 evening: game exits and launch failures, PC
// basics, and why players who stopped say they stopped.
// ---------------------------------------------------------------------------

// 32 characters of 0-9 and a-f (lower case), or empty.
inline std::string clean_install_id(std::string id)
{
    for (char& c : id) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    if (id.size() != 32 ||
        !std::all_of(id.begin(), id.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; })) {
        return std::string();
    }
    return id;
}

// A Steam id of 17 digits, or 0.
inline unsigned long long clean_steam_id(const std::string& text)
{
    if (text.size() != 17 ||
        !std::all_of(text.begin(), text.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; })) {
        return 0;
    }
    const unsigned long long id = std::strtoull(text.c_str(), nullptr, 10);
    return id >= 76561197960265728ULL ? id : 0;
}

// Free text, printable characters only, cut to a length.
inline std::string clean_text(const std::string& text, std::size_t maxLength)
{
    std::string out;
    for (const char c : text) {
        if (out.size() >= maxLength) {
            break;
        }
        if (static_cast<unsigned char>(c) >= 0x20) {
            out.push_back(c);
        } else if (c == '\n' || c == '\r' || c == '\t') {
            out.push_back(' ');
        }
    }
    // Never cut a UTF-8 character in half.
    //
    // 7 Oct 2026: this now also catches a cut that fell right after the FIRST
    // byte of a character. The old check only looked when the text ended in a
    // follow-on byte, so a lone first byte was left on the end, and the
    // database can refuse a row whose text is not whole.
    {
        std::size_t start = out.size();
        while (start > 0 && (static_cast<unsigned char>(out[start - 1]) & 0xC0) == 0x80) {
            --start;  // back over the follow-on bytes at the end
        }
        if (start > 0) {
            const unsigned char lead = static_cast<unsigned char>(out[start - 1]);
            if (lead >= 0xC0) {
                const std::size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
                if (out.size() - (start - 1) < need) {
                    out.erase(start - 1);  // the last character is not all there
                }
            }
        }
    }
    return out;
}

}  // namespace stats_service_detail

using namespace stats_service_detail;

}  // namespace cs
