#pragma once

// ---------------------------------------------------------------------------
// FPS sharing, the launcher's side (23 Dec 2026). The rules are in
// fps_share_rules.hpp; this part holds the state, reads the game's file and
// sends the results. Plan: "FPS SHARING - what the launcher and host must
// do.md" in the NEXT update folder.
//
// Nothing is measured or sent unless the host says this player's saved answer
// is a real yes AND the host collects FPS (legal_rules.hpp may_collect_fps).
// That answer arrives with the terms check after sign-in; until then, and if
// the host cannot be reached, it is no.
// ---------------------------------------------------------------------------

#include <filesystem>
#include <string>

namespace cs {
namespace fps_share {

// The host's answer for the signed-in player. Turned from yes to no while a
// game runs, nothing from that game run is sent, even if it is turned on
// again before the game closes (review round 1, 23 Dec 2026). Turned off,
// the list of maps already sent is deleted, and the game's own fps_report.txt
// too when no game runs. The first answer after the launcher opens tidies the
// list (ids over 90 days old go), or deletes it if the answer is no.
void set_allowed(bool allowed);
bool allowed();

// Turned off on this PC when the host could not be told (review round 1):
// sharing stays off here until the host has the "off" too. Kept in a small
// file beside the launcher's own files, by Steam account.
bool locally_off(unsigned long long steamId);
void set_locally_off(unsigned long long steamId, bool off);

// Whether this game start should measure: allowed, and not a filming start.
bool share_for_start(bool movieFilming);

// A game was started (the file's lines older than this are not this run's).
void game_started();

// The launcher handed the game something. Only a 5v5 or Wingman match is
// ever sent (23 Dec 2026): kind "5v5" or "wingman" with its map.
// Every other hand-over (a warm-up, a deathmatch or casual server, an honour
// duel, an admin join) is "other": it ends the match before it, so its
// figures are never taken for that match, and is itself never sent.
void handed_over(const std::string& kind, const std::string& map);

// For join_server_in_game, which every server-list and duel join goes
// through: always "other".
void handed_over_join();

// The match is over (the game said so): the file is read 20 seconds later.
void match_over();

// The game closed: the file is read one last time, or deleted unsent when
// sharing is not allowed. Quick: the reading is done on its own thread.
void game_closed();

// Once a minute or so while a game runs: notes a PC running on battery.
void tick();

}  // namespace fps_share
}  // namespace cs
