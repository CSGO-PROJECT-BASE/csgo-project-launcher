// Starts the game with the right settings and watches it. The core; parts are
// in src/game_launch. What other files may use from here is listed in
// game_launch.hpp.

#include "game_launch/game_launch_internal.hpp"

#include "csgo_project/fps_share.hpp"
#include "csgo_project/names_when_aiming.hpp"
#include "csgo_project/warmup_routines.hpp"

namespace cs {

namespace {

// A fresh port for a game that is about to start.
static void new_game_client_port()
{
    gGameClientPort.store(random_game_client_port(gGameClientPort.load()));
}

}  // namespace

GameProcess::GameProcess() = default;

GameProcess::~GameProcess()
{
    // A join that is still waiting for the game to open, first: its thread
    // uses everything below.
    stop_delayed_join();
    // The mouse lock, which releases the mouse on its way out.
    stop_cursor_lock();

    // Closes our handle only. The game is not killed: a launcher closing must
    // not take the running game with it.
    close_handle();
}

void GameProcess::close_handle()
{
    std::lock_guard<std::recursive_mutex> lock(stateMutex_);
    if (processHandle_ != nullptr) {
        CloseHandle(processHandle_);
    }
    processHandle_ = nullptr;
    processId_ = 0;
}

// True while our game runs.
bool GameProcess::running()
{
    std::lock_guard<std::recursive_mutex> lock(stateMutex_);
    if (processHandle_ == nullptr) {
        return false;
    }
    DWORD exitCode = STILL_ACTIVE;
    if (GetExitCodeProcess(processHandle_, &exitCode) == 0) {
        close_handle();
        return false;
    }
    if (exitCode == STILL_ACTIVE) {
        // Round 2 review (22 Dec 2026): noted for the damaged files window,
        // which must only show for a game that never got going.
        if (!windowSeen_ && processId_ != 0 && find_game_window(processId_) != nullptr) {
            windowSeen_ = true;
        }
        return true;
    }
    // It ended by itself: noted for take_exit.
    {
        const long long nowSteady = std::chrono::duration_cast<std::chrono::seconds>(
                                        std::chrono::steady_clock::now().time_since_epoch())
                                        .count();
        lastExit_.exitedAt = static_cast<long long>(std::time(nullptr));
        lastExit_.ranSeconds = startedSteadySeconds_ > 0 ? std::max(0LL, nowSteady - startedSteadySeconds_) : 0;
        lastExit_.code = static_cast<unsigned long>(exitCode);
        lastExit_.launchedHere = startedSteadySeconds_ > 0;
        lastExit_.windowSeen = windowSeen_;
        exitPending_ = true;
    }
    close_handle();
    return false;
}

namespace {

std::wstring lower_wide(std::wstring value)
{
    for (wchar_t& character : value) {
        character = static_cast<wchar_t>(std::towlower(character));
    }
    return value;
}

// Whether a process's exe name (as the snapshot gives it) is the game: the
// new CSGO Project.exe, or the old csgo_runtime.exe from before the
// rename. Neither is ever anything else. csgo.exe is not checked by name:
// in a Steam-style install the launcher runs under it.
bool is_game_exe_name(const std::wstring& exeName)
{
    const std::wstring lower = lower_wide(exeName);
    return lower == lower_wide(kGameExeName) || lower == lower_wide(kOldGameExeName);
}

// The path of a process image as the kernel reports it, or empty when the
// process cannot be queried (a protected process, or one that exited between
// the snapshot and the query).
std::wstring process_image_path(HANDLE process)
{
    wchar_t buffer[MAX_PATH * 2]{};
    DWORD length = static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0]));
    if (QueryFullProcessImageNameW(process, 0, buffer, &length) == 0) {
        return std::wstring();
    }
    return std::wstring(buffer, length);
}

