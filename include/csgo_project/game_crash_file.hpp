#pragma once

// THE GAME'S OWN CRASH FILES (22 Dec 2026). Some closes are caught by the
// game itself: it writes "CS:GO Project_<date>_<time>_..._crash.mdmp" into
// the game folder and Windows saves nothing in CrashDumps (the stack overflow
// at tier0.dll + 0x3B839 found in game test 47). These rules pick such a file
// for the game that has just ended, so it goes into the same GAME CRASH
// report as Windows' crash files (crash_report.cpp). Kept free of the file
// system so tools/game_crash_file_tests.cpp can check them.

#include <cstdint>
#include <cwctype>
#include <string>
#include <vector>

namespace cs {
namespace game_crash_file {

// A crash file is copied next to the GAME CRASH log only up to this size. A
// bigger one stays where it is and the log says where (the folder keeps 20
// logs, and a whole-memory file is about 170 MB). Windows' small crash files
// on players' PCs are well under it.
constexpr std::uint64_t kMaxCopyBytes = 64ull * 1024 * 1024;

// "CSGO Project_20261222_032426_1_x354B66E8_crash.mdmp", any case. The
// "(failed)..." files the game leaves when its writer fails do not match.
inline bool is_crash_file_name(const std::wstring& name)
{
    std::wstring lower;
    lower.reserve(name.size());
    for (const wchar_t c : name) {
        lower.push_back(static_cast<wchar_t>(std::towlower(c)));
    }
    const std::wstring start = L"CSGO Project_";
    const std::wstring end = L"_crash.mdmp";
    return lower.size() > start.size() + end.size() && lower.compare(0, start.size(), start) == 0 &&
           lower.compare(lower.size() - end.size(), end.size(), end) == 0;
}

// Was a file last changed `ageSeconds` ago written by the game that ended
// `sinceExitSeconds` ago after running `ranSeconds`? Only while that game ran
// (30 seconds of slack each side for clocks and the file being closed), so an
// older crash file in the folder is never pinned on this game.
inline bool written_by_this_game(long long ageSeconds, long long sinceExitSeconds, long long ranSeconds)
{
    if (ranSeconds < 0 || sinceExitSeconds < 0) {
        return false;
    }
    const long long slack = 30;
    return ageSeconds >= sinceExitSeconds - slack && ageSeconds <= sinceExitSeconds + ranSeconds + slack;
}

struct Candidate {
    std::wstring name;
    std::uint64_t bytes = 0;
    long long ageSeconds = 0;  // how long ago it was last changed
};

// The index of the game's crash file for the game that has just ended, or -1.
// The newest one wins when there are several; empty files never count.
inline int pick(const std::vector<Candidate>& files, long long sinceExitSeconds, long long ranSeconds)
{
    int best = -1;
    for (std::size_t i = 0; i < files.size(); ++i) {
        const Candidate& f = files[i];
        if (f.bytes == 0 || !is_crash_file_name(f.name) ||
            !written_by_this_game(f.ageSeconds, sinceExitSeconds, ranSeconds)) {
            continue;
        }
        if (best < 0 || f.ageSeconds < files[static_cast<std::size_t>(best)].ageSeconds) {
            best = static_cast<int>(i);
        }
    }
    return best;
}

// OLD CRASH FILES ARE REMOVED AFTER 7 DAYS (the owner, 22 Dec 2026: "remove
// after 7d"). Each one is about 170 MB and nothing else ever clears them.
// Only a plain file with the crash file name, in the game folder's top
// level, last changed more than 7 days ago, and never while a game is
// running (its crash file may be the one the pickup above is about to
// read). The pickup only takes a file written while the game that has just
// ended ran, 15 seconds after it ended, so a file 7 days old could only be
// its file if that game had run for 7 days: and then a game was running
// when the clean-up looked, so nothing went.
constexpr long long kRemoveAfterSeconds = 7ll * 24 * 60 * 60;

inline bool remove_when_old(const std::wstring& name, bool plainFile, long long ageSeconds, bool gameRunning)
{
    if (gameRunning || !plainFile || !is_crash_file_name(name)) {
        return false;
    }
    return ageSeconds > kRemoveAfterSeconds;
}

// Does this exit count as a crash? A Windows error code (0xC0000000 and up)
// always does. Any other code that is not 0 does when the game left its own
// crash file during that run. Code 0 is a clean exit and never does.
inline bool counts_as_crash(unsigned long exitCode, bool gameWroteCrashFile)
{
    if (exitCode == 0) {
        return false;
    }
    return exitCode >= 0xC0000000ul || gameWroteCrashFile;
}

}  // namespace game_crash_file
}  // namespace cs
