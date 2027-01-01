#pragma once
// ---------------------------------------------------------------------------
// What the cup page shows of the extras before sign-up (25 Dec 2026, rules
// part 7): the doubled prizes for paying Supporters and the weeks of
// Supporter+ and Supporter won. The page (components/CupSupporterPrizes.tsx)
// works the amounts out from the prizes it already has.
//
// Only what is switched on is sent, from the same switches that pay them
// (doubleOn, membersOn). Both stay OFF until the owner says, so with them off the
// page shows nothing new. Never in the Major: the Major has its own service.
// ---------------------------------------------------------------------------

#include "csgo_project/cup_service.hpp"
#include "csgo_project/json.hpp"

namespace cs {
namespace cup_extras {

/** Null when both switches are off. */
inline json::Value view(const CupService::Settings& settings, bool twoVTwo)
{
    if (!settings.doubleOn && !settings.membersOn) return json::Value();
    json::Value out = json::Value::object();
    out.set("teamSize", static_cast<long long>(twoVTwo ? 2 : 5));
    if (settings.doubleOn) {
        json::Value times = json::Value::object();
        times.set("money", static_cast<long long>(std::max(1, settings.doubleMoney)));
        times.set("cases", static_cast<long long>(std::max(1, settings.doubleCases)));
        times.set("stars", static_cast<long long>(std::max(1, settings.doubleStars)));
        out.set("times", std::move(times));
    }
    if (settings.membersOn) {
        json::Value weeks = json::Value::array();
        for (int i = 0; i < 3; ++i) {
            json::Value week = json::Value::object();
            const bool on = settings.memberDays[i] > 0 &&
                            (settings.memberKind[i] == "supporter" || settings.memberKind[i] == "donator");
            week.set("days", static_cast<long long>(on ? settings.memberDays[i] : 0));
            week.set("kind", on ? settings.memberKind[i] : std::string());
            weeks.push_back(std::move(week));
        }
        out.set("weeks", std::move(weeks));
    }
    return out;
}

}  // namespace cup_extras
}  // namespace cs
