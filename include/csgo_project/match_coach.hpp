#pragma once

// The after-match coach (2 Nov 2026, rebuilt 18 Nov 2026): what a player did
// well on a map, what went wrong, why it mattered and how to get better,
// worked out from the match analysis.
//
// Each figure is measured against players of the same rank letter (or the
// whole community when the player has no rank yet), using the same spread
// the Stats page shows ("better than 7 in 10"), and against the player's own
// recent maps ("your usual"). The strongest figures become "did well", the
// weakest "work on". The most important thing to work on is the focus: it
// gets a goal for the next match, where on the map it kept happening, how
// many rounds it cost, and a short practice plan. The next map checks how
// the player did on that focus.

#include <map>
#include <string>
#include <vector>

#include "csgo_project/json.hpp"

namespace cs {
namespace match_coach {

// The version of the answer. Answers stored by an older host are worked out
// again when someone opens the match (match_analysis.cpp).
// 3 (22 Dec 2026): the personal coach (roles by side, habits, at most five
// points). Older answers are worked out again when the match is opened.
// 4 (22 Dec 2026, same day): five points instead of three; stored 3s are rebuilt.
constexpr int kVersion = 5;  // 5: the coach check (22 Dec 2026); stored version-4 answers are rebuilt

struct Moment {
    int round = 0;
    double t = 0.0;  // seconds since the round went live
};

// Where on the map something kept happening, by the map's own place names
// ("BombsiteA", "LongDoors" ...).
struct Where {
    std::string place;
    int count = 0;  // times there
    int of = 0;     // out of this many
};

struct Point {
    std::string id;    // "adr", "openingWinPct", "weakT", "deathSpot" ... (see match_coach.cpp)
    double value = 0;  // the player's figure
    int better = -1;   // better than this many in 10 (0..9), -1 when unknown
    int count = 0;     // for figures that are "count of total", such as opening duels won
    int total = 0;
    std::vector<Moment> moments;
    // 18 Nov 2026.
    bool hasUsual = false;  // the player's own average of this figure over their recent maps
    double usual = 0;
    bool hasTarget = false;  // the goal for the next match (things to work on)
    double target = 0;
    int rounds = 0;       // how many rounds were behind this point
    int lostRounds = -1;  // how many of those the player's team lost (-1 unknown)
    std::string side;     // "T" or "CT" when it is about one side only
    Where where;
};

// One line of the coach's opening words ("formUp", "topOfTeam" ...).
struct Story {
    std::string id;
    double value = 0;
    double other = 0;
    int count = 0;
    int total = 0;
};

struct KeyRound {
    bool has = false;
    int round = 0;
    double t = 0;  // when it started to matter: the player's first kill, or their death
    int kills = 0;
    int damage = 0;
    int equip = 0;
    bool won = false;
    std::string why;  // worst round only: diedFirst, noDamage, alone, down
};

struct Drill {
    std::string id;
    int minutes = 0;  // 0: something to do during the next match, not practice
};

// How the player did on the focus the coach gave them on their last map.
struct FollowUp {
    bool has = false;
    std::string id;
    double before = 0;
    double now = 0;
    double target = 0;
    bool hasTarget = false;
    std::string state;  // met, better, same, worse
    bool share = false; // version 3: before and now are 0 to 1 shares ("x in 10")
};

// ---------------------------------------------------------------------------
// THE PERSONAL COACH (22 Dec 2026, match_coach_personal.cpp).
//
// Roles by side (player_role.hpp), habits over the player's last 15 maps
// judged for their role, and at most five points a map, ranked by the rounds
// they cost. Each point names a real round, gives one thing to do in the
// role's own words and a warm-up drill. The role table (kRoleTable) says
// which points may be said to which role and how; tools/match_coach_tests.cpp
// checks every tip line against it, so a new tip can never break a role.
// ---------------------------------------------------------------------------

using Counts = std::map<std::string, double>;

// One map's counts for one player, side by side ("T" and "CT"), worked out
// from the analysis (side_counts) and kept by the host for the habit window.
struct SideFacts {
    Counts t;
    Counts ct;
    int version = 0;  // the recording reader's version (9 has figures N1 to N7)
    const Counts& side(const std::string& name) const { return name == "CT" ? ct : t; }
};

// The role the coach used for one side, and how it was found.
struct RoleLine {
    std::string side;     // "T" or "CT"
    std::string role;     // entry, second, lurker, support, awper, anchor, rotator, aggressor, allround
    std::string kind;     // set, map, main, leaning, flex, allround
    std::string other;    // flex: the other role
    std::string usual;    // the window role when this map's differs from it ("" otherwise)
    std::string set;      // what the player set themselves ("" = let the coach work it out)
    std::string seen;     // when they set one: what their games look like
    int maps = 0;
};

// One moment of a fix the coach found (shown or not), with its own numbers.
struct SeenMoment {
    int round = 0;
    double t = 0.0;
    double cost = 0.0;
    std::map<std::string, int> v;  // this moment's numbers (teamFlash: mates, died; flashNoFollow: enemies)
    std::string place;             // missedTrade: where the team-mate died
};

// A fix the coach found on a map, before any limit.
struct SeenPoint {
    std::string id, side, role, drill;
    double value = 0;  // rounds it cost
    int count = 0;
    std::vector<SeenMoment> moments;  // clearest first, at most five
};

struct CoachPoint {
    std::string id;          // openingDuels, untraded, awpLost ... (see kRoleTable)
    std::string kind;        // fix, praise, teamKill
    std::string side;        // "T", "CT" or "" for both
    std::string role;        // the role it is said to
    std::string tip;         // the catalog line: coach.tip.<tip>
    double value = 0;        // rounds it cost (fixes), for the order
    bool habit = false;
    int habitMaps = 0;       // on this many of the last ...
    int habitOf = 0;         // ... maps
    int count = 0;           // times this map
    Moment moment;           // the moment with the biggest swing
    std::string place;       // where that was
    std::string what;        // what happened at that moment: coach.moment.<what>
    std::vector<Moment> moments;
    std::string drill;       // warm-up mode ("nadr:flash", "duels" ...)
    int before = -1;         // praise: x in 10 before ...
    int now = -1;            // ... and now
    std::string group;       // who they were compared with: roleRank, role, rank, all, lobby, own
    double figure = -1;      // the habit figure on this map, for next map's follow-up (-1 none)
    // The coach check (22 Dec 2026).
    std::map<std::string, int> vals;  // numbers for the lines: {m} of your {n}, {kills}, {mates} ...
    std::vector<std::string> proof;   // proof lines, coach.proof.<key>: "That was 3 of your 7 first duels."
    bool still = false;               // the same point as last map: one line, the tip is not repeated
};

// "You set entry, but your games look like support": said once, after five
// maps in a row disagree.
struct RoleCheck {
    bool has = false;
    std::string side;
    std::string set;
    std::string seen;
    int maps = 0;
};

// The spread of each habit figure for a group of player maps: "T|entry|A"
// (side, role, rank letter), "T|entry|" (any rank), "T||A" (any role).
using HabitSpread = std::map<std::string, std::map<std::string, std::vector<double>>>;

struct Result {
    bool ok = false;
    int version = kVersion;
    std::string verdict;  // great, good, average, tough, rough
    double rating = 0;
    int ratingBetter = -1;
    std::string against;  // the rank letter compared with, or "" for everyone
    int rounds = 0;
    std::vector<Point> good;
    std::vector<Point> work;  // a team kill first when there was one, then the focus
    // 18 Nov 2026.
    int formMaps = 0;          // how many of the player's own earlier maps "usual" is made of
    double usualRating = 0;
    double bestRating = 0;     // the best rating of those maps
    int teamPlace = 0;         // 1 = best rating on the team
    int teamSize = 0;
    std::vector<Story> story;
    std::string focus;         // the id of the work point to fix first, "" when none
    std::vector<Drill> drills;
    FollowUp followUp;
    KeyRound bestRound;
    KeyRound worstRound;
    // The personal coach (version 3).
    std::vector<RoleLine> roles;     // T then CT
    bool igl = false;
    std::vector<CoachPoint> points;  // at most five: fixes by rounds cost, then one praise
    // Every fix the map showed before the limits (Sunday session faults, 23 Dec
    // 2026): the week counts what happened, not which points made the card.
    std::vector<SeenPoint> seen;
    RoleCheck roleCheck;
    SideFacts facts;                 // this map's counts, kept for the habit window
    bool limited = false;            // the free and Supporter split is on and this player gets the top point only
    // The line with the points, coach.note.<note>: short (too few rounds to judge), nothing (a clean
    // map: rating 1.10 or more and fewer deaths than kills), noClear (no point, but not a clean map),
    // rough (rating under 0.60: at most three points, gently). "" for none.
    std::string note;
};

// What the host knows beyond the map itself.
struct Context {
    int historyMaps = 0;                  // the player's earlier maps of the same mode, newest 10
    std::map<std::string, double> usual;  // figure name -> the player's average over them
    double bestRating = 0;
    bool hasLast = false;                 // the coach's focus on the player's previous map
    std::string lastFocus;
    std::string lastSide;   // version 3 focus: its side and role, and lastValue is its habit figure
    std::string lastRole;
    double lastValue = 0;
    double lastTarget = 0;
    bool lastHasTarget = false;
    int teamPlace = 0;
    int teamSize = 0;
    // The personal coach (22 Dec 2026).
    std::vector<SideFacts> history;  // the player's earlier maps of the same mode, newest first (up to 15)
    std::string setT;                // the role the player set for each side ("" = work it out)
    std::string setCT;
    bool igl = false;
    std::string tier;                // their rank letter, "" in placements
    const HabitSpread* spread = nullptr;
    bool limited = false;            // free and Supporter split on, and not a Supporter
    // The points of the player's last three maps, newest first: "id|side" for a full point,
    // "id|side|still" for one that was shown as a still line.
    std::vector<std::vector<std::string>> recent;
    // Good points (23 Dec 2026): "praise:<id>|side" in recent marks a good point
    // shown on that map (each kind rests for 3 maps). For "better than last
    // time": the last map's first fix and its side, and that map's counts.
    std::string lastFirst;
    std::string lastFirstSide;
    bool hasLastMap = false;
    SideFacts lastMap;
};

// "rating" -> the nine values 10% ... 90% of player maps fall below.
using Deciles = std::map<std::string, std::vector<double>>;

Result build(const json::Value& player, const json::Value& rounds, const Deciles& deciles, double rating,
             const std::string& against, const Context& context);
// The same with the whole analysis, so the personal coach can see every
// player, the grenades and the reader's version.
Result build_full(const json::Value& player, const json::Value& root, const Deciles& deciles, double rating,
                  const std::string& against, const Context& context);
Result build(const json::Value& player, const json::Value& rounds, const Deciles& deciles, double rating,
             const std::string& against);

// One player's counts for each side of a map (root: the whole analysis).
SideFacts side_counts(const json::Value& player, const json::Value& root);
json::Value facts_to_json(const SideFacts& facts);
SideFacts facts_from_json(const json::Value& value);

// The habit spreads out of many player maps: (rank letter, that map's counts).
HabitSpread habit_spread(const std::vector<std::pair<std::string, SideFacts>>& rows);
// The same over players' whole windows (rank letter, that player's last maps):
// each player's maps added up first, so a figure over many maps is compared
// with others over many maps (Sunday session faults, 23 Dec 2026).
HabitSpread window_spread(const std::vector<std::pair<std::string, std::vector<SideFacts>>>& players);

// Works the personal part (roles, up to five points, the role check) into a
// result build() made. Called by build().
void personal(Result& result, const json::Value& player, const json::Value& root, const Context& context);

// The role table: how a point is said to a role. "" means it is never said to
// that role. tip_for("openingDuels", "entry") -> "openingDuels.entry".
std::string tip_for(const std::string& point, const std::string& role);
// Every point id and every role the table knows, for the checks.
const std::vector<std::string>& table_points();
const std::vector<std::string>& table_roles();
// Words that must never be said to a role, in English (lower case).
const std::vector<std::string>& never_say(const std::string& role);

// Habit figures, shared with the Sunday session (coach_session.cpp).
// The habit behind a point for a role ("" when none), the figure over some
// counts, and whether it is worse than the bar (the group's 7 in 10, or the
// worst 3 in 10 of the 80 real maps without a group).
std::string habit_for_point(const std::string& point, const std::string& role);
bool habit_figure(const std::string& habitId, const Counts& counts, int version, double& value, double& bottom);
bool habit_higher_is_better(const std::string& habitId);
bool habit_is_share(const std::string& habitId);
bool habit_is_bad(const std::string& habitId, const std::string& side, const std::string& role, double value,
                  const HabitSpread* spread, const std::string& tier);
// The figures a role is praised for, and whether a figure reaches a decent level.
std::vector<std::string> praise_habits_for(const std::string& role);
bool habit_is_good(const std::string& habitId, double value);

// The deciles out of a community answer ({"deciles":{"adr":[...],...}}).
Deciles deciles_from(const json::Value& community);

json::Value to_json(const Result& result);
Result from_json(const json::Value& value);

// One line for a phone notification, such as
// "Good map (1.18). Well done: opening duels. Next match: trading team-mates."
std::string summary_en(const Result& result);
// One personal coach point as plain English (the screen's own words).
std::string point_en(const CoachPoint& point);
// The whole thing as short English lines, headline first.
std::vector<std::string> lines_en(const Result& result);

// Better than how many in 10 (0..9), or -1 without a spread.
int better_than(double value, const std::vector<double>& deciles, bool higherIsBetter);

// A place name as people say it: "BombsiteA" -> "Bombsite A", "LongDoors" -> "Long Doors".
std::string place_name(const std::string& place);

}  // namespace match_coach
}  // namespace cs
