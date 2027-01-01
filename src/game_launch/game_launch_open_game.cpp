// ---------------------------------------------------------------------------
// Talking to a game that is already open: joining a server, changing settings, bringing it to the front.
//
// Split out of game_launch.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "game_launch_internal.hpp"

namespace cs {

bool game_path_ready_for_launch(const GameLaunchSettings& settings, std::string& problem)
{
    // The launcher finds the game beside itself, so no path means the file is
    // not there either. The same words a failed start uses (23 Dec 2026), so
    // the page knows them and offers Check and fix files.
    static const char* const kMissing =
        "The game file CSGO Project.exe is missing from your game folder. An antivirus may "
        "have removed it. Use Check and fix files in the installer to put it back.";
    const std::string path = trim_copy(settings.executablePath);
    if (path.empty()) {
        problem = kMissing;
        return false;
    }
    std::error_code ignored;
    // u8path: the saved path is UTF-8. std::filesystem::path(std::string) reads
    // it in the PC's own code page instead, so a game folder with any letter
    // outside plain English was "not found" (10 Nov 2026 sweep).
    if (!std::filesystem::exists(std::filesystem::u8path(path), ignored)) {
        problem = kMissing;
        return false;
    }
    problem.clear();
    return true;
}

namespace {

// Set once a game has answered that it does not take console text from the
// launcher. See GameProcess::open_game_join_works.
std::atomic<bool> g_openGameJoinRefused{false};

// How long a freshly started game must have been answering, without a pause,
// before it is told to join. Counted only while it answers (10 Oct 2026): on a
// slow PC the window is there long before the game has finished loading.
constexpr DWORD kMenuSettleMs = 20000; // 20 seconds from 10 Oct 2026 (was 10)

// How long the waiting join keeps trying a game that is still loading before
// it gives up, counted from when the game's window appeared. A Connect press
// on a game open for less than this waits for it too, rather than closing it.
constexpr DWORD kJoinGiveUpMs = 240000;

// How long one "are you there?" to the game's window may take. A game busy
// loading does not answer inside it.
constexpr DWORD kWindowPingMs = 1000;

// True when the game's window answered an empty message in `timeoutMs`, so
// the game is running its menu rather than busy loading. An empty message
// does nothing in the game.
bool game_window_answers(HWND window, DWORD timeoutMs)
{
    DWORD_PTR answer = 0;
    return SendMessageTimeoutA(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, timeoutMs, &answer) != 0;
}

// Whether `address` is nothing but a server address. It goes into the game's
// console, where a semicolon or a new line would start a second command.
bool is_plain_server_address(const std::string& address)
{
    if (address.empty() || address.size() > 128) {
        return false;
    }
    for (const char c : address) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || c == '.' || c == ':' || c == '-' || c == '_' || c == '[' || c == ']';
        if (!ok) {
            return false;
        }
    }
    return true;
}

}  // namespace

GameJoinResult GameProcess::join_in_running_game(const std::string& address, DWORD timeoutMs)
{
    stop_delayed_join();
    return join_in_running_game_now(address, timeoutMs);
}

bool GameProcess::open_game_join_works()
{
    return !g_openGameJoinRefused.load();
}

// THE WAITING JOIN (join_when_settled). delayedJoinControl_ is held to start or
// stop the thread, so two bridge workers can never join the same thread; the
// thread itself never takes it.
void GameProcess::stop_delayed_join()
{
    std::lock_guard<std::mutex> control(delayedJoinControl_);
    if (!delayedJoinThread_.joinable()) {
        return;
    }
    if (delayedJoinThread_.get_id() == std::this_thread::get_id()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(delayedJoinMutex_);
        delayedJoinStop_ = true;
    }
    delayedJoinWake_.notify_all();
    delayedJoinThread_.join();
    delayedJoinThread_ = std::thread();
}

// For a game that was started a moment ago WITHOUT a server on its start-up
// line: waits for it to open, waits until it has settled at the menu (its window
// answering without a pause for twenty seconds), then tells it to join `address`
// (7 Oct 2026; settled rather than a fixed ten seconds from 10 Oct 2026).
void GameProcess::join_when_settled(const GameLaunchSettings& settings, ClientState& state,
                                    const std::string& address, int giveUpSeconds)
{
    stop_delayed_join();
    std::lock_guard<std::mutex> control(delayedJoinControl_);
    if (delayedJoinThread_.joinable()) {
        // Another worker started one in the gap. One is enough.
        return;
    }
    {
        std::lock_guard<std::mutex> lock(delayedJoinMutex_);
        delayedJoinStop_ = false;
    }
    delayedJoinPending_ = true;
    ClientState* statePointer = &state;
    // Caught for the same reason as the watchdog: an exception leaving a
    // std::thread closes the launcher.
    delayedJoinThread_ = std::thread([this, settings, statePointer, address, giveUpSeconds] {
        try {
            run_delayed_join(settings, statePointer, address, giveUpSeconds);
        } catch (const std::exception& exception) {
            log_warn("launch", std::string("the waiting join stopped: ") + exception.what());
        } catch (...) {
            log_warn("launch", "the waiting join stopped on an unexpected error");
        }
        delayedJoinPending_ = false;
    });
}

