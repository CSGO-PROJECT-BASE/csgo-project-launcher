#pragma once

// ---------------------------------------------------------------------------
// FPS sharing, the host's checks (23 Dec 2026). POST /v1/stats/fps
// (stats_service_fps.cpp) runs every result through check_fps() before
// anything is stored, and works out "held" with held(). Pure, so
// tools/fps_host_rules_tests.cpp can test it. The plan: "FPS SHARING - what
// the launcher and host must do.md".
// ---------------------------------------------------------------------------

#include "csgo_project/fps_share_rules.hpp"
#include "csgo_project/json.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <utility>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace cs {
namespace fps_host {

struct Row {
    std::string installId;
    long long startedAt = 0;
    std::string version;
    std::string gc;
    std::string kind;
    std::string map;
    long long seconds = 0;
    long long avg = 0;
    long long mid = 0;
    long long low1 = 0;
    long long over33 = 0;
    long long over100 = 0;
    long long frozen = 0;
    long long width = 0;
    long long height = 0;
    bool changed = false;
    bool battery = false;
    long long freeMb = 0;
    std::string settings;
    bool held = false;
};

inline bool known_kind(const std::string& kind)
{
    // 5v5 and Wingman only (23 Dec 2026): every other kind is refused.
    return kind == "5v5" || kind == "wingman";
}

// Letters, digits and . only, at most max (a version, the gc fingerprint).
inline bool plain(const std::string& text, std::size_t max)
{
    if (text.size() > max) {
        return false;
    }
    return std::all_of(text.begin(), text.end(),
                       [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '.'; });
}

// The game's settings, as stored (review round 1): only the names the game
// writes, each a whole number (at most 6 digits, may start with -) or "?",
// in one fixed order. Anything else is dropped, so no free text is ever kept.
inline const char* const* known_setting_names(std::size_t& count)
{
    static const char* const kNames[] = {"fps_max", "mat_vsync", "mat_queue_mode", "csm_quality_level",
                                         "gpu_mem_level", "cpu_level", "gpu_level", "mat_antialias"};
    count = sizeof(kNames) / sizeof(kNames[0]);
    return kNames;
}

inline bool setting_value_ok(const std::string& value)
{
    if (value == "?") {
        return true;
    }
    const std::size_t start = !value.empty() && value[0] == '-' ? 1 : 0;
    if (value.size() <= start || value.size() - start > 6) {
        return false;
    }
    return std::all_of(value.begin() + static_cast<std::ptrdiff_t>(start), value.end(),
                       [](char c) { return c >= '0' && c <= '9'; });
}

// Keeps only settings it knows, with values that make sense.
inline std::string known_settings(const std::string& text)
{
    std::size_t count = 0;
    const char* const* names = known_setting_names(count);
    std::string out;
    for (std::size_t n = 0; n < count; ++n) {
        const std::string key = std::string(names[n]) + "=";
        std::size_t at = 0;
        while ((at = text.find(key, at)) != std::string::npos) {
            if (at == 0 || text[at - 1] == ' ') {
                break;
            }
            at += key.size();
        }
        if (at == std::string::npos) {
            continue;
        }
        const std::size_t start = at + key.size();
        const std::size_t end = text.find(' ', start);
        const std::string value = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!setting_value_ok(value)) {
            continue;
        }
        out += (out.empty() ? "" : " ") + key + value;
    }
    return out;
}

// One setting's number from "name=value name=value", or fallback.
inline long long setting_number(const std::string& settings, const std::string& name, long long fallback)
{
    const std::string key = name + "=";
    std::size_t at = 0;
    while ((at = settings.find(key, at)) != std::string::npos) {
        if (at == 0 || settings[at - 1] == ' ') {
            const std::size_t start = at + key.size();
            const std::size_t end = settings.find(' ', start);
            const std::string value = settings.substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (value.empty() || value == "?") {
                return fallback;
            }
            char* stop = nullptr;
            const long long number = std::strtoll(value.c_str(), &stop, 10);
            return stop && *stop == '\0' ? number : fallback;
        }
        at += key.size();
    }
    return fallback;
}

