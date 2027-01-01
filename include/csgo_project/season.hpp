// When a season starts and ends.

#pragma once

#include <ctime>
#include <string>

namespace cs {

// ---------------------------------------------------------------------------
// Seasons.
//
// A CS:GO Project season runs from the FIRST FRIDAY of a month, 00:00 UTC,
// to the first Friday of the month after it. Every client therefore derives the
// same window from the same instant with no round trip -- which is the point:
// the shop's countdown is drawn sixty times a minute and must not be a query.
//
// UTC, DELIBERATELY. A season boundary computed in local time puts a player in
// Sydney into a different season from a player in Los Angeles for most of a
// day, and the shop rotation they are looking at is the same shop. The clock
// the countdown counts down to is one instant for everybody; only its
// PRESENTATION is localised, on the page.
//
// The arithmetic is Howard Hinnant's days_from_civil rather than mktime/timegm:
// timegm is not portable (Windows spells it _mkgmtime) and mktime is local
// time, which is the one thing this must not be. days_from_civil is pure
// integer arithmetic with no ambient state at all, so the host, the launcher
// and the syntax check off Windows all agree.
//
// The window is also STORED, per season, in shop_seasons -- see
// InventoryRepository::ensure_season. That row is not what the countdown reads;
// it is what season-scoped data (the shop rotation, and in time the end-of-
// season rank rewards) hangs off, and what makes "which season was that?"
// answerable after the fact.
// ---------------------------------------------------------------------------

struct SeasonWindow {
    // Monotonic season number. Season 1 is the one that begins on the first
    // Friday of January 2026; it increments once per calendar month forever.
    // Stored with every season-scoped row, so it must never be recomputed to
    // mean something else.
    int number = 0;
    std::time_t startsAt = 0;  // first Friday of the month, 00:00 UTC
    std::time_t endsAt = 0;    // first Friday of the NEXT month, 00:00 UTC
};

namespace detail {

// Days since 1970-01-01 for a civil (proleptic Gregorian) date.
// Howard Hinnant, "chrono-Compatible Low-Level Date Algorithms". Exact for
// every date this program will ever see, and free of any locale or TZ.
constexpr long long days_from_civil(int y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);              // [0, 399]
    const unsigned doy = (153u * (m + (m > 2 ? -3 : 9)) + 2u) / 5u + d - 1; // [0, 365]
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;             // [0, 146096]
    return era * 146097LL + static_cast<long long>(doe) - 719468LL;
}

// 0 = Thursday, because 1970-01-01 was one. Friday is therefore 1.
constexpr unsigned weekday_from_days(long long days)
{
    return static_cast<unsigned>(((days % 7) + 7) % 7);
}

// Midnight UTC on the first Friday of the given month, as epoch seconds.
constexpr std::time_t first_friday_utc(int year, unsigned month)
{
    const long long firstOfMonth = days_from_civil(year, month, 1);
    // Days to add to reach the first Friday: 0 when the 1st IS a Friday.
    const unsigned weekday = weekday_from_days(firstOfMonth);
    const unsigned toFriday = (1u + 7u - weekday) % 7u;
    return static_cast<std::time_t>((firstOfMonth + static_cast<long long>(toFriday)) * 86400LL);
}

// Season 1 begins on the first Friday of January 2026. The number is derived
// from the month a season STARTS in, so it is stable regardless of when it is
// asked for.
constexpr int season_number_for(int year, unsigned month)
{
    return (year - 2026) * 12 + static_cast<int>(month);
}

}  // namespace detail

// The season containing `when`.
//
// A moment before this month's first Friday belongs to the season that began
// LAST month -- the common case for the first few days of any month, and the
// reason this walks back rather than truncating to the month.
inline SeasonWindow season_for(std::time_t when)
{
    // Start from the calendar month of `when`, in UTC, without gmtime: divide
    // the epoch into days and convert back to a civil date the same way round.
    long long days = static_cast<long long>(when) / 86400LL;
    if (static_cast<long long>(when) < 0 && static_cast<long long>(when) % 86400LL != 0) {
        --days;  // floor, not truncate-toward-zero
    }

    // Inverse of days_from_civil (Hinnant, civil_from_days).
    long long z = days + 719468LL;
    const long long era = (z >= 0 ? z : z - 146096LL) / 146097LL;
    const unsigned doe = static_cast<unsigned>(z - era * 146097LL);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long y = static_cast<long long>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned m = mp + (mp < 10 ? 3 : -9);
    y += (m <= 2);

    int year = static_cast<int>(y);
    unsigned month = m;

    // If we are before this month's first Friday, the live season is the
    // previous month's.
    if (when < detail::first_friday_utc(year, month)) {
        if (month == 1) {
            month = 12;
            --year;
        } else {
            --month;
        }
    }

    int nextYear = year;
    unsigned nextMonth = month + 1;
    if (nextMonth > 12) {
        nextMonth = 1;
        ++nextYear;
    }

    SeasonWindow window;
    window.number = detail::season_number_for(year, month);
    window.startsAt = detail::first_friday_utc(year, month);
    window.endsAt = detail::first_friday_utc(nextYear, nextMonth);
    return window;
}

