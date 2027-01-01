#pragma once
// ---------------------------------------------------------------------------
// The quiet warm-up log (25 Dec 2026).
//
// A warm-up routine tells the launcher how it went through the game's console
// log (cs_routine.log). Before, the start config turned that log on for the
// whole routine, so the game wrote every console line to disk while the
// player played. With this switch on, the start config leaves the log off and
// the routine's data file says quietLog = true: the routine script keeps its
// own lines and writes them in one go (assets/game_routine/cs_routine/
// 015_quiet_log.nut), at once for the lines the launcher acts on.
//
// Launcher config key `warmup_quiet_log`: ON unless set to 0. Set to 0, the
// routine works exactly as before.
// ---------------------------------------------------------------------------

#include <map>
#include <string>

namespace cs {
namespace warmup {
namespace quiet_log {

inline constexpr const char* kSwitch = "warmup_quiet_log";
inline constexpr bool kStandard = true;

/** The switch from the launcher's config values: on unless it says 0. */
inline bool on(const std::map<std::string, std::string>& values)
{
    const auto found = values.find(kSwitch);
    return found == values.end() ? kStandard : found->second != "0";
}

/** The start config's log line: none when quiet, else the log on as before. */
inline std::string start_line(bool quiet, const std::string& logName)
{
    return quiet ? std::string() : "con_logfile " + logName + "\n";
}

/** The routine data file's line, read by 015_quiet_log.nut. */
inline std::string data_line(bool quiet)
{
    return std::string("\tquietLog = ") + (quiet ? "true" : "false") + ",\n";
}

}  // namespace quiet_log
}  // namespace warmup
}  // namespace cs
