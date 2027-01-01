#pragma once

// THE WAIT BETWEEN LAYERS (21 Dec 2026). When the Montage Maker films the
// next layer in the game that is already open, it tells the game to leave the
// recording and play it again. Sent as one console line ("endmovie;
// disconnect; ...; playdemo <name>") the game closed about 1 time in 32 at
// the map start: the main menu is built for one frame and torn down again,
// and materialsystem calls address 0. It is stock CS:GO, not ours. With the
// game left 2 seconds at the main menu first it closed 0 times in 70.
//
// So the launcher sends the leaving line on its own, then waits until the
// game's console log says it is back at the main menu, and at least 2
// seconds, then sends "playdemo <name>" by itself. The console says so with
//
//   ChangeGameUIState: CSGO_GAME_UI_STATE_INGAME -> CSGO_GAME_UI_STATE_MAINMENU
//
// A game that never says it (no console log, or a game that is stuck) is
// waited for up to kReloadMostWait, then played anyway: still much safer
// than the one line.
//
// Plain code with no Windows parts, so tools/montage_reload_wait_tests.cpp
// can run it on its own.

#include <chrono>
#include <cstddef>
#include <functional>
#include <string>

namespace cs {
namespace montage_reload {

// Time from sending the leaving line before playdemo may follow.
constexpr std::chrono::milliseconds kReloadLeastWait{2000};
// Time the main menu is left standing before playdemo, when it came late.
constexpr std::chrono::milliseconds kReloadMenuSettle{500};
// Longest wait for the game to say it is at the main menu.
constexpr std::chrono::milliseconds kReloadMostWait{15000};
// How often the console log is read while waiting.
constexpr std::chrono::milliseconds kReloadLook{100};

// What the launcher sends first: leave the recording, set things back, read
// the layer's settings. Never "playdemo" in the same line.
inline std::string leave_line(const std::string& filmCfgName)
{
    return "endmovie; disconnect; host_framerate 0; exec " + filmCfgName + "\n";
}

// What it sends once the game is back at the main menu.
inline std::string play_line(const std::string& playName)
{
    return "playdemo " + playName + "\n";
}

enum class UiState { Unknown, MainMenu, Other };

// The screen the console text last said the game moved to, from its
// "ChangeGameUIState: A -> B" lines. Unknown when the text has none.
inline UiState last_ui_state(const std::string& text)
{
    static const std::string kChange = "ChangeGameUIState:";
    const std::size_t at = text.rfind(kChange);
    if (at == std::string::npos) {
        return UiState::Unknown;
    }
    std::size_t end = text.find_first_of("\r\n", at);
    if (end == std::string::npos) {
        end = text.size();
    }
    const std::string line = text.substr(at, end - at);
    const std::size_t arrow = line.rfind("->");
    if (arrow == std::string::npos) {
        return UiState::Unknown;
    }
    const std::string to = line.substr(arrow + 2);
    return to.find("CSGO_GAME_UI_STATE_MAINMENU") != std::string::npos ? UiState::MainMenu : UiState::Other;
}

enum class WaitEnd {
    AtMenu,    // the game said it is at the main menu: send playdemo
    TimedOut,  // it never said so in kReloadMostWait: send playdemo anyway
    GameGone,  // the game closed while waiting: start a fresh one
    Stopped,   // the player stopped the filming
};

inline const char* wait_end_name(WaitEnd end)
{
    switch (end) {
        case WaitEnd::AtMenu: return "at the main menu";
        case WaitEnd::TimedOut: return "no word of the main menu";
        case WaitEnd::GameGone: return "the game closed";
        case WaitEnd::Stopped: return "the filming was stopped";
    }
    return "?";
}

// What the wait needs from the outside, so it can be tried with a made-up
// clock and console.
struct WaitHooks {
    std::function<std::chrono::steady_clock::time_point()> now;
    std::function<void(std::chrono::milliseconds)> sleep;
    // What the console log gained since the last call (empty when nothing).
    std::function<std::string()> consoleNews;
    std::function<bool()> gameOpen;
    std::function<bool()> stopped;
};

// Waits after the leaving line was sent at `sentAt`. `before` is the screen
// the console last named before that line was sent: a game already at the
// main menu (the recording had ended) says nothing new, and needs only the
// least wait. Ready once at the main menu, at least kReloadLeastWait after
// `sentAt` and at least kReloadMenuSettle after the menu was first seen.
inline WaitEnd wait_for_main_menu(const WaitHooks& hooks, std::chrono::steady_clock::time_point sentAt, UiState before)
{
    UiState state = before;
    std::chrono::steady_clock::time_point menuSince = sentAt;
    bool menuSeenNow = false;
    // Only whole lines count. The game may be halfway through writing one
    // when the log is read ("... -> CSGO_GAME_UI_STA"): that part is kept
    // here and read with the rest of its line next time (review, 21 Dec).
    std::string partLine;
    for (;;) {
        if (hooks.stopped()) {
            return WaitEnd::Stopped;
        }
        if (!hooks.gameOpen()) {
            return WaitEnd::GameGone;
        }
        const auto now = hooks.now();
        partLine += hooks.consoleNews();
        const std::size_t lineEnd = partLine.find_last_of('\n');
        std::string news;
        if (lineEnd != std::string::npos) {
            news = partLine.substr(0, lineEnd + 1);
            partLine.erase(0, lineEnd + 1);
        }
        const UiState said = last_ui_state(news);
        if (said != UiState::Unknown) {
            if (said == UiState::MainMenu && state != UiState::MainMenu) {
                menuSince = now;
                menuSeenNow = true;
            }
            state = said;
        }
        const bool longEnough = now - sentAt >= kReloadLeastWait;
        const bool settled = !menuSeenNow || now - menuSince >= kReloadMenuSettle;
        if (state == UiState::MainMenu && longEnough && settled) {
            return WaitEnd::AtMenu;
        }
        if (now - sentAt >= kReloadMostWait) {
            return WaitEnd::TimedOut;
        }
        hooks.sleep(kReloadLook);
    }
}

}  // namespace montage_reload
}  // namespace cs
