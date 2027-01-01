#pragma once

// The in-game watermark's game files (29 Sep 2026).
//
// The watermark (CS:GO PROJECT and the player's launcher name in the top
// left) is drawn by the game's own interface, which lives in
// csgo\panorama\code.pbin. Before every game start the launcher makes sure the
// game has the current watermark files, so players never have to run anything
// themselves and a new launcher can change the look:
//
//   csgo\panorama\code.pbin      the HUD and main menu layouts get the
//                                watermark panel, plus two new entries,
//                                scripts\cs_watermark.js and
//                                styles\cs_watermark.css
//   csgo\panorama\fonts\fonts.conf   <fontpattern>csgoproject</fontpattern>
//   csgo\panorama\fonts\csgoproject-brand.ttf and
//   csgo\panorama\fonts\csgoproject-text.ttf (Fraunces Soft; the
//   older Groovello and Creato Display files are deleted)
//
// The files themselves are built into the launcher from assets\game_watermark
// (include/csgo_project/game_watermark_files.hpp, made by
// tools/generate_game_watermark_files.py). Whether it SHOWS is still decided by
// the launcher's two settings, through csgo_project_launch.cfg (see
// kLaunchCfgName in game_launch.hpp).
//
// Nothing is written when the game already has exactly these files. The
// untouched layouts are kept inside code.pbin (panorama\_cs_watermark_orig\...)
// so a newer launcher always starts again from them. The same result, byte for
// byte, comes from GC\tools\pbin_watermark.py, which the owner can run on the
// game folder the release file list is built from.

#include <filesystem>
#include <string>

namespace cs {

struct GameWatermarkResult {
    bool ok = false;       // the game has the current watermark files
    bool changed = false;  // something was written this time
    std::string message;   // what was written, or what went wrong
};

GameWatermarkResult ensure_game_watermark(const std::filesystem::path& gameRoot);

namespace game_watermark_detail {
// Both return the patched text, identical to the input when it is already
// current, or an empty string with `error` set.
std::string patch_pbin(const std::string& blob, std::string& error);
std::string patch_fonts_conf(const std::string& text, std::string& error);
} // namespace game_watermark_detail

} // namespace cs
