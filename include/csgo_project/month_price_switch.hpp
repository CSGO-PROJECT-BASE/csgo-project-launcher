#pragma once

// The one switch for the monthly market prices (29 Dec 2026).
//
// csgo_project_month_prices.cfg beside the host, read again every few
// seconds, so it works without a restart:
//     month_prices=1    on. Anything else, no line or no file: off.
//     crazy_times=5     how many times last month's price is crazy, 2 to 100
//                       (crazy_price_check.hpp). No line: five.
//
// Off means our own list everywhere, at once: quick sell, the item limit, shop,
// sticker studio, flash rounds, phone, website, and what the launchers are told.
// CSFloat is not asked. What was read is kept for when it goes on again.
// It also needs the CSFloat key in csgo_project_db.cfg at the host's start.

#include "csgo_project/crazy_price_check.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

namespace cs {

class MonthPriceSwitch {
public:
    /** Where the file is. Never called in a launcher: there it is off. */
    static void use_file(const std::filesystem::path& file)
    {
        State& state = shared();
        std::lock_guard<std::mutex> lock(state.mutex);
        state.file = file;
        state.readAt = {};
    }

    static bool on()
    {
        State& state = shared();
        std::lock_guard<std::mutex> lock(state.mutex);
        const auto now = std::chrono::steady_clock::now();
        if (state.file.empty()) {
            return false;
        }
        if (state.readAt == std::chrono::steady_clock::time_point{} || now - state.readAt >= std::chrono::seconds(5)) {
            state.readAt = now;
            read(state);
        }
        return state.on;
    }

private:
    struct State {
        std::mutex mutex;
        std::filesystem::path file;
        std::chrono::steady_clock::time_point readAt{};
        bool on = false;
    };
    static State& shared()
    {
        static State state;
        return state;
    }
    static void read(State& state)
    {
        bool on = false;
        int times = CrazyPriceCheck::kTimes;
        std::ifstream in(state.file);
        for (std::string line; std::getline(in, line);) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
                line.pop_back();
            }
            if (line.rfind("month_prices=", 0) == 0) {
                on = line == "month_prices=1";
            } else if (line.rfind("crazy_times=", 0) == 0) {
                times = std::atoi(line.c_str() + 12);
            }
        }
        state.on = on;
        CrazyPriceCheck::set_times(times);
    }
};

}  // namespace cs
