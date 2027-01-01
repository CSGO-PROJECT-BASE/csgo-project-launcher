#pragma once

// ---------------------------------------------------------------------------
// FPS sharing, the rules with no files or network (23 Dec 2026). Tested by
// tools/fps_share_rules_tests.cpp. The plan is "FPS SHARING - what the
// launcher and host must do.md" in the NEXT update folder (engine-performance).
//
// The game (GC) writes csgo_gc/fps_report.txt, one line per map, only when it
// was started with CS_FPS_SHARE=1. The launcher reads it, works out which game
// each line belongs to (a 5v5 or Wingman match it handed over),
// and sends one result per map. No Steam ID and no name is ever in it.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

namespace cs {
namespace fps_share {

// One set of figures from a line ("live_..." or "other_...").
struct Figures {
    long long seconds = 0;
    long long avg = 0;    // tenths of an FPS
    long long mid = 0;
    long long low1 = 0;
    long long over33 = 0;
    long long over100 = 0;
    long long frozen = 0;
};

struct Line {
    long long id = 0;  // unix time the map was joined; also the line's name
    bool done = false;
    std::string map;
    long long width = 0;
    long long height = 0;
    bool changed = false;
    long long freeMb = 0;
    Figures live;
    Figures other;
    std::string settings;  // the game's settings, "name=value" with spaces
};

// A map name as the host accepts it: letters, digits and _ - . only, 1 to 48.
inline bool clean_map(const std::string& map)
{
    if (map.empty() || map.size() > 48) {
        return false;
    }
    for (const char c : map) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-' && c != '.') {
            return false;
        }
    }
    return true;
}

namespace detail {

inline bool number(const std::string& text, long long& out)
{
    if (text.empty() || text.size() > 12) {
        return false;
    }
    for (const char c : text) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    out = std::atoll(text.c_str());
    return true;
}

inline bool figure(Figures& set, const std::string& name, const std::string& value)
{
    long long n = 0;
    if (!number(value, n)) {
        return false;
    }
    if (name == "s") set.seconds = n;
    else if (name == "avg") set.avg = n;
    else if (name == "mid") set.mid = n;
    else if (name == "low1") set.low1 = n;
    else if (name == "over33") set.over33 = n;
    else if (name == "over100") set.over100 = n;
    else if (name == "frozen") set.frozen = n;
    return true;
}

// The game's settings that travel in "settings" (the rest are left out).
inline bool is_setting(const std::string& name)
{
    static const char* const kNames[] = {"fps_max", "mat_vsync", "mat_queue_mode", "csm_quality_level",
                                         "gpu_mem_level", "cpu_level", "gpu_level", "mat_antialias"};
    for (const char* known : kNames) {
        if (name == known) {
            return true;
        }
    }
    return false;
}

}  // namespace detail

// Reads one line. False for anything that is not a version 1 line with an id
// and a clean map name. Names it does not know are ignored, as the game's
// plan asks; a known number that is not a number spoils the line.
inline bool parse_line(const std::string& text, Line& out)
{
    out = Line();
    if (text.size() > 2000) {
        return false;
    }
    std::istringstream words(text);
    std::string word;
    bool versionOne = false;
    std::string settings;
    while (words >> word) {
        const std::size_t eq = word.find('=');
        if (eq == std::string::npos || eq == 0) {
            continue;
        }
        const std::string name = word.substr(0, eq);
        const std::string value = word.substr(eq + 1);
        long long n = 0;
        if (name == "v") {
            versionOne = value == "1";
        } else if (name == "id") {
            if (!detail::number(value, out.id)) return false;
        } else if (name == "done") {
            out.done = value == "1";
        } else if (name == "map") {
            out.map = value;
        } else if (name == "w") {
            if (!detail::number(value, out.width)) return false;
        } else if (name == "h") {
            if (!detail::number(value, out.height)) return false;
        } else if (name == "changed") {
            out.changed = value == "1";
        } else if (name == "free_mb") {
            if (!detail::number(value, out.freeMb)) return false;
        } else if (name.rfind("live_", 0) == 0) {
            if (!detail::figure(out.live, name.substr(5), value)) return false;
        } else if (name.rfind("other_", 0) == 0) {
            if (!detail::figure(out.other, name.substr(6), value)) return false;
        } else if (detail::is_setting(name)) {
            // "?" = the game could not read it; kept as it is.
            bool plain = !value.empty() && value.size() <= 8;
            for (const char c : value) {
                plain = plain && (std::isdigit(static_cast<unsigned char>(c)) || c == '-' || c == '?' || c == '.');
            }
            if (plain && settings.size() + word.size() + 1 <= 320) {
                settings += (settings.empty() ? "" : " ") + word;
            }
        }
        (void)n;
    }
    out.settings = settings;
    return versionOne && out.id > 0 && clean_map(out.map);
}

