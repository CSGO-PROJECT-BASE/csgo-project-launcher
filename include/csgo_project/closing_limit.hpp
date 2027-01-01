#pragma once

// ---------------------------------------------------------------------------
// The top limit on closing (23 Dec 2026).
//
// While the host closes it waits for everything that is still being saved, and
// never takes a service apart under work that uses it. This is what stops that
// wait from lasting for ever: when the time is up the whole program is ended on
// the spot, with nothing cleared away first, so nothing can touch memory that is
// gone. To the database that is a lost connection (a half done change is rolled
// back) and to a game server a missing answer (it sends the result again).
//
// Declare it before whatever it guards, so it is still there while that goes.
// ---------------------------------------------------------------------------

#include "csgo_project/launcher_log.hpp"

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace cs {

// The new host waits this long for the old one, and the old one is always gone
// before: a second host is never needed, and never let in, while one still saves.
inline constexpr std::chrono::seconds kWaitForOldHost{120};
inline constexpr std::chrono::seconds kHostClosesWithin{90};
inline constexpr std::chrono::seconds kHostRequestsFinishWithin{45};
// A player's launcher only ever answers its own PC.
inline constexpr std::chrono::seconds kLauncherClosesWithin{30};
inline constexpr std::chrono::seconds kLauncherRequestsFinishWithin{10};

class ClosingLimit {
public:
    ClosingLimit() = default;
    ClosingLimit(const ClosingLimit&) = delete;
    ClosingLimit& operator=(const ClosingLimit&) = delete;

    ~ClosingLimit()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            done_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    // Only the first call counts, from any thread. `onTimeUp` is for the tests.
    void start(std::chrono::milliseconds limit, std::function<void()> onTimeUp = {})
    {
        std::lock_guard<std::mutex> starting(startMutex_);
        if (thread_.joinable()) {
            return;
        }
        if (!onTimeUp) {
            onTimeUp = [limit]() {
                end_program_now("it was still closing after " + std::to_string(limit.count() / 1000) +
                                " seconds and was ended; what was not finished is sent or done again");
            };
        }
        thread_ = std::thread([this, limit, onTimeUp = std::move(onTimeUp)]() {
            std::unique_lock<std::mutex> lock(mutex_);
            if (!wake_.wait_for(lock, limit, [this]() { return done_; })) {
                onTimeUp();
            }
        });
    }

private:
    std::mutex startMutex_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool done_ = false;
    std::thread thread_;
};

}  // namespace cs
