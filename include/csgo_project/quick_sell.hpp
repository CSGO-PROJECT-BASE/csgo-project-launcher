#pragma once
// ---------------------------------------------------------------------------
// Quick sell (10 Oct 2026): the maths, kept on its own so it can be tested
// without a database and so the host and the tests read the same rules.
//
// A player sells a skin straight back to the community for wallet money.
// What they get is a percentage of what the host's price sheet says the item
// is worth, and that percentage depends on two things:
//
//   1. HOW DEAR THE ITEM IS. Cheap items get the top rate (33 percent by
//      default). From there the rate falls the dearer the item is, on a log
//      scale, down to the bottom rate (15 percent) at 10,000 pounds and above.
//      With the defaults: 1 pound 33%, 10 pounds 28.5%, 100 pounds 24%,
//      1,000 pounds 19.5%, 10,000 pounds 15%.
//
//   2. HOW MUCH THE PLAYER HAS QUICK SOLD LATELY. Every quick sell wears the
//      rate down a little, and each sale's effect fades away evenly over the
//      recovery time (a week), so a player who stops is back to full after a
//      week. "Freshness" is how much of the gap between the bottom rate and
//      the item's own rate is still there: 100 percent fresh pays the item's
//      own rate, 0 percent fresh pays the bottom rate. So nothing ever pays
//      less than the bottom rate, and a 10,000 pound item is always at the
//      bottom rate however fresh the player is.
//
//      A sale of an item worth at least `fullWeightCents` counts as one whole
//      sale; a cheaper one counts as part of one, so clearing out a pile of
//      penny skins does not ruin the rate for a knife.
//
// Every figure is whole numbers: rates in basis points (3300 = 33.00
// percent), freshness in parts per thousand, sale weights in thousandths of
// a sale. Money is US cents, like the wallet.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cmath>
#include <vector>