// Every process that is a copy of the configured game, opened with `access`
// (plus the query right this function needs itself). The launcher's own
// process is never in the list, whatever it is named.
std::vector<HANDLE> open_game_processes(const std::filesystem::path& executable, DWORD access)
{
    std::vector<HANDLE> handles;
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return handles;
    }

    const std::wstring wantedPath = lower_wide(executable.wstring());
    const std::wstring wantedName = lower_wide(executable.filename().wstring());
    const DWORD self = GetCurrentProcessId();

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
        if (entry.th32ProcessID == self) {
            continue;
        }
        const std::wstring name = lower_wide(entry.szExeFile);
        if (name != wantedName && !is_game_exe_name(name)) {
            continue;
        }
        const HANDLE process = OpenProcess(
            PROCESS_QUERY_LIMITED_INFORMATION | access,
            FALSE,
            entry.th32ProcessID);
        if (process == nullptr) {
            continue;
        }
        const std::wstring imagePath = lower_wide(process_image_path(process));
        // Matched by full path when the kernel will tell us one; by the
        // runtime's name alone when it will not, or when the name is the one
        // that can only be the game. A csgo.exe somewhere else on the machine
        // is not ours to close.
        const bool matches = imagePath.empty()
            ? is_game_exe_name(name)
            : (imagePath == wantedPath || is_game_exe_name(name));
        if (!matches) {
            CloseHandle(process);
            continue;
        }
        handles.push_back(process);
    }
    CloseHandle(snapshot);
    return handles;
}

// ---------------------------------------------------------------------------
// THE FAST GRAPHICS CARD (28 Sep 2026).
//
// A laptop with two graphics chips -- a small one built into the processor and
// a separate, much faster one -- runs a game on whichever Windows picks, and
// for a program it does not recognise that is often the small one. CS:GO on
// the built-in chip gets a fraction of the frames. Windows keeps a per-program
// choice for this (Settings, System, Display, Graphics), stored under the key
// below, and "GpuPreference=2;" means "high performance".
//
// Set ONLY when there is no choice there already: a player who picked a chip
// for the game themselves keeps it. On a PC with one graphics card Windows
// has nothing to choose between and ignores it.
// ---------------------------------------------------------------------------
void prefer_fast_graphics_card(const std::wstring& executable)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\DirectX\\UserGpuPreferences", 0, nullptr,
                        0, KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return;
    }
    DWORD type = 0;
    DWORD size = 0;
    const LONG existing = RegQueryValueExW(key, executable.c_str(), nullptr, &type, nullptr, &size);
    if (existing == ERROR_SUCCESS) {
        RegCloseKey(key);
        return;  // the player (or Windows) already chose; leave it alone
    }
    static const wchar_t kHighPerformance[] = L"GpuPreference=2;";
    if (RegSetValueExW(key, executable.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(kHighPerformance),
                       sizeof(kHighPerformance)) == ERROR_SUCCESS) {
        log_info("launch", "asked Windows to run the game on the high performance graphics card");
    }
    RegCloseKey(key);
}

// The name of whoever is signed in, for the launch config.
std::string signed_in_name(const ClientState& state)
{
    const PlayerProfile* player = state.current_player();
    return player == nullptr ? std::string() : player->username;
}

}  // namespace

// How much memory the game still has.
int GameProcess::free_memory_mb(const GameLaunchSettings& settings)
{
    const std::filesystem::path executable = std::filesystem::u8path(trim_copy(settings.executablePath));
    const std::vector<HANDLE> handles = open_game_processes(executable, PROCESS_QUERY_INFORMATION);
    int lowest = -1;
    for (const HANDLE process : handles) {
        // Only a 32-bit game has the 4 GB ceiling this is about.
        BOOL wow64 = FALSE;
        if (IsWow64Process(process, &wow64) && wow64) {
            unsigned long long freeBytes = 0;
            unsigned long long address = 0x10000ULL;
            const unsigned long long top = 0x100000000ULL;
            MEMORY_BASIC_INFORMATION info{};
            bool read = false;
            while (address < top &&
                   VirtualQueryEx(process, reinterpret_cast<LPCVOID>(static_cast<uintptr_t>(address)), &info,
                                  sizeof(info)) == sizeof(info)) {
                read = true;
                const unsigned long long base = reinterpret_cast<uintptr_t>(info.BaseAddress);
                const unsigned long long size = info.RegionSize;
                if (size == 0) {
                    break;
                }
                if (info.State == MEM_FREE) {
                    const unsigned long long end = base + size < top ? base + size : top;
                    if (end > address) {
                        freeBytes += end - (base > address ? base : address);
                    }
                }
                address = base + size;
            }
            if (read) {
                const int mb = static_cast<int>(freeBytes >> 20);
                if (lowest < 0 || mb < lowest) {
                    lowest = mb;
                }
            }
        }
        CloseHandle(process);
    }
    return lowest;
}

