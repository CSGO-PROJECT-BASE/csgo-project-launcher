#pragma once
// ---------------------------------------------------------------------------
// How many reports for our figures one internet address may send in an hour
// (30 Dec 2026): installs, sign-up steps, launcher starts with crashes, PC
// details, FPS reports, clips and game reports.
// Nobody is refused anything by these, a report too many is just not counted.
//
// Tested by tools/statistics_limits_tests.cpp.
// ---------------------------------------------------------------------------


#include <string>

namespace cs {
namespace statistics_limits {

constexpr int kInstalls = 30;
constexpr int kSignUpSteps = 60;
constexpr int kLauncherReports = 60;
constexpr int kPcDetails = 30;
constexpr int kFpsReports = 30;
constexpr int kClips = 60;
constexpr int kGameReports = 120;

inline int most(int perHour, const std::string&)
{
    return perHour;
}

}  // namespace statistics_limits
}  // namespace cs
