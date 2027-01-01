#pragma once
// ---------------------------------------------------------------------------
// The Major's rules (10 Nov 2026), with no database and no Windows in them,
// so the host and tools/major_rules_tests.cpp read the same code.
//
//   * When a League season ends, its top eight teams (active, five
//     or more players, enough matches) are seeded 1 to 8 from the final
//     leaderboard. Fewer teams shrink the bracket: 5 to 7 give the top seeds
//     a bye, 4 start at the semi-finals, 2 or 3 play only a final (the top
//     two). Fewer than major_min_teams and there is no Major.
//   * Each team's captain (the owner or a manager) ticks the hours the team
//     can play on a calendar of the Major's days. They get three days.
//   * Every match is put where both teams' ticked hours overlap for long
//     enough (two hours for a best of 1, three for a best of 3), at the
//     earliest such time that gives the teams enough notice and rest. No
//     overlap: the fallback time (19:00 UK) on the first day that fits.
//   * Quarter-finals are a best of 1; semi-finals and the final a best of 3.
//     The captains ban and pick the maps in the launcher before each match.
// ---------------------------------------------------------------------------

#include "csgo_project/cup_rules.hpp"
#include "csgo_project/missions.hpp"

#include <algorithm>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace cs {
namespace major {

/** A stretch of time, unix seconds, end not included. */
struct Range {
    long long start = 0;
    long long end = 0;
};

/** Sorted, with touching and overlapping ranges joined, empty ones dropped. */
inline std::vector<Range> merge(std::vector<Range> ranges)
{
    ranges.erase(std::remove_if(ranges.begin(), ranges.end(), [](const Range& r) { return r.end <= r.start; }),
                 ranges.end());
    std::sort(ranges.begin(), ranges.end(), [](const Range& a, const Range& b) { return a.start < b.start; });
    std::vector<Range> out;
    for (const Range& range : ranges) {
        if (!out.empty() && range.start <= out.back().end) {
            out.back().end = std::max(out.back().end, range.end);
        } else {
            out.push_back(range);
        }
    }
    return out;
}

/** The times both lists share. */
inline std::vector<Range> overlap(const std::vector<Range>& a, const std::vector<Range>& b)
{
    const std::vector<Range> left = merge(a);
    const std::vector<Range> right = merge(b);
    std::vector<Range> out;
    std::size_t i = 0;
    std::size_t j = 0;
    while (i < left.size() && j < right.size()) {
        const long long start = std::max(left[i].start, right[j].start);
        const long long end = std::min(left[i].end, right[j].end);
        if (end > start) out.push_back(Range{start, end});
        if (left[i].end < right[j].end) ++i;
        else ++j;
    }
    return out;
}

/**
 * The earliest start inside `shared` with `need` seconds free after it, not
 * before `earliest` and not after `latest`. Starts are rounded up to the next
 * whole hour (UTC hours are whole hours in every zone the players are in that
 * matters here, and the calendar is ticked in hours). -1 when nothing fits.
 */
inline long long first_slot(const std::vector<Range>& shared, long long earliest, long long latest, long long need)
{
    for (const Range& range : merge(shared)) {
        long long start = std::max(range.start, earliest);
        start = (start + 3599) / 3600 * 3600;
        if (start > latest) return -1;
        if (start + need <= range.end) return start;
    }
    return -1;
}

/** The first `hour`:`minute` UK time at or after `earliest`. */
inline long long next_uk_time(long long earliest, int hour, int minute)
{
    const long long offset = mission_uk_offset(earliest);
    const long long localDay = (earliest + offset) / 86400;
    for (int add = 0; add <= 3; ++add) {
        const long long local = (localDay + add) * 86400 + hour * 3600LL + minute * 60LL;
        const long long at = local - mission_uk_offset(local - 3600);
        if (at >= earliest) return at;
    }
    return earliest;
}

/** "19:00" or "6:19:00" (an older day:HH:MM setting) -> hour and minute. Bad text = 19:00. */
inline void parse_clock(const std::string& text, int& hourOut, int& minuteOut)
{
    hourOut = 19;
    minuteOut = 0;
    const std::size_t colon = text.rfind(':');
    if (colon == std::string::npos || colon == 0) return;
    std::size_t start = text.rfind(':', colon - 1);
    start = start == std::string::npos ? 0 : start + 1;
    const int hour = std::atoi(text.substr(start, colon - start).c_str());
    const int minute = std::atoi(text.substr(colon + 1).c_str());
    if (hour >= 0 && hour <= 23 && minute >= 0 && minute <= 59 && !text.substr(start, colon - start).empty()) {
        hourOut = hour;
        minuteOut = minute;
    }
}

// ---- the bracket -------------------------------------------------------------

/** How many of `qualified` teams play: 2 or 3 -> 2 (a final), 4 -> 4, 5 to 8 -> all, more -> 8. */
inline int teams_that_play(int qualified)
{
    if (qualified < 2) return 0;
    if (qualified <= 3) return 2;
    return std::min(qualified, 8);
}

struct Slot {
    int round = 1;      // 1 = first round ... rounds = the final
    int slot = 0;       // position in the round, top to bottom
    int seedA = 0;      // first round only; 0 = a bye
    int seedB = 0;
};

/** Every match of the bracket for `teams` players, first round first. */
inline std::vector<Slot> bracket(int teams, int& roundsOut)
{
    std::vector<Slot> out;
    roundsOut = 0;
    if (teams < 2) return out;
    const int size = cup::bracket_size(teams);
    roundsOut = cup::round_count(size);
    const std::vector<int> order = cup::seed_order(size);
    for (int round = 1; round <= roundsOut; ++round) {
        const int count = size >> round;
        for (int slot = 0; slot < count; ++slot) {
            Slot entry;
            entry.round = round;
            entry.slot = slot;
            if (round == 1) {
                const int a = order[static_cast<std::size_t>(slot * 2)];
                const int b = order[static_cast<std::size_t>(slot * 2 + 1)];
                entry.seedA = a <= teams ? a : 0;
                entry.seedB = b <= teams ? b : 0;
            }
            out.push_back(entry);
        }
    }
    return out;
}

/** Quarter-finals are a best of 1; the semi-finals and the final a best of 3. */
inline int best_of(int round, int rounds)
{
    return round >= rounds - 1 ? 3 : 1;
}

/** What a round is called from how far it is from the final. */
inline std::string round_key(int round, int rounds)
{
    const int fromFinal = rounds - round;
    if (fromFinal == 0) return "final";
    if (fromFinal == 1) return "semi";
    if (fromFinal == 2) return "quarter";
    return "round";
}

// ---- the map veto ------------------------------------------------------------

/**
 * The order of a best of 3 veto over a pool of `maps` maps: 'b' a ban, 'p' a
 * pick, taken by the two captains in turn (the higher seed first). The map
 * left at the end is the third map. Seven maps: ban, ban, pick, pick, ban,
 * ban. Fewer maps: up to two bans open, the picks follow, then any bans left.
 * Empty (an ordinary ban-only veto) when the pool is too small for three.
 */
inline std::string bo3_veto_plan(int maps)
{
    if (maps < 3) return std::string();
    const int bans = maps - 3;
    const int before = std::min(2, bans);
    std::string plan(static_cast<std::size_t>(before), 'b');
    plan += "pp";
    plan += std::string(static_cast<std::size_t>(bans - before), 'b');
    return plan;
}

}  // namespace major
}  // namespace cs
