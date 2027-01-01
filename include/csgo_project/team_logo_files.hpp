#pragma once
// ---------------------------------------------------------------------------
// Team logos on the CLIENT, for the scoreboard of a League match.
//
// The game server names a team's logo with mp_teamlogo_1/2 (the plugin sets
// it from the match config's "logo" key), but the image itself has to be on
// every player's disk: Panorama looks for
//   csgo/materials/panorama/images/tournaments/teams/<logo>.svg
// and the old Scaleform HUD for
//   csgo/resource/flash/econ/tournaments/teams/<logo>.png.
// A server cannot push files, so the launcher does it: before CONNECT on a
// league lobby it fetches both teams' logos from the host (team_get, base64
// PNG) and writes them under both paths as cl_<teamId>. A logo that is
// already there with the same bytes is left alone. Nothing here can stop a
// connect: a failure is a note in the log and a blank logo on the board.
// ---------------------------------------------------------------------------

#include <filesystem>
#include <string>
#include <vector>

namespace cs {

class AppHost;

namespace team_logo_files {

/** Where the images go, relative to the game root (the folder CSGO Project.exe is in). */
std::filesystem::path panorama_dir(const std::filesystem::path& gameRoot);
std::filesystem::path scaleform_dir(const std::filesystem::path& gameRoot);

/**
 * Fetches and installs the logos of `teamIds` (empty ids skipped). Returns
 * how many files were written; `noteOut` says what happened, for the log.
 */
int install(AppHost& host, const std::filesystem::path& executable, const std::vector<std::string>& teamIds,
            std::string& noteOut);

/** The SVG wrapper written for Panorama: a 256 px viewport with the PNG embedded. */
std::string svg_for_png(const std::string& pngBase64);

}  // namespace team_logo_files
}  // namespace cs