// Held back by something other than the PC: vsync on, the FPS cap reached
// (average at least 90% of fps_max), or a game so even (mid no more than 3%
// above low1) that something else holds it, such as a driver limit. The 3% is
// a guess until there are real results; it lives only here.
inline bool held(const Row& row)
{
    const long long vsync = setting_number(row.settings, "mat_vsync", 0);
    if (vsync != 0) {
        return true;
    }
    const long long fpsMax = setting_number(row.settings, "fps_max", 0);
    if (fpsMax > 0 && row.avg * 100 >= fpsMax * 10 * 90) {
        return true;
    }
    return row.low1 > 0 && row.mid * 100 <= row.low1 * 103;
}

// THE 90 DAYS (23 Dec 2026). Rows are totalled a whole week at a time, so a
// week is cleared once all its rows are old enough to go: the cut is the end
// of the week holding "now less 89 days". Every row older than 89 days is
// cleared, so with the clear-out once a day nothing is ever 90 days old, and
// the week cleared is complete (its newest row is at least 82 days old, so no
// more can arrive in it). Weeks start at the same point as the totals' weeks.
constexpr long long kDaySeconds = 24LL * 3600;
constexpr long long kWeekSeconds = 7 * kDaySeconds;
constexpr long long kClearAfterSeconds = 89 * kDaySeconds;

inline long long clear_before(long long now)
{
    return ((now - kClearAfterSeconds) / kWeekSeconds + 1) * kWeekSeconds;
}

// What a stored row may say about when (review round 1): only the week, never
// the start time, and the minutes rounded to 5, so a row cannot be matched to
// one match in our match history by its time or its length.
inline long long week_of(long long at)
{
    return (at / kWeekSeconds) * kWeekSeconds;
}

// The least free memory room, to the nearest 100 MB (an exact number could
// match a memory line kept elsewhere).
inline long long rounded_free_mb(long long mb)
{
    return ((mb + 50) / 100) * 100;
}

inline long long rounded_minutes(long long seconds)
{
    // Never 0 for a result that was kept, so its slow pictures are never set
    // against no time at all (a match result is 300 seconds or more anyway).
    return std::max(5LL, ((seconds + 150) / 300) * 5);
}

// The 5 PC rule for weekly totals. PCs are counted by a scrambled key whose
// secret is new each host start, so one PC can show under two keys if the
// host restarted that week. Only the largest count within one secret is
// trusted: never more PCs than there really were.
inline long long sure_pc_count(const std::vector<long long>& pcsPerSecret)
{
    long long most = 0;
    for (const long long n : pcsPerSecret) {
        most = std::max(most, n);
    }
    return most;
}

// RARE MAPS (review round 2, 23 Dec 2026). When a week is over, a row whose
// map and game type had fewer than 5 matches that week loses its map, so it
// cannot be matched to one match in our history. For 5v5 and Wingman the
// matches are counted in the match history itself (only those two kinds
// are kept). Then card, size group and version are checked again against
// that week's players of that kind (keep_mask).
// Rows of the week still running keep their map until that week is over.
constexpr long long kSettleAtLeast = 5;

// One map name the way both the game and the match history may write it:
// lower case, without a folder or a de_/cs_/ar_/dz_ start.
inline std::string map_family(std::string name)
{
    const std::size_t slash = name.find_last_of("/\\");
    if (slash != std::string::npos) {
        name = name.substr(slash + 1);
    }
    for (char& c : name) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    for (const char* start : {"de_", "cs_", "ar_", "dz_"}) {
        if (name.rfind(start, 0) == 0) {
            name = name.substr(3);
            break;
        }
    }
    return name;
}

// The match history has every kind that is kept (both are matches).
// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
inline bool kind_in_history(const std::string& kind)
{
    return kind == "5v5" || kind == "wingman";
}

struct SettleRow {
    std::string kind;
    std::string map;
};

// historyMatches(kind, map family): matches that week in the history.
template <typename HistoryCount>
inline void settle_week(std::vector<SettleRow>& rows, HistoryCount historyMatches)
{
    for (SettleRow& row : rows) {
        if (row.map.empty()) {
            continue;
        }
        if (historyMatches(row.kind, map_family(row.map)) < kSettleAtLeast) {
            row.map.clear();
        }
    }
}

