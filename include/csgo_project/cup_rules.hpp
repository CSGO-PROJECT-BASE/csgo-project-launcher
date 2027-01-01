#pragma once
// ---------------------------------------------------------------------------
// The Weekly Cup's rules (25 Oct 2026), with no database and no Windows in
// them, so the host and tools/cup_rules_tests.cpp read the same code.
//
//   * Every Tuesday at 18:00 UK time (the day and time are admin settings). Players sign up any time before, as a
//     solo player or with their party (2 to 5). Check-in is 17:30 to 17:55;
//     anybody who has not checked in by then is out.
//   * At 17:55 the checked-in players are made into teams of five. Parties
//     are never split (15 Dec 2026): a party that does not fit whole makes
//     the latest solo players subs instead. Solo players and small parties
//     fill the gaps; teams are evened out by skill rating. Whoever does not
//     fit (the last to sign up) waits as a sub and steps in when someone on
//     a team does not accept their match.
//   * Single elimination, best of 1, with a third place match. The final is
//     a best of 3. The whole night is played on one map, drawn at random
//     from the map pool when the week's cup is made (not last week's map
//     while there are others), so one week is Nuke, the next Inferno.
//     The final's three games are all on that map.
//   * The top three teams split the prize pool (50 / 30 / 20 by default),
//     shared evenly between each team's players.
// ---------------------------------------------------------------------------

#include "csgo_project/missions.hpp"

#include <algorithm>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

