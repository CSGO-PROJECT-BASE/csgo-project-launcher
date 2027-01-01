#pragma once

// ---------------------------------------------------------------------------
// XP, LEVELS, XP OVERLOAD AND PRESTIGE (2 Nov 2026). The rules, and nothing else.
//
// THE OWNER'S RULES. Players earn XP for playing, the way CS2 does it, with
// CS2's weekly XP Overload. Levels run 1 to 40 at 5,000 XP each, like CS:GO's
// profile rank. Finishing level 40 is a prestige: the player goes back to
// level 1 and is given the next Prestige medal (the game's service medals,
// renamed). Case Watch verdicts also earn XP.
//
// WHERE THE NUMBERS COME FROM.
//   Earned XP per map, from CS2: 5v5 (competitive and League) is
//   30 x the team's rounds won, Wingman is 15 x the team's rounds won.
//   XP Overload, from CS2: once a player has earned 11,166 XP in a week they
//   are "in XP Overload" and XP from matches drops to a reduced rate until
//   the week ends. CS2 does not publish its reduced rate; ours is 20%, in the
//   settings file so it can be changed. Weeks in a row spent reaching the cap
//   are the Overload streak, like CS2's badge.
//   Weekly XP bonus, from CS:GO and CS2: the first XP of each week counts
//   extra. Ours: each match's earned XP gets three times as much again as a
//   bonus until the week's bonus pool (3,750) is used, so the first 1,250
//   earned XP of a week is worth 5,000 - one level.
//   Case Watch: 300 XP for a verdict that matches what the case was
//   decided as. It is not part of the weekly cap and gets no bonus.
// All of these are defaults; the host reads csgo_project_xp.cfg.
//
// The XP categories are the game's own numbers for the end of match XP screen
// (endofmatch-rank.js and the SFUI_XP_Bonus_RankUp_<n> strings):
//   2  Earned XP (rounds won)    52 Earned XP at the reduced rate (Overload)
//   3  Weekly XP bonus            4 Case Watch reward
//
// THE PRESTIGE ORDER (the owner's choice, 2 Nov 2026). The game has nine
// service medals, 2015 to 2023, most with several colour levels. Prestige 1 is
// 2015's first level, Prestige 2 is 2016's, and so on to Prestige 9 (2023).
// After that it loops back and levels the medals up, one colour each pass,
// skipping a medal that has run out of levels. A levelled-up medal is named
// with its medal number followed by how many times it has been levelled:
// medal 1's second level is "Prestige 11", medal 2's is "Prestige 21", medal
// 2's third level is "Prestige 22". 51 medals in all; after the last one a
// player keeps prestiging (the count goes up) but there is no new medal.
//
// No database, Windows or host code in here, so tools/progression_tests.cpp
// can run it anywhere.
// ---------------------------------------------------------------------------

#include <cstdint>
#include <string>
#include <vector>

