#pragma once

// ---------------------------------------------------------------------------
// Rules for telling the player what went wrong with the game (22 Dec 2026).
//
// Pure functions only, so tools/game_problem_rules_tests.cpp can run them
// without Windows or a game. The launcher uses them in crash_report.cpp (the
// crash record and the crash window), web_view_host_game_watch.cpp (the game
// that closed at once) and game_launch_options.cpp (the refresh rate).
//
// Where each rule came from:
//   * Game files: 692 game closes in four weeks (216 players) ended with exit
//     code 1 within a minute. That is the game's start program failing to load
//     bin\launcher.dll or another file it needs: damaged or
//     missing game files. Check and fix files in the installer puts them back.
//   * Call chain: the crash analyst asked for the first 24 values on the
//     crashing thread's stack that point into a file, as file + offset.
//   * Graphics drivers: 6 crashes inside the NVIDIA driver in four weeks.
//   * Refresh rate: the owner, 22 Dec 2026: "set to monitor refresh rate when
//     first opened and then its up to them to change settings after".
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace cs {
namespace game_problem {

// ---- the game closed at once ------------------------------------------------

constexpr long long kFilesProblemSeconds = 60;

// Exit code 1 within a minute.
// Round 2 review (22 Dec 2026): a normal quit is code 1 too, and many end
// within a minute (80 of 164 on the reviewer's PC). So it also needs proof
// that the game never got going: this launcher started it and watched it,
// its window never appeared, and our GC wrote nothing to gc_log.txt during
// the run. When any of that is not known, it is not shown.
inline bool looks_like_damaged_files(unsigned long exitCode, long long ranSeconds, bool launchedHere, bool windowSeen, bool gcWroteDuringRun)
{
    return launchedHere && !windowSeen && !gcWroteDuringRun && exitCode == 1 &&
           ranSeconds >= 0 && ranSeconds <= kFilesProblemSeconds;
}

// Whether a file last written at `writtenAt` (unix seconds, 0 when unknown)
// was written while a game ran that ended at `exitedAt` after `ranSeconds`.
// Unknown counts as written, so the damaged files window stays away.
inline bool written_during_run(long long writtenAt, long long exitedAt, long long ranSeconds)
{
    if (writtenAt <= 0 || exitedAt <= 0) {
        return true;
    }
    return writtenAt >= exitedAt - ranSeconds - 2;
}

// ---- small text helpers -------------------------------------------------------

inline std::string lower_ascii(std::string text)
{
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

inline std::string hex_value(unsigned long long value)
{
    char text[24];
    std::snprintf(text, sizeof(text), "0x%llX", value);
    return text;
}

// The id of one kind of crash: the part of the game and the place in it,
// "engine.dll+0x1A2B" (at most 80 letters). The same crash on the same build
// always gives the same id.
inline std::string crash_signature(const std::string& module, unsigned long long offset)
{
    std::string out = lower_ascii(module.empty() ? std::string("unknown") : module) + "+" + hex_value(offset);
    return out.size() > 80 ? out.substr(0, 80) : out;
}

// A path with the Windows user name swapped for %USERNAME% ("C:\Users\Sam\..."
// becomes "C:\Users\%USERNAME%\..."), so it can be sent without the name.
inline std::string hide_user_name(const std::string& path)
{
    const std::string lower = lower_ascii(path);
    for (const char* marker : {"\\users\\", "/users/"}) {
        const std::size_t at = lower.find(marker);
        if (at == std::string::npos) {
            continue;
        }
        const std::size_t start = at + 7;
        std::size_t end = path.find_first_of("\\/", start);
        if (end == std::string::npos) {
            end = path.size();
        }
        if (end == start) {
            continue;
        }
        return path.substr(0, start) + "%USERNAME%" + path.substr(end);
    }
    return path;
}

// ---- the call chain ---------------------------------------------------------

struct Module {
    std::string name;               // file name only
    unsigned long long base = 0;
    unsigned long long size = 0;
    std::uint32_t stamp = 0;        // the build stamp (TimeDateStamp)
    std::uint32_t versionHigh = 0;  // VS_FIXEDFILEINFO dwFileVersionMS, 0 when not known
    std::uint32_t versionLow = 0;   // dwFileVersionLS
};

// The module that `address` is inside, or null.
inline const Module* module_at(const std::vector<Module>& modules, unsigned long long address)
{
    for (const Module& m : modules) {
        if (address >= m.base && address - m.base < m.size) {
            return &m;
        }
    }
    return nullptr;
}

// The first `most` values on a stack (from its top) that point into a file,
// as "file+0xOFFSET". pointerSize is 4 for the 32-bit game, 8 otherwise.
inline std::vector<std::string> call_chain(const std::vector<Module>& modules, const unsigned char* stack,
                                           std::size_t bytes, unsigned pointerSize, std::size_t most = 24)
{
    std::vector<std::string> out;
    if (stack == nullptr || (pointerSize != 4 && pointerSize != 8)) {
        return out;
    }
    for (std::size_t at = 0; at + pointerSize <= bytes && out.size() < most; at += pointerSize) {
        unsigned long long value = 0;
        for (unsigned i = 0; i < pointerSize; ++i) {
            value |= static_cast<unsigned long long>(stack[at + i]) << (8 * i);
        }
        if (value == 0) {
            continue;
        }
        const Module* m = module_at(modules, value);
        if (m != nullptr) {
            out.push_back(m->name + "+" + hex_value(value - m->base));
        }
    }
    return out;
}

// ---- graphics drivers ---------------------------------------------------------

// Who made the graphics driver a file belongs to, or empty when it is not a
// graphics driver's file. The 32-bit names, as the game loads them.
inline std::string graphics_driver_maker(const std::string& module)
{
    const std::string name = lower_ascii(module);
    static const char* const kNvidia[] = {"nvd3dum.dll", "nvd3dumx.dll", "nvwgf2um.dll", "nvwgf2umx.dll",
                                          "nvoglv32.dll", "nvldumd.dll", "nvumdshim.dll", "nvgpucomp32.dll"};
    static const char* const kAmd[] = {"aticfx32.dll", "atiumdag.dll", "atiumdva.dll", "atidxx32.dll",
                                       "amdxx32.dll", "atiuxpag.dll", "amdxc32.dll", "atiu9pag.dll",
                                       "amdihk32.dll", "atiadlxy.dll"};
    static const char* const kIntel[] = {"igdumdim32.dll", "igd9dxva32.dll", "igdusc32.dll", "igc32.dll",
                                         "igdumd32.dll", "igd9trinity32.dll", "igdgmm32.dll", "igdml32.dll",
                                         "igxelpicd32.dll"};
    for (const char* n : kNvidia) {
        if (name == n) return "NVIDIA";
    }
    for (const char* n : kAmd) {
        if (name == n) return "AMD";
    }
    for (const char* n : kIntel) {
        if (name == n) return "Intel";
    }
    return std::string();
}

// The driver's version as its maker shows it. NVIDIA's files carry
// 31.0.15.5222, which NVIDIA calls 552.22 (the last five digits). Others are
// shown as they are. Empty when the version is not known.
inline std::string driver_version_text(const std::string& maker, std::uint32_t high, std::uint32_t low)
{
    if (high == 0 && low == 0) {
        return std::string();
    }
    const unsigned a = high >> 16, b = high & 0xFFFF, c = low >> 16, d = low & 0xFFFF;
    if (maker == "NVIDIA" && d < 10000) {
        const unsigned n = (c % 10) * 10000 + d;
        char text[24];
        std::snprintf(text, sizeof(text), "%u.%02u", n / 100, n % 100);
        return text;
    }
    char text[48];
    std::snprintf(text, sizeof(text), "%u.%u.%u.%u", a, b, c, d);
    return text;
}

// A build stamp that can be a real date: after 1 Jan 2010 and not in the future.
inline bool plausible_build_date(std::uint32_t stamp, long long now)
{
    return stamp >= 1262304000u && static_cast<long long>(stamp) <= now + 86400;
}

// ---- the refresh rate ---------------------------------------------------------

struct DisplayMode {
    unsigned width = 0;
    unsigned height = 0;
    unsigned hertz = 0;
};

// The highest refresh rate the screen offers at the size it is set to now, or
// 0. Rates over 1000 are ignored (a broken mode list).
inline unsigned best_refresh_rate(const std::vector<DisplayMode>& modes, unsigned width, unsigned height)
{
    unsigned best = 0;
    for (const DisplayMode& m : modes) {
        if (m.width == width && m.height == height && m.hertz <= 1000) {
            best = (std::max)(best, m.hertz);
        }
    }
    return best;
}

// Whether the launch options already pick a refresh rate (-refresh,
// -refreshrate or -freq, any case, with or without a value joined by "=").
inline bool has_refresh_option(const std::string& args)
{
    std::size_t at = 0;
    while (at < args.size()) {
        while (at < args.size() && std::isspace(static_cast<unsigned char>(args[at]))) ++at;
        std::size_t end = at;
        while (end < args.size() && !std::isspace(static_cast<unsigned char>(args[end]))) ++end;
        std::string token = lower_ascii(args.substr(at, end - at));
        const std::size_t equals = token.find('=');
        if (equals != std::string::npos) {
            token.resize(equals);
        }
        if (token == "-refresh" || token == "-refreshrate" || token == "-freq" || token == "+refresh") {
            return true;
        }
        at = end;
    }
    return false;
}

// Only rates above 60 are worth adding: 60 is what the game picks anyway.
// Whether an installer file knows the --repair start option (22 Dec 2026):
// the option is written in it as UTF-16 text, so an older installer, which
// would ignore the option and show its normal screen, is told apart.
inline bool installer_knows_repair(const std::string& bytes)
{
    static const char kWide[] = {'-', 0, '-', 0, 'r', 0, 'e', 0, 'p', 0, 'a', 0, 'i', 0, 'r', 0};
    return bytes.find(std::string(kWide, sizeof(kWide))) != std::string::npos;
}

// A brand-new install, for the refresh rate (the owner, 22 Dec 2026: existing
// players keep their settings, only a new install gets the best rate): no
// launcher settings file and no launcher log from an earlier run.
inline bool counts_as_new_install(bool settingsFileThere, int earlierLauncherLogs)
{
    return !settingsFileThere && earlierLauncherLogs == 0;
}

inline std::string refresh_option_for(unsigned hertz)
{
    return hertz > 60 ? "-refresh " + std::to_string(hertz) : std::string();
}

}  // namespace game_problem
}  // namespace cs
