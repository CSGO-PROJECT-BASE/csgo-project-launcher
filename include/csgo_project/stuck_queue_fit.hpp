#pragma once

// 6 Dec 2026: the stuck queue fallback.
//
// The normal team packing in matchmaking_service.cpp deals waiting groups
// first come, first served. That is quick and fair, but it can get stuck:
// with groups of 3, 4, 3, 2 and 2 waiting it puts the 3 on team A, the 4 on
// team B, then a 2 on team A, and nothing left fits team B - even though
// 3 + 2 against 3 + 2 was a perfectly good match. And sometimes the groups
// cannot make two teams of five at all (five parties of three, say).
//
// When that happens the matchmaker calls fit_two_teams below straight away
// (no wait), at the full team size only, trying every way to fit the groups
// so a full match is found whenever one exists. It never makes a smaller
// match: the 4v4 / 3v3 fallback added earlier on 6 Dec 2026 was taken out
// the same day. Parties are never split.
//
// Kept free of the rest of the matchmaker so tools/stuck_queue_fit_tests.cpp
// can test it on its own.

#include <array>
#include <cstddef>
#include <vector>

namespace csgo_project {

namespace stuck_queue_detail {

struct Search {
    const std::vector<int>& sizes;
    int teamSize = 0;
    long long budget = 0;
    std::array<std::vector<std::size_t>, 2> current;
    std::array<std::vector<std::size_t>, 2> found;
    bool done = false;
    std::vector<int> playersFrom;  // players in groups i.. to the end

    void walk(std::size_t i, int fillA, int fillB)
    {
        if (done || budget-- <= 0) {
            return;
        }
        if (fillA == teamSize && fillB == teamSize) {
            found = current;
            done = true;
            return;
        }
        if (i >= sizes.size()) {
            return;
        }
        // Not enough players left to finish both teams.
        if (playersFrom[i] < (teamSize - fillA) + (teamSize - fillB)) {
            return;
        }
        const int size = sizes[i];
        // Taking a group is always tried before leaving it out, so the first
        // answer found keeps the longest waiting groups in.
        if (size > 0 && fillA + size <= teamSize) {
            current[0].push_back(i);
            walk(i + 1, fillA + size, fillB);
            current[0].pop_back();
        }
        // While both teams are still empty, A and B are the same thing, so the
        // first group taken always goes on team A (halves the search).
        if (size > 0 && !(fillA == 0 && fillB == 0) && fillB + size <= teamSize) {
            current[1].push_back(i);
            walk(i + 1, fillA, fillB + size);
            current[1].pop_back();
        }
        walk(i + 1, fillA, fillB);
    }
};

}  // namespace stuck_queue_detail

// sizes: how many players are in each waiting group, longest waiting first.
// Finds two teams of exactly teamSize players each without splitting a group,
// keeping the longest waiting groups in wherever possible (group 0 plays if
// any match can hold it, then group 1, and so on). teamsOut gets the positions
// in sizes for each team. Returns false when no two such teams exist (or the
// search ran out of steps, which only happens with a huge queue).
inline bool fit_two_teams(const std::vector<int>& sizes, int teamSize,
                          std::array<std::vector<std::size_t>, 2>& teamsOut,
                          long long budget = 200000)
{
    teamsOut = {};
    if (teamSize < 1) {
        return false;
    }
    stuck_queue_detail::Search search{sizes, teamSize, budget, {}, {}, false, {}};
    search.playersFrom.assign(sizes.size() + 1, 0);
    for (std::size_t i = sizes.size(); i-- > 0;) {
        search.playersFrom[i] = search.playersFrom[i + 1] + (sizes[i] > 0 ? sizes[i] : 0);
    }
    search.walk(0, 0, 0);
    if (!search.done) {
        return false;
    }
    teamsOut = search.found;
    return true;
}

}  // namespace csgo_project