// ---------------------------------------------------------------------------
// WHAT A ROW SAYS ABOUT THE PC (review round 2). The graphics card, the size
// group and the launcher version are each kept only while the PCs that could
// have sent the row, as far as our other tables can tell, number at least 5
// for every field kept together. "Could have sent it" is every install that
// has signed in, or, for a 5v5 or Wingman row, only the installs of players
// in that week's matches of that kind (on that map, when the map is kept),
// because the match history narrows it to them. Fields are dropped in this
// order until that holds: size group, then version, then card.
// ---------------------------------------------------------------------------
struct PcFacts {
    std::string card;     // graphics card, as stats_install_pc has it
    std::string group;    // size_group of the screen or game window
    std::string version;  // launcher version
    // The signed-in player this install belongs to (a candidate only; never
    // stored). One install per player and per install a player signed in on.
    unsigned long long player = 0;
};

// The rule counts different players, not PCs (review, 23 Dec 2026): one
// player with several installs is still one player to hide among.
constexpr long long kSamePlayersAtLeast = 5;

// Different signed-in players among the candidates (0 = unknown, not counted).
inline long long players_in(const std::vector<PcFacts>& candidates)
{
    std::set<unsigned long long> seen;
    for (const PcFacts& c : candidates) {
        if (c.player != 0) {
            seen.insert(c.player);
        }
    }
    return static_cast<long long>(seen.size());
}

// A rough size: height band and shape, never the exact size ("1080 16:9",
// "1440 4:3"). The same rule turns a screen in stats_install_pc into a group.
inline std::string size_group(long long width, long long height)
{
    if (width <= 0 || height <= 0) {
        return std::string();
    }
    const char* band = height <= 768 ? "768" : height <= 900 ? "900" : height <= 1080 ? "1080"
                     : height <= 1200 ? "1200" : height <= 1440 ? "1440" : height <= 2160 ? "2160" : "more";
    const double ratio = static_cast<double>(width) / static_cast<double>(height);
    const char* shape = ratio < 1.29 ? "5:4" : ratio < 1.45 ? "4:3" : ratio < 1.7 ? "16:10"
                      : ratio < 1.9 ? "16:9" : ratio < 2.6 ? "21:9" : "32:9";
    return std::string(band) + " " + shape;
}

inline std::string size_group_of_screen(const std::string& screen)
{
    const std::size_t x = screen.find('x');
    if (x == std::string::npos) {
        return std::string();
    }
    return size_group(std::atoll(screen.substr(0, x).c_str()), std::atoll(screen.substr(x + 1).c_str()));
}

constexpr int kKeepCard = 1;
constexpr int kKeepVersion = 2;
constexpr int kKeepGroup = 4;

// Different players with an install that fits every field the mask keeps.
inline long long matching(const PcFacts& row, int mask, const std::vector<PcFacts>& candidates)
{
    std::set<unsigned long long> seen;
    for (const PcFacts& c : candidates) {
        if ((mask & kKeepCard) && c.card != row.card) continue;
        if ((mask & kKeepVersion) && c.version != row.version) continue;
        if ((mask & kKeepGroup) && c.group != row.group) continue;
        if (c.player != 0) {
            seen.insert(c.player);
        }
    }
    return static_cast<long long>(seen.size());
}

// Which fields stay. Only fields the row has can stay; 0 = none.
inline int keep_mask(const PcFacts& row, const std::vector<PcFacts>& candidates)
{
    int has = 0;
    has |= row.card.empty() ? 0 : kKeepCard;
    has |= row.version.empty() ? 0 : kKeepVersion;
    has |= row.group.empty() ? 0 : kKeepGroup;
    static const int kOrder[] = {7, 3, 5, 1, 6, 2, 4};
    for (const int mask : kOrder) {
        if ((mask & ~has) != 0) {
            continue;
        }
        if (matching(row, mask, candidates) >= kSamePlayersAtLeast) {
            return mask;
        }
    }
    return 0;
}