namespace cs {
namespace progression {

constexpr int kXpPerLevel = 5000;
constexpr int kMaxLevel = 40;
// The game's XP number: 5,000 in the top 16 bits says "5,000 XP per level",
// the XP into the level in the bottom 16. client.dll reads it that way
// (the high half, when it is not 0 or 5,000, rescales the low half).
constexpr uint32_t kGameXpBase = 327680000u;  // 5000 << 16

enum XpCategory : int {
    kCategoryEarned = 2,
    kCategoryWeeklyBonus = 3,
    kCategoryWatch = 4,
    kCategoryEarnedReduced = 52,
};

struct Settings {
    int xpPerRoundFiveVFive = 30;  // competitive and League
    int xpPerRoundWingman = 15;
    long long weeklyCap = 11166;   // XP from matches (earned + bonus) before XP Overload
    int overloadPercent = 20;      // XP from matches while in Overload, % of normal
    int bonusMultiplier = 4;       // a match's earned XP counts this many times over while the pool lasts
    long long weeklyBonusPool = 3750;
    int watchXp = 300;             // a Case Watch verdict that matched the decision
};

/** Everything the host keeps about one player's XP (table player_progress). */
struct State {
    int prestige = 0;            // prestiges done; the medal held is prestige_medal(prestige)
    int level = 1;               // 1..40
    int levelXp = 0;             // 0..4999, XP into the current level
    long long weekKey = 0;       // UK day number of the Monday the counters below belong to
    long long weekXp = 0;        // XP from matches this week (earned + bonus, the Overload count)
    long long weekBonusUsed = 0; // weekly bonus given this week
    int overloadStreak = 0;      // weeks in a row that reached the cap
    long long lastCappedWeek = 0;  // weekKey of the last week that reached the cap, 0 = never
    long long totalXp = 0;       // every XP ever given, for the record
};

struct Line {
    int category = 0;
    int xp = 0;
};

/** What one grant did. */
struct Grant {
    std::vector<Line> lines;     // in the order the game should show them
    int total = 0;
    int levelBefore = 1;
    int levelXpBefore = 0;
    int prestigeBefore = 0;
    std::vector<int> prestigesReached;  // each new prestige number reached by this grant
    bool overloadStarted = false;       // this grant took the player over the week's cap
};

/** Earned XP for one map: 30 or 15 per team round won. 0 for an unknown mode. */
int earned_for_map(const Settings& settings, const std::string& mode, int teamRoundsWon);

/**
 * Weekly Cup maps (the owner, Q259, 24 Dec 2026): a cup map earns the XP of a
 * normal match of its mode ("cup" is the 5v5 cup, "cup_wingman" the 2v2 cup),
 * but only if it was played at or after `cupXpFrom`, the moment the host first
 * ran with this rule. Cup maps before that earned 0 and stay at 0: nothing is
 * paid back, also not if the one-time catch-up ever runs again. `cupXpFrom` 0
 * (not known) pays no cup map at all. Every other mode is earned_for_map.
 */
int earned_for_map_at(const Settings& settings, const std::string& mode, int teamRoundsWon, long long playedAt,
                      long long cupXpFrom);

/** "cup" or "cup_wingman": a map whose XP depends on the cup start moment. */
inline bool is_cup_mode(const std::string& mode) { return mode == "cup" || mode == "cup_wingman"; }

/**
 * Whether a map can earn XP at all (4 Nov 2026): only maps of a lobby our
 * own matchmaking made (ids "mm-...", which also covers the League
 * and scheduled league matches) or a Weekly Cup lobby ("cup-..."). The host
 * already takes results only from our game servers; this also stops matches
 * played on them outside matchmaking (the plugin's "manual" match id: a
 * match an admin loads by hand, a pickup game, the deathmatch, duel or casual
 * servers) from being farmed for XP. `matchKey` may carry the "#m<n>" map
 * suffix.
 */
bool map_can_earn_xp(const std::string& matchKey);

/**
 * Moves `state` into the week `weekKey` (UK day number of its Monday). A new
 * week empties the weekly counters; the Overload streak survives only if the
 * week before the new one reached the cap.
 */
void roll_week(State& state, long long weekKey);

/** XP from a match: earned XP, then the weekly bonus and the Overload rules. */
Grant grant_match(State& state, const Settings& settings, int earned, long long weekKey);

/** XP from a Case Watch verdict (category 4; no bonus, not counted to the cap). */
Grant grant_watch(State& state, const Settings& settings, int xp, long long weekKey);

/** True while the player is in XP Overload (they reached the cap this week). */
bool in_overload(const State& state, long long weekKey);

/** Overload streak to show now: 0 unless this week or last week reached the cap. */
int overload_streak_now(const State& state, long long weekKey);

/** The 51 medals in prestige order. */
struct Medal {
    int prestige = 0;        // 1..51
    int defIndex = 0;        // items_game.txt
    int year = 0;            // 2015..2023
    int level = 1;           // the medal's colour level, 1 = its first
    std::string name;        // "Prestige 1", "Prestige 11"
};
const std::vector<Medal>& medals();

/** The medal for a prestige count (1-based). nullptr for 0 or past the last medal. */
const Medal* medal_for_prestige(int prestige);

/** The medal a player holds after `prestige` prestiges: the latest one, or nullptr. */
const Medal* medal_held(int prestige);

/** Reads csgo_project_xp.cfg text ("key=value" lines, # comments). Unknown keys are ignored. */
Settings parse_settings(const std::string& text);

/** The file written on first start, with every key and what it does. */
std::string default_settings_text();

}  // namespace progression
}  // namespace cs