namespace cs {
namespace cup {

constexpr int kTeamSize = 5;         // the Weekly Cup (Tuesday, 5v5)
constexpr int kTeamSize2v2 = 2;      // the Wednesday 2v2 cup (24 Dec 2026)
// The 2v2 cup's ids start here (cup_events_2v2 AUTO_INCREMENT); every 5v5 cup id is below it.
constexpr unsigned long long kFirst2v2CupId = 1000000ULL;

// ---- the weekly clock --------------------------------------------------------

/** Unix time of the next cup start at or after `now` (UK local weekday/hour/minute). */
inline long long next_start(long long now, int weekday /* 0 = Monday ... 6 = Sunday */, int hour, int minute)
{
    // Today's UK midnight, then walk forward day by day (at most eight).
    const long long offset = mission_uk_offset(now);
    const long long localDay = (now + offset) / 86400;
    for (int add = 0; add <= 8; ++add) {
        const long long day = localDay + add;
        const int dayOfWeek = static_cast<int>(((day + 3) % 7 + 7) % 7);  // 1970-01-01 was a Thursday; 0 = Monday
        if (dayOfWeek != weekday) {
            continue;
        }
        const long long local = day * 86400 + hour * 3600LL + minute * 60LL;
        // Local time back to UTC with the offset in force at that time.
        const long long start = local - mission_uk_offset(local - 3600);
        if (start >= now) {
            return start;
        }
    }
    return now + 7 * 86400;
}

// ---- making teams ----------------------------------------------------------

struct Player {
    std::string id;
    std::string name;
    int rating = 1000;
};

/** One sign-up: a solo player or a party, in the order they signed up. */
struct Group {
    std::string entryId;
    long long signedUpAt = 0;
    std::vector<Player> players;  // 1 to 5, everyone checked in
};

struct Team {
    std::vector<Player> players;
    std::vector<std::string> entryIds;  // the sign-ups it was made from
    long long ratingTotal = 0;
    int average() const { return players.empty() ? 0 : static_cast<int>(ratingTotal / static_cast<long long>(players.size())); }
};

struct TeamsResult {
    std::vector<Team> teams;   // best average rating first (seed 1 first)
    std::vector<Player> subs;  // in the order they step in
};

namespace detail {

// First fit decreasing into `binCount` bins of `teamSize`: can these group sizes be packed?
inline bool packs(std::vector<int> sizes, int binCount, int teamSize = kTeamSize)
{
    std::sort(sizes.begin(), sizes.end(), std::greater<int>());
    std::vector<int> room(static_cast<std::size_t>(binCount), teamSize);
    for (int size : sizes) {
        bool placed = false;
        for (int& free : room) {
            if (free >= size) {
                free -= size;
                placed = true;
                break;
            }
        }
        if (!placed) {
            return false;
        }
    }
    return true;
}

}  // namespace detail

/**
 * Makes the teams. `groups` in sign-up order. At most `maxTeams` teams, and
 * as many as the players allow (one per five). Fewer than two teams' worth
 * of players gives no teams at all (the cup does not go ahead).
 */
inline TeamsResult build_teams(std::vector<Group> groups, int maxTeams, int teamSize = kTeamSize,
                               bool strongWithWeak = false)
{
    // teamSize 2 and strongWithWeak (the 2v2 cup, 24 Dec 2026): solo players
    // are placed highest rating first, each into the team with the lowest
    // total that has room, so the best solo player is paired with the
    // lowest. The 5v5 cup keeps its sign-up order (strongWithWeak false).
    if (teamSize < 1) teamSize = kTeamSize;
    // 15 Dec 2026: a party is never split up. A party that does not fit
    // whole makes the latest solo players already in it into subs instead,
    // even when the party signed up after them (a five-stack
    // that re-signed late was cut into three players plus two subs).
    TeamsResult result;
    std::stable_sort(groups.begin(), groups.end(),
                     [](const Group& a, const Group& b) { return a.signedUpAt < b.signedUpAt; });
    int total = 0;
    for (const Group& group : groups) {
        total += static_cast<int>(group.players.size());
    }
    const int teamCount = std::min(std::max(0, maxTeams), total / teamSize);
    if (teamCount < 2) {
        for (const Group& group : groups) {
            for (const Player& player : group.players) {
                result.subs.push_back(player);
            }
        }
        return result;
    }

    // Who plays: whole sign-ups, earliest first, while they still pack into
    // the teams. A party that would not fit takes the places of the latest
    // solo players already picked, as few as it needs. Anyone who does not
    // play waits (and may still fill a gap below).
    std::vector<Group> playing;
    std::vector<Group> waiting;
    const auto sizes_of = [](const std::vector<Group>& list) {
        std::vector<int> sizes;
        for (const Group& group : list) sizes.push_back(static_cast<int>(group.players.size()));
        return sizes;
    };
    for (const Group& group : groups) {
        std::vector<int> sizes = sizes_of(playing);
        sizes.push_back(static_cast<int>(group.players.size()));
        if (detail::packs(sizes, teamCount, teamSize)) {
            playing.push_back(group);
            continue;
        }
        bool placed = false;
        if (group.players.size() > 1) {
            std::vector<Group> kept = playing;
            std::vector<Group> bumped;
            for (std::size_t index = kept.size(); index-- > 0;) {
                if (kept[index].players.size() != 1) continue;
                bumped.push_back(kept[index]);
                kept.erase(kept.begin() + static_cast<std::ptrdiff_t>(index));
                std::vector<int> trial = sizes_of(kept);
                trial.push_back(static_cast<int>(group.players.size()));
                if (detail::packs(trial, teamCount, teamSize)) {
                    kept.push_back(group);
                    playing = std::move(kept);
                    for (Group& solo : bumped) waiting.push_back(std::move(solo));
                    placed = true;
                    break;
                }
            }
        }
        if (!placed) waiting.push_back(group);
    }

    // Biggest parties first, each into the team with the lowest rating total
    // that has room, so the teams come out even.
    std::vector<Team> teams(static_cast<std::size_t>(teamCount));
    const auto place_whole = [&teams, teamSize](const Group& group) {
        Team* best = nullptr;
        for (Team& team : teams) {
            if (team.players.size() + group.players.size() > static_cast<std::size_t>(teamSize)) continue;
            if (best == nullptr || team.ratingTotal < best->ratingTotal) best = &team;
        }
        if (best == nullptr) return false;
        for (const Player& player : group.players) {
            best->players.push_back(player);
            best->ratingTotal += player.rating;
        }
        best->entryIds.push_back(group.entryId);
        return true;
    };
    std::stable_sort(playing.begin(), playing.end(), [strongWithWeak](const Group& a, const Group& b) {
        if (a.players.size() != b.players.size()) return a.players.size() > b.players.size();
        if (strongWithWeak && a.players.size() == 1) return a.players.front().rating > b.players.front().rating;
        return false;
    });
    for (const Group& group : playing) {
        if (!place_whole(group)) waiting.push_back(group);  // rare: the even-out order left no whole space
    }

    // Gaps left over: filled from the waiting sign-ups, earliest first, a
    // whole sign-up at a time where it fits.
    std::stable_sort(waiting.begin(), waiting.end(),
                     [](const Group& a, const Group& b) { return a.signedUpAt < b.signedUpAt; });
    std::vector<Group> left;
    for (const Group& group : waiting) {
        if (!place_whole(group)) left.push_back(group);
    }
    // Only if a team would still be short (no solo player left to fill it,
    // e.g. three parties of four for two teams) is a waiting party used one
    // player at a time, earliest first: a match is never played four against
    // five. Everyone else waits whole as subs, a party's players together.
    for (const Group& group : left) {
        for (const Player& player : group.players) {
            Team* best = nullptr;
            for (Team& team : teams) {
                if (team.players.size() >= static_cast<std::size_t>(teamSize)) continue;
                if (best == nullptr || team.ratingTotal < best->ratingTotal) best = &team;
            }
            if (best == nullptr) {
                result.subs.push_back(player);
                continue;
            }
            best->players.push_back(player);
            best->ratingTotal += player.rating;
            if (std::find(best->entryIds.begin(), best->entryIds.end(), group.entryId) == best->entryIds.end()) {
                best->entryIds.push_back(group.entryId);
            }
        }
    }
    std::stable_sort(teams.begin(), teams.end(), [](const Team& a, const Team& b) { return a.average() > b.average(); });
    result.teams = std::move(teams);
    return result;
}

// ---- the bracket -------------------------------------------------------------

/** The smallest power of two that holds `teams` (at least 2). */
inline int bracket_size(int teams)
{
    int size = 2;
    while (size < teams) size *= 2;
    return size;
}

/**
 * Seed order of the first round's slots, the usual way round so seed 1 and
 * seed 2 can only meet in the final: for 8, {1,8,4,5,2,7,3,6}.
 */
inline std::vector<int> seed_order(int size)
{
    std::vector<int> order{1, 2};
    while (static_cast<int>(order.size()) < size) {
        const int next = static_cast<int>(order.size()) * 2 + 1;
        std::vector<int> grown;
        for (int seed : order) {
            grown.push_back(seed);
            grown.push_back(next - seed);
        }
        order = std::move(grown);
    }
    return order;
}

/** How many rounds a bracket of `size` has (the final is the last). */
inline int round_count(int size)
{
    int rounds = 0;
    while ((1 << rounds) < size) ++rounds;
    return rounds;
}

// ---- maps --------------------------------------------------------------------

/**
 * Picks `count` different maps from `pool`, preferring ones not in `used`.
 * `seed` makes it repeatable in tests; the host passes a random one.
 */
inline std::vector<std::string> pick_maps(const std::vector<std::string>& pool, const std::vector<std::string>& used,
                                          int count, std::uint32_t seed)
{
    std::vector<std::string> fresh;
    std::vector<std::string> played;
    for (const std::string& map : pool) {
        (std::find(used.begin(), used.end(), map) == used.end() ? fresh : played).push_back(map);
    }
    std::mt19937 rng(seed);
    std::shuffle(fresh.begin(), fresh.end(), rng);
    std::shuffle(played.begin(), played.end(), rng);
    std::vector<std::string> out;
    for (const std::string& map : fresh) {
        if (static_cast<int>(out.size()) >= count) break;
        out.push_back(map);
    }
    for (const std::string& map : played) {
        if (static_cast<int>(out.size()) >= count) break;
        out.push_back(map);
    }
    return out;
}

// ---- prizes ------------------------------------------------------------------

/** Each player's share of a place's prize: the place's percent of the pool, split evenly, floored. */
inline long long prize_per_player(long long poolCents, int percent, int players)
{
    if (poolCents <= 0 || percent <= 0 || players <= 0) return 0;
    return poolCents * percent / 100 / players;
}

// ---- a match that did not get going (10 Nov 2026, round 2) ---------------------
//
// Two kinds of failed start are counted apart:
//   * a real missed ready check (players did not accept and no sub could take
//     their place): after kMaxMissedChecks of these the side missing more
//     players loses; the same number missing on both sides waits for an admin;
//   * anything that is not the players' fault (no server free or answering,
//     the server fell over, everybody missing was swapped for a sub): tried
//     again up to kMaxStartFailures times, then it waits for an admin. These
//     never count against a team.
// An admin pressing "Start again" sets both counts back to nothing.

constexpr int kMaxMissedChecks = 3;
constexpr int kMaxStartFailures = 6;

enum class AfterFailedStart { TryAgain, Stuck, TeamALoses, TeamBLoses };

struct StartCounts {
    int missedChecks = 0;
    int startFailures = 0;
};

/** Counts one failed start and says what happens to the match next. */
inline AfterFailedStart after_failed_start(StartCounts& counts, int missingA, int missingB)
{
    if (missingA <= 0 && missingB <= 0) {
        counts.startFailures += 1;
        return counts.startFailures < kMaxStartFailures ? AfterFailedStart::TryAgain : AfterFailedStart::Stuck;
    }
    counts.missedChecks += 1;
    if (counts.missedChecks < kMaxMissedChecks) return AfterFailedStart::TryAgain;
    if (missingA == missingB) return AfterFailedStart::Stuck;
    return missingA > missingB ? AfterFailedStart::TeamALoses : AfterFailedStart::TeamBLoses;
}

}  // namespace cup
}  // namespace cs
