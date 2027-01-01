#pragma once

// The "come and play" pop-up (18 Nov 2026).
//
// The numbers export of 18 Nov 2026 showed most people online in the evening
// were not searching: about 39 online, 11 playing or searching. This asks the
// ones who have sat in the launcher for a while to join the people who are
// searching.
//
// The matchmaking poll thread (web_view_host_matchmaking_poll.cpp) does the watching: once a
// player has been in the launcher for kIdleNudgeAfterSeconds without
// searching, being in a match or having the game open, and is looking at the
// launcher (it is the window in front and they are using the PC), and enough
// people are searching for one of the modes, it fills this in and emits
// "mm.idle-nudge". The page shows it as a card in the side column, never over
// anything; mm/idle-nudge reads it and takes it down. 18 Nov 2026, second
// round: no Windows notification and no flashing taskbar -- nothing reaches a
// player who is busy with something else. "Not now" keeps it away for an
// hour. Players can turn it off in Settings ("idle_nudge" in the settings
// file, on unless turned off). Joining from it and finishing the match earns
// 2 cases once a day (the host's "come_and_play" bonus).
//
// Shared by two threads, so it sits behind a mutex. Not saved anywhere.

#include <mutex>
#include <string>

namespace cs {

// Thirty minutes in the launcher without searching, being in a match or having
// the game open. After a pop-up the count starts again, so a player who says
// "not now" is asked again at the earliest half an hour later.
constexpr long long kIdleNudgeAfterSeconds = 30 * 60;

// "Not now" keeps it away for an hour.
constexpr long long kIdleNudgeSnoozeSeconds = 60 * 60;

// A pop-up nobody answered goes away by itself after this long: the numbers in
// it are stale by then.
constexpr long long kIdleNudgeLifetimeSeconds = 10 * 60;

// How many need to be searching before the pop-up is worth showing: three of
// the ten a 5v5 needs, or one of the four a Wingman match needs.
constexpr int kIdleNudgeCompetitiveMinimum = 3;
constexpr int kIdleNudgeWingmanMinimum = 1;

struct IdleNudge {
    bool pending = false;
    std::string mode;     // "competitive" or "wingman"
    int searching = 0;    // searching for that mode right now
    int needed = 0;       // more needed to fill a match
    long long shownAt = 0;  // steady-clock seconds
};

// Steady-clock seconds before which no pop-up is shown ("Not now").
inline long long& idle_nudge_snooze_until()
{
    static long long until = 0;
    return until;
}

inline std::mutex& idle_nudge_mutex()
{
    static std::mutex mutex;
    return mutex;
}

// Read and write only with idle_nudge_mutex() held.
inline IdleNudge& idle_nudge_state()
{
    static IdleNudge nudge;
    return nudge;
}

inline IdleNudge idle_nudge_snapshot()
{
    std::lock_guard<std::mutex> lock(idle_nudge_mutex());
    return idle_nudge_state();
}

// Clears the pop-up. With snoozeUntil (steady-clock seconds) set, none is
// shown again before then. True when there was one to clear.
inline bool idle_nudge_clear(long long snoozeUntil = 0)
{
    std::lock_guard<std::mutex> lock(idle_nudge_mutex());
    const bool was = idle_nudge_state().pending;
    idle_nudge_state() = IdleNudge{};
    if (snoozeUntil > idle_nudge_snooze_until()) {
        idle_nudge_snooze_until() = snoozeUntil;
    }
    return was;
}

}  // namespace cs
