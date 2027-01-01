#pragma once

// The trial year cards (29 Dec 2026, the owner: "can the new cards get checked
// around 26th 27th for mistakes so we can change?").
//
//   made      from 26 December 01:00 UK, with the matches up to the end of
//             25 December, so the job's own checks still add up while people play
//   shown     to staff only, marked as a trial, to the end of 29 December
//   then      thrown away: the cards of 30 December are made new from the
//             matches, and nothing of a trial is ever read for them
//
// A trial's rows have a number of their own in the database (20272 for 2027),
// so a trial can never be taken for a real card, not even by a host that was
// off on the 30th. 2026 has no trial: its cards were made by an older version.

#include "csgo_project/year_card_season.hpp"

namespace cs {
class DatabaseManager;
}

namespace cs::year_card_trial {

inline long long trial_key(long long year)
{
    return year * 10 + 2;
}

// The trial of a card year: the same card, with an earlier end.
inline year_card_season::Season trial_of(int year)
{
    year_card_season::Season s = year_card_season::season_of(year);
    s.trial = true;
    s.key = trial_key(year);
    s.to = s.showFrom = coach_session::uk_to_unix(year, 12, 26, 0, 0);
    s.jobFrom = coach_session::uk_to_unix(year, 12, 26, 1, 0);
    s.showUntil = coach_session::uk_to_unix(year, 12, 30, 0, 0);
    s.lastDate = year_card::uk_date(s.to - 1);
    return s;
}

// What the job works on and staff see at a moment: the trial in its four
// days, else the card year of that moment (year_card_season::season_at).
inline year_card_season::Season season_now(long long now)
{
    const int year = coach_session::uk_time(now).year;
    if (year > year_card_season::kFirstYear) {
        const year_card_season::Season trial = trial_of(year);
        if (year_card_season::in_the_month(trial, now)) return trial;
    }
    return year_card_season::season_at(now);
}

// Takes away every trial's cards, counts, job and match list, except
// the trial that is on at `now`. Real cards have a year of four digits and are never
// touched. False on a database fault: tried again at the next step.
bool throw_away(DatabaseManager& database, const year_card_season::Season& now);

}  // namespace cs::year_card_trial
