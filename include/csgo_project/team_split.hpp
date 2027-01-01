#pragma once

// ---------------------------------------------------------------------------
// Which side each group plays on, once a match has been found.
//
// Who plays is decided before this. This only picks the split whose two teams
// are closest on rating. Parties are never split and nobody waits for it.
//
// This is the plain version. Put your own idea of a fair match in choose().
// ---------------------------------------------------------------------------

#include <cstdlib>
#include <vector>

namespace cs {
namespace team_split {

struct Group {
    int size = 0;          // a party, or one player on their own
    long long rating = 0;  // everybody's rating added up
};

struct Result {
    unsigned mask = 0;   // bit k set = group k on team A; 0 = no split found
    long long diff = 0;  // the gap between the two teams' totals
};

// Group 0 (the oldest search) is always on team A, which halves the search. At
// most 16 groups (a match never has more than 10).
inline Result choose(const std::vector<Group>& groups, int teamSize)
{
    Result best;
    const std::size_t count = groups.size();
    if (count < 2 || count > 16) {
        return best;
    }
    long long total = 0;
    for (const Group& group : groups) {
        total += group.rating;
    }
    for (unsigned mask = 1; mask < (1u << count); mask += 2) {
        int size = 0;
        long long sum = 0;
        for (std::size_t k = 0; k < count; ++k) {
            if ((mask >> k) & 1u) {
                size += groups[k].size;
                sum += groups[k].rating;
            }
        }
        if (size != teamSize) {
            continue;
        }
        const long long diff = std::llabs(2 * sum - total);
        if (best.mask == 0 || diff < best.diff) {
            best = Result{mask, diff};
        }
    }
    return best;
}

}  // namespace team_split
}  // namespace cs