// A game the launcher handed over. map "" = any map (an "other" hand-over,
// which only ends the match before it).
struct Session {
    std::string kind;  // "5v5", "wingman" or "other"
    std::string map;
    long long startedAt = 0;
    long long endedAt = 0;  // 0 = still going
};

// The map was joined a little after the hand-over: up to this many seconds
// before it still counts (clocks, and a join started a moment early).
constexpr long long kSlackSeconds = 60;

// The session a line belongs to: same map (or any) and the id inside it. The
// newest one that fits wins. -1 when nothing fits: then nothing is sent.
inline int session_for(const Line& line, const std::vector<Session>& sessions)
{
    int found = -1;
    for (std::size_t i = 0; i < sessions.size(); ++i) {
        const Session& s = sessions[i];
        if (!s.map.empty() && s.map != line.map) {
            continue;
        }
        if (line.id + kSlackSeconds < s.startedAt) {
            continue;
        }
        if (s.endedAt > 0 && line.id > s.endedAt) {
            continue;
        }
        if (found < 0 || s.startedAt >= sessions[static_cast<std::size_t>(found)].startedAt) {
            found = static_cast<int>(i);
        }
    }
    return found;
}

// Which figures go, and whether there are enough. Only 5v5 and Wingman are
// ever sent (23 Dec 2026): the live rounds, 300 s at least. False =
// send nothing.
inline bool pick_figures(const Line& line, const std::string& kind, Figures& out)
{
    if (kind != "5v5" && kind != "wingman") {
        return false;
    }
    out = line.live;
    return out.seconds >= 300 && out.avg > 0;
}

// What the launcher sends to POST /v1/stats/fps. No Steam ID, no name.
struct Report {
    std::string installId;
    std::string version;
    std::string gc;  // first 12 letters of csgc.dll's fingerprint
    bool battery = false;
};

inline std::string json_text(const std::string& text)
{
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(c);
        } else if (static_cast<unsigned char>(c) >= 0x20) {
            out.push_back(c);
        }
    }
    return out + "\"";
}

inline std::string body(const Report& report, const Line& line, const std::string& kind, const Figures& f)
{
    std::ostringstream out;
    out << "{\"installId\":" << json_text(report.installId) << ",\"version\":" << json_text(report.version)
        << ",\"gc\":" << json_text(report.gc.substr(0, 12)) << ",\"startedAt\":" << line.id
        << ",\"kind\":" << json_text(kind) << ",\"map\":" << json_text(line.map) << ",\"seconds\":" << f.seconds
        << ",\"avg\":" << f.avg << ",\"mid\":" << f.mid << ",\"low1\":" << f.low1 << ",\"over33\":" << f.over33
        << ",\"over100\":" << f.over100 << ",\"frozen\":" << f.frozen << ",\"width\":" << line.width
        << ",\"height\":" << line.height << ",\"changed\":" << (line.changed ? "true" : "false")
        << ",\"battery\":" << (report.battery ? "true" : "false") << ",\"freeMb\":" << line.freeMb
        << ",\"settings\":" << json_text(line.settings) << "}";
    return out.str();
}

// The list of maps already sent keeps ids only (when a map started): none
// older than 90 days, the newest 200. It is tidied when the launcher opens
// and each time it is saved, and deleted when sharing is turned off
// (23 Dec 2026). Deleting it can never send a map twice: ready_to_send only
// takes lines from the game run that is on now, and a run turned off part way
// sends nothing more.
constexpr long long kSentKeptSeconds = 90LL * 24 * 3600;
constexpr std::size_t kSentKept = 200;
inline std::vector<long long> kept_sent(std::vector<long long> ids, long long now)
{
    const long long oldest = now - kSentKeptSeconds;
    ids.erase(std::remove_if(ids.begin(), ids.end(), [oldest](long long id) { return id <= 0 || id <= oldest; }),
              ids.end());
    if (ids.size() > kSentKept) {
        ids.erase(ids.begin(), ids.end() - static_cast<std::ptrdiff_t>(kSentKept));
    }
    return ids;
}

// Whether a line may be sent now: the map is over (done=1) or the game has
// closed; it is from this game run; it was not sent before.
inline bool ready_to_send(const Line& line, bool gameClosed, long long gameStartedAt,
                          const std::vector<long long>& sentIds)
{
    if (!line.done && !gameClosed) {
        return false;
    }
    if (line.id + kSlackSeconds < gameStartedAt) {
        return false;
    }
    for (const long long sent : sentIds) {
        if (sent == line.id) {
            return false;
        }
    }
    return true;
}

}  // namespace fps_share
}  // namespace cs