// Whether ANY copy of the configured game is open: the child, or a process whose
// image is `settings.executablePath` / is named CSGO Project.exe (or the old
// csgo_runtime.exe) (same match as close_running, never csgo.exe by name).
bool GameProcess::any_running(const GameLaunchSettings& settings)
{
    if (running()) {
        return true;
    }
    const std::filesystem::path executable = std::filesystem::u8path(trim_copy(settings.executablePath));

    // By NAME first, from the snapshot alone. The snapshot lists every
    // process on the machine whether or not this one may open it, so a game
    // running elevated -- which OpenProcess below would refuse -- is still
    // seen. CSGO Project.exe (or the old csgo_runtime.exe) can only be the game.
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot != INVALID_HANDLE_VALUE) {
        const DWORD self = GetCurrentProcessId();
        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
            if (entry.th32ProcessID != self && is_game_exe_name(entry.szExeFile)) {
                CloseHandle(snapshot);
                return true;
            }
        }
        CloseHandle(snapshot);
    }

    // Then by full path, for a configured executable under another name.
    // Query rights only: this asks, it does not act.
    if (executable.empty()) {
        return false;
    }
    const std::vector<HANDLE> found = open_game_processes(executable, 0);
    for (HANDLE process : found) {
        CloseHandle(process);
    }
    return !found.empty();
}

GameCloseResult GameProcess::close_running(const GameLaunchSettings& settings, DWORD timeoutMs)
{
    stop_delayed_join();
    return close_running_now(settings, timeoutMs);
}