// MAP OR CARD (the owner, 23 Dec 2026: keep the graphics card). When a row
// cannot safely keep both its map and its graphics card, the card stays: a
// row whose card would be taken off with its map loses the map instead, if
// the card is safe without it. true would keep the map (the old way).
constexpr bool kMapBeforeCard = false;

struct MapAndMask {
    bool keepMap = false;
    int mask = 0;
};

// withMap: the candidates when the map is kept; withoutMap: when it is not.
// mapAllowed: the map passed the 5 match rule.
inline MapAndMask choose_map_and_mask(const PcFacts& row, bool mapAllowed, const std::vector<PcFacts>& withMap,
                                      const std::vector<PcFacts>& withoutMap)
{
    if (!mapAllowed) {
        return MapAndMask{false, keep_mask(row, withoutMap)};
    }
    const int maskWithMap = keep_mask(row, withMap);
    if (kMapBeforeCard || row.card.empty() || (maskWithMap & kKeepCard) != 0) {
        return MapAndMask{true, maskWithMap};
    }
    const int maskWithout = keep_mask(row, withoutMap);
    if ((maskWithout & kKeepCard) != 0) {
        return MapAndMask{false, maskWithout};
    }
    return MapAndMask{true, maskWithMap};
}

inline PcFacts apply_mask(PcFacts facts, int mask)
{
    if (!(mask & kKeepCard)) facts.card.clear();
    if (!(mask & kKeepVersion)) facts.version.clear();
    if (!(mask & kKeepGroup)) facts.group.clear();
    return facts;
}

// The checks from the plan. False = refuse, with why. cleanInstallId is the
// install id after the host's own check (clean_install_id): empty = bad.
inline bool check_fps(const json::Value& root, const std::string& cleanInstallId, Row& out, std::string& why)
{
    out = Row();
    if (!root.is_object()) {
        why = "bad request";
        return false;
    }
    if (cleanInstallId.empty()) {
        why = "bad install id";
        return false;
    }
    out.installId = cleanInstallId;
    out.startedAt = root["startedAt"].as_integer(0);
    out.version = root["version"].as_string();
    out.gc = root["gc"].as_string();
    out.kind = root["kind"].as_string();
    out.map = root["map"].as_string();
    out.seconds = root["seconds"].as_integer(-1);
    out.avg = root["avg"].as_integer(-1);
    out.mid = root["mid"].as_integer(-1);
    out.low1 = root["low1"].as_integer(-1);
    out.over33 = std::max(0LL, std::min(root["over33"].as_integer(0), 1000000LL));
    out.over100 = std::max(0LL, std::min(root["over100"].as_integer(0), 1000000LL));
    out.frozen = std::max(0LL, std::min(root["frozen"].as_integer(0), 100000LL));
    out.width = std::max(0LL, std::min(root["width"].as_integer(0), 16384LL));
    out.height = std::max(0LL, std::min(root["height"].as_integer(0), 16384LL));
    out.changed = root["changed"].as_bool(false);
    out.battery = root["battery"].as_bool(false);
    out.freeMb = std::max(0LL, std::min(root["freeMb"].as_integer(0), 4096LL));
    out.settings = known_settings(root["settings"].as_string());
    if (out.startedAt <= 1600000000LL) {
        why = "bad start time";
        return false;
    }
    if (!known_kind(out.kind)) {
        why = "unknown kind";
        return false;
    }
    if (!fps_share::clean_map(out.map)) {
        why = "bad map";
        return false;
    }
    if (!plain(out.version, 16) || !plain(out.gc, 12)) {
        why = "bad version";
        return false;
    }
    if (out.seconds < 120 || out.seconds > 4 * 3600) {
        why = "bad seconds";
        return false;
    }
    for (const long long fps : {out.avg, out.mid, out.low1}) {
        if (fps < 50 || fps > 15000) {  // tenths: 5 to 1,500 FPS
            why = "bad fps";
            return false;
        }
    }
    if (out.low1 > out.mid) {
        why = "low1 above mid";
        return false;
    }
    out.held = held(out);
    return true;
}

}  // namespace fps_host
}  // namespace cs
