#pragma once
// ---------------------------------------------------------------------------
// "My connection is bad: smoother players" (24 Dec 2026, the owner Q263: "For
// people on bad connections do that then"; in on 29 Dec 2026). The
// rules only; the reading of the player's files is in src/own_interp.cpp.
//
// Every start, csgo_project_launch.cfg runs after the player's autoexec
// and says how the game draws other players:
//   - with the choice off, everybody gets the standard, cl_interp 0 +
//     cl_interp_ratio 1: one update at 128 a second (8 ms), the smallest the
//     server allows. Also over a value in the player's own autoexec, as the
//     launcher has always done ("our values stay the standard", the owner);
//   - with the choice on, cl_interp_ratio 2: two updates (16 ms). One lost
//     update no longer makes other players jump, and they are seen 8 ms
//     later. It helps against LOST updates, not against a high ping;
//   - with the choice on, a player who sets cl_interp or cl_interp_ratio in
//     their own autoexec.cfg keeps their own.
//
// THE PLAYER'S OWN VALUE IS WRITTEN AGAIN, not just left out (29 Dec 2026).
// The game does not save either setting; its built-in values are 0.03125 and
// 2, together 31 ms. If the launcher left the line out and the game had not
// run that autoexec (the one in the Steam profile folder, see below), the
// player would silently get 31 ms.
//
// Only a sensible value is kept: a ratio from 1 to 5 and a cl_interp up to
// 0.1. The highest ratio is the server's
// own limit, 5 (sv_client_max_interp_ratio, 39 ms at 128 updates).
// ---------------------------------------------------------------------------

#include <cctype>
#include <string>

namespace cs {
namespace interp_choice {

/** The ratio written with the choice on. */
inline constexpr int kSmoothRatio = 2;

/** What of their own a player keeps: at least, at most. */
inline constexpr double kLowestInterp = 0.0;
inline constexpr double kHighestInterp = 0.1;
inline constexpr double kLowestRatio = 1.0;
inline constexpr double kHighestRatio = 5.0;

/**
 * The value the config text itself gives `cvar` (a line or a ;-separated
 * command starting with it), the last one when there are more; empty when it
 * sets none. Comments (//) are left out. Case does not matter, as in the
 * game's console.
 */
inline std::string value_of_cvar(const std::string& text, const std::string& cvar)
{
    const auto lower = [](std::string value) {
        for (char& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return value;
    };
    const char* const kGap = " \t\r\"";
    const std::string want = lower(cvar);
    std::string value;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(start, end - start);
        // Commands end at a ; and the line at a //, but not inside quotes.
        std::size_t from = 0;
        bool quoted = false;
        for (std::size_t i = 0; i <= line.size(); ++i) {
            const bool comment = !quoted && i + 1 < line.size() && line[i] == '/' && line[i + 1] == '/';
            if (i < line.size() && !comment && (quoted || line[i] != ';')) {
                if (line[i] == '"') quoted = !quoted;
                continue;
            }
            const std::string command = line.substr(from, i - from);
            from = i + 1;
            const std::size_t a = command.find_first_not_of(kGap);
            const std::size_t b = a == std::string::npos ? a : command.find_first_of(kGap, a);
            const std::size_t c = b == std::string::npos ? b : command.find_first_not_of(kGap, b);
            if (c != std::string::npos && lower(command.substr(a, b - a)) == want) {
                const std::size_t d = command.find_first_of(kGap, c);
                value = command.substr(c, d == std::string::npos ? d : d - c);
            }
            if (comment) break;
        }
        start = end + 1;
    }
    return value;
}

/** True for a plain number such as 2, 0.031 or .03125 between the two limits. */
inline bool plain_number_between(const std::string& value, double lowest, double highest)
{
    if (value.empty() || value.size() > 12) return false;
    double number = 0.0;
    double part = 0.0;  // 0 before the point, then 0.1, 0.01 and so on
    bool digits = false;
    for (char c : value) {
        if (c == '.' && part == 0.0) {
            part = 0.1;
        } else if (c >= '0' && c <= '9') {
            digits = true;
            number = part == 0.0 ? number * 10.0 + (c - '0') : number + part * (c - '0');
            if (part != 0.0) part /= 10.0;
        } else {
            return false;
        }
    }
    return digits && number >= lowest - 1e-9 && number <= highest + 1e-9;
}

/** The player's own values, as they wrote them. Empty: none, or none we keep. */
struct OwnSettings {
    std::string interp;  // cl_interp
    std::string ratio;   // cl_interp_ratio
    bool any() const { return !interp.empty() || !ratio.empty(); }
};

inline OwnSettings own_settings(const std::string& autoexecText)
{
    OwnSettings own;
    own.interp = value_of_cvar(autoexecText, "cl_interp");
    if (!plain_number_between(own.interp, kLowestInterp, kHighestInterp)) own.interp.clear();
    own.ratio = value_of_cvar(autoexecText, "cl_interp_ratio");
    if (!plain_number_between(own.ratio, kLowestRatio, kHighestRatio)) own.ratio.clear();
    return own;
}

/**
 * Two places can hold an autoexec.cfg: the game's csgo\cfg, and the Steam
 * profile folder beside video.txt (userdata\<account>\<game>\local\cfg).
 * Whether the game runs the second one could not be read from its files, so a
 * value in either counts (decided 24 Dec 2026). With one in both, the one in
 * csgo\cfg is taken: valve.rc runs that file at every start.
 */
inline OwnSettings own_settings_of(const std::string& gameFolderText, const std::string& profileText)
{
    OwnSettings own = own_settings(gameFolderText);
    const OwnSettings profile = own_settings(profileText);
    if (own.interp.empty()) own.interp = profile.interp;
    if (own.ratio.empty()) own.ratio = profile.ratio;
    return own;
}

/** Reads both files, new each time. A missing or unreadable file is none. src/own_interp.cpp */
OwnSettings read_own_settings(const std::string& utf8GameExecutable);

/** The interpolation lines of the launch file. `own` counts only with the choice on. */
inline std::string lines(bool smoothPlayers, const OwnSettings& own)
{
    if (!smoothPlayers) return "cl_interp 0\ncl_interp_ratio 1\n";
    return "cl_interp " + (own.interp.empty() ? std::string("0") : own.interp) + "\n"
         + "cl_interp_ratio " + (own.ratio.empty() ? std::to_string(kSmoothRatio) : own.ratio) + "\n";
}

}  // namespace interp_choice
}  // namespace cs
