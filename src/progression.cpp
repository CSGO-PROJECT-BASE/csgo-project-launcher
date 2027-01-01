// XP, levels, XP Overload and prestige. Rules only. What other files may use
// from here is listed in progression.hpp.

#include "csgo_project/progression.hpp"

#include <algorithm>
#include <cstdlib>
#include <sstream>

namespace cs {
namespace progression {

namespace {

// Gives `total` XP to the levels: up through 40, then a prestige back to 1.
void add_to_levels(State& state, Grant& grant, int total)
{
    if (total <= 0) {
        return;
    }
    grant.total += total;
    state.totalXp += total;
    state.levelXp += total;
    while (state.levelXp >= kXpPerLevel) {
        state.levelXp -= kXpPerLevel;
        if (state.level < kMaxLevel) {
            ++state.level;
        } else {
            // Level 40's bar filled: that is the prestige.
            ++state.prestige;
            grant.prestigesReached.push_back(state.prestige);
            state.level = 1;
        }
    }
}

Grant begin(const State& state)
{
    Grant grant;
    grant.levelBefore = state.level;
    grant.levelXpBefore = state.levelXp;
    grant.prestigeBefore = state.prestige;
    return grant;
}

// A state read from the database may hold anything; never let a bad row walk
// the level loop out of range.
void tidy(State& state)
{
    state.level = std::clamp(state.level, 1, kMaxLevel);
    state.levelXp = std::clamp(state.levelXp, 0, kXpPerLevel - 1);
    state.prestige = std::max(state.prestige, 0);
    state.weekXp = std::max<long long>(state.weekXp, 0);
    state.weekBonusUsed = std::max<long long>(state.weekBonusUsed, 0);
    state.overloadStreak = std::max(state.overloadStreak, 0);
}

}  // namespace

int earned_for_map(const Settings& settings, const std::string& mode, int teamRoundsWon)
{
    const int rounds = std::clamp(teamRoundsWon, 0, 60);
    if (mode == "wingman") {
        return rounds * std::max(settings.xpPerRoundWingman, 0);
    }
    if (mode == "competitive" || mode == "league" || mode.empty()) {
        return rounds * std::max(settings.xpPerRoundFiveVFive, 0);
    }
    return 0;
}

// Weekly Cup maps (the owner, Q259, 24 Dec 2026): a cup map earns the XP of a
// normal match of its mode ("cup" is the 5v5 cup, "cup_wingman" the 2v2 cup),
// but only if it was played at or after `cupXpFrom`, the moment the host first
// ran with this rule.
int earned_for_map_at(const Settings& settings, const std::string& mode, int teamRoundsWon, long long playedAt,
                      long long cupXpFrom)
{
    const bool cup = mode == "cup" || mode == "cup_wingman";
    if (!cup) {
        return earned_for_map(settings, mode, teamRoundsWon);
    }
    if (cupXpFrom <= 0 || playedAt < cupXpFrom) {
        return 0;
    }
    return earned_for_map(settings, mode == "cup_wingman" ? "wingman" : "competitive", teamRoundsWon);
}

bool map_can_earn_xp(const std::string& matchKey)
{
    const auto starts = [&matchKey](const char* prefix) {
        const std::string p(prefix);
        return matchKey.size() > p.size() && matchKey.compare(0, p.size(), p) == 0;
    };
    return starts("mm-") || starts("cup-") || starts("major-");
}

// Moves `state` into the week `weekKey` (UK day number of its Monday). A new
// week empties the weekly counters; the Overload streak survives only if the
// week before the new one reached the cap.
void roll_week(State& state, long long weekKey)
{
    tidy(state);
    if (state.weekKey == weekKey) {
        return;
    }
    // The streak carries on only if the week just before this one reached
    // the cap (or this very week already did, which cannot happen on a roll
    // forward but keeps a clock that went backwards harmless).
    if (state.lastCappedWeek != weekKey - 7 && state.lastCappedWeek != weekKey) {
        state.overloadStreak = 0;
    }
    state.weekKey = weekKey;
    state.weekXp = 0;
    state.weekBonusUsed = 0;
}

// XP from a match: earned XP, then the weekly bonus and the Overload rules.
Grant grant_match(State& state, const Settings& settings, int earned, long long weekKey)
{
    roll_week(state, weekKey);
    Grant grant = begin(state);
    if (earned <= 0) {
        return grant;
    }

    const long long cap = std::max<long long>(settings.weeklyCap, 0);
    const int percent = std::clamp(settings.overloadPercent, 0, 100);

    long long earnedNormal = 0;
    long long bonus = 0;
    long long leftover = earned;
    if (state.weekXp < cap) {
        long long room = cap - state.weekXp;
        earnedNormal = std::min<long long>(earned, room);
        room -= earnedNormal;
        leftover = earned - earnedNormal;
        const long long poolLeft = std::max<long long>(settings.weeklyBonusPool - state.weekBonusUsed, 0);
        const long long bonusWanted =
            earnedNormal * std::max(settings.bonusMultiplier - 1, 0);
        bonus = std::min({bonusWanted, poolLeft, room});
        state.weekXp += earnedNormal + bonus;
        state.weekBonusUsed += bonus;
        if (state.weekXp >= cap && cap > 0) {
            grant.overloadStarted = true;
            state.overloadStreak = state.lastCappedWeek == weekKey - 7 ? state.overloadStreak + 1 : 1;
            state.lastCappedWeek = weekKey;
        }
    }
    const long long reduced = leftover * percent / 100;

    if (earnedNormal > 0) {
        grant.lines.push_back({kCategoryEarned, static_cast<int>(earnedNormal)});
    }
    if (reduced > 0) {
        grant.lines.push_back({kCategoryEarnedReduced, static_cast<int>(reduced)});
    }
    if (bonus > 0) {
        grant.lines.push_back({kCategoryWeeklyBonus, static_cast<int>(bonus)});
    }
    add_to_levels(state, grant, static_cast<int>(earnedNormal + reduced + bonus));
    return grant;
}

// XP from a Case Watch verdict (category 4; no bonus, not counted to the cap).
Grant grant_watch(State& state, const Settings& settings, int xp, long long weekKey)
{
    static_cast<void>(settings);
    roll_week(state, weekKey);
    Grant grant = begin(state);
    if (xp <= 0) {
        return grant;
    }
    grant.lines.push_back({kCategoryWatch, xp});
    add_to_levels(state, grant, xp);
    return grant;
}

bool in_overload(const State& state, long long weekKey)
{
    return state.lastCappedWeek != 0 && state.lastCappedWeek == weekKey;
}

int overload_streak_now(const State& state, long long weekKey)
{
    if (state.lastCappedWeek != 0 && (state.lastCappedWeek == weekKey || state.lastCappedWeek == weekKey - 7)) {
        return state.overloadStreak;
    }
    return 0;
}

const std::vector<Medal>& medals()
{
    static const std::vector<Medal> kMedals = [] {
        // Each year's levels, first level first (items_game.txt def indexes).
        struct Year {
            int year;
            std::vector<int> defs;
        };
        const std::vector<Year> years = {
            {2015, {1331, 1332}},
            {2016, {1339, 1340, 1341, 1342, 1343, 1344}},
            {2017, {1357, 1358, 1359, 1360, 1361, 1362, 1363}},
            {2018, {1367, 1368, 1369, 1370, 1371, 1372}},
            {2019, {1376, 1377, 1378, 1379, 1380, 1381}},
            {2020, {4674, 4675, 4676, 4677, 4678, 4679}},
            {2021, {4737, 4738, 4739, 4740, 4741, 4742}},
            {2022, {4819, 4820, 4821, 4822, 4823, 4824}},
            {2023, {4873, 4874, 4875, 4876, 4877, 4878}},
        };
        std::size_t deepest = 0;
        for (const Year& year : years) {
            deepest = std::max(deepest, year.defs.size());
        }
        std::vector<Medal> list;
        for (std::size_t level = 0; level < deepest; ++level) {
            for (std::size_t medal = 0; medal < years.size(); ++medal) {
                if (level >= years[medal].defs.size()) {
                    continue;  // this year has run out of colours
                }
                Medal entry;
                entry.prestige = static_cast<int>(list.size()) + 1;
                entry.defIndex = years[medal].defs[level];
                entry.year = years[medal].year;
                entry.level = static_cast<int>(level) + 1;
                entry.name = "Prestige " + std::to_string(medal + 1) + (level == 0 ? std::string() : std::to_string(level));
                list.push_back(entry);
            }
        }
        return list;
    }();
    return kMedals;
}

const Medal* medal_for_prestige(int prestige)
{
    const std::vector<Medal>& list = medals();
    if (prestige < 1 || prestige > static_cast<int>(list.size())) {
        return nullptr;
    }
    return &list[static_cast<std::size_t>(prestige - 1)];
}

const Medal* medal_held(int prestige)
{
    const std::vector<Medal>& list = medals();
    if (prestige < 1 || list.empty()) {
        return nullptr;
    }
    return &list[static_cast<std::size_t>(std::min(prestige, static_cast<int>(list.size())) - 1)];
}

// Reads the settings file.
Settings parse_settings(const std::string& text)
{
    Settings settings;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const std::size_t hash = line.find('#');
        if (hash != std::string::npos) {
            line.erase(hash);
        }
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        auto trim = [](std::string s) {
            const auto first = s.find_first_not_of(" \t");
            const auto last = s.find_last_not_of(" \t");
            return first == std::string::npos ? std::string() : s.substr(first, last - first + 1);
        };
        const std::string key = trim(line.substr(0, eq));
        const std::string value = trim(line.substr(eq + 1));
        if (value.empty()) {
            continue;
        }
        const long long number = std::strtoll(value.c_str(), nullptr, 10);
        if (number < 0) {
            continue;
        }
        if (key == "xp_per_round_5v5") settings.xpPerRoundFiveVFive = static_cast<int>(std::min(number, 1000LL));
        else if (key == "xp_per_round_wingman") settings.xpPerRoundWingman = static_cast<int>(std::min(number, 1000LL));
        else if (key == "weekly_cap") settings.weeklyCap = std::min(number, 10000000LL);
        else if (key == "overload_percent") settings.overloadPercent = static_cast<int>(std::min(number, 100LL));
        else if (key == "bonus_multiplier") settings.bonusMultiplier = static_cast<int>(std::clamp(number, 1LL, 10LL));
        else if (key == "weekly_bonus_pool") settings.weeklyBonusPool = std::min(number, 10000000LL);
        else if (key == "watch_xp") settings.watchXp = static_cast<int>(std::min(number, 100000LL));
    }
    return settings;
}

// The file written on first start, with every key and what it does.
std::string default_settings_text()
{
    return "# CS:GO Project XP settings (read when the host starts).\r\n"
           "# Earned XP per map: this many XP for each round the player's team won.\r\n"
           "xp_per_round_5v5=30\r\n"
           "xp_per_round_wingman=15\r\n"
           "# XP from matches a player can earn in a week (UK Monday to Sunday) before XP Overload.\r\n"
           "weekly_cap=11166\r\n"
           "# While in XP Overload, match XP is this percent of normal.\r\n"
           "overload_percent=20\r\n"
           "# Weekly bonus: early in the week each match's earned XP counts this many times over,\r\n"
           "# until this much bonus XP has been given that week.\r\n"
           "bonus_multiplier=4\r\n"
           "weekly_bonus_pool=3750\r\n"
           "# XP for a Case Watch verdict that matched how the case was decided.\r\n"
           "watch_xp=300\r\n";
}

}  // namespace progression
}  // namespace cs
