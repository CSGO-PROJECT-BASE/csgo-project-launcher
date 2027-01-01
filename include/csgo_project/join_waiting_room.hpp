#pragma once
// ---------------------------------------------------------------------------
// Join in the launcher: many people signing up at the same moment (30 Dec 2026,
// the owner: no number of people is refused, they wait in line).
//
// Three small parts, used by join_launcher_host.cpp only. Pure rules, no
// network and no database, tested by tools/join_waiting_room_tests.cpp and all
// together by tools/join_rush_tests.cpp.
//
//   Crowd   how many are signing up, and so how soon a launcher asks again:
//           every 3 seconds on a quiet day, up to once a minute in a rush.
//   Passes  a launcher that went through every check may ask "how far is it"
//           again without them, so waiting costs the database nothing. It can
//           only read its own state with it. A form, an answer to staff and the
//           sign-in itself always go through every check.
//   Door    the checks before a form use the host's one database lock. One at
//           a time goes in, and then the door rests, so signing up never takes
//           more than about a quarter of it from sign-ins and Find match.
//           Whoever finds it full hears "wait" and comes again by itself.
//           Password and Steam sign-in are checked before it (no database),
//           and each Steam account has one request at it, so a script with
//           many connections takes one place and not all of them.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace cs {
namespace join_waiting_room {

class Crowd {
public:
    static constexpr int kSoonest = 3;             // seconds
    static constexpr int kLatest = 60;
    static constexpr int kPeopleEachSecond = 10;   // questions a second we aim for, all launchers together
    static constexpr int kDoorEachSecond = 20;     // people the door can take, carefully reckoned
    static constexpr long long kHereSeconds = 150; // longer than two of the longest waits

    void seen(unsigned long long steamId, long long now)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        here_[steamId] = now;
        tidy(now);
    }

    // The door was full. Seconds until this one should come again: the more
    // there are, the longer.
    int turned_away(long long now)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (now - awaySince_ >= 5 || awaySince_ - now >= 5) {
            awaySince_ = now;
            away_ = 0;
        }
        ++away_;
        return between(away_ / kDoorEachSecond);
    }

    // Seconds until a launcher should ask again.
    int again(long long now)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        tidy(now);
        return between(static_cast<long long>(here_.size()) / kPeopleEachSecond);
    }

private:
    static int between(long long seconds)
    {
        return static_cast<int>((std::min)(static_cast<long long>(kLatest), (std::max)(static_cast<long long>(kSoonest), seconds)));
    }

    void tidy(long long now)
    {
        if (now == tidied_) {
            return;
        }
        tidied_ = now;
        for (auto it = here_.begin(); it != here_.end();) {
            // Requests don't come in the order of their seconds, so a little
            // "later than now" is normal; a lot means the clock was put back.
            it = now - it->second > kHereSeconds || it->second - now > kHereSeconds ? here_.erase(it) : std::next(it);
        }
    }

    std::mutex mutex_;
    std::unordered_map<unsigned long long, long long> here_;
    long long tidied_ = 0;
    long long awaySince_ = 0;
    long long away_ = 0;
};

class Passes {
public:
    static constexpr long long kSeconds = 3LL * 60LL * 60LL;  // from the checks, never made longer by asking
    static constexpr std::size_t kMost = 20000;

    // key: a scramble of everything secret the checked request carried
    // (service password, Steam account, code and verifier of its Steam sign-in).
    void give(unsigned long long steamId, const std::string& key, long long now)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (passes_.size() >= kMost && passes_.count(steamId) == 0) {
            for (auto it = passes_.begin(); it != passes_.end();) {
                it = over(it->second, now) ? passes_.erase(it) : std::next(it);
            }
            if (passes_.size() >= kMost) {
                return;  // it goes through the checks each time, as before
            }
        }
        const auto found = passes_.find(steamId);
        if (found != passes_.end() && found->second.key == key && !over(found->second, now)) {
            return;  // three hours from the first time
        }
        passes_[steamId] = Pass{key, now};
    }

    bool good(unsigned long long steamId, const std::string& key, long long now)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = passes_.find(steamId);
        return found != passes_.end() && !key.empty() && found->second.key == key && !over(found->second, now);
    }

    void take_back(unsigned long long steamId)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        passes_.erase(steamId);
    }

private:
    struct Pass {
        std::string key;
        long long at = 0;
    };
    static bool over(const Pass& pass, long long now) { return now < pass.at || now - pass.at >= kSeconds; }

    std::mutex mutex_;
    std::unordered_map<unsigned long long, Pass> passes_;
};

class Door {
public:
    static constexpr int kMostWaiting = 16;    // each one holds a connection for a moment
    static constexpr int kWaitMs = 2000;
    static constexpr int kRestTimes = 3;       // it rests three times as long as the check took
    static constexpr int kLongestRestMs = 250;

    class Turn {
    public:
        Turn(Door& door, unsigned long long steamId) : door_(door), steamId_(steamId), in_(door.enter(steamId, twice_)) {}
        ~Turn()
        {
            if (in_) {
                door_.leave(steamId_);
            }
        }
        Turn(const Turn&) = delete;
        Turn& operator=(const Turn&) = delete;
        bool in() const { return in_; }
        // Another request of this Steam account is at the door already.
        bool twice() const { return twice_; }

    private:
        Door& door_;
        const unsigned long long steamId_;
        bool twice_ = false;
        const bool in_;
    };

private:
    using Clock = std::chrono::steady_clock;

    bool enter(unsigned long long steamId, bool& twice)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        if (here_.count(steamId) != 0) {
            twice = true;
            return false;
        }
        if (waiting_ >= kMostWaiting) {
            return false;
        }
        here_.insert(steamId);
        ++waiting_;
        const auto until = Clock::now() + std::chrono::milliseconds(kWaitMs);
        bool mine = false;
        while (true) {
            const auto now = Clock::now();
            if (!busy_ && now >= opens_) {
                mine = true;
                break;
            }
            if (now >= until) {
                break;
            }
            changed_.wait_until(lock, busy_ ? until : (std::min)(until, opens_));
        }
        --waiting_;
        if (mine) {
            busy_ = true;
            began_ = Clock::now();
        } else {
            here_.erase(steamId);
        }
        return mine;
    }

    void leave(unsigned long long steamId)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        here_.erase(steamId);
        const auto now = Clock::now();
        const auto rest = (now - began_) * kRestTimes;
        const auto longest = std::chrono::duration_cast<Clock::duration>(std::chrono::milliseconds(kLongestRestMs));
        opens_ = now + (rest < longest ? rest : longest);
        busy_ = false;
        changed_.notify_all();
    }

    std::mutex mutex_;
    std::condition_variable changed_;
    std::unordered_set<unsigned long long> here_;  // waiting or inside
    int waiting_ = 0;
    bool busy_ = false;
    Clock::time_point began_{};
    Clock::time_point opens_{};
};

}  // namespace join_waiting_room
}  // namespace cs