GameCloseResult GameProcess::close_running_now(const GameLaunchSettings& settings, DWORD timeoutMs)
{
    // Serialised against launch() for the obvious reason: closing every copy
    // of the game while another worker is half way through starting one is a
    // race with no sensible outcome.
    std::lock_guard<std::mutex> closing(launchMutex_);


    GameCloseResult result;
    std::vector<HANDLE> victims;

    // The child this instance started, first. Its handle already carries
    // every right needed, and it is reaped here so the launch that follows is
    // not refused by running().
    //
    // THE LOCK IS HELD ONLY FOR THIS. Everything below -- the process
    // snapshot, TerminateProcess, and a wait that runs to timeoutMs -- touches
    // no member of this class, and holding stateMutex_ across it blocked the
    // window thread for the whole of the close.
    {
        std::lock_guard<std::recursive_mutex> lock(stateMutex_);
        if (running()) {
            victims.push_back(processHandle_);
            processHandle_ = nullptr;
            processId_ = 0;
        }
    }

    // Then everything else that is the game, by image. The child is in the
    // snapshot too when it is alive; it is skipped by id so it is not waited
    // on twice.
    const std::filesystem::path executable = std::filesystem::u8path(trim_copy(settings.executablePath));
    if (!executable.empty()) {
        for (HANDLE process : open_game_processes(executable, PROCESS_TERMINATE | SYNCHRONIZE)) {
            // Deduplicated by process id, with the id read ONCE and checked.
            // GetProcessId returns zero on failure, and the old comparison
            // treated two failures as a match -- so a handle it could not
            // identify was silently dropped from the kill list the moment any
            // other unidentifiable handle was already in it. The game it
            // belonged to would then survive the close, and the launch that
            // followed would be refused for a reason nothing explained.
            const DWORD candidateId = GetProcessId(process);
            bool duplicate = false;
            if (candidateId != 0) {
                for (HANDLE known : victims) {
                    if (GetProcessId(known) == candidateId) {
                        duplicate = true;
                        break;
                    }
                }
            }
            if (duplicate) {
                CloseHandle(process);
            } else {
                victims.push_back(process);
            }
        }
    }

    if (victims.empty()) {
        return result;
    }

    // ONE deadline for everything below, so asking nicely first does not make
    // the whole close any longer than the caller allowed.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);

    // ASKED TO QUIT FIRST (7 Oct 2026). A game that is ended by force never
    // tells Steam or the game server it has left: Steam finds out by itself a
    // little later, and that late news can land on the game the player has
    // just started again, which the server then kicks with "No Steam logon".
    // "quit" in the game's own console is the same as pressing Quit in its
    // menu, so it leaves properly. Only up to half the allowed time is spent
    // waiting for that (five seconds at most); a game that is frozen, or that
    // does not take the request, is ended by force exactly as before.
    {
        const DWORD politeMs = std::min<DWORD>(5000, timeoutMs / 2);
        const auto politeDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(politeMs);
        std::vector<HANDLE> asked;
        for (HANDLE process : victims) {
            const DWORD victimId = GetProcessId(process);
            if (victimId != 0
                && send_console_text(victimId, "quit\n", 1500) == ConsoleSend::Accepted) {
                debug_log("asked the running game (PID " + std::to_string(victimId) + ") to quit");
                asked.push_back(process);
            }
        }
        for (HANDLE process : asked) {
            const auto now = std::chrono::steady_clock::now();
            const DWORD remaining = now >= politeDeadline
                ? 0
                : static_cast<DWORD>(std::chrono::duration_cast<std::chrono::milliseconds>(politeDeadline - now).count());
            WaitForSingleObject(process, remaining);
        }
    }

    for (HANDLE process : victims) {
        if (WaitForSingleObject(process, 0) != WAIT_OBJECT_0) {
            debug_log("closing running game (PID " + std::to_string(GetProcessId(process)) + ") by force");
            TerminateProcess(process, 0);
        }
        ++result.closed;
    }

    // Wait for each in turn against the ONE deadline, so a game that takes a
    // while to tear down does not multiply the wait by the number of copies.
    // The process object is signalled only once the kernel has released it,
    // which is what matters: the next launch reads and rewrites files this
    // one had open.
    for (HANDLE process : victims) {
        const auto now = std::chrono::steady_clock::now();
        const DWORD remaining = now >= deadline
            ? 0
            : static_cast<DWORD>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        if (WaitForSingleObject(process, remaining) != WAIT_OBJECT_0) {
            result.allExited = false;
        }
        CloseHandle(process);
    }
    return result;
}

GameLaunchResult GameProcess::launch(const GameLaunchSettings& settings,
                                     ClientState& state,
                                     const std::string& extraArgs)
{
    GameLaunchExtras extras;
    extras.args = extraArgs;
    return launch(settings, state, extras);
}

GameLaunchResult GameProcess::launch(const GameLaunchSettings& settings,
                                     ClientState& state,
                                     const GameLaunchExtras& extras)
{
    // A game that is still opening for a match is left alone: stopping its
    // waiting join here would leave it at the menu with nobody to tell it
    // where to go.
    if (delayed_join_pending() && running()) {
        return {false, "The game is already starting for your match."};
    }
    // Too many items for the game to load (6 Dec 2026, kGameItemLimit in
    // client_state.hpp). Here, so it covers every way the game is started:
    // Start Game, a match, a casual server, a demo, a warm-up, a clip.
    {
        const std::size_t items = state.game_item_count();
        if (items > kGameItemLimit) {
            log_warn("launch", "launch refused: " + std::to_string(items) + " items is over the game's limit of "
                                   + std::to_string(kGameItemLimit));
            return {false, game_item_limit_refusal(items)};
        }
    }
    stop_delayed_join();
    return launch_now(settings, state, extras);
}

