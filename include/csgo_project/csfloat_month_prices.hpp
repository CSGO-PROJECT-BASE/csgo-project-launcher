#pragma once
// ---------------------------------------------------------------------------
// CSFloat's prices, every skin once a month (29 Dec 2026).
//
// the owner: "The prices are updated once a month per skin but so its not all at
// once it should surely cycle through a skin and all its wear ratings every so
// often". And our own list counts where CSFloat has no price or a crazy one
// (crazy_price_check.hpp).
//
// WHO IS NEXT. A skin with all its wears (normal, StatTrak, souvenir) is one
// family. Next is always the family read longest ago, so there is no place to
// lose: after a restart it simply goes on. The time to the next family follows
// from how many prices this one has, so a month's questions are spread evenly.
// Shop items come first in the very first month.
//
// SOONER: an item our list has no price for, once somebody has one, and a sticker
// the studio is asked for that was never read. Its whole family is read with it.
//
// Souvenirs, and StatTraks our list has no row for, join their family once
// somebody has one: the list does not say which of them exist.
//
// This is the only place that asks CSFloat for item prices. HostMarketPrices holds
// the one copy. All times are passed in, so the tests run a month in seconds.
// ---------------------------------------------------------------------------
#include "csgo_project/crazy_price_check.hpp"
#include "csgo_project/month_price_switch.hpp"

#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cs {

class InventoryPricing;

class CsfloatMonthPrices {
public:
    static constexpr long long kMonthSeconds = 30LL * 24 * 3600;
    static constexpr long long kBetweenQuestionsSeconds = 5;
    static constexpr std::size_t kQuestionsPerHour = 240;
    /** The monthly round's share of those, so there is always room for what somebody waits for. */
    static constexpr std::size_t kRoundQuestionsPerHour = 150;
    /** A price read less than this ago is not read again with the rest of its family. */
    static constexpr long long kFreshSeconds = kMonthSeconds / 2;
    /** Time lost (host off, CSFloat silent) is caught up for this much at most; the rest just comes later. */
    static constexpr long long kCatchUpSeconds = 2LL * 24 * 3600;
    static constexpr std::size_t kMostWaiting = 2000;

    /** Reads every item and its list price from the tables, once; they are not used after that. */
    explicit CsfloatMonthPrices(const InventoryPricing& tables, std::string apiKey = {});
    ~CsfloatMonthPrices();
    CsfloatMonthPrices(const CsfloatMonthPrices&) = delete;
    CsfloatMonthPrices& operator=(const CsfloatMonthPrices&) = delete;

    /** Carries on from the saved file. The refused prices go into a list for staff beside it. */
    void load(const std::filesystem::path& file, long long now);
    void save();
    void start();
    void stop();

    struct Found {
        long long cents = 0;   // CSFloat's price, when it counts
        bool market = false;   // it counts; false: our list does
        bool waiting = false;  // no price anywhere yet, and CSFloat has not been asked
        bool read = false;     // CSFloat has been asked at least once
        bool known = false;    // one of our items
    };
    /** `key` as InventoryPricing::price_key gives it. */
    Found find(const std::string& key) const;

    /**
     * Somebody has this item. True when that changed something: it joined its
     * family, or it is asked sooner. `sooner` asks for it even though our list
     * has a price, as long as it was never read.
     */
    bool want(const std::string& key, bool sooner = false);

    /**
     * What the house sells it for: the price that counts, but while CSFloat's is
     * missing or refused never less than the last good one. Without this a single
     * silly listing would make a sticker cheap for a month, to be sold dear after.
     */
    long long house_cents(const std::string& key) const;

    /** At most one question to CSFloat, if one is due and the switch is on. True when it asked. */
    bool step(long long now);

    struct Refused {
        std::string name;
        long long listCents = 0;
        long long lastGoodCents = 0;
        long long csfloatCents = 0;
        long long since = 0;
        int readings = 0;
        bool unproven = false;  // taken, but there was nothing to hold it against
        bool unanswered = false;  // CSFloat's last answer had no price in it: nothing was changed
    };
    /** What staff should look at, the biggest difference first. */
    std::vector<Refused> refused() const;

    std::size_t prices() const;   // how many are read each month
    std::size_t waiting() const;  // families asked for sooner

private:
    struct Entry {
        std::string name;  // market hash name
        int paint = 0;     // only where the name alone does not tell (Doppler phases, gloves)
        int family = 0;
        int kind = 0;  // 0 normal, 1 StatTrak, 2 souvenir
        CrazyPriceCheck::ListPrice list;
        bool active = false;  // read every month
        long long readAt = 0;
        long long good = 0;  // the last CSFloat price that was taken
        bool market = false;
        long long refused = 0;  // CSFloat's price, when it was crazy
        long long refusedSince = 0;
        int readings = 0;
        bool unproven = false;
        bool unanswered = false;
    };
    struct Family {
        std::vector<int> entries;
        int order = 0;
        long long oldest = -1;  // as it stands in byAge_; -1: not in it
        bool sooner = false;
    };
    struct Round {
        std::vector<int> entries;
        std::size_t at = 0;
        bool sales = false;     // the second question, its recent sales
        long long listing = 0;  // what the first one said
        int failures = 0;
        bool unclear = false;   // an answer without prices, which is not the same as "nobody sells it"
        bool planned = false;
    };

    void add(int family, int kind, const std::string& key, CrazyPriceCheck::ListPrice list, bool active);
    int entry_of(const std::string& key) const;
    void activate(int index);
    void place(int family);
    bool choose_round(long long now);
    void take_answer(long long now, int status, long long cents);
    void settle(long long now, long long cents, bool crazy, bool unproven);
    void next_entry(long long now);

    mutable std::mutex mutex_;
    std::vector<Entry> entries_;
    std::unordered_map<std::string, int> byKey_;
    std::vector<Family> families_;
    std::set<std::pair<std::pair<long long, int>, int>> byAge_;  // ((oldest reading, order), family)
    std::deque<int> sooner_;
    std::size_t active_ = 0;

    Round round_;
    long long nextRoundAt_ = 0;
    long long paceLeft_ = 0;
    long long lastQuestionAt_ = 0;
    long long waitUntil_ = 0;
    long long waitSeconds_ = 0;
    std::deque<std::pair<long long, bool>> lastHour_;  // when, and whether for the monthly round

    std::string apiKey_;  // kept here alone, never printed: nothing else on the host may ask with it
    std::filesystem::path file_;
    std::mutex fileMutex_;
    bool changed_ = false;
    std::condition_variable wake_;
    bool stopping_ = false;
    std::thread worker_;
};

}  // namespace cs
