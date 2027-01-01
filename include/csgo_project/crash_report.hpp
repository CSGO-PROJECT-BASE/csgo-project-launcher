#pragma once

// When the launcher crashes, crash_report_note() (called from the crash
// handlers in main.cpp) writes two things into
// %LOCALAPPDATA%\CsgoProject\crashes:
//   * pending_crash.txt  - one line: version, kind, module, offset, code.
//   * crash-<time>.dmp   - a small minidump for a developer to open. Only the
//                          newest five are kept. It never leaves the PC unless
//                          the player sends it by hand.
//
// On the next start, crash_report_send_pending() sends the one-line summary
// to the host (/v1/stats/crash) and deletes the file, and every start sends a
// session count (/v1/stats/session). No name, no address, no file contents:
// just the launcher version and where in the code the crash happened.

#include <windows.h>

#include <cstdint>

#include <string>

namespace cs {

// From a crash handler. `info` may be null (std::terminate, CRT abort).
void crash_report_note(const std::string& kind, EXCEPTION_POINTERS* info);

// From a background thread once the host address is known. Never throws.
// installId is the installer's random id (launcher_activity.hpp), sent with
// the start report so the numbers can tell "installed but never opened" from
// "opened the launcher". Empty sends none.
void crash_report_send_pending(const std::string& hostBaseUrl, const std::string& version,
                               const std::string& installId = std::string());

// The folder the dumps are kept in (for a "show crash files" button).
std::wstring crash_report_folder();

// GAME CRASHES (15 Nov 2026). The game's own crash writer fails on players'
// PCs and leaves empty "(failed)...mdmp" files, so the installer asks Windows to keep a small crash file of CSGO Project.exe in
// %LOCALAPPDATA%\CrashDumps.
//
// For every game crash this writes a plain text log called
// "GAME CRASH <date> <time>.txt" into game_crash_log_folder(), with a copy of
// Windows' crash file beside it under the same name (.dmp), so a player can
// send both. The log says when, how long the game ran, whether it was in a
// match, the Windows error code in plain words, which part of the game it
// crashed in, and the last lines of gc_log.txt. The newest 20 crashes are kept.
//
// It also sends one line (the part of the game, the place inside it and the
// error code) to /v1/stats/crash with kind "game", the same as a launcher
// crash. The crash file itself never leaves the PC.

// What the launcher saw of a game that has just ended with a crash.
struct GameExitDetails {
    long long exitedAt = 0;        // unix seconds
    long long ranSeconds = 0;
    unsigned long exitCode = 0;
    bool inMatch = false;
    std::string phase;             // the matchmaking state at the time
    std::wstring gameFolder;       // where gc_log.txt is; empty if unknown
    std::string engineError;       // the game's own fatal error message, if it left one
    std::string memoryBreakdown;   // who held the game's memory just before, if the GC wrote it (20 Dec 2026)
    // 22 Dec 2026, for the crash record (the crash analyst's list): the map the
    // game last said it was on, and when the last match it heard ended
    // (unix seconds, 0 when not known).
    std::string lastMap;
    long long matchEndedAt = 0;
};

// What the crash window on the page shows for the game that has just crashed
// (22 Dec 2026). Filled by game_crash_reports_send for that game only.
struct GameCrashForPage {
    bool filled = false;
    long long crashedAt = 0;       // unix seconds
    std::string place;             // "engine.dll + 0x1A2B", or empty when no crash file was read
    std::string code;              // "Access violation (0xC0000005)"
    std::string reason;            // the short reason, may be empty
    std::string signature;         // crash_signature(), or "exit 0x..." with no crash file
    std::wstring dumpPath;         // the .dmp kept on the PC, or empty
    unsigned long long dumpSize = 0;  // its size in bytes, 0 if unknown (round 2 review)
    std::wstring logPath;          // the GAME CRASH .txt
    bool inMatch = false;
    std::string driverMaker;       // "NVIDIA", "AMD", "Intel" when it crashed in a graphics driver
    std::string driverVersion;     // as the maker shows it, may be empty
    long long driverBuiltAt = 0;   // the driver file's build date, 0 when not known
};

// The game's own fatal error message for a game that ended at `exitedAt`
// (unix seconds), or empty (19 Nov 2026). The GC writes it to
// cs_engine_error.txt in the game folder when the game stops itself
// (GC/client_error_note.cpp): the time on one line, the message on the next.
// Only a note written in the three minutes before the game ended counts, so
// an old note is never pinned on a new crash. Never throws.
std::string game_engine_error_note(const std::wstring& gameFolder, long long exitedAt);

// The GC's last "memory: breakdown: ..." line in gc_log.txt from the three
// minutes before a game that ended at `exitedAt` (unix seconds), or empty
// (20 Dec 2026). It is written when the game runs short of memory and says
// the map, what the caches held and how the memory was split up
// (memory_breakdown_note.hpp, GC/client_memory_breakdown.h). Never throws.
std::string game_memory_breakdown(const std::wstring& gameFolder, long long exitedAt);

// <launcher folder>\logs\game crashes
std::wstring game_crash_log_folder();

// The game's own crash file ("CS:GO Project_<date>_<time>_..._crash.mdmp"
// in the game folder) written while the game that ended at `exitedAt` (unix
// seconds) ran for `ranSeconds`, or empty (22 Dec 2026). The game writes one
// when it catches a crash itself, and then Windows keeps none. Older files in
// the folder never count (game_crash_file.hpp). Never throws.
std::wstring game_own_crash_file(const std::wstring& gameFolder, long long exitedAt, long long ranSeconds);

// From a background thread. Never throws. `exit` is the game that has just
// crashed, or null for the check at launcher start (crash files Windows saved
// while the launcher was closed). Remembers what it has handled in
// game_dumps_sent.txt in the crashes folder. For a game that has just ended
// with no Windows crash file, the game's own crash file from that run is used
// instead (game_own_crash_file), counted and written up the same way.
// Returns a short reason for the game that has just ended, read from its
// Windows crash file ("Out of memory: ...", "Access violation in ..."), or
// an empty string when there is no readable file for it (9 Dec 2026).
// 22 Dec 2026: `pageOut`, when given, is filled for the game that has just
// ended, for the crash window.
std::string game_crash_reports_send(const std::string& hostBaseUrl, const std::string& version,
                                    const GameExitDetails* exit = nullptr, GameCrashForPage* pageOut = nullptr);

// The last "memory:" line the GC wrote to gc_log.txt while the game that ended
// at `exitedAt` ran for `ranSeconds` (without the time and "memory: "), or
// empty. At most 400 letters. Never throws.
std::string game_last_memory_line(const std::wstring& gameFolder, long long exitedAt, long long ranSeconds);

// OLD GAME CRASH FILES (22 Dec 2026, game_crash_file.hpp). Removes the
// game's own crash files in the top level of `gameFolder` that are more than
// 7 days old. Nothing is removed when `gameRunning` is true. Only files
// named like the game's crash files are ever touched. Never throws.
struct OldCrashFilesCleared {
    int removed = 0;
    std::uint64_t bytes = 0;  // the size of the removed files together
    int failed = 0;           // old enough, but Windows would not remove them
};
OldCrashFilesCleared game_old_crash_files_clear(const std::wstring& gameFolder, bool gameRunning);

// Is a game running: any CSGO Project.exe (or the old csgo_runtime.exe)
// anywhere, or any program started from `gameFolder`? True when it cannot
// tell. Never throws.
bool game_running_now(const std::wstring& gameFolder);

// The launcher log line for a clean-up: the count and total size only, never
// a file name. Empty when nothing was old enough.
std::string game_old_crash_files_note(const OldCrashFilesCleared& cleared);

// For the launcher start, from a background thread, after
// game_crash_reports_send: checks for a running game, clears the old crash
// files and writes the count and total size to the launcher log. Takes turns
// with game_crash_reports_send, so the two never look at the folder at once.
void game_old_crash_files_tidy(const std::wstring& gameFolder);



}  // namespace cs
