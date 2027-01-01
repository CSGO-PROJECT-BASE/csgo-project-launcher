#pragma once

// ---------------------------------------------------------------------------
// Warm-up routines (29 Nov 2026) and training modes (30 Nov 2026).
//
// A routine is a list of drills the player puts together on the launcher's
// Warm-up page (ui/src/pages/Warmup.tsx). Each drill is one of the training
// modes, the way Refrag has them: route modes such as Prefire and Angle
// Trainer, hold modes such as Quickfire and AWP Hold, bot deathmatch and
// NADR grenade practice, each on a normal map with its own goal.
// Pressing Start writes the routine into the game and loads a local game,
// where the routine script (assets/game_routine/cs_routine) plays the
// drills one after another and moves on by itself, the way Refrag's routines
// do on their servers.
//
// This file is the launcher's half:
//   - prepare() checks a routine from the page and writes the game files:
//     the script, the map data (routes and spots to hold), the routine itself (cs_routine_data.nut)
//     and the config that starts it (cfg/cs_routine_start.cfg);
//   - read_log() reads what the game wrote about the last routine. The game
//     script cannot write files, so the start config turns the console log on
//     (csgo/cs_routine.log) and the script prints lines that start "WU|";
//   - read_store() / write_store() keep the page's own document (the
//     player's routines and past results) on this PC.
//
// Everything here is plain file work with no Windows calls, so it is checked
// and tested on Linux (tools/run_warmup_routine_tests.sh).
// ---------------------------------------------------------------------------

#include "csgo_project/json.hpp"
#include "csgo_project/warmup_movements.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace cs {
namespace warmup {

// The name of the config the game is told to run ("exec cs_routine_start").
extern const char* const kStartConfig;
// The config the game is told to run to carry on a routine in a fresh game
// ("exec cs_routine_resume"). 1 Dec 2026.
extern const char* const kResumeConfig;

struct Prepared {
    bool ok = false;
    // When not ok: why, in words for the player.
    std::string error;
    long long token = 0;
    std::string firstMap;
    int drills = 0;
};

// The normal maps (de_ and cs_) in the game's maps folder that the training modes have routes or
// spots to hold on (the rest are left out of warm-ups), each with whether bots can walk it
// (it has a .nav file) and how many routes and spots to hold the training modes have on it.
json::Value maps(const std::filesystem::path& csgo);

// Checks `routine` (as the page sends it) and writes the game files.
Prepared prepare(const std::filesystem::path& csgo, const json::Value& routine);
// The same, with the player's movements (warmup_movements.hpp) for My movements
// drills and the in-game list (22 Dec 2026).
Prepared prepare(const std::filesystem::path& csgo, const json::Value& routine, const std::vector<Movement>& moves);
// The same, with the quiet log switch (warmup_quiet_log.hpp, 25 Dec 2026). The
// two above use its standard (on).
Prepared prepare(const std::filesystem::path& csgo, const json::Value& routine, const std::vector<Movement>& moves,
                 bool quietLog);

// What the console log says about the routine that ran last.
json::Value read_log(const std::filesystem::path& csgo);

// How much memory the open game has left, in MB, from the last "memory:" line
// the GC wrote to gc_log.txt in the game folder (the folder above csgo), or -1
// when there is no recent line (no game open, or an older GC). 1 Dec 2026.
int game_free_mb(const std::filesystem::path& csgo);

// A routine about to move to another map: the drill it moves to and the map.
struct MapChange {
    int index = 0;
    std::string map;
};

// What the console log says about one routine, for the launcher's memory
// watch (1 Dec 2026): each "about to change map" line, the last drill the
// routine started from in a game, and whether it has ended.
struct LogWatch {
    std::vector<MapChange> changes;
    int lastBoot = -1;
    bool ended = false;
};
LogWatch watch_log(const std::filesystem::path& csgo, long long token);

// Writes cfg/cs_routine_resume.cfg: the start config again, but starting
// from drill `index` on `map`, for a fresh game that carries on a routine.
bool write_resume_config(const std::filesystem::path& csgo, long long token, int index, const std::string& map,
                         bool quietLog = true);

// Takes the launcher's own lines out of cfg/gamemode_casual_server.cfg once a
// routine is over (the file is deleted only if the launcher made it and
// nothing else is in it). 23 Dec 2026.
void quiet_map_start_remove(const std::filesystem::path& csgo);

int refresh_scripts(const std::filesystem::path& csgo);

// The page's document. Empty when there is none yet.
std::string read_store(const std::filesystem::path& file);
bool write_store(const std::filesystem::path& file, const std::string& document, std::string& error);

// 5 Dec 2026. The folder each player's own launcher files live in
// (%APPDATA%\CsgoProject), outside the game folder, so an update can
// never write over or remove the routines kept there. Empty when Windows
// does not say where that is.
std::filesystem::path own_folder();

} // namespace warmup
} // namespace cs