// The window of a season BY NUMBER.
//
// The inverse of the numbering above, and nothing more: `number` is
// (year - 2026) * 12 + month by construction, so the month and year it came
// from are recoverable exactly, and the window is then the same first-Friday
// arithmetic every other function here uses. No new rule, no second calendar.
//
// This exists because the end-of-season rewards pay a season that has already
// ENDED, and are asked to do so from a launcher whose only handle on it is the
// number stored beside the ledger. Deriving the window rather than reading it
// back from shop_seasons means a run can pay a season whose row predates the
// table, and means the two can be checked against each other.
//
// A number at or below zero is not a season this project has ever issued; it
// returns a zeroed window rather than walking backwards into 2025.
inline SeasonWindow season_window_for_number(int number)
{
    SeasonWindow window;
    if (number <= 0) {
        return window;
    }
    // month is 1..12, so the year offset floors rather than truncates -- which
    // matters not at all for numbers this project issues (they start at 1) and
    // is written correctly anyway.
    const int zeroBased = number - 1;
    const int year = 2026 + zeroBased / 12;
    const unsigned month = static_cast<unsigned>(zeroBased % 12) + 1;

    int nextYear = year;
    unsigned nextMonth = month + 1;
    if (nextMonth > 12) {
        nextMonth = 1;
        ++nextYear;
    }

    window.number = number;
    window.startsAt = detail::first_friday_utc(year, month);
    window.endsAt = detail::first_friday_utc(nextYear, nextMonth);
    return window;
}

// The season after the one containing `when`. What the admin panel edits when
// it is stocking the shelf for the rotation that has not started yet.
inline SeasonWindow next_season_after(std::time_t when)
{
    const SeasonWindow current = season_for(when);
    // One second into the next window is unambiguously inside it.
    return season_for(current.endsAt + 1);
}

// ---------------------------------------------------------------------------
// Windows an admin set.
//
// The arithmetic above is the DEFAULT, not the law. A season's stored row may
// be moved by an operator -- a launch slipped a week, a tournament runs long --
// and everything that asks "which season is it?" looks for a stored window
// containing the instant before falling back to the calendar.
//
// What does NOT change is that a launcher with no backend still has an answer.
// That is the whole reason the calendar stays: an unreachable host means the
// countdown keeps counting to the right first Friday rather than going blank,
// and only an operator's deliberate edit is missing from it.
//
// The bounds below are guard rails, not policy. A season of four minutes or of
// nine years is a typo in a date field, and a date field is exactly where a
// typo lands -- the cost of accepting one is a shop that rolls over sixty times
// an hour, or never.
// ---------------------------------------------------------------------------

constexpr std::time_t kMinSeasonSeconds = 24LL * 60 * 60;        // a day
constexpr std::time_t kMaxSeasonSeconds = 366LL * 24 * 60 * 60;  // a leap year

/**
 * Checks a window an operator typed. `errorOut` is a sentence they read.
 *
 * Pure, and deliberately separate from the storing of it, so the rule can be
 * tested against a table of edge cases rather than against a database.
 */
inline bool validate_season_window(std::time_t startsAt, std::time_t endsAt,
                                   std::string& errorOut)
{
    errorOut.clear();
    if (startsAt <= 0 || endsAt <= 0) {
        errorOut = "A season needs a start and an end.";
        return false;
    }
    if (endsAt <= startsAt) {
        errorOut = "A season has to end after it starts.";
        return false;
    }
    const long long length = static_cast<long long>(endsAt) - static_cast<long long>(startsAt);
    if (length < static_cast<long long>(kMinSeasonSeconds)) {
        errorOut = "A season has to last at least a day.";
        return false;
    }
    if (length > static_cast<long long>(kMaxSeasonSeconds)) {
        errorOut = "A season cannot last more than a year.";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Naming.
//
// The monotonic `number` above never changes meaning -- it is the key every
// season-scoped row hangs off. What a PLAYER is shown is a different thing:
// the ladder launches with the first Friday of September 2026 ("Season 1"),
// and everything before that -- the pre-launch period the game shipped in --
// is one continuous "Beta" season rather than a run of numbered months no one
// played. September 2026 is monotonic number 9 ((2026 - 2026) * 12 + 9), so the
// display number is the internal number minus eight and anything below 9 is
// Beta.
//
// This mapping is mirrored in ui/src/season.ts; keep the two in step.
// ---------------------------------------------------------------------------

// Internal season number of the first numbered season -- first Friday, Sep 2026.
constexpr int kFirstNumberedSeason = 9;

// True for any season before the numbered ladder began: the Beta era.
constexpr bool is_beta_season(int number) { return number < kFirstNumberedSeason; }

// The number a player sees: 1 for the launch season, counting up from there.
// Only meaningful when !is_beta_season(number).
constexpr int display_season_number(int number)
{
    return number - kFirstNumberedSeason + 1;
}

// The bare label: "Beta", or "1", "2", ...
inline std::string season_label(int number)
{
    return is_beta_season(number) ? std::string("Beta")
                                  : std::to_string(display_season_number(number));
}

// The full name as shown to players: "Season Beta", "Season 1", ...
inline std::string season_name(int number) { return "Season " + season_label(number); }

}  // namespace cs
