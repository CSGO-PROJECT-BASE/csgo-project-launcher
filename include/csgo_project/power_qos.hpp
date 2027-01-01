#pragma once

// ---------------------------------------------------------------------------
// Windows' power and scheduling hints (28 Sep 2026).
//
// Windows 10 and 11 can run a process or a thread in "efficiency mode"
// (EcoQoS): lower clock speed, and on processors with performance and
// efficiency cores (Intel 12th generation and later), the efficiency cores.
// Used two ways here, both to give the game more of the PC without taking
// anything from the player's other programs:
//
//   * The game is told NEVER to be put into efficiency mode, and to keep its
//     timer precision, even while its window is not in front -- on a second
//     screen, say, or while the player alt-tabs to check something.
//
// Only our own processes and threads are ever changed. The functions are
// looked up at run time, so on a Windows that does not have them each call
// simply returns false and nothing else happens.
// ---------------------------------------------------------------------------

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace cs {
namespace power {

// The structure both calls take, spelled out here so this does not depend on
// which Windows SDK a build uses.
struct ThrottlingState {
    ULONG version;
    ULONG controlMask;
    ULONG stateMask;
};

constexpr ULONG kThrottlingVersion = 1;
constexpr ULONG kExecutionSpeed = 0x1;         // efficiency mode
constexpr ULONG kIgnoreTimerResolution = 0x4;  // Windows 11: timer precision
constexpr int kProcessPowerThrottling = 4;     // PROCESS_INFORMATION_CLASS
constexpr int kThreadPowerThrottling = 3;      // THREAD_INFORMATION_CLASS

inline bool set_process_throttling(HANDLE process, ULONG control, ULONG state)
{
    using Fn = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD);
    static const Fn fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetProcessInformation")));
    if (fn == nullptr || process == nullptr) {
        return false;
    }
    ThrottlingState value{kThrottlingVersion, control, state};
    return fn(process, kProcessPowerThrottling, &value, sizeof(value)) != FALSE;
}

inline bool set_thread_throttling(HANDLE thread, ULONG control, ULONG state)
{
    using Fn = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD);
    static const Fn fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadInformation")));
    if (fn == nullptr || thread == nullptr) {
        return false;
    }
    ThrottlingState value{kThrottlingVersion, control, state};
    return fn(thread, kThreadPowerThrottling, &value, sizeof(value)) != FALSE;
}

// The game: never efficiency mode, and keep its timer precision. On a Windows
// 10 that does not know the timer flag, the call is retried with the
// efficiency-mode part alone.
inline bool never_throttle_process(HANDLE process)
{
    if (set_process_throttling(process, kExecutionSpeed | kIgnoreTimerResolution, 0)) {
        return true;
    }
    return set_process_throttling(process, kExecutionSpeed, 0);
}

// Our own background work: into efficiency mode, or back out of it.
inline bool efficiency_mode_process(HANDLE process, bool on)
{
    return set_process_throttling(process, kExecutionSpeed, on ? kExecutionSpeed : 0);
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
inline bool efficiency_mode_thread(HANDLE thread)
{
    return set_thread_throttling(thread, kExecutionSpeed, kExecutionSpeed);
}

// Those three threads call this when they start. It takes them out of
// efficiency mode (a thread's own setting wins over its process's) and
// raises them two steps, which inside a below-normal launcher puts them level
// with an ordinary program -- never above the game. They sleep almost all the
// time, so this costs the game nothing. The rest of the launcher still steps
// back as before.
// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
inline void keep_thread_responsive(HANDLE thread)
{
    if (thread == nullptr) {
        return;
    }
    set_thread_throttling(thread, kExecutionSpeed, 0);
    SetThreadPriority(thread, THREAD_PRIORITY_HIGHEST);
}

}  // namespace power
}  // namespace cs
