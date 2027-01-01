#pragma once

// One price for a sticker, in the studio and on a gun (29 Dec 2026).
//
// The studio sold a sticker at this week's (CSFloat) price, while a gun wearing
// it counted 5% of the SHEET's price. Four stickers the sheet puts at 17,800
// dollars each made a cheap gun quick sell for hundreds, whatever they cost.
// Now both start from the same market price, and nothing here is ever worth more
// than the studio sells it for this week.
//
// HostShopPrices writes the week in here; the price lists read it. It has a lock
// of its own and calls nothing while holding it: HostShopPrices asks the market
// list for prices under its own lock, so the market list may never ask it back.
// Empty in a launcher and on a host without weekly prices: worth() then changes
// nothing. (The host answers a launcher's question with the week already in it.)

#include "csgo_project/month_price_switch.hpp"

#include <algorithm>
#include <mutex>
#include <string>
#include <unordered_map>

namespace cs {

class StudioStickerPrices {
public:
    static StudioStickerPrices& instance()
    {
        static StudioStickerPrices prices;
        return prices;
    }

    static bool is_sticker(const std::string& name) { return name.rfind("Sticker | ", 0) == 0; }

    /** The whole week, after a load or a new week. Everything but stickers is left out. */
    void take_week(const std::unordered_map<std::string, long long>& week)
    {
        std::unordered_map<std::string, long long> stickers;
        for (const auto& [name, cents] : week) {
            if (cents > 0 && is_sticker(name)) {
                stickers.emplace(name, cents);
            }
        }
        std::lock_guard<std::mutex> lock(mutex_);
        week_ = std::move(stickers);
    }

    /** One sticker that has just joined the week. */
    void take_one(const std::string& name, long long cents)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (cents > 0 && is_sticker(name)) {
            week_[name] = cents;
        }
    }

    /** `cents`, but never more than the studio sells this sticker for this week. Other items: unchanged. */
    long long worth(const std::string& name, long long cents) const
    {
        if (cents <= 0 || !is_sticker(name) || !MonthPriceSwitch::on()) {
            return cents;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = week_.find(name);
        return found != week_.end() ? std::min(cents, found->second) : cents;
    }

private:
    mutable std::mutex mutex_;
    std::unordered_map<std::string, long long> week_;
};

}  // namespace cs
