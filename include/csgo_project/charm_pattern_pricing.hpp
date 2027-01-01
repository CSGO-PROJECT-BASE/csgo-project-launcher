#pragma once

// Pattern prices for the CS2 charms (8 December 2026).
//
// A CS2 charm's pattern (0 to 100000) changes its colours (GC\charm_patterns.h),
// and on the real market some patterns cost far more than others: a red
// Butane Buddy, a gold Die-cast AK, a pink Hot Hands. In the Sticker studio the
// player picks the exact pattern, and the price is what CSFloat asks for a
// charm that looks like it: the cheapest buy-now listing of that charm whose
// pattern is close to the one picked.
//
//   1. listings with a pattern within 1000 of the one picked (the look barely
//      moves in that span: Butane Buddy's liquid turns about 3 degrees),
//   2. else within 3000, then within 10000,
//   3. else the cheapest listing of that charm at all,
//   4. else (CSFloat out of reach, or refusing us) the list price in
//      cs2_charms.hpp, which is what every charm cost before patterns.
//
// The HOST works the price out, never the launcher: the price a player is
// charged is the host's, and the launcher only shows the host's quote
// (InventoryManager::quote_charm_price, the "charmprice" action). Answers are
// kept for six hours per charm and band of 1000 patterns, so dragging the
// slider and then buying costs the same, and CSFloat is asked a few times per
// band at most. A refused or failed lookup is kept for ten minutes.
//
// CSFloat's listings take min_keychain_pattern / max_keychain_pattern; every
// listing's own keychain_pattern is checked against the window as well, so a
// CSFloat that ignored the filter would give the cheapest listings overall,
// none of which pass, and the window widens rather than charging a rare
// pattern at the cheapest price by mistake.

#include "csgo_project/cs2_charms.hpp"
#include "csgo_project/http_client.hpp"
#include "csgo_project/inventory_pricing.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/weapon_charms.hpp"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <string>
#include <unordered_map>

namespace cs {

struct CharmPatternPrice {
    long long cents = 0;
    bool fromMarket = false; // a CSFloat listing; false = the list price in cs2_charms.hpp
    int low = 0;             // the pattern window the listing came from (fromMarket)
    int high = 0;
    int listings = 0;        // listings of that charm in that window
};

// The cheapest listing (cents) in a CSFloat listings answer whose charm pattern
// lies in [low, high]; 0 when none does. `countOut` is how many do.
inline long long cheapest_charm_listing(const std::string& body, int low, int high, int& countOut)
{
    countOut = 0;
    std::string error;
    const json::Value root = json::parse(body, error);
    const json::Value& list = root.is_array() ? root : root["data"];
    long long best = 0;
    for (const json::Value& listing : list.items()) {
        const long long price = listing["price"].as_integer(0);
        const long long pattern = listing["item"]["keychain_pattern"].as_integer(-1);
        if (price <= 0 || pattern < low || pattern > high) {
            continue;
        }
        ++countOut;
        if (best == 0 || price < best) {
            best = price;
        }
    }
    return best;
}

class CharmPatternPricing {
public:
    static CharmPatternPricing& instance()
    {
        static CharmPatternPricing pricing;
        return pricing;
    }

    // What putting this CS2 charm on in this pattern costs, in US cents. Asks
    // CSFloat on a miss (a few seconds at most), so call it off the UI thread.
    CharmPatternPrice price(int charmId, int pattern)
    {
        CharmPatternPrice out;
        const Cs2Charm* charm = cs2_charm(charmId);
        if (!charm) {
            return out;
        }
        pattern = clamp_charm_pattern(pattern);
        const long long key = static_cast<long long>(charmId) * 1000 + pattern / 1000;
        const auto now = std::chrono::steady_clock::now();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto it = cache_.find(key);
            if (it != cache_.end() && now < it->second.until) {
                return it->second.price;
            }
        }
        out = look_up(*charm, pattern);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            Entry entry;
            entry.price = out;
            entry.until = now + (out.fromMarket ? std::chrono::hours(6) : std::chrono::minutes(10));
            cache_[key] = entry;
        }
        return out;
    }

private:
    struct Entry {
        CharmPatternPrice price;
        std::chrono::steady_clock::time_point until;
    };

    static CharmPatternPrice list_price(const Cs2Charm& charm)
    {
        CharmPatternPrice out;
        out.cents = charm.priceCents > 0 ? charm.priceCents : 1;
        return out;
    }

    CharmPatternPrice look_up(const Cs2Charm& charm, int pattern)
    {
        // the band's middle, so every pattern in one band of 1000 gets the same answer
        const int middle = (pattern / 1000) * 1000 + 500;
        const std::string base =
            "https://csfloat.com/api/v1/listings?limit=50&type=buy_now&sort_by=lowest_price&market_hash_name=" +
            url_encode_component(std::string("Charm | ") + charm.name);
        static const int kSpans[] = { 1000, 3000, 10000 };
        for (const int span : kSpans) {
            const int low = (std::max)(0, middle - span);
            const int high = (std::min)(kCharmPatternMax, middle + span);
            const HttpResponse response = http_get_url(base + "&min_keychain_pattern=" + std::to_string(low) +
                                                           "&max_keychain_pattern=" + std::to_string(high),
                                                       6000, csfloat_auth_header());
            if (!response.success || response.statusCode != 200) {
                return list_price(charm); // refused (429) or out of reach: the list price, asked again later
            }
            int count = 0;
            const long long cents = cheapest_charm_listing(response.body, low, high, count);
            if (cents > 0) {
                CharmPatternPrice out;
                out.cents = cents;
                out.fromMarket = true;
                out.low = low;
                out.high = high;
                out.listings = count;
                return out;
            }
        }
        // nothing close: the cheapest of that charm at all
        const HttpResponse response = http_get_url(base, 6000, csfloat_auth_header());
        if (response.success && response.statusCode == 200) {
            int count = 0;
            const long long cents = cheapest_charm_listing(response.body, 0, kCharmPatternMax, count);
            if (cents > 0) {
                CharmPatternPrice out;
                out.cents = cents;
                out.fromMarket = true;
                out.low = 0;
                out.high = kCharmPatternMax;
                out.listings = count;
                return out;
            }
        }
        return list_price(charm);
    }

    std::mutex mutex_;
    std::unordered_map<long long, Entry> cache_;
};

}  // namespace cs
