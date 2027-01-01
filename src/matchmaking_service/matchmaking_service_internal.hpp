#pragma once

// ---------------------------------------------------------------------------
// Constants and file-local helpers shared by matchmaking_service.cpp and the files in
// src/matchmaking_service. Not for anyone else to include.
//
// Split out of matchmaking_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "csgo_project/matchmaking_service.hpp"
#include "csgo_project/major_rules.hpp"
#include "csgo_project/party_rank_rules.hpp"
#include "csgo_project/stuck_queue_fit.hpp"

// The community plugin answers the scoreboard command with one line of JSON,
// which is the only structured thing this service has ever had to READ. The
// kv wire it speaks everywhere else cannot carry a list of ten players with
// nine fields each without becoming a second parser nobody trusts.
#include "csgo_project/json.hpp"
#include "csgo_project/stats_service.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <exception>
#include <iterator>
#include <random>
#include <sstream>
#include <thread>
#include <typeinfo>
#include <unordered_set>
#include <utility>

namespace cs {
namespace matchmaking_service_detail {

// How long a finished lobby record is kept. The record IS the CONNECT button —
// it carries the server address the client launches against — so collecting it
// while the match is still being played locked out anyone whose game crashed.
// Keeping it costs nothing in server allocation: start_server_allocation_locked
// ignores complete/failed lobbies when hunting for a free server, and since
// MM-1 a_server_seat_is_free_locked reads the same presence sweep, so the pool
// seat is released when the server is seen empty, not at collection.
inline constexpr long long kCompleteMinRetentionSeconds = 15 * 60;      // never collect before this (someone connected)
// The plugin's 5-minute connect countdown, the 2 minutes more it gives players
// who are still loading (22 Dec 2026), and slack. Inside it a "complete"
// lobby holds its server whatever the sweep says; past it the server is the
// sweep's to judge (MM-1).
inline constexpr long long kCompleteConnectWindowSeconds = 9 * 60;
// A presence sweep older than this proves nothing: a stalled or unconfigured
// probe must never be read as "the match ended".
inline constexpr long long kPresenceFreshSeconds        = 60;
inline constexpr long long kQueueConfirmGraceSeconds    = 60;
// The launcher polls state every second. Miss this many seconds and it is
// gone - closed, killed or offline - so it should not hold a queue slot or a
// lobby seat. Generous enough to ride out a stall or a slow reconnect.
inline constexpr long long kLauncherHeartbeatSeconds    = 45;
// The ready check is 20 seconds and a live launcher polls every second, so a
// launcher that has not been heard from for this long when the ready check
// runs out was not able to show the accept prompt at all: it crashed, the PC
// slept, or the connection dropped. That player is not penalised for missing
// the accept. Lives at namespace scope so lambdas can read it on MSVC.
inline constexpr long long kAcceptLivenessSeconds       = 8;
// The newcomer rule (see the team packing): a player with fewer than this
// many matches counts as new. A top rated player (newcomer_avoid_rating) is
// only put back for the next match while their search is younger than the
// first time, and a strong one (newcomer_strong_rating) while it is younger
// than the second.
// 5 Dec 2026: 10 matches (was 5), counted over the player's whole history
// rather than this season's placements, which went back to 0 for everyone at
// every season reset.
inline constexpr int kNewcomerMatchCount                = 10;

// An exception escaping a std::thread callable calls std::terminate, which
// aborts the entire launcher (0xC0000409 inside ucrtbase.dll). These workers do
// socket I/O and JSON parsing, both of which throw, so each one runs behind
// this net: report the failure through the service logger, end that thread,
// leave the launcher alive.
template <typename Logger, typename Callable>
std::thread spawn_guarded_thread(const char* threadName, Logger logger, Callable&& body)
{
    return std::thread([threadName, logger, body = std::forward<Callable>(body)]() mutable {
        try {
            body();
        } catch (const std::exception& exception) {
            logger(std::string("MM: thread '") + threadName + "' stopped: " +
                typeid(exception).name() + ": " + exception.what());
        } catch (...) {
            logger(std::string("MM: thread '") + threadName + "' stopped: non-standard exception");
        }
    });
}

inline long long now_epoch_seconds()
{
    return static_cast<long long>(
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

inline std::string trim(const std::string& text);

inline std::string trim(const std::string& text)
{
    const auto begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) {
        return std::string();
    }
    const auto end = text.find_last_not_of(" \t\r\n");
    return text.substr(begin, end - begin + 1);
}

// The offence-specific wording. The ladder and reset rules are identical for
// all three kinds; only these phrases change with the reason a player is being
// penalised (a ban and its warning read differently for each).
struct OffenseWords {
    const char* actionPast;   // "did not accept the match"
    const char* keepDoing;    // "failing to accept matches"
    const char* reasonNoun;   // "not accepting a match"
};

inline OffenseWords offense_words(OffenseKind kind)
{
    switch (kind) {
        case OffenseKind::LeaveVeto:
            return {"left during the map ban phase", "leaving matches early",
                    "leaving during the map ban phase"};
        case OffenseKind::NotJoin:
            return {"did not join the game", "failing to join matches", "not joining the game"};
        case OffenseKind::LeaveMatch:
            return {"left a match and did not come back", "leaving matches", "leaving a match"};
        case OffenseKind::NotAccept:
        default:
            return {"did not accept the match", "failing to accept matches", "not accepting a match"};
    }
}

// A remaining ban length in words, for the message a blocked player is shown.
inline std::string format_remaining(long long seconds)
{
    if (seconds < 0) {
        seconds = 0;
    }
    const long long days = seconds / 86400;
    seconds %= 86400;
    const long long hours = seconds / 3600;
    seconds %= 3600;
    const long long minutes = seconds / 60;
    const long long secs = seconds % 60;
    std::ostringstream out;
    if (days > 0) {
        out << days << (days == 1 ? " day" : " days");
        if (hours > 0) {
            out << ' ' << hours << (hours == 1 ? " hour" : " hours");
        }
    } else if (hours > 0) {
        out << hours << (hours == 1 ? " hour" : " hours");
        if (minutes > 0) {
            out << ' ' << minutes << (minutes == 1 ? " minute" : " minutes");
        }
    } else if (minutes > 0) {
        out << minutes << (minutes == 1 ? " minute" : " minutes");
        if (secs > 0) {
            out << ' ' << secs << (secs == 1 ? " second" : " seconds");
        }
    } else {
        out << secs << (secs == 1 ? " second" : " seconds");
    }
    return out.str();
}

// Parses the plain-text "key=value" line protocol used by all hosted services.
inline std::unordered_map<std::string, std::string> parse_kv_lines(const std::string& body)
{
    std::unordered_map<std::string, std::string> values;
    std::istringstream stream(body);
    std::string line;
    while (std::getline(stream, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const std::size_t separator = line.find('=');
        if (separator == std::string::npos) {
            continue;
        }
        values[trim(line.substr(0, separator))] = trim(line.substr(separator + 1));
    }
    return values;
}

// Player names travel inside ':'-and-'|'-separated lists; strip the
// separators (and newlines) rather than inventing an escaping scheme.
inline std::string sanitize_name(const std::string& name)
{
    std::string result;
    result.reserve(name.size());
    for (char c : name) {
        if (c == ':' || c == '|' || c == ',' || c == '\r' || c == '\n' || c == '=') {
            result.push_back(' ');
        } else {
            result.push_back(c);
        }
    }
    const std::string trimmed = trim(result);
    return trimmed.empty() ? std::string("Player") : trimmed;
}

// Values embedded in the Valve KeyValues match config sit inside double
// quotes; strip embedded quotes and backslashes so names can never break the
// document structure.
inline std::string kv_escape(const std::string& text)
{
    std::string result;
    result.reserve(text.size());
    for (char c : text) {
        if (c == '"' || c == '\\') {
            continue;
        }
        result.push_back(c);
    }
    return result;
}

// -- Team names and server names (11 Nov 2026) --------------------------------
//
// A matchmaking team (5v5 or Wingman) is called "Team <captain's launcher
// username>" from the moment the veto starts; before that it is Team A / Team
// B. The game keeps a team's scoreboard name in 32 bytes (31 and the end
// marker), so the whole name has to fit in 31 bytes. The name also travels in
// the match config (a quoted KeyValues string), the launcher's key=value wire
// and the game server's chat, so only characters that are harmless in all of
// them are kept.
inline constexpr std::size_t kScoreboardTeamNameBytes = 31;

// Cuts to at most maxBytes without splitting a UTF-8 character in half.
inline std::string utf8_cut(const std::string& text, std::size_t maxBytes)
{
    if (text.size() <= maxBytes) {
        return text;
    }
    std::size_t cut = maxBytes;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) {
        --cut;
    }
    return text.substr(0, cut);
}

// A launcher username made safe for a team name: no control characters,
// quotes, semicolons, backslashes or braces (braces are the game chat's colour
// codes), runs of spaces squeezed to one, trimmed.
inline std::string clean_captain_name(const std::string& raw)
{
    std::string out;
    out.reserve(raw.size());
    bool pendingSpace = false;
    for (const char c : raw) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7f || c == '"' || c == ';' || c == '\\' || c == '{' || c == '}' ||
            c == '=' || c == ' ') {
            // A removed character counts as a space, so "a;b" does not become "ab".
            pendingSpace = !out.empty();
            continue;
        }
        if (pendingSpace) {
            out.push_back(' ');
            pendingSpace = false;
        }
        out.push_back(c);
    }
    return out;
}

inline bool same_name_ignoring_case(const std::string& a, const std::string& b)
{
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

// "Team <name>" for each side, from the two captains' launcher usernames. An
// empty or unusable name falls back to Team A / Team B. Two names that read the
// same get " (2)" on the second team, so the scoreboard can tell them apart.
inline std::array<std::string, 2> captain_team_names(const std::array<std::string, 2>& captainNames)
{
    static const std::string kPrefix = "Team ";
    static const std::string kSecond = " (2)";
    std::array<std::string, 2> cleaned;
    std::array<std::string, 2> names;
    for (std::size_t t = 0; t < 2; ++t) {
        cleaned[t] = clean_captain_name(captainNames[t]);
        names[t] = cleaned[t].empty()
                       ? std::string(t == 0 ? "Team A" : "Team B")
                       : kPrefix + utf8_cut(cleaned[t], kScoreboardTeamNameBytes - kPrefix.size());
    }
    if (same_name_ignoring_case(names[0], names[1])) {
        const std::string base = cleaned[1].empty() ? std::string("B") : cleaned[1];
        names[1] = kPrefix + utf8_cut(base, kScoreboardTeamNameBytes - kPrefix.size() - kSecond.size()) + kSecond;
    }
    return names;
}

// Display name -> engine map name for the game server's changelevel.
inline std::string engine_map_name(const std::string& displayName)
{
    static const std::pair<const char*, const char*> kMaps[] = {
        {"Mirage", "de_mirage"},     {"Dust 2", "de_dust2"}, {"Ancient", "de_ancient"},
        {"Anubis", "de_anubis"},     {"Inferno", "de_inferno"}, {"Overpass", "de_overpass"},
        {"Nuke", "de_nuke"},         {"Cache", "de_cache"},  {"Train", "de_train"},
        // Wingman maps, named here so their file names are never guessed.
        {"Cobblestone", "de_cbble"}, {"Shortnuke", "de_shortnuke"},
    };
    for (const auto& entry : kMaps) {
        if (displayName == entry.first) {
            return entry.second;
        }
    }
    std::string slug;
    for (char c : displayName) {
        if (c != ' ') {
            slug.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
    }
    return "de_" + slug;
}

// ---------------------------------------------------------------------------
// The maps the admin Map Pool page can choose from (8 Oct 2026).
//
// Only maps the game servers already have and the launcher has a picture for
// (client_state.hpp map_art_catalog). `full` maps can go in the 5v5 and
// League pools; `wingman` maps can go in the Wingman pool. The
// small Wingman-only maps (Shortdust, Lake, Shortnuke) are not offered for
// 5v5, and full maps with no Wingman layout in the game (Mirage, Nuke...)
// are not offered for Wingman.
//
// Adding a map here is not enough on its own: it also has to be installed on
// every game server, and have a picture in the launcher.
// ---------------------------------------------------------------------------
struct PoolChoice {
    const char* name;
    bool full;
    bool wingman;
};

inline const PoolChoice kPoolChoices[] = {
    {"Mirage", true, false},      {"Dust 2", true, false},    {"Ancient", true, false},
    {"Anubis", true, false},      {"Inferno", true, true},    {"Overpass", true, true},
    {"Nuke", true, false},        {"Cache", true, false},     {"Train", true, false},
    {"Vertigo", true, true},      {"Cobblestone", true, true}, {"Shortdust", false, true},
    {"Lake", false, true},        {"Shortnuke", false, true},
};

// A pool needs at least three maps so the map ban still means something, and
// no more than twelve so a ban phase does not drag on.
inline constexpr std::size_t kMinPoolMaps = 3;
inline constexpr std::size_t kMaxPoolMaps = 12;

inline bool pool_choice_allowed(const std::string& name, bool wingman)
{
    for (const PoolChoice& choice : kPoolChoices) {
        if (name == choice.name) {
            return wingman ? choice.wingman : choice.full;
        }
    }
    return false;
}

inline std::string join_pool(const std::vector<std::string>& maps)
{
    std::string out;
    for (const std::string& name : maps) {
        out += (out.empty() ? "" : ",") + name;
    }
    return out;
}

// Comma separated names, trimmed, empty ones and repeats dropped.
inline std::vector<std::string> split_pool(const std::string& text)
{
    std::vector<std::string> maps;
    std::string item;
    for (const char c : text + ",") {
        if (c != ',') {
            item.push_back(c);
            continue;
        }
        const std::string name = trim(item);
        item.clear();
        if (!name.empty() && std::find(maps.begin(), maps.end(), name) == maps.end()) {
            maps.push_back(name);
        }
    }
    return maps;
}

}  // namespace matchmaking_service_detail

using namespace matchmaking_service_detail;

}  // namespace cs