namespace cs {
namespace quick_sell {

struct Rules {
    int maxPercent = 33;                  // the rate for a cheap item when fully fresh
    int minPercent = 15;                  // the lowest rate there is
    long long fullRateUpToCents = 125;    // worth this or less: the top rate (125 cents = 1 pound)
    long long floorFromCents = 1250000;   // worth this or more: the lowest rate (10,000 pounds)
    int salesToFloor = 50;                // whole sales inside the recovery time that wear the rate to the bottom
    int recoveryDays = 7;                 // how long one sale's effect takes to fade away
    long long fullWeightCents = 625;      // an item worth this or more counts as one whole sale (5 pounds)
    int poolPercent = 3;                  // of the money paid out, added on top to the Major prize pool
    // 25 Oct 2026: percentage points added to the rate for a Supporter or a
    // Supporter+ (member_perks.hpp), on top of whatever the item and the
    // player's recent sales give. 0 for everyone else.
    int memberBonusPercent = 0;
};

/** One earlier quick sell, as far as the rate cares. */
struct PastSale {
    long long weightMilli = 0;
    long long soldAt = 0;
};

/**
 * What a player's earlier quick sells come to at one moment (19 Dec 2026):
 * all the rate needs from them. Read by AuctionRepository::quick_sell_wear.
 */
struct Wear {
    long long wornMilli = 0;     // fatigue_milli, or any total past the lowest rate once that is reached
    long long newestSoldAt = 0;  // 0 when nothing was sold inside the recovery time
};

/** The rules with every figure pulled into a range that makes sense. */
inline Rules sane(Rules rules)
{
    rules.maxPercent = std::max(0, std::min(100, rules.maxPercent));
    rules.minPercent = std::max(0, std::min(rules.maxPercent, rules.minPercent));
    rules.fullRateUpToCents = std::max(1LL, rules.fullRateUpToCents);
    rules.floorFromCents = std::max(rules.fullRateUpToCents + 1, rules.floorFromCents);
    rules.salesToFloor = std::max(1, rules.salesToFloor);
    rules.recoveryDays = std::max(1, rules.recoveryDays);
    rules.fullWeightCents = std::max(1LL, rules.fullWeightCents);
    rules.poolPercent = std::max(0, std::min(100, rules.poolPercent));
    rules.memberBonusPercent = std::max(0, std::min(50, rules.memberBonusPercent));
    return rules;
}

/** The rate an item of this value gets when the player is fully fresh, in basis points. */
inline int value_rate_bp(const Rules& rules, long long valueCents)
{
    const int top = rules.maxPercent * 100;
    const int bottom = rules.minPercent * 100;
    if (valueCents <= rules.fullRateUpToCents) {
        return top;
    }
    if (valueCents >= rules.floorFromCents) {
        return bottom;
    }
    const double along = std::log(static_cast<double>(valueCents) / static_cast<double>(rules.fullRateUpToCents)) /
                         std::log(static_cast<double>(rules.floorFromCents) / static_cast<double>(rules.fullRateUpToCents));
    const double rate = static_cast<double>(top) - static_cast<double>(top - bottom) * along;
    const int rounded = static_cast<int>(std::lround(rate));
    return std::max(bottom, std::min(top, rounded));
}

/** How much of a whole sale selling an item of this value counts as, in thousandths (1 to 1000). */
inline long long sale_weight_milli(const Rules& rules, long long valueCents)
{
    if (valueCents <= 0) {
        return 1;
    }
    if (valueCents >= rules.fullWeightCents) {
        return 1000;
    }
    return std::max(1LL, valueCents * 1000 / rules.fullWeightCents);
}

/** The worn-down total of earlier sales at `now`, in thousandths of a sale. */
inline long long fatigue_milli(const Rules& rules, const std::vector<PastSale>& sales, long long now)
{
    const long long window = static_cast<long long>(rules.recoveryDays) * 86400;
    long long total = 0;
    for (const PastSale& sale : sales) {
        const long long age = std::max(0LL, now - sale.soldAt);
        if (age >= window) {
            continue;
        }
        // Fades evenly: full weight the moment it happens, nothing left a
        // recovery time later.
        total += sale.weightMilli * (window - age) / window;
    }
    return total;
}

/** How fresh the player is, in parts per thousand: 1000 = full rate, 0 = bottom rate. */
inline int freshness_permille(const Rules& rules, long long fatigueMilli)
{
    const long long worn = fatigueMilli / rules.salesToFloor;  // thousandths of the way to the bottom
    return static_cast<int>(std::max(0LL, 1000 - worn));
}

/** The rate actually paid, in basis points: between the bottom rate and the item's own rate. */
inline int final_rate_bp(const Rules& rules, int valueRateBp, int freshnessPermille)
{
    const int bottom = rules.minPercent * 100;
    if (valueRateBp <= bottom) {
        return bottom;
    }
    const int fresh = std::max(0, std::min(1000, freshnessPermille));
    return bottom + static_cast<int>(static_cast<long long>(valueRateBp - bottom) * fresh / 1000);
}

/** What the player is paid for an item of this value at this rate, floored to whole cents. */
inline long long payout_cents(long long valueCents, int rateBp)
{
    if (valueCents <= 0 || rateBp <= 0) {
        return 0;
    }
    return valueCents * rateBp / 10000;
}

/** The prize pool's share of a quick sell that paid out `paidCents`, floored. */
inline long long pool_cents(const Rules& rules, long long paidCents)
{
    return paidCents > 0 ? paidCents * rules.poolPercent / 100 : 0;
}

/** When the last earlier sale has faded away and the rate is fully back, or 0 when it already is. */
inline long long full_again_at(const Rules& rules, const std::vector<PastSale>& sales, long long now)
{
    const long long window = static_cast<long long>(rules.recoveryDays) * 86400;
    long long latest = 0;
    for (const PastSale& sale : sales) {
        if (now - sale.soldAt < window) {
            latest = std::max(latest, sale.soldAt + window);
        }
    }
    return latest;
}

/** full_again_at for a player whose newest sale is known. */
inline long long full_again_at(const Rules& rules, const Wear& wear, long long now)
{
    const long long window = static_cast<long long>(rules.recoveryDays) * 86400;
    return wear.newestSoldAt > 0 && now - wear.newestSoldAt < window ? wear.newestSoldAt + window : 0;
}

/** One item's offer inside a batch. */
struct Offer {
    long long valueCents = 0;
    int valueRateBp = 0;      // the item's own rate when fully fresh
    int freshnessPermille = 0;
    int rateBp = 0;           // what is actually paid
    long long payoutCents = 0;
    long long weightMilli = 0;
};

/**
 * Prices a batch, in the order given. Each item is priced at the freshness
 * left after the items before it in the same batch, exactly as if they had
 * been sold one at a time at that moment. `wornMilli` is the worn-down total
 * before the batch; a sale made right now counts in full, so each item just
 * adds its weight to it.
 */
inline std::vector<Offer> price_batch(const Rules& rules, long long wornMilli, const std::vector<long long>& valuesCents)
{
    std::vector<Offer> offers;
    offers.reserve(valuesCents.size());
    for (long long value : valuesCents) {
        Offer offer;
        offer.valueCents = value;
        offer.valueRateBp = value_rate_bp(rules, value);
        offer.freshnessPermille = freshness_permille(rules, wornMilli);
        offer.rateBp = std::min(10000, final_rate_bp(rules, offer.valueRateBp, offer.freshnessPermille) +
                                           rules.memberBonusPercent * 100);
        offer.payoutCents = payout_cents(value, offer.rateBp);
        offer.weightMilli = sale_weight_milli(rules, value);
        wornMilli += offer.weightMilli;
        offers.push_back(offer);
    }
    return offers;
}

/** The same, from the earlier sales themselves. */
inline std::vector<Offer> price_batch(const Rules& rules, const std::vector<PastSale>& history,
                                      const std::vector<long long>& valuesCents, long long now)
{
    return price_batch(rules, fatigue_milli(rules, history, now), valuesCents);
}

}  // namespace quick_sell
}  // namespace cs
