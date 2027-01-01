#pragma once

// ---------------------------------------------------------------------------
// The live match, as the game itself reports it (10 Oct 2026).
//
// WHAT THIS IS FOR. Discord Rich Presence used to show the map and nothing
// else, because the launcher had no idea what was happening inside the match:
// the host only knows the lobby, and the server's scoreboard is only ever
// swept for the admin page. The game, though, can tell us directly. CS:GO has
// "game state integration": drop a gamestate_integration_*.cfg file into
// csgo\cfg and the game POSTs a small JSON message to the address in it every
// time something changes -- the score, the round, the player's kills.
//
// So this does two things:
//
//   1. Writes csgo\cfg\gamestate_integration_csgoproject.cfg, pointing the
//      game at 127.0.0.1 on kPort. The game only reads these files when it
//      starts, so the file is written as soon as the launcher knows where the
//      game is -- which is always before the launcher starts the game.
//   2. Listens on that port, on this PC only, and keeps the latest score and
//      the player's own kills, assists and deaths for the presence to show.
//
// Nothing here talks to the server, the host or the plugin, and nothing here
// can change anything in the game. If the port is taken or the cfg cannot be
// written, the presence simply goes back to showing the map without a score.
// ---------------------------------------------------------------------------

#include <chrono>
#include <filesystem>
#include <string>

namespace cs {
namespace game_state_feed {

/** The port the game posts to. Fixed, because the cfg file names it and the
 *  game only reads that file at startup -- a port that moved every launch
 *  would break a game that was already running when the launcher restarted. */
constexpr unsigned short kPort = 3174;

/** The cfg file's name inside csgo\cfg. */
constexpr const char* kCfgName = "gamestate_integration_csgoproject.cfg";

/** What the game last told us. */
struct Live {
    bool inMatch = false;       // false: in the menus, or nothing heard lately
    std::string mapName;        // engine name, "de_mirage"
    std::string mode;           // "competitive", "gungameprogressive" (Arms Race)...
    std::string phase;          // "warmup", "live", "intermission", "gameover"
    int scoreCt = 0;
    int scoreT = 0;
    std::string ownTeam;        // "CT", "T", or empty when not known yet
    bool statsKnown = false;    // false until the player's own block arrived
    int kills = 0;
    int assists = 0;
    int deaths = 0;

    std::string roundPhase;      // "freezetime", "live", "over", or empty
    bool ownStateKnown = false;  // whether the player's own state has been heard
    bool ownAlive = false;       // the game is showing the player themselves, alive
    std::string activity;        // "playing", "menu" (escape menu), "textinput" (chat/console)
    std::chrono::steady_clock::time_point onMapSince{};     // first heard on this map
    std::chrono::steady_clock::time_point roundLiveSince{}; // the round last went live
    // The player was last said to be in this match, on a team or watching
    // (20 Dec 2026). Not set while the game is still loading in.
    std::chrono::steady_clock::time_point playingAt{};
};

/**
 * Whether the game itself outlines a player for the other team in this mode
 * (10 Dec 2026). The first Thursday fun modes day flagged nine players for a
 * glow wallhack: every one was in Arms Race or Demolition, always with exactly
 * one enemy lit up. A real match is never excused, whatever map it is on.
 */
// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
inline bool mode_outlines_an_enemy(const Live& live)
{
    if (!live.inMatch || live.mode == "competitive" || live.mode == "scrimcomp2v2") {
        return false;
    }
    if (live.mode == "gungameprogressive" || live.mode == "gungametrbomb") {
        return true;
    }
    // The game names its mode differently, or not at all: go by the map.
    for (const char* map : {"de_lake", "de_stmarc", "de_safehouse", "de_bank", "de_sugarcane"}) {
        if (live.mapName == map) {
            return true;
        }
    }
    return live.mapName.rfind("ar_", 0) == 0;
}

/**
 * Writes the cfg into <gameRoot>\csgo\cfg (only when it is missing or
 * different) and starts listening. Safe to call again with the same or a new
 * game folder. Returns false when either half failed; the reason is logged.
 */
bool start(const std::filesystem::path& gameRoot);

/** Stops listening. Safe to call twice, or without start(). */
void stop();

/**
 * The latest state. inMatch is false when the game has said nothing for a
 * while (it sends a heartbeat every 10 seconds, so silence means it closed).
 */
Live current();

bool heard_recently();

/**
 * The last map the game said it was on, and when (unix seconds) the last match
 * it heard reached "gameover", the match result (22 Dec 2026, for the crash
 * record). Kept after the game closes; empty and 0 until heard.
 */
struct LastSeen {
    std::string mapName;
    long long matchEndedAt = 0;
};
LastSeen last_seen();
// The same, then forgotten (round 2 review, 22 Dec 2026): called when a game
// closes, so a later game's crash never carries this game's map or time.
LastSeen take_last_seen();

/** When the game last said anything, and when it last said the player was in
 *  a match rather than loading in. Never (zero) if it has not. Unlike
 *  current(), kept after the game closes. For network_route's second chance. */
std::chrono::steady_clock::time_point last_heard();
std::chrono::steady_clock::time_point last_playing();

/** "CT 7 - 5 T", the player's own side first when known; with "Warmup",
 *  "Half time" or "Final" where that applies. Empty when not in a match. */
std::string score_line(const Live& live);

/** "Team the owner 7 - 5 Team Darek": own team first, never CT or T; just
 *  "7 - 5" when a name or the player's side is not known. With "Warmup",
 *  "Half time" or "Final" like score_line. Empty when not in a match. */
std::string score_with_teams(const Live& live, const std::string& mine, const std::string& theirs);

/** "K/A/D 12 / 3 / 8", or empty before the player's own numbers arrived. */
std::string kad_line(const Live& live);

// -- For the tests ----------------------------------------------------------

/** The cfg file's text for a given token. */
std::string cfg_text(const std::string& token);

/** The token out of an existing cfg file's text, or empty. */
std::string token_from_cfg(const std::string& text);

/**
 * Folds one message from the game into `live`. False (and `live` untouched)
 * when the body is not JSON or its token is wrong.
 */
bool apply_payload(const std::string& body, const std::string& token, Live& live);

}  // namespace game_state_feed
}  // namespace cs
