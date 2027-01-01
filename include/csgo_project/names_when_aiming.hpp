#pragma once

// NAMES WHEN AIMING, AFTER A WARM-UP ROUTINE (29 Dec 2026).
//
// The target drills hide the name shown when you aim at somebody
// (hud_showtargetid). The game saves that setting, so quitting in a drill left
// the names off for good. Now:
//   - before a routine is sent to the game, before_routine() looks in the
//     player's own config.cfg. Names on: a note says the routine may turn them
//     off, and the routine's words wu_names_off and wu_names_on do so. Names
//     off, by the player's own choice: both words do nothing.
//   - at every start of the game, start_line() turns them back on if the note
//     is there and the file has them off.
//   - the note goes once the file has them on, or once the game saved them off
//     again after we turned them on: then it is the player's choice.
// No note could be written: the words do nothing, and the names just stay on.
// Tests: tools/run_settings_put_back_tests.sh

#include "csgo_project/settings_put_back.hpp"

namespace cs {
namespace clips {
std::filesystem::path steam_profile_cfg_folder(const std::filesystem::path& gameRoot, unsigned long long steamId);
unsigned long long active_steam_account();
} // namespace clips

namespace names_when_aiming {

constexpr const char* kWordsCfg = "cs_names_when_aiming";
constexpr const char* kRoutineNote = "a warm-up routine may have turned the names off";

enum class Names { Unknown, On, Off };

// One line of config.cfg:  hud_showtargetid "1"
inline Names in_config(const std::string& text)
{
    const std::string name = "hud_showtargetid";
    Names found = Names::On; // the game's own value
    for (std::size_t at = 0; at < text.size();) {
        std::size_t end = text.find('\n', at);
        end = end == std::string::npos ? text.size() : end;
        const std::string line = text.substr(at, end - at);
        at = end + 1;
        const std::size_t from = line.find_first_not_of(" \t");
        if (from == std::string::npos || line.compare(from, name.size(), name) != 0) {
            continue;
        }
        const std::size_t value = line.find_first_not_of(" \t\"", from + name.size());
        if (value == from + name.size() || value == std::string::npos) {
            continue; // a longer name, or no value
        }
        found = line[value] == '0' ? Names::Off : Names::On;
    }
    return found;
}

// One note for each account's settings file.
inline std::filesystem::path note_file(const std::filesystem::path& csgo, const std::filesystem::path& config)
{
    return csgo / "cfg" /
           (std::string(kWordsCfg) + "_" + settings_put_back::fingerprint(config.u8string()).substr(0, 16) + ".txt");
}

// Ours when a routine left it so, or when it is still the file we already
// wanted to put right and the game has not saved since.
inline bool off_is_ours(const std::filesystem::path& note, const std::string& configText)
{
    std::string text;
    if (!settings_put_back::read_whole(note, text)) {
        return false;
    }
    text = settings_put_back::without_line_end(text);
    return text == kRoutineNote || text == settings_put_back::fingerprint(configText);
}

inline std::string words_cfg(bool routineMayHide)
{
    return std::string("// Written by the CS:GO Project launcher when a warm-up routine is started.\n"
                       "alias wu_names_noop \"\"\n") +
           (routineMayHide ? "alias wu_names_off \"hud_showtargetid 0\"\nalias wu_names_on \"hud_showtargetid 1\"\n"
                           : "alias wu_names_off wu_names_noop\nalias wu_names_on wu_names_noop\n");
}

// Before a routine is sent to the game. True when it may hide the names.
inline bool before_routine(const std::filesystem::path& csgo, const std::filesystem::path& config)
{
    std::error_code ec;
    const std::filesystem::path note = note_file(csgo, config);
    std::string text;
    bool may = false;
    if (settings_put_back::read_whole(config, text)) {
        if (in_config(text) == Names::On || off_is_ours(note, text)) {
            may = settings_put_back::replace_file(note, std::string(kRoutineNote) + "\n");
        } else {
            std::filesystem::remove(note, ec); // the player's own choice
        }
    }
    const std::filesystem::path words = csgo / "cfg" / (std::string(kWordsCfg) + ".cfg");
    if (!settings_put_back::replace_file(words, words_cfg(may))) {
        std::filesystem::remove(words, ec); // no words: the names stay as they are
        return false;
    }
    return may;
}

// For the file the game runs at every start: the line that turns the names
// back on, or nothing.
inline std::string start_line(const std::filesystem::path& csgo, const std::filesystem::path& config)
{
    std::error_code ec;
    const std::filesystem::path note = note_file(csgo, config);
    std::string text;
    if (!std::filesystem::exists(note, ec) || !settings_put_back::read_whole(config, text)) {
        return std::string();
    }
    if (in_config(text) == Names::Off && off_is_ours(note, text)) {
        // From now on only this very file counts as ours.
        settings_put_back::replace_file(note, settings_put_back::fingerprint(text) + "\n");
        return "hud_showtargetid 1\n";
    }
    std::filesystem::remove(note, ec);
    return std::string();
}

// The settings file of the account signed in to Steam.
inline std::filesystem::path players_config(const std::filesystem::path& csgo)
{
    const std::filesystem::path profile =
        clips::steam_profile_cfg_folder(csgo.parent_path(), clips::active_steam_account());
    return (profile.empty() ? csgo / "cfg" : profile) / "config.cfg";
}

inline bool before_routine(const std::filesystem::path& csgo)
{
    return before_routine(csgo, players_config(csgo));
}

inline std::string start_line(const std::filesystem::path& csgo)
{
    return start_line(csgo, players_config(csgo));
}

} // namespace names_when_aiming
} // namespace cs
