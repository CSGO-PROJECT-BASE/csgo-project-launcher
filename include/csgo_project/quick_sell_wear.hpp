#pragma once
// ---------------------------------------------------------------------------
// How worn down a player's quick sell rate is, read cheaply (19 Dec 2026).
//
// The host used to fetch one row for every moment the player had sold
// something inside the recovery time, up to ten thousand of them, and add
// them up itself: twice for every sale, once for the quote and once for the
// sale. Now the database does the sum and sends back one row.
//
// It also looks at the newest sales first. The rate only depends on the
// player's recent sales until it reaches the lowest rate; past that point
// more sales change nothing. So it asks about the newest moments, and about
// all of them only when those do not already reach the lowest rate.
//
// Why the player is paid exactly the same:
//   - the sum is the one fatigue_milli does, moment by moment, each rounded
//     down the same way.
//   - a sale never counts for less than nothing, so leaving older ones out
//     can only make the total smaller. If the newest ones alone already reach
//     the lowest rate, so do all of them, and freshness is 0 either way.
//   - when the rate is fully back depends only on the newest sale.
//
// No database in here, so the test can check it against the old way.
// ---------------------------------------------------------------------------

#include "csgo_project/quick_sell.hpp"

#include <algorithm>

namespace cs {
namespace quick_sell {

/** The worn-down total from which the rate is at its lowest (freshness 0). */
inline long long lowest_rate_fatigue_milli(const Rules& rules)
{
    return 1000LL * std::max(1, rules.salesToFloor);
}

/** How many of the newest moments are looked at first. Most players are done then. */
constexpr int kNewestMoments = 256;

/**
 * The same for a full inventory's payment, which has always rounded each sale
 * record down on its own rather than each moment. A cent can hang on that, so
 * it still does, and there are about a hundred records to a mass sale.
 */
constexpr int kNewestRecords = 20000;

/** What the database answers about a player's sales inside the recovery time. */
struct WearAnswer {
    long long wornMilli = 0;     // fatigue_milli of the moments it looked at
    long long newestSoldAt = 0;  // 0 when there are none
    long long moments = 0;       // how many it looked at
};

/**
 * `ask(limit, answerOut)` adds up the newest `limit` moments (or records), or
 * every one when limit is 0, and returns false when the read failed; then so
 * does this. When only the second question failed, wearOut still holds what
 * the first one found: less than the player really has, but better than
 * nothing for a caller that has to pay something.
 */
template <typename Ask>
bool read_wear(const Rules& rules, Ask&& ask, Wear& wearOut, int newest = kNewestMoments)
{
    wearOut = Wear{};
    WearAnswer answer;
    if (!ask(newest, answer)) {
        return false;
    }
    if (answer.moments >= newest && answer.wornMilli < lowest_rate_fatigue_milli(rules)) {
        wearOut.wornMilli = answer.wornMilli;
        wearOut.newestSoldAt = answer.newestSoldAt;
        answer = WearAnswer{};
        if (!ask(0, answer)) {
            return false;
        }
    }
    wearOut.wornMilli = answer.wornMilli;
    wearOut.newestSoldAt = answer.newestSoldAt;
    return true;
}

}  // namespace quick_sell
}  // namespace cs
