#pragma once

// "Tell me when it fills up" on the Play screen.
//
// The player presses the button, the page calls mm/fill-alert, and this value
// is set. The matchmaking poll thread (web_view_host_matchmaking_poll.cpp) reads it every pass
// and, once enough players are searching for the chosen mode, shows a Windows
// notification and flashes the taskbar, then switches itself off. It is one
// value shared by two threads, so it is an atomic and nothing more.
//
// Not saved anywhere: closing the launcher forgets it, which is what a player
// who closed the launcher wants.

#include <atomic>

namespace cs {

enum FillAlertMode : int {
    kFillAlertOff = 0,
    kFillAlertCompetitive = 1,
    kFillAlertWingman = 2,
};

// Searching players that count as "filling up". Seven of the ten a 5v5 needs,
// and three of the four a Wingman match needs.
constexpr int kFillAlertCompetitiveThreshold = 7;
constexpr int kFillAlertWingmanThreshold = 3;

inline std::atomic<int>& fill_alert_mode()
{
    static std::atomic<int> mode{kFillAlertOff};
    return mode;
}

inline const char* fill_alert_name(int mode)
{
    return mode == kFillAlertCompetitive ? "competitive" : mode == kFillAlertWingman ? "wingman" : "off";
}

}  // namespace cs