void GameProcess::run_delayed_join(GameLaunchSettings settings, ClientState* state, std::string address,
                                   int giveUpSeconds)
{
    // True when this wait was told to stop.
    const auto stopped_after = [this](std::chrono::milliseconds duration) {
        std::unique_lock<std::mutex> lock(delayedJoinMutex_);
        return delayedJoinWake_.wait_for(lock, duration, [this] { return delayedJoinStop_; });
    };

    DWORD gameId = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(stateMutex_);
        gameId = processId_;
    }

    // 1. The game's window. A slow PC can take a while to show one.
    const auto windowDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    while (find_game_window(gameId) == nullptr) {
        if (!running()) {
            log_info("launch", "the game closed before it could be told to join the match");
            return;
        }
        if (std::chrono::steady_clock::now() >= windowDeadline) {
            log_warn("launch", "the game showed no window in two minutes, so it was not told to "
                               "join the match");
            return;
        }
        if (stopped_after(std::chrono::milliseconds(250))) {
            return;
        }
    }

    const auto windowSeenAt = std::chrono::steady_clock::now();
    // An already-open busy game gets its own, shorter, wait (see the header).
    const auto giveUpAt = windowSeenAt + (giveUpSeconds > 0
                                              ? std::chrono::milliseconds(static_cast<long long>(giveUpSeconds) * 1000)
                                              : std::chrono::milliseconds(kJoinGiveUpMs));
    const auto seconds_since_window = [windowSeenAt]() {
        return static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(
                                          std::chrono::steady_clock::now() - windowSeenAt)
                                          .count());
    };

    // 2. SETTLED AT THE MENU, NOT JUST OPEN (10 Oct 2026). The game must have
    //    been answering for twenty seconds without a pause: long enough for Steam
    //    to have caught up with it, and proof it is no longer loading. Before,
    //    this was ten seconds from the window appearing, and on a slow PC the
    //    game was still loading then -- it either took the instruction too
    //    early and never joined, or did not answer at all and was never told
    //    (10 Oct 2026, a player whose game loaded for over a minute).
    //    Returns false when the wait was stopped or the game closed.
    const auto wait_until_settled = [&]() -> bool {
        auto steadySince = std::chrono::steady_clock::now();
        for (;;) {
            if (!running()) {
                log_info("launch", "the game closed before it could be told to join the match");
                return false;
            }
            const auto now = std::chrono::steady_clock::now();
            if (now - steadySince >= std::chrono::milliseconds(kMenuSettleMs)) {
                return true;
            }
            if (now >= giveUpAt) {
                // Never settled. Asked anyway: the worst it can do is not answer.
                return true;
            }
            const HWND window = find_game_window(gameId);
            if (window == nullptr || !game_window_answers(window, kWindowPingMs)) {
                steadySince = std::chrono::steady_clock::now();
            }
            if (stopped_after(std::chrono::milliseconds(500))) {
                return false;
            }
        }
    };

    // 3. Told to join. A game still too busy to answer is waited for and asked
    //    again, until four minutes after its window appeared.
    bool saidBusy = false;
    GameJoinResult joined;
    for (;;) {
        if (!wait_until_settled()) {
            return;
        }
        joined = join_in_running_game_now(address, 15000);
        if (joined.joined) {
            log_info("launch", "the game was told to join the match once it had settled at the menu ("
                                   + std::to_string(seconds_since_window())
                                   + " seconds after its window appeared)");
            return;
        }
        if (joined.refused) {
            break;
        }
        if (!joined.busy || std::chrono::steady_clock::now() >= giveUpAt) {
            if (joined.busy && giveUpSeconds > 0) {
                // 25 Oct 2026: an already-open game that has not answered
                // for the whole wait is frozen. Started again (step 4) so the
                // player still reaches the match inside its connect window.
                log_warn("launch", "the open game did not answer for " + std::to_string(giveUpSeconds)
                                       + " seconds; closing it and starting it again to join the match");
                break;
            }
            log_warn("launch", "the game could not be told to join the match (" + joined.why
                                   + "); pressing Connect again tries once more");
            return;
        }
        if (!saidBusy) {
            log_info("launch", "the game was still too busy to answer when it was told to join "
                               "the match; waiting for it to settle and asking again");
            saidBusy = true;
        }
    }

    // 4. This game does not take instructions at all, or (25 Oct 2026) an
    //    already-open game stayed frozen for its whole wait. The old way:
    //    closed, and started again with the server on the start-up line.
    if (joined.refused) {
        log_warn("launch", "the game does not take a join instruction from the launcher; starting "
                           "it again with the server on its start-up line");
    }
    const GameCloseResult closed = close_running_now(settings, 15000);
    if (!closed.allExited) {
        log_warn("launch", "the game did not close, so it was not started again; press Connect");
        return;
    }
    GameLaunchExtras extras;
    extras.args = join_record_args() + "+connect " + address;
    const GameLaunchResult again = launch_now(settings, *state, extras);
    if (!again.success) {
        log_warn("launch", "starting the game again failed: " + again.message);
    }
}

