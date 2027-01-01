#pragma once

// ---------------------------------------------------------------------------
// Whether a player has a Weekly Cup or League match coming up (22 Dec 2026), so
// nobody starts an honour duel their team-mates then have to wait for. Pure
// rules, no database: tools/duel_search_tests.cpp checks them. The answers are
// what the player reads; empty means nothing is due.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cstdio>
#include <set>
#include <string>

namespace cs {
namespace match_due {

struct Cup {
    std::string status;  // signup | checkin | running | finished | cancelled
    long long startsAt = 0;
    std::set<std::string> entered;    // signed up, before the teams are made
    std::set<std::string> checkedIn;
    std::set<std::string> inIt;       // while it runs: on a team still in it, or a sub
};

// Says why a player in tonight's cup can't search now, or nothing.
inline std::string cup_reason(const Cup& cup, const std::string& playerId, long long now, long long within,
                              const std::string& startText)
{
    if (within <= 0) {
        return std::string();  // switched off
    }
    if (cup.status == "running") {
        return cup.inIt.count(playerId) == 0
                   ? std::string()
                   : "You are playing in tonight's Weekly Cup. You can duel again when your team is out or the cup is over.";
    }
    if (cup.status != "signup" && cup.status != "checkin") {
        return std::string();
    }
    if (cup.checkedIn.count(playerId) != 0) {
        return "You have checked in for the Weekly Cup at " + startText +
               " UK time. You can duel again when your team is out or the cup is over.";
    }
    if (cup.entered.count(playerId) != 0 && now >= cup.startsAt - within) {
        return "The Weekly Cup you signed up for starts at " + startText +
               " UK time, and you have to check in before that. You can duel again after it.";
    }
    return std::string();
}

// A League or Major match with a set time. closesAt: until when it can be played.
inline bool league_is_due(long long scheduledAt, long long closesAt, bool beingPlayed, long long now, long long within)
{
    return within > 0 && (beingPlayed || (now >= scheduledAt - within && now <= closesAt));
}

// Roughly how long a duel has left, in minutes. 0: not started, cannot tell.
inline int duel_minutes_left(int firstTo, int roundsA, int roundsB, long long liveFor)
{
    const int played = roundsA + roundsB;
    const int best = std::max(roundsA, roundsB);
    // Rounds still to come if it goes on the way it went; before anybody has a
    // round, as if the loser takes six in ten of what the winner does.
    const double left = best > 0 ? static_cast<double>(firstTo - best) * played / best : firstTo * 1.6;
    const double each = played >= 3 ? static_cast<double>(liveFor) / played : 25.0;
    return std::max(1, std::min(40, static_cast<int>(left * each / 60.0 + 0.999)));
}

}  // namespace match_due
}  // namespace cs
