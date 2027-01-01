#pragma once

// ---------------------------------------------------------------------------
// Starting the game at the normal user level (11 Oct 2026).
//
// WHY THIS EXISTS. The launcher runs as admin (src/launcher.manifest), and a
// process started with plain CreateProcessW gets its parent's level. So the
// game ran as admin too. Windows does not let a program at the normal level
// reach a window at the admin level: its keyboard hooks are not called while
// that window is in front, and it cannot hook into it. Medal, NVIDIA's overlay
// and OBS all run at the normal level unless the player goes out of their way,
// so their clip hotkeys (F8, Alt+F10, Alt+Z) did nothing while the game was in
// front, and their overlays could not be used. Medal's own help says exactly
// this: some games need Medal to be run as administrator.
//
// WHAT CHANGES. Only the game's integrity LEVEL. The launcher hands the game a
// copy of its own sign-in (a "restricted" copy, which Windows lets a process
// give to its child without any special rights) with the level set to normal.
//
// WHAT DOES NOT CHANGE, on purpose:
//
//   * Who may open the game. The game process and its first thread are created
//     with an explicit access list: SYSTEM and Administrators get everything,
//     and the signed-in user gets only "ask its name" and "wait for it to
//     close". A program that is not running as admin still cannot read or
//     write the game's memory or start a thread in it, exactly as before.
//   * The game still has the Administrators group, so it can still write into
//     its own folder under Program Files: its configs, recordings and clips.
//
// IF ANY OF THIS FAILS the launcher starts the game the old way, at the admin
// level, and says why in the log. A game that does not start because of this
// would be far worse than the problem it fixes. The player config key
// `game_normal_level 0` turns it off without a rebuild.
// ---------------------------------------------------------------------------

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>
#include <vector>

namespace cs {
namespace game_level {

class NormalLevelStart {
public:
    NormalLevelStart() = default;
    ~NormalLevelStart();
    NormalLevelStart(const NormalLevelStart&) = delete;
    NormalLevelStart& operator=(const NormalLevelStart&) = delete;

    // Builds the game's sign-in and the access lists. True when the game can
    // be started at the normal level. False when it should be started the old
    // way; `reason` then says why, in a sentence for the log. A launcher that
    // is not running as admin returns false too: its game is already at the
    // normal level and there is nothing to do.
    bool prepare(std::string& reason);

    // Lines worth putting in the launcher log after prepare() succeeded.
    const std::vector<std::string>& notes() const { return notes_; }

    // CreateProcessAsUserW with what prepare() built. The arguments are the
    // ones the old CreateProcessW call took, minus the security attributes,
    // which this supplies. Same return value and GetLastError() behaviour.
    BOOL create(LPWSTR commandLine, DWORD creationFlags, LPCWSTR workingDirectory,
                STARTUPINFOW* startupInfo, PROCESS_INFORMATION* info);

private:
    HANDLE token_ = nullptr;
    PSECURITY_DESCRIPTOR processDescriptor_ = nullptr;
    PSECURITY_DESCRIPTOR threadDescriptor_ = nullptr;
    std::vector<std::string> notes_;
};

// The integrity level of a running process, in words for the log: "low",
// "normal", "high" (admin), "system", or "unknown".
std::string level_of(HANDLE process);

}  // namespace game_level
}  // namespace cs
