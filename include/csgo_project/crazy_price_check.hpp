#pragma once

// Is a new CSFloat price crazy (29 Dec 2026)?
//
// the owner: "Any values still taken from our list if they seem crazy different to
// previous month and or have no pricing". NOT a cap: it is held against last
// month's price, never against a fixed amount.
//
// A price is crazy when it is over five times, or under a fifth of, the last good
// CSFloat price AND the same against our own list. The list counts as a second
// yardstick so that staff can settle a real jump by correcting our list: the next
// reading is then taken. In the first month there is only the list.
// With neither, nothing can be crazy (csfloat_month_prices.cpp then asks twice).
//
// Why five (market prices of 29 Dec 2026): 0.6% of 37,465 real prices moved more
// than that in a month, and of the CSFloat prices more than five times our list
// four in five were a silly seller. The other wears are no help: one honest price
// in a hundred is eleven times its dearest other wear.
//
// And however slowly it got there: over ten times our list (twice the number), or
// under a tenth of it, is always crazy, so a price can't creep up month by month.
// Of the CSFloat prices ten to twenty-five times our list only one in seven was
// near Steam's. A real rise beyond that counts once our list is corrected.
//
// The number: crazy_times in csgo_project_month_prices.cfg (month_price_switch.hpp).

#include <atomic>

namespace cs {

class CrazyPriceCheck {
public:
    static constexpr int kTimes = 5;

    /** Our list's price; a souvenir's is a range, as its tournament is not in the name. 0: not on the list. */
    struct ListPrice {
        long long low = 0;
        long long high = 0;
    };

    /** 2 to 100; anything else is five. */
    static void set_times(int times) { value().store(times >= 2 && times <= 100 ? times : kTimes); }
    static int times() { return value().load(); }

    static bool crazy(long long cents, long long lastMonth, const ListPrice& list)
    {
        if (lastMonth <= 0 && list.low <= 0) {
            return false;
        }
        if (list.low > 0 && !close(cents, list, 2)) {
            return true;
        }
        return !close(cents, {lastMonth, lastMonth}) && !close(cents, list);
    }

private:
    static bool close(long long cents, const ListPrice& to, int wider = 1)
    {
        const long long most = static_cast<long long>(times()) * wider;
        return to.low > 0 && cents <= to.high * most && cents >= (to.low + most - 1) / most;
    }
    static std::atomic<int>& value()
    {
        static std::atomic<int> times{kTimes};
        return times;
    }
};

}  // namespace cs
