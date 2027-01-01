#pragma once

// ---------------------------------------------------------------------------
// The warm-up scripts the launcher carries, by the names it gives them in the
// game's csgo\scripts\vscripts\csgo_project folder (23 Dec 2026).
//
// One list for everything that needs it, so the three can never disagree:
//   * warmup_routines.cpp writes these files when a warm-up starts and puts
//     them back to these contents before each game (refresh_scripts);
//
// cs_routine_data.nut is NOT here: it is made afresh at every start.
// ---------------------------------------------------------------------------

#include <cstddef>
#include <string>
#include <vector>

#include "csgo_project/game_routine_files.hpp"

namespace cs {
namespace game_routine_files {

struct Carried {
    std::string name;  // the file's name in the folder, "cs_map_de_dust2.nut"
    const unsigned char* data = nullptr;
    std::size_t size = 0;
};

inline std::vector<Carried> carried()
{
    std::vector<Carried> all;
    all.push_back({"cs_routine.nut", kEngine, sizeof(kEngine)});
    all.push_back({"cs_routine_kick.nut", kKick, sizeof(kKick)});
    for (const auto& file : kMapFiles) {
        all.push_back({std::string("cs_map_") + file.map + ".nut", file.data, file.size});
    }
    for (const auto& file : kNadeFiles) {
        all.push_back({std::string("cs_nades_") + file.map + ".nut", file.data, file.size});
    }
    for (const auto& file : kWalkFiles) {
        all.push_back({std::string("cs_walk_") + file.map + ".nut", file.data, file.size});
    }
    return all;
}

}  // namespace game_routine_files
}  // namespace cs
