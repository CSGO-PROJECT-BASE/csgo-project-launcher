#pragma once

// The Sunday coaching session (22 Dec 2026).
//
// Everything here works without a database, so it can be tested on its own:
//   - the UK clock (summer time included) and the week, Sunday 17:00 to
//     Sunday 17:00 UK, ready at 18:00;
//   - the week note saved after every match, for everyone (counts are the
//     map's side facts, kept in match_coach_facts; the note adds the result,
//     the points and up to five possible key rounds with their facts);
//   - the session itself, made from a week of notes. Saved as ids and
//     numbers, never sentences, so it shows in the player's own language.
//
// The host side (coach_session table, the Sunday worker, the route) is
// CoachSundayService in coach_sunday_service.hpp.

#include "csgo_project/json.hpp"
#include "csgo_project/match_coach.hpp"

#include <map>
#include <set>
#include <string>
#include <vector>

namespace cs::coach_session {

constexpr int kVersion = 1;
constexpr int kFullMatches = 3;        // a full session, and the first session ever
constexpr int kFullRounds = 12;        // a full match: 12 rounds or more
constexpr int kFewChances = 8;         // fewer: "too few to tell yet"
constexpr double kRealStep = 0.1;      // a move smaller than 1 in 10 is not progress
constexpr int kKeyRoundsKept = 5;      // possible key rounds saved per match
constexpr int kTryWeeks = 4;           // a rested focus is not picked again for this many weeks
// A "what you could try" line is never used twice in one session or in the
// session straight after; otherwise the one used longest ago is picked
// (game-designer fault 7: with one or two lines a point, a 4-week ban ran out).
constexpr int kFocusKeptDays = 60;     // after a membership ends, the focus is kept this long
constexpr int kOldNoteDays = 14;       // a match older than this counts for habits only

// ---------------------------------------------------------------------------
// The UK clock. Summer time: from 01:00 UTC on the last Sunday of March to
// 01:00 UTC on the last Sunday of October.
// ---------------------------------------------------------------------------
struct UkTime {
    int year = 1970, month = 1, day = 1, hour = 0, minute = 0, weekday = 4;  // weekday 0 = Sunday
};
bool uk_summer_time(long long unixSeconds);
UkTime uk_time(long long unixSeconds);
// The unix time of a UK wall-clock time (the first one when a time comes twice).
long long uk_to_unix(int year, int month, int day, int hour, int minute);

// The week a moment belongs to: it starts at the latest Sunday 17:00 UK at or
// before it. Its session is ready at the next Sunday 18:00 UK.
long long week_start(long long unixSeconds);
long long week_end(long long weekStart);        // the next Sunday 17:00 UK
long long week_ready(long long weekStart);      // the next Sunday 18:00 UK
long long week_catch_up(long long weekStart);   // a host that was down catches up until Tuesday 18:00 UK
// Messages never go between 22:00 and 09:00 UK; they wait until 09:00.
bool quiet_hours(long long unixSeconds);

// ---------------------------------------------------------------------------
// The week note, saved after every match for everyone.
// ---------------------------------------------------------------------------
// Made from the map's coach result (its strict moments only, so the session
// never says more than the recording shows) and the recording itself.
json::Value week_note(const match_coach::Result& result, const json::Value& player, const json::Value& root);

// One match of the week, as the host reads it back.
struct WeekMatch {
    std::string matchKey;
    long long createdAt = 0;       // when the match was played
    json::Value note;              // week_note()
    match_coach::SideFacts facts;  // the side counts (match_coach_facts)
};

// What the session needs from earlier sessions (newest first).
struct Earlier {
    long long weekStart = 0;
    json::Value body;  // the stored session body
};

// Everything the session is made from.
struct Input {
    long long weekStart = 0;
    std::vector<WeekMatch> matches;            // this week's 5v5 matches, oldest first
    std::vector<match_coach::SideFacts> window; // the player's last 15 maps' counts, newest first (habits)
    std::vector<double> lastRatings;           // their last 15 ratings before this week (their usual)
    std::vector<Earlier> earlier;              // earlier sessions, newest first, up to kFocusKeptDays back
    std::string roleT, roleCT;                 // the role for each side: their pick, else the coach's (allround when unknown)
    bool igl = false;                          // they lead the team
    const match_coach::HabitSpread* spread = nullptr;
    std::string tier;
};

// The session body, or a null value when there is no session this week:
// no full match, or fewer than 3 for the first session ever.
json::Value build(const Input& input);

// The lines a key round's "what you could try" may use (sun.try.<id>), best
// fit first. key is the key round (its "held" and "bombDown"), or null.
std::vector<std::string> try_lines(const std::string& point, const std::string& side, const std::string& role,
                                   const json::Value& key);

}  // namespace cs::coach_session
