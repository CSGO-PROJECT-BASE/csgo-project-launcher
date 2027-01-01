#pragma once
// ---------------------------------------------------------------------------
// The new League's season dates (20 Dec 2026).
//
// A league season is THREE normal seasons (season.hpp: first Friday to first
// Friday, 00:00 UTC). The first one covers normal seasons 13, 14 and 15:
// 1 January to 2 April 2027. Every later one is the next three.
//
// The dates are read from the normal seasons' stored windows (shop_seasons),
// so when an admin moves one of those, the league moves with it. A season
// with no stored row uses the calendar.
//
// Pure arithmetic, no database, so tools/league_steps_tests.cpp can check it.
// ---------------------------------------------------------------------------

#include "csgo_project/season.hpp"

#include <map>
#include <string>

namespace cs {
namespace league_season {

constexpr int kFirstNormalSeason = 13;  // starts the first Friday of January 2027
constexpr int kNormalSeasonsPerLeague = 3;
// The old team queue closes this long before the new league starts, so no
// old league match can still be running when it does.
constexpr long long kOldQueueClosesBeforeSeconds = 4 * 3600;

/** Stored normal season windows by number (only those read from the database). */
using StoredWindows = std::map<int, SeasonWindow>;

/** When normal season `number` starts: its own row, else the end of the one before it, else the calendar. */
inline long long normal_season_start(int number, const StoredWindows& stored)
{
    const auto own = stored.find(number);
    if (own != stored.end() && own->second.startsAt > 0) {
        return static_cast<long long>(own->second.startsAt);
    }
    const auto before = stored.find(number - 1);
    if (before != stored.end() && before->second.endsAt > 0) {
        return static_cast<long long>(before->second.endsAt);
    }
    return static_cast<long long>(season_window_for_number(number).startsAt);
}

/** When normal season `number` ends: its own row, else the start of the next one, else the calendar. */
inline long long normal_season_end(int number, const StoredWindows& stored)
{
    const auto own = stored.find(number);
    if (own != stored.end() && own->second.endsAt > 0) {
        return static_cast<long long>(own->second.endsAt);
    }
    return normal_season_start(number + 1, stored);
}

struct Window {
    int firstNormalSeason = 0;
    long long startsAt = 0;
    long long endsAt = 0;
    bool valid() const { return firstNormalSeason > 0 && endsAt > startsAt; }
};

/** The league season with this index (0 = the first, 1 January to 2 April 2027). */
inline Window window_at(int index, const StoredWindows& stored)
{
    Window window;
    if (index < 0) {
        return window;
    }
    const int first = kFirstNormalSeason + index * kNormalSeasonsPerLeague;
    window.firstNormalSeason = first;
    window.startsAt = normal_season_start(first, stored);
    window.endsAt = normal_season_end(first + kNormalSeasonsPerLeague - 1, stored);
    return window;
}

/** The moment the new league starts. */
inline long long new_league_start(const StoredWindows& stored)
{
    return normal_season_start(kFirstNormalSeason, stored);
}

/** The league season `when` falls in. Not valid() before the first one. */
inline Window window_for(long long when, const StoredWindows& stored)
{
    for (int index = 0; index < 400; ++index) {
        const Window window = window_at(index, stored);
        if (when < window.startsAt) {
            break;
        }
        if (when < window.endsAt) {
            return window;
        }
    }
    return Window{};
}

/** "1 January 2027" (the day in UTC, the clock the seasons run on). */
inline std::string day_text(long long when)
{
    static const char* kMonths[] = {"January", "February", "March",     "April",   "May",      "June",
                                    "July",    "August",   "September", "October", "November", "December"};
    const long long z = when / 86400 + 719468;
    const long long era = z / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned day = doy - (153 * mp + 2) / 5 + 1;
    const unsigned month = mp < 10 ? mp + 3 : mp - 9;
    const long long year = static_cast<long long>(yoe) + era * 400 + (month <= 2 ? 1 : 0);
    return std::to_string(day) + " " + kMonths[month - 1] + " " + std::to_string(year);
}

}  // namespace league_season
}  // namespace cs
