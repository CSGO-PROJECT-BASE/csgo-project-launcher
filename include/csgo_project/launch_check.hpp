// Whether this PC can start the game at all, asked before a search.

#pragma once

#include <cstddef>
#include <string>

namespace cs {

// Can this PC start the game at all? (23 Dec 2026.) The things the launcher
// can know before anybody is matched, so a full lobby never waits for a game
// that was never going to start. Asked at Find Match, and every 30 seconds
// while in a party, because only the leader presses Find Match.
//
// Whether the host will let the game start (its own check of the files) is
// only known when the game starts; game_launch.cpp asks twice.
namespace launch_check {

struct Problem {
    // "" fine, "game_missing", or "too_many_items". The host knows the same words (match_start_rules.hpp).
    std::string code;
    std::string message;  // what the player is told, with what to do
};

Problem look(std::size_t gameItems);

// The last answer, for the matchmaking requests and the Play page.
void remember(const std::string& code);
std::string remembered();

}  // namespace launch_check
}  // namespace cs
