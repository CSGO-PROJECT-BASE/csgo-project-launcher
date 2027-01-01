#pragma once

// ---------------------------------------------------------------------------
// Constants and small helpers shared by game_launch.cpp and the files in
// src/game_launch. Not for anyone else to include.
//
// Split out of game_launch.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "csgo_project/game_launch.hpp"
#include "csgo_project/clip_maker.hpp"
#include "csgo_project/profile.hpp" // Tracy zones, profiling build only (CS_TRACY)

#include <fstream>
#include <mutex>

#include "csgo_project/json.hpp"
#include "csgo_project/game_watermark.hpp"
#include "csgo_project/game_level.hpp"
#include "csgo_project/host_runtime.hpp"
#include "csgo_project/launcher_log.hpp"
#include "csgo_project/demo_list.hpp"
#include "csgo_project/power_qos.hpp"

#include "csgo_project/client_state.hpp"

#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <random>
#include <string>
#include <chrono>
#include <ctime>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <system_error>
#include <cwctype>
#include <sstream>
#include <vector>

namespace cs {

// In game_launch_recordings.cpp.
void prepare_match_recordings(const std::filesystem::path& gameRoot);
namespace game_launch_detail {

// The port the game listens on for the server's answers (9 Dec 2026).
// CS:GO's own default is 27005, and some Russian internet providers block
// incoming game traffic to exactly that port: the server answered but the
// answers never arrived, so the game sat on "Retrying" forever. A Russian
// player found this and fixed it himself with clientport in autoexec.cfg.
// His full report (9 Dec 2026) also found that a port he had already played
// a game on stopped getting answers for a while afterwards, so the next join
// from it hung the same way, and a fresh port worked straight away. So the
// launcher no longer uses one fixed port: every game start gets a new one,
// picked at random between 30000 and 39999 and never the same as the last.
// If another program already has it, the game moves up to the next free one
// by itself. Nobody else is affected by which port the game listens on. A
// player who sets their own clientport in the launch options keeps theirs.
inline std::atomic<int> gGameClientPort{0};

inline int random_game_client_port(int avoid)
{
    static std::mt19937 rng{std::random_device{}()
                            ^ static_cast<std::uint32_t>(std::time(nullptr))};
    std::uniform_int_distribution<int> pick(30000, 39999);
    int port = pick(rng);
    while (port == avoid) {
        port = pick(rng);
    }
    return port;
}

// The port for the game that is open, or about to be. The same number every
// time until the next game start, so the start-up line, the launch config
// file and settings sent to an open game all agree.
inline std::string game_client_port()
{
    int port = gGameClientPort.load();
    if (port == 0) {
        port = random_game_client_port(0);
        gGameClientPort.store(port);
    }
    return std::to_string(port);
}

// ---------------------------------------------------------------------------
// Talking to a game that is already open (7 Oct 2026).
//
// The game's main window (class "Valve001") takes console text from another
// program: a WM_COPYDATA message whose dwData is 0 and whose data is the
// text, ending in a new line. It is how the game's original launcher handed a
// "connect" to a copy that was already running. The window answers 1 when it
// took the text; anything else means it did not, and the caller must not
// assume the command ran.
// ---------------------------------------------------------------------------

struct GameWindowSearch {
    DWORD processId = 0;
    HWND found = nullptr;
};

inline BOOL __stdcall find_game_window_callback(HWND window, LPARAM parameter)
{
    GameWindowSearch* search = reinterpret_cast<GameWindowSearch*>(parameter);
    DWORD owner = 0;
    GetWindowThreadProcessId(window, &owner);
    if (owner != search->processId) {
        return TRUE;
    }
    char className[32]{};
    if (GetClassNameA(window, className, static_cast<int>(sizeof(className))) > 0
        && std::string(className) == "Valve001") {
        search->found = window;
        return FALSE;
    }
    return TRUE;
}

// The game window of process `processId`, or null while it has none.
inline HWND find_game_window(DWORD processId)
{
    GameWindowSearch search;
    search.processId = processId;
    EnumWindows(&find_game_window_callback, reinterpret_cast<LPARAM>(&search));
    return search.found;
}

enum class ConsoleSend {
    Accepted,   // the game took the text
    NoWindow,   // the game has no window (yet)
    Refused,    // the window answered, but not with "taken"
    NoAnswer,   // the window did not answer in time, or Windows blocked it
};

// Hands `text` to the console of the game in process `processId`.
// Blocking, up to `timeoutMs`.
inline ConsoleSend send_console_text(DWORD processId, const std::string& text, DWORD timeoutMs,
                              HWND* windowOut = nullptr)
{
    const HWND window = find_game_window(processId);
    if (windowOut != nullptr) {
        *windowOut = window;
    }
    if (window == nullptr) {
        return ConsoleSend::NoWindow;
    }
    // A copy the message can point at for as long as the call lasts. Windows
    // carries the bytes across to the game itself.
    std::string buffer = text;
    COPYDATASTRUCT data{};
    data.dwData = 0;
    data.cbData = static_cast<DWORD>(buffer.size() + 1);
    data.lpData = buffer.data();
    DWORD_PTR answer = 0;
    const LRESULT sent = SendMessageTimeoutA(window, WM_COPYDATA, 0,
                                             reinterpret_cast<LPARAM>(&data),
                                             SMTO_NORMAL, timeoutMs, &answer);
    if (sent == 0) {
        return ConsoleSend::NoAnswer;
    }
    return answer != 0 ? ConsoleSend::Accepted : ConsoleSend::Refused;
}

}  // namespace game_launch_detail

using namespace game_launch_detail;

}  // namespace cs
