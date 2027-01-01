#pragma once

// ---------------------------------------------------------------------------
// The last thing that went wrong with the game, for the page (22 Dec 2026).
//
// Two kinds, both shown in one window on the page (GameProblemDialog):
//   "files"  the game closed within a minute with exit code 1: damaged or
//            missing game files (game_problem_rules.hpp). The window offers
//            Check and fix files in the installer.
//   "crash"  the game crashed. The window says where the crash file is kept
//            on the PC and offers to open a Discord ticket for it (the owner:
//            "it should save it and the launcher should tell them to open a
//            ticket and where that file is located"). The file never leaves
//            the PC.
//
// The game watch sets it (on the window's thread, or the crash thread 15 s
// later), the window's one-second tick sends "game.problem" to the page, and
// the page reads it with game/problem. The paths never come from the page:
// crash/show-file and crash/ticket use the ones kept here.
// ---------------------------------------------------------------------------

#include "csgo_project/crash_report.hpp"

#include <vector>
#include <string>

namespace cs {
namespace game_problem {

struct Problem {
    unsigned long id = 0;        // set by set(), counts up
    std::string kind;            // "files", "crash" or "options"
    long long at = 0;            // unix seconds
    GameCrashForPage crash;      // kind "crash" only
    bool ticketedBefore = false; // a ticket was already opened from this PC for this crash id
    // Kind "options" (round 2 review): the old FPS boost launch options taken
    // out at the first open after the update, told to the player once.
    std::vector<std::string> removedOptions;
};

// Keeps `problem` as the current one (a new id) and marks it to be announced.
void set(Problem problem);
// True once for each set(): the window's tick then emits "game.problem".
bool take_unannounced();
// The current one, if there is one the player has not closed.
bool current(Problem& out);
// The player closed the window for this one.
void dismiss(unsigned long id);

// Crash ids a ticket was opened for from this PC (the bot said "posted").
// Kept in %LOCALAPPDATA%\CsgoProject\crashes\crash_tickets_opened.txt, the
// 40 newest. Never throws.
bool ticket_opened_before(const std::string& signature);
void remember_ticket(const std::string& signature);

}  // namespace game_problem
}  // namespace cs