GameLaunchResult GameProcess::launch_now(const GameLaunchSettings& settings,
                                         ClientState& state,
                                         const GameLaunchExtras& extras)
{
    // One launch at a time. See launchMutex_'s comment for what two at once
    // did.
    std::lock_guard<std::mutex> launching(launchMutex_);

    stop_cursor_lock();

    DWORD alreadyRunning = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(stateMutex_);
        if (running()) {
            alreadyRunning = processId_;
        }
    }
    if (alreadyRunning != 0) {
        // Plain words (19 Nov 2026). Start Game no longer gets here: it shows
        // the open game instead (bridge game/launch). The PID stays in the log.
        log_warn("core", "launch refused: a game this launcher started is still open (PID "
                             + std::to_string(alreadyRunning) + ")");
        return {false, "The game is already open. Close it first, or give it a moment if it "
                       "is still loading."};
    }

    const std::filesystem::path executable = std::filesystem::u8path(trim_copy(settings.executablePath));
    std::error_code ignored;
    if (settings.executablePath.empty() || !std::filesystem::exists(executable, ignored)) {
        // Plain words (22 Dec 2026). "Game executable not found at: ." was
        // the most common failed start (647 in four weeks): the launcher
        // lives in the game folder, so an empty path means CS:GO
        // Project.exe is not next to it any more, nearly always removed by an
        // antivirus. The page matches the start of this sentence and offers
        // Check and fix files.
        log_warn("launch", "launch refused: the game file is missing (" +
                               (settings.executablePath.empty() ? std::string("not next to the launcher")
                                                                : settings.executablePath) + ")");
        return {false, "The game file CSGO Project.exe is missing from your game folder. An antivirus may "
                       "have removed it. Use Check and fix files in the installer to put it back."};
    }

    // A fresh network port for this game (9 Dec 2026, see game_client_port).
    new_game_client_port();
    log_info("core", "game network port for this start: " + game_client_port());
    std::wstring commandLine = L"\"" + executable.wstring() + L"\" ";
    commandLine += widen(settings.effective_args());
    commandLine += L" " + widen(settings.ui_commands());
    // Our own warm-up scripts in the game folder are put back to the ones
    // this launcher carries first (23 Dec 2026), so what an older launcher
    // left is not noted as changed game files. A few milliseconds; nothing
    // is written when they are current. A failure changes nothing else.
    try {
        const int refreshed = warmup::refresh_scripts(executable.parent_path() / "csgo");
        if (refreshed > 0) {
            log_info("core", "warm-up scripts in the game folder brought up to date: " + std::to_string(refreshed));
        }
    } catch (...) {
    }
    // The watermark's own files in the game (29 Sep 2026): the interface
    // changes and fonts, put in place or brought up to date here so players
    // never run anything themselves. Nothing is written when they are
    // already current. A failure does not stop the game; the watermark just
    // does not show.
    {
        const GameWatermarkResult watermarkFiles = ensure_game_watermark(executable.parent_path());
        if (!watermarkFiles.ok) {
            log_warn("core", "watermark files: " + watermarkFiles.message);
        } else if (watermarkFiles.changed) {
            log_info("core", "watermark files: " + watermarkFiles.message);
        }
    }
    clips::montage_camera_put_right(settings, any_running(settings));  // 29 Dec 2026: before this game can save newer settings
    // Local match recordings: the folder they go in, kept under its limit.
    if (settings.recordMatches) {
        prepare_match_recordings(executable.parent_path());
    }
    // The launch config file ui_commands() runs: the item floats and
    // watermark settings, the signed-in player's name.
    {
        const std::filesystem::path cfgPath = executable.parent_path() / "csgo" / "cfg"
                                              / (std::string(kLaunchCfgName) + ".cfg");
        std::string cfgText = settings.launch_cfg(signed_in_name(state));
        cfgText += names_when_aiming::start_line(executable.parent_path() / "csgo");
        std::ofstream cfg(cfgPath, std::ios::binary | std::ios::trunc);
        cfg.write(cfgText.data(), static_cast<std::streamsize>(cfgText.size()));
        cfg.close();
        if (!cfg) {
            log_warn("core", "could not write " + cfgPath.u8string() + "; the game was not started");
            return {false, "The launcher could not write a file the game needs (csgo\\cfg\\"
                               + std::string(kLaunchCfgName) + ".cfg in the game folder). Check"
                               "  the game folder is not "
                               "read-only and that your antivirus is not blocking the launcher, then "
                               "try again."};
        }
    }
    if (!extras.args.empty()) {
        commandLine += L" " + widen(extras.args);
    }

    prefer_fast_graphics_card(executable.wstring());

    // The exact string handed to CreateProcessW. When a launch option looks
    // like it was ignored, this line settles whether the launcher passed it
    // or the game rejected it - guessing about that cost a round trip once.
    debug_log("game launch command line: " + wide_to_utf8(commandLine));

    // The game reads inventory.txt as-is during startup, so everything in the
    // current inventory becomes known to its GC memory. Done BEFORE the process
    // exists rather than after: the acknowledgement rewrites the file, and a
    // rewrite that lands after the game has already opened it acknowledges a
    // file the game never read. Marshalled to the thread that owns ClientState
    // (4.2) -- this function runs on a bridge worker.
    if (stateThreadRunner_) {
        stateThreadRunner_([&state] { state.mark_gc_inventory_acknowledged(); });
    } else {
        state.mark_gc_inventory_acknowledged();
    }

    STARTUPINFOW startupInfo{};
    startupInfo.cb = sizeof(startupInfo);
    // A highlight clip being filmed (4 Oct 2026): the window is asked to open
    // without taking the keyboard from whatever the player is doing. The clip
    // maker then keeps it off the screen.
    if (extras.background) {
        startupInfo.dwFlags |= STARTF_USESHOWWINDOW;
        startupInfo.wShowWindow = SW_SHOWNOACTIVATE;
    }
    // Its own settings folder, for this game only. The game inherits this
    // process's environment, so the name is set just for the start and taken
    // away again straight after, and a normal game never sees it.
    const bool ownSettingsFolder = !extras.userLocalFolder.empty();
    if (ownSettingsFolder) {
        SetEnvironmentVariableW(L"USRLOCALCSGO", extras.userLocalFolder.wstring().c_str());
    }

    // OUR OWN MOVIE LAYERS (12 Dec 2026). Only a game started for montage
    // filming gets CS_MOVIE_FILMING=1, and only for this one start; the GC
    // (client_movie_layers.cpp) leaves its green screen and depth layers off
    // in any game without it. Every other start has it taken out first, so a
    // copy set on the PC by hand never reaches a game.
    SetEnvironmentVariableW(L"CS_MOVIE_FILMING", extras.movieFilming ? L"1" : nullptr);

    // FPS SHARING (23 Dec 2026, fps_share.cpp). CS_FPS_SHARE=1 only when the
    // host says this player said yes, and never for a filming start; every
    // other start has it taken out, like the filming name above.
    const bool fpsShare = fps_share::share_for_start(extras.movieFilming);
    SetEnvironmentVariableW(L"CS_FPS_SHARE", fpsShare ? L"1" : nullptr);

    // Every handle CreateProcessW hands back, owned.
    //
    // Closes the thread handle always, closes the process handle unless it has
    // been claimed, and resumes the game if nobody else got round to it.
    struct CreatedProcess {
        PROCESS_INFORMATION info{};
        bool resumed = false;
        bool claimed = false;

        ~CreatedProcess()
        {
            if (info.hThread != nullptr) {
                if (!resumed) {
                    ResumeThread(info.hThread);
                }
                CloseHandle(info.hThread);
            }
            if (claimed) {
                return;
            }
            if (info.hProcess != nullptr) {
                CloseHandle(info.hProcess);
            }
        }
    } created;

    const DWORD creationFlags = CREATE_SUSPENDED;

    const std::wstring workingDirectory = executable.parent_path().wstring();

    // THE GAME STARTS AT THE NORMAL USER LEVEL (11 Oct 2026), not at the
    // launcher's admin level. As admin, Windows kept every normal program away
    // from the game's window: Medal's F8, NVIDIA's Alt+F10 and Alt+Z and OBS's
    // hotkeys did nothing while the game was in front, and their overlays
    // could not be used. Who may read or write the game's memory does not
    // change; see csgo_project/game_level.hpp. Anything going wrong here
    // falls back to the old start below, so this can never stop a game.
    game_level::NormalLevelStart normalLevelStart;
    bool tryNormalLevel = false;
    if (settings.normalLevel) {
        std::string notReady;
        tryNormalLevel = normalLevelStart.prepare(notReady);
        if (!tryNormalLevel) {
            log_info("core", "the game starts at the launcher's level: " + notReady);
        }
    } else {
        log_info("core", "game_normal_level is 0 in the player config, so the game starts at "
                         "the launcher's level (admin); recording apps that are not run as "
                         "admin will not reach it");
    }

    BOOL createdOk = FALSE;
    DWORD createError = 0;
    if (tryNormalLevel) {
        createdOk = normalLevelStart.create(commandLine.data(), creationFlags,
                                            workingDirectory.c_str(),
                                            &startupInfo, &created.info);
        if (createdOk) {
            for (const std::string& note : normalLevelStart.notes()) {
                log_info("core", note);
            }
        } else {
            createError = GetLastError();
            log_warn("core", "the game could not be started at the normal level (Windows error "
                                 + std::to_string(createError)
                                 + "); starting it the old way, at the launcher's level");
            created.info = PROCESS_INFORMATION{};
        }
    }
    if (!createdOk) {
        createdOk = CreateProcessW(
            nullptr,
            commandLine.data(),
            nullptr,
            nullptr,
            FALSE,
            creationFlags,
            nullptr,
            workingDirectory.c_str(),
            &startupInfo,
            &created.info);
        createError = createdOk ? 0 : GetLastError();
    }
    if (createdOk) {
        // One line that says which it was, for when a player says their
        // hotkeys still do nothing.
        log_info("core", "the game is running at the "
                             + game_level::level_of(created.info.hProcess) + " level");
    }
    if (ownSettingsFolder) {
        SetEnvironmentVariableW(L"USRLOCALCSGO", nullptr);
    }
    SetEnvironmentVariableW(L"CS_MOVIE_FILMING", nullptr);
    SetEnvironmentVariableW(L"CS_FPS_SHARE", nullptr);
    if (createdOk) {
        fps_share::game_started();
    }
    if (!createdOk) {
        const DWORD errorCode = createError;
        return {false, "Launch failed from configured path (Win32 error " + std::to_string(errorCode) + ")."};
    }

    // And now it runs.
    //
    // ResumeThread's failure is CHECKED, which it was not before. A launch
    // that reported success while leaving the game suspended is the worst
    // shape this function can return in: the player sees "Controller started"
    // and then nothing at all, forever, with no error anywhere to explain it.
    if (!created.resumed) {
        if (ResumeThread(created.info.hThread) == static_cast<DWORD>(-1)) {
            const DWORD errorCode = GetLastError();
            TerminateProcess(created.info.hProcess, 1);
            created.resumed = true;  // nothing left to resume
            return {false, "The game was created but could not be started (Win32 error "
                        + std::to_string(errorCode) + ")."};
        }
        created.resumed = true;
    }

    const DWORD launchedId = created.info.dwProcessId;

    // Never put into efficiency mode, and keeps its timer precision, even
    // while its window is not in front. See csgo_project/power_qos.hpp.
    if (power::never_throttle_process(created.info.hProcess)) {
        log_info("launch", "the game is exempt from Windows power throttling");
    }

    {
        std::lock_guard<std::recursive_mutex> lock(stateMutex_);
        processHandle_ = created.info.hProcess;
        processId_ = launchedId;
        backgroundGame_ = extras.background;
        created.claimed = true;
        startedSteadySeconds_ = std::chrono::duration_cast<std::chrono::seconds>(
                                    std::chrono::steady_clock::now().time_since_epoch())
                                    .count();
        windowSeen_ = false;
        recordWatchCheckedAt_ = 0;
        recordWatchStoppedAt_ = 0;
        recordWatchDumpAskedAt_ = 0;
        recordWatchStops_ = 0;
        recordWatchSeen_ = false;
        recordWatchFrom_ = 0;
    }

    // Started whatever the setting says: it re-reads the setting as it runs,
    // so turning it on or off in Settings takes effect without a restart.
    // Not for a clip being filmed out of sight: its window is off the screen,
    // and the mouse must never be held inside it.
    if (!extras.background) {
        start_cursor_lock();
        // If a filming game was ever closed while Windows had it silenced,
        // this game's sound is turned back on (clip_maker.hpp).
        clips::game_started(static_cast<unsigned long>(launchedId), executable.parent_path());
    }

    return {true, "Controller started (PID " + std::to_string(launchedId) + ") using " + settings.executablePath + "."};
}

}  // namespace cs
