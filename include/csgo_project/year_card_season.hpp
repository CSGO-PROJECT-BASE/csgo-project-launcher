#pragma once

// When the year cards are made and shown, every year (29 Dec 2026, the owner:
// shown for a month from 30 December, then off, and back the next year).
// Pure rules in UK time, no database: year_card_service asks this file, and
// tools/year_card_season_tests.cpp checks every edge.
//
// A card year Y:
//   matches   from where last year's card stopped (30 December) to the end of
//             29 December Y, by when the match ended. the owner, 29 Dec 2026
//             (Q352): a match too late for one year's card counts on the next.
//             Which card holds which match is written down in the database:
//             year_card_matches.hpp
//   made      from 30 December 01:00 (never 16:00 to midnight: the job's own rule)
//   shown     30 December 00:00 to the end of 29 January, off at any other time,
//             whatever the switch file says
//
// 2026 is the first year and is fixed as the first version made it: matches from
// 4 September to the end of 30 December, made and shown from 31 December 00:00.
//
// The trial cards staff check from 26 December are in year_card_trial.hpp.
//
// Every date here is in winter time, but the UK clock is asked anyway.

#include "csgo_project/coach_session.hpp"  // the UK clock
#include "csgo_project/year_card.hpp"      // 2026's own dates

#include <string>

namespace cs::year_card_season {

constexpr int kFirstYear = 2026;

struct Season {
    long long year = 0;
    bool trial = false;                     // the trial cards, for staff only (year_card_trial.hpp)
    long long key = 0;                      // the number its rows have in the database: the year, or a trial's own
    long long from = 0, to = 0;             // matches: from <= ended < to
    long long jobFrom = 0;                  // the job may make cards from here
    long long showFrom = 0, showUntil = 0;  // showFrom <= now < showUntil
    std::string firstDate, lastDate;        // the UK days under the picture
};

// The first moment that is not on the card of `year`.
inline long long cut_off(int year)
{
    return year == kFirstYear ? year_card::kCardEnd : coach_session::uk_to_unix(year, 12, 30, 0, 0);
}

inline Season season_of(int year)
{
    Season s;
    s.year = s.key = year;
    s.to = cut_off(year);
    s.showUntil = coach_session::uk_to_unix(year + 1, 1, 30, 0, 0);
    if (year == kFirstYear) {
        s.from = year_card::kYearStart;
        s.jobFrom = s.showFrom = year_card::kCardEnd;
        s.firstDate = year_card::kFirstDate;
    } else {
        s.from = year > kFirstYear ? cut_off(year - 1) : coach_session::uk_to_unix(year, 1, 1, 0, 0);
        s.showFrom = coach_session::uk_to_unix(year, 12, 30, 0, 0);
        s.jobFrom = coach_session::uk_to_unix(year, 12, 30, 1, 0);
        s.firstDate = year_card::uk_date(s.from);
    }
    s.lastDate = year_card::uk_date(s.to - 1);
    return s;
}

// The card year of a moment: this year once its cards may show, else last year.
inline Season season_at(long long now)
{
    const int year = coach_session::uk_time(now).year;
    const Season thisYear = season_of(year);
    return now >= thisYear.showFrom ? thisYear : season_of(year - 1);
}

// The month. Outside it nobody sees a card, staff included.
inline bool in_the_month(const Season& s, long long now)
{
    return s.year >= kFirstYear && now >= s.showFrom && now < s.showUntil;
}

inline bool job_may_work(const Season& s, long long now)
{
    return in_the_month(s, now) && now >= s.jobFrom;
}

// Q351, the owner, 29 Dec 2026: staff look first, every year. Players see a year's cards only when the
// switch file's yes_for names that year; without it only staff do. A file with
// no such line is an older version's own file and counts as 2026. Never a trial card.
inline bool players_may_see(const Season& s, int yesFor)
{
    return !s.trial && s.year == yesFor;
}

}  // namespace cs::year_card_season