GameJoinResult GameProcess::join_in_running_game_now(const std::string& address, DWORD timeoutMs)
{
    // Not while a launch or a close is half way through.
    std::lock_guard<std::mutex> joining(launchMutex_);

    GameJoinResult result;
    if (!is_plain_server_address(address)) {
        result.why = "the server address had characters a server address never has";
        return result;
    }

    DWORD gameId = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(stateMutex_);
        if (!running()) {
            result.why = "no game started by this launcher is open";
            return result;
        }
        if (backgroundGame_) {
            result.why = "the open game is filming a highlight clip";
            return result;
        }
        gameId = processId_;
        if (startedSteadySeconds_ > 0) {
            result.gameOpenSeconds =
                std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count()
                - startedSteadySeconds_;
        }
    }

    // 11 Oct 2026: the match recording is asked for in the same breath as
    // the join, so it starts the moment the game is in (set_match_recording).
    std::string recordingName;
    const std::string joinText = join_console_text(address, recordingName);

    // A game started a moment ago may not have its window yet, and one that
    // is loading answers slowly. Tried until the time allowed runs out.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    HWND window = nullptr;
    ConsoleSend sent = ConsoleSend::NoWindow;
    for (;;) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            break;
        }
        const DWORD remaining = static_cast<DWORD>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        sent = send_console_text(gameId, joinText, remaining, &window);
        if (sent != ConsoleSend::NoWindow) {
            break;
        }
        if (!running()) {
            result.why = "the game closed while it was being asked to join";
            return result;
        }
        Sleep(250);
    }

    switch (sent) {
    case ConsoleSend::Accepted:
        break;
    case ConsoleSend::NoWindow:
        result.why = "the open game had no window to ask";
        return result;
    case ConsoleSend::Refused:
        result.why = "the open game did not take the instruction";
        result.refused = true;
        g_openGameJoinRefused = true;
        return result;
    case ConsoleSend::NoAnswer:
        result.why = "the open game did not answer in time (Windows error "
                     + std::to_string(GetLastError()) + ")";
        result.busy = true;
        return result;
    }

    // In front of the launcher, so the player sees it joining. Allowed
    // because the player has just clicked in the launcher, which makes this
    // the program Windows lets hand the front over.
    if (window != nullptr) {
        if (IsIconic(window)) {
            ShowWindow(window, SW_RESTORE);
        }
        SetForegroundWindow(window);
    }

    debug_log("the open game (PID " + std::to_string(gameId) + ") was told to join " + address);
    if (!recordingName.empty()) {
        // The watch counts from now: the recording only becomes a file once
        // the game is in the match.
        {
            std::lock_guard<std::recursive_mutex> lock(stateMutex_);
            recordWatchFrom_ = std::chrono::duration_cast<std::chrono::seconds>(
                                   std::chrono::steady_clock::now().time_since_epoch())
                                   .count();
            recordWatchCheckedAt_ = 0;
            recordWatchStoppedAt_ = 0;
            recordWatchDumpAskedAt_ = 0;
            recordWatchStops_ = 0;
            recordWatchSeen_ = false;
        }
        log_info("core", "match recordings: " + recordingName.substr(recordingName.find('/') + 1) +
                             ".dem was asked for together with the join, so it begins the moment the game "
                             "is in the match");
    }
    result.joined = true;
    return result;
}

const char* settings_applied_name(GameSettingsApplied applied)
{
    switch (applied) {
    case GameSettingsApplied::Now:
        return "now";
    case GameSettingsApplied::RestartNeeded:
        return "restart";
    case GameSettingsApplied::NextStart:
        break;
    }
    return "next";
}

