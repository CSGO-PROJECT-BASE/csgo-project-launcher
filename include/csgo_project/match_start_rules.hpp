#pragma once

// ---------------------------------------------------------------------------
// Why a match did not start, and who is let off for it (23 Dec 2026).
//
// Plain rules with no matchmaking state in them, so tools/match_start_tests.cpp
// can check each one by itself.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <vector>

namespace cs {
namespace match_start {

// What the game server plugin counted when it gave up on a match
// (startrule.sp, sent with match_start_failed). -1 = it did not say, which is
// every plugin from before 22 Dec 2026.
struct ServerCount {
    int expected = -1;
    int here = -1;
    int loading = -1;
    int crashed = -1;
    int left = -1;
    int kicked = -1;
    int never = -1;
    int waited = -1;  // how many times it gave the players longer

    // Every number that says where a missing player is came with the report.
    bool complete() const
    {
        return loading >= 0 && crashed >= 0 && left >= 0 && kicked >= 0 && never >= 0;
    }
};

// Only the words the plugin is known to send go into the record; anything else
// (or nothing) is "unknown".
inline std::string start_failed_reason(const std::string& sent)
{
    static const char* const kKnown[] = {"still_loading", "crashed",     "left",  "kicked",
                                         "never_came",    "nobody_came", "mixed", "unknown"};
    for (const char* known : kKnown) {
        if (sent == known) {
            return sent;
        }
    }
    return "unknown";
}

inline int count_field(const std::unordered_map<std::string, std::string>& values, const char* key)
{
    const auto found = values.find(key);
    if (found == values.end() || found->second.empty() || found->second.size() > 4 ||
        !std::all_of(found->second.begin(), found->second.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        return -1;
    }
    return std::atoi(found->second.c_str());
}

inline ServerCount server_count_from(const std::unordered_map<std::string, std::string>& values)
{
    ServerCount count;
    count.expected = count_field(values, "expected");
    count.here = count_field(values, "here");
    count.loading = count_field(values, "loading");
    count.crashed = count_field(values, "crashed");
    count.left = count_field(values, "left");
    count.kicked = count_field(values, "kicked");
    count.never = count_field(values, "never");
    count.waited = count_field(values, "waited");
    return count;
}

// Everybody was on the server or still loading into it: nobody failed to join,
// whatever the host's own look at the server (every 15 to 30 seconds) missed.
// Those there and those loading have to add up to the whole match: `players` is
// how many this lobby has (10, 4 in Wingman, fewer in a small one), and if the
// server waited for more than that, to its number.
inline bool everyone_reached_the_server(const ServerCount& count, int players)
{
    return count.complete() && count.crashed == 0 && count.left == 0 && count.kicked == 0 && count.never == 0 &&
           count.here >= 0 && players > 0 && count.here + count.loading >= std::max(players, count.expected);
}

// The server saw every missing player's game stop answering, so it is a crash
// for each of them. It sends numbers and not names, so this only holds when
// there is nothing else any of them could have done.
inline bool all_missing_crashed(const ServerCount& count, std::size_t missing)
{
    return missing > 0 && count.complete() && count.crashed >= static_cast<int>(missing) && count.loading == 0 &&
           count.left == 0 && count.kicked == 0 && count.never == 0;
}

// One time a player was let off for a crash or a failed launch.
struct LetOff {
    long long at = 0;
    std::string lobbyId;
    std::string kind;  // "crash" or "launch_failed"
};

// How long after a match a launcher may still say its game had crashed: it was
// offline, or was closed, and only got through when it was started again.
constexpr long long kLateReportSeconds = 24 * 3600;

// the owner, 22 Dec 2026: the first crash before getting in is let off, once in
// any 7 days. `allowed` 0 switches it off.
inline bool may_let_off(const std::vector<LetOff>& earlier, long long now, int allowed, int days)
{
    if (allowed <= 0 || days <= 0) {
        return false;
    }
    const long long since = now - static_cast<long long>(days) * 86400;
    const auto recent = std::count_if(earlier.begin(), earlier.end(),
                                      [since](const LetOff& entry) { return entry.at > since; });
    return recent < allowed;
}

inline std::string in_days(int days)
{
    return days == 1 ? std::string("1 day") : std::to_string(days) + " days";
}

inline std::string let_off_words(const std::string& kind, int days)
{
    return std::string(kind == "launch_failed" ? "Your game did not start, so this one doesn't count."
                                               : "Your game crashed before you got in, so this one doesn't count.") +
           " If it happens again in the next " + in_days(days) + ", it will count as not joining.";
}

inline std::string not_let_off_words(const std::string& kind, int days)
{
    return std::string(kind == "launch_failed" ? " Your game did not start"
                                               : " Your game crashed before you got in") +
           ", but you were already let off for that in the last " + in_days(days) + ", so this one counts.";
}

// The launcher's words for why this PC cannot start the game, sent while in a
// party. Unknown words are ignored, so a made-up one can stop nobody.
inline bool known_launch_problem(const std::string& code)
{
    return code == "game_missing" || code == "too_many_items" ||
           code == "memory_integrity";
}

}  // namespace match_start
}  // namespace cs
