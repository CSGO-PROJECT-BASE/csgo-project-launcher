#pragma once
// ---------------------------------------------------------------------------
// LEAGUE NIGHT (29 Dec 2026): one day a week, five players who queued together
// get extra cases and double XP for every normal 5v5 match they finish.
//
// This file and league_night.cpp are only the rules: which day it is, who gets
// something, how the XP adds up. No database, no Windows. The giving is in
// src/inventory_manager/inventory_manager_league_night.cpp.
//
// OFF unless csgo_project_league_night.cfg beside the host says enabled=1
// and every line in it makes sense. No file, a wrong day or a number that is
// not one: off, and the host's log says why.
//
// THE RULES
//   * The moment the match was FOUND decides, on the UK clock, so a match found
//     at 23:50 still counts when it ends after midnight.
//   * Normal 5v5 from our own queue only. Not Wingman, cups, the Major or a
//     match loaded by hand.
//   * All five of a side queued as one party (league_record.hpp remembers that
//     when the match is found). Both sides can have it.
//   * Win or lose. Not a player who left and was not back at the end, and not
//     somebody who came in for another.
//
// HOW THE XP ADDS UP
//   A normal match gives 30 XP a round won, then the weekly bonus (three times
//   as much again until 3,750 is used up that week), and only 20% once 11,166
//   is reached in a week. What League night adds goes on top of that:
//     double_xp=match    the 30 a round once more, and the weekly bonus this
//                        match got once more: 390 + 1170 becomes 780 + 2340
//     double_xp=rounds   only the 30 a round once more
//   What is added does not use the weekly bonus up, does not count towards the
//   11,166 and is never cut to 20%: after the limit a match gives its 20% and
//   the full 30 a round on top. There is no other double XP and no XP for
//   members, so nothing else can stack with it.
// ---------------------------------------------------------------------------

#include "csgo_project/progression.hpp"

#include <map>
#include <string>
#include <vector>

namespace cs {

struct EloMatchReport;
struct LeagueLobbyRecord;

namespace league_night {

inline constexpr const char* kSettingsFile = "csgo_project_league_night.cfg";

enum class DoubleXp { Off, Rounds, Match };

struct Settings {
    bool enabled = false;
    int weekday = 0;               // 0 = Monday ... 6 = Sunday
    int startMinute = 0;           // UK clock, minutes after midnight
    int endMinute = 24 * 60;       // not counted any more from here on
    int cases = 2;                 // for each player, each match
    std::string caseBand = "medium";
    DoubleXp doubleXp = DoubleXp::Match;
    bool needsTeam = false;        // the five must also be a registered team (four of it are enough)
    // Against five friends giving up matches fast for the cases:
    int minRounds = 10;            // both sides together; 0 = no minimum
    bool payWhoGivesUp = false;    // the side that gave up
    int sameFiveADay = 1;          // paid matches a day against the same five (same_five below); 0 = no limit
    int matchesADay = 0;           // paid matches a day for one player; 0 = no limit
};

/** Reads the settings text. Anything it cannot use: enabled is false and problemOut says what. */
Settings parse_settings(const std::string& text, std::string& problemOut);

/** True when a match found at `foundAt` belongs to the night. */
bool counts_at(const Settings& settings, long long foundAt);

/** The UK day `at` falls in, as a day number (for the limits a day). */
long long uk_day(long long at);

/** One player who gets the extras, before the limits a day. */
struct Earner {
    unsigned long long steamId = 0;
    int roundsXp = 0;         // the XP for the rounds won, once more
    std::string opponents;    // the other five's ids in order, when they queued as five too
};

/** Who gets the extras for this map. Empty, with whyNot filled in, when nobody does. */
std::vector<Earner> earners(const Settings& settings, const EloMatchReport& report, const LeagueLobbyRecord& lobby,
                            int xpPerRound, std::string& whyNot);

/** Two lists as in Earner::opponents: the same five when three or more players are the same,
    so swapping a friend or two does not make a new five. A mixed side (empty) never is. */
bool same_five(const std::string& a, const std::string& b);

/** Adds to a match's grant: `roundsXp`, and with `bonusToo` the weekly bonus the match got.
    Straight to the levels, shown in the same lines as the match's own. Returns what was added. */
int add_xp(progression::State& state, progression::Grant& grant, int roundsXp, bool bonusToo, long long weekKey);

}  // namespace league_night
}  // namespace cs
