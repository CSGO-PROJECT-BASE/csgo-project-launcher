#pragma once

// ---------------------------------------------------------------------------
// Discord Rich Presence, as the rest of the launcher sees it.
//
// WHY THIS FILE EXISTS. src/discord.cpp has been in this repository, fully
// written, since the Discord work started -- and it has never once run. Two
// things kept it dark, and both are invisible from the code itself:
//
//   1. CMake EXCLUDES src/discord.cpp from the build unless
//      DISCORDPP_INCLUDE_DIR points at a folder holding discordpp.h. That
//      cache entry is empty, so the translation unit was never compiled.
//   2. Nothing anywhere in the launcher ever named DiscordPresence. Not
//      main.cpp, not app.cpp, not the WebView host. It was never constructed,
//      never initialized, never ticked and never told what the player was
//      doing.
//
// So the module was not broken. It was orphaned -- and the fix for the first
// half was a download, a licence, a .lib to link and a .dll to ship beside the
// launcher, on every build machine, forever, for a status line.
//
// This is that job done without any of it. discord_status.cpp speaks to the
// Discord desktop client directly, over the local pipe Rich Presence has
// always used and every third-party presence library still uses. No SDK, no
// header to obtain, no extra file to ship, and nothing that can silently drop
// out of a build again.
//
// The interface is kept narrow on purpose: it names nothing from Discord at
// all, so web_view_host.cpp calls these knowing only what the player is doing.
//
// Every function here is safe to call from any thread, at any time, including
// before start() and after stop().
// ---------------------------------------------------------------------------

#include <string>

namespace cs {
namespace discord_status {

/**
 * Whether this build can do Rich Presence at all.
 *
 * Always true now, and kept as a function rather than deleted because the
 * launcher logs the difference between "this build cannot" and "Discord is not
 * running" at startup -- and those two looking identical from the outside is
 * precisely how a module nobody had compiled went unnoticed for months.
 */
bool available();

/** True while the Discord desktop client is connected and being talked to. */
bool running();

/**
 * Connects to the Discord client, if one is running, and starts the pump.
 *
 * Safe to call when Discord is not installed: Rich Presence simply stays
 * unavailable and the launcher is otherwise unaffected. Never throws.
 */
void start();

/** Clears the activity and stops the pump. Safe to call twice. */
void stop();

/**
 * The player's rating, shown on every state.
 *
 * `rank` may be empty, which reads as "Unranked" -- the launcher has no rank
 * ladder in C++, only in the front end, so an empty rank here is the ordinary
 * case rather than a missing value. A new rating is shown straight away on
 * whatever the player is doing.
 */
void set_rating(const std::string& rank, int skillRating);

/** In the launcher, doing nothing in particular. */
void set_launcher();

/** In a party of `size`, which seats `maxSize`. */
void set_party(const std::string& partyId, int size, int maxSize);

/**
 * Searching for a match.
 *
 * `mode` is the queue's mode ("competitive", "wingman", "league", "major",
 * "cup"; anything else reads as Competitive). `startedAtUnix` is when the
 * search began on THIS PC's clock, and drives Discord's elapsed timer, so the
 * profile shows how long the player has been searching. 0 = no timer. A
 * party searching together passes its id and size so Discord shows "2 of 5".
 */
void set_queueing(const std::string& mode = std::string(), long long startedAtUnix = 0,
                  const std::string& partyId = std::string(), int partySize = 0,
                  int partyMax = 0);

/** The accept prompt is up. */
void set_match_found(const std::string& mode = std::string());

/**
 * In a match.
 *
 * `startedAtUnix` drives Discord's own elapsed-time counter, so it must be
 * when the MATCH started rather than when this call was made -- otherwise the
 * timer restarts every time anything else about the activity changes.
 *
 * `score` ("Team the owner 7 - 5 Team Darek", never CT or T) and `kad` ("K/A/D 12 / 3 / 8") come from the game
 * itself (see game_state_feed.hpp). Either may be empty -- before the game has
 * said anything, or on a game that started before the launcher wrote its cfg
 * -- and the presence then shows the map and the rating as it always did.
 */
void set_in_game(const std::string& map, const std::string& score,
                 const std::string& matchId, long long startedAtUnix,
                 const std::string& kad = std::string(),
                 const std::string& mode = std::string());

}  // namespace discord_status
}  // namespace cs