// Hands the in-game switches from Settings (floats, buy menu, watermark, match
// recordings) to a game that is already open (12 Oct 2026). WHY.
GameSettingsApplied GameProcess::apply_settings_to_open_game(const GameLaunchSettings& settings,
                                                             const std::string& utf8Name)
{
    DWORD gameId = 0;
    bool filming = false;
    {
        std::lock_guard<std::recursive_mutex> lock(stateMutex_);
        if (running()) {
            gameId = processId_;
            filming = backgroundGame_;
        }
    }
    // A highlight clip is being filmed out of sight. The player's own game
    // cannot be open beside it, so the change waits for the next start, and
    // the filming copy keeps the settings the clip maker gave it.
    if (filming) {
        return GameSettingsApplied::NextStart;
    }
    if (gameId == 0) {
        // Not a game this launcher is watching, but a game is open: started
        // by hand, or left over from before the launcher was restarted. It
        // cannot be told, so only a fresh start from the launcher brings the
        // change in.
        return any_running(settings) ? GameSettingsApplied::RestartNeeded : GameSettingsApplied::NextStart;
    }

    // The launch file's own lines, so the open game ends up exactly as a
    // fresh start would leave it. Comment lines are left out.
    const std::string cfg = settings.launch_cfg(utf8Name);
    std::string text;
    for (std::size_t start = 0; start < cfg.size();) {
        std::size_t end = cfg.find('\n', start);
        if (end == std::string::npos) {
            end = cfg.size();
        }
        const std::string line = cfg.substr(start, end - start);
        if (!line.empty() && line.rfind("//", 0) != 0) {
            text += line + "\n";
        }
        start = end + 1;
    }

    // The file on disk follows too, so it says what the open game has.
    const std::filesystem::path executable = std::filesystem::u8path(trim_copy(settings.executablePath));
    if (!settings.executablePath.empty()) {
        const std::filesystem::path cfgPath = executable.parent_path() / "csgo" / "cfg"
                                              / (std::string(kLaunchCfgName) + ".cfg");
        std::ofstream file(cfgPath, std::ios::binary | std::ios::trunc);
        file.write(cfg.data(), static_cast<std::streamsize>(cfg.size()));
        file.close();
        // Recordings switched on mid-session need their folder for the next match.
        if (settings.recordMatches) {
            prepare_match_recordings(executable.parent_path());
        }
    }

    const ConsoleSend sent = send_console_text(gameId, text, 2000);
    if (sent == ConsoleSend::Accepted) {
        log_info("core", "settings: the open game was given the new in-game settings straight away");
        return GameSettingsApplied::Now;
    }
    const char* why = sent == ConsoleSend::NoWindow ? "it has no window yet"
                    : sent == ConsoleSend::Refused  ? "it did not take the instruction"
                                                    : "it did not answer in time";
    log_warn("core", std::string("settings: the open game could not be given the new in-game settings (")
                         + why + "); they apply from its next start");
    return GameSettingsApplied::RestartNeeded;
}

// Types `text` into the console of the game this launcher started and is still
// watching (10 Nov 2026, the Demos page's Watch: "playdemo ..."). The same
// window message a join uses; nothing is injected.
std::string GameProcess::send_to_open_game(const std::string& text, DWORD timeoutMs)
{
    DWORD gameId = 0;
    bool filming = false;
    {
        std::lock_guard<std::recursive_mutex> lock(stateMutex_);
        if (running()) {
            gameId = processId_;
            filming = backgroundGame_;
        }
    }
    if (filming) {
        return "filming";
    }
    if (gameId == 0) {
        return "none";
    }
    const ConsoleSend sent = send_console_text(gameId, text, timeoutMs);
    if (sent == ConsoleSend::Accepted) {
        return "sent";
    }
    log_warn("core", std::string("game: the open game did not take a console line from the launcher (")
                         + (sent == ConsoleSend::NoWindow ? "no window yet"
                            : sent == ConsoleSend::Refused ? "refused" : "no answer") + ")");
    return "unreachable";
}

// Brings the open game to the front.
GameProcess::OpenGame GameProcess::show_open_game(bool bringForward)
{
    OpenGame found;
    DWORD gameId = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(stateMutex_);
        if (!running()) {
            return found;
        }
        found.open = true;
        found.filming = backgroundGame_;
        gameId = processId_;
        if (startedSteadySeconds_ > 0) {
            found.openSeconds = std::max<long long>(
                0, std::chrono::duration_cast<std::chrono::seconds>(
                       std::chrono::steady_clock::now().time_since_epoch())
                           .count()
                       - startedSteadySeconds_);
        }
    }
    if (found.filming || gameId == 0) {
        return found;
    }
    const HWND window = find_game_window(gameId);
    found.hasWindow = window != nullptr;
    // In front of the launcher. Allowed because the player has just clicked
    // in the launcher, as in join_in_running_game_now.
    if (bringForward && window != nullptr) {
        if (IsIconic(window)) {
            ShowWindow(window, SW_RESTORE);
        }
        SetForegroundWindow(window);
    }
    return found;
}

}  // namespace cs
