// Reads the player's own cl_interp and cl_interp_ratio out of their
// autoexec.cfg, for "My connection is bad: smoother players". The rules and
// the why are in interp_choice.hpp. It only reads, never writes.
#include "csgo_project/interp_choice.hpp"

#include "csgo_project/clip_maker.hpp"

#include <filesystem>
#include <fstream>

namespace cs {
namespace interp_choice {
namespace {

std::string read_autoexec(const std::filesystem::path& folder)
{
    // An autoexec is a page or two; anything past this is not one.
    std::string text(256 * 1024, '\0');
    std::ifstream in(folder / "autoexec.cfg", std::ios::binary);
    in.read(&text[0], static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<std::size_t>(in.gcount()));
    return text;
}

}  // namespace

// Reads both files, new each time. A missing or unreadable file is none.
// src/own_interp.cpp.
OwnSettings read_own_settings(const std::string& utf8GameExecutable)
{
    try {
        const std::size_t a = utf8GameExecutable.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) return OwnSettings();
        const std::size_t b = utf8GameExecutable.find_last_not_of(" \t\r\n");
        const std::filesystem::path gameRoot =
            std::filesystem::u8path(utf8GameExecutable.substr(a, b - a + 1)).parent_path();
        // The account signed in to Steam, the one the game itself uses.
        const std::filesystem::path profile =
            clips::steam_profile_cfg_folder(gameRoot, clips::active_steam_account());
        return own_settings_of(read_autoexec(gameRoot / "csgo" / "cfg"),
                               profile.empty() ? std::string() : read_autoexec(profile));
    } catch (...) {
        return OwnSettings();  // the launcher's own lines, as before
    }
}

}  // namespace interp_choice
}  // namespace cs
