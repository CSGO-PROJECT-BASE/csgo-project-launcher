// ---------------------------------------------------------------------------
// Keeping the mouse inside the game window.
//
// Split out of game_launch.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "game_launch_internal.hpp"

namespace cs {

void GameProcess::start_cursor_lock()
{
    stop_cursor_lock();
    {
        std::lock_guard<std::mutex> lock(cursorMutex_);
        cursorStop_ = false;
    }
    cursorThread_ = std::thread([this] { run_cursor_lock(); });
}

void GameProcess::stop_cursor_lock()
{
    if (!cursorThread_.joinable()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(cursorMutex_);
        cursorStop_ = true;
    }
    cursorWake_.notify_all();
    cursorThread_.join();
    cursorThread_ = std::thread();
}

// Keeps the mouse on the game's screen while it plays, and lets go when it
// should.
void GameProcess::run_cursor_lock()
{
    using Clock = std::chrono::steady_clock;
    bool enabled = GameLaunchSettings::load().lockCursor;
    auto lastSettingCheck = Clock::now();
    auto lastRunningCheck = Clock::now();
    bool clipped = false;
    RECT applied{};

    // Lets go of the mouse, but only if the lock in force is still the one
    // this put on. If the game or anything else has set its own since, that
    // is theirs and is left alone.
    const auto release = [&clipped, &applied]() {
        if (!clipped) {
            return;
        }
        RECT current{};
        if (GetClipCursor(&current) && EqualRect(&current, &applied)) {
            ClipCursor(nullptr);
        }
        clipped = false;
    };

    for (;;) {
        {
            std::unique_lock<std::mutex> lock(cursorMutex_);
            // Twenty times a second: fast enough that the mouse cannot get
            // across to another screen between two checks. With the setting
            // switched off there is nothing to hold, so once a second is
            // enough to notice the switch coming back on or the game closing.
            const auto pause = std::chrono::milliseconds((enabled || clipped) ? 50 : 1000);
            if (cursorWake_.wait_for(lock, pause, [this] { return cursorStop_; })) {
                break;
            }
        }
        CS_ZONE("launcher.cursor.Tick"); // profiling build only (after the wait)
        const auto now = Clock::now();

        // The setting, re-read now and then so the Settings switch applies to
        // a game that is already running.
        if (now - lastSettingCheck >= std::chrono::seconds(2)) {
            enabled = GameLaunchSettings::load().lockCursor;
            lastSettingCheck = now;
        }
        if (now - lastRunningCheck >= std::chrono::seconds(1)) {
            lastRunningCheck = now;
            if (!running()) {
                break;
            }
        }

        const DWORD gameId = process_id();
        const HWND foreground = GetForegroundWindow();
        DWORD foregroundId = 0;
        if (foreground != nullptr) {
            GetWindowThreadProcessId(foreground, &foregroundId);
        }

        // Only while the game is the active window and not minimised. The
        // moment the player Alt+Tabs, presses the Windows key or anything else
        // takes the foreground, the mouse is free again.
        bool want = enabled && gameId != 0 && foreground != nullptr && foregroundId == gameId
            && !IsIconic(foreground);

        RECT area{};
        if (want) {
            RECT client{};
            POINT topLeft{};
            POINT bottomRight{};
            if (GetClientRect(foreground, &client) && client.right > client.left
                && client.bottom > client.top) {
                topLeft = {client.left, client.top};
                bottomRight = {client.right, client.bottom};
                ClientToScreen(foreground, &topLeft);
                ClientToScreen(foreground, &bottomRight);
                area = {topLeft.x, topLeft.y, bottomRight.x, bottomRight.y};
            } else {
                want = false;
            }
        }

        if (!want) {
            release();
            continue;
        }

        // Already kept inside the game's area -- by this or by the game
        // itself, which clips tighter while aiming -- then nothing to do.
        // Otherwise the game's area is enforced.
        RECT current{};
        const bool haveCurrent = GetClipCursor(&current) != 0;
        const bool inside = haveCurrent && current.left >= area.left && current.top >= area.top
            && current.right <= area.right && current.bottom <= area.bottom;
        if (!inside) {
            if (ClipCursor(&area)) {
                clipped = true;
                applied = area;
            }
        }
    }
    release();
}

}  // namespace cs
