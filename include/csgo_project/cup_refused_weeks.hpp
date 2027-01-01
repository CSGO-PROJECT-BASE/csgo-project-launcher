#pragma once
// ---------------------------------------------------------------------------
// The free membership weeks the website refused for good (30 Dec 2026), for
// staff: who, which place and the website's word for why. The reason is kept in
// the cup's own record beside the player ("refused: chargeback"; a cup from an
// older host has only "refused"), and the admin cup page shows it
// (components/CupRefusedWeeks.tsx). Players are never told here.
// ---------------------------------------------------------------------------

#include "csgo_project/cup_service.hpp"
#include "csgo_project/json.hpp"

#include <cctype>
#include <set>
#include <string>

namespace cs {
namespace cup_extras {

/** What the cup's record keeps for a refusal: only small letters, digits and _ of the word, at most 40. */
inline std::string refused_mark(const std::string& word)
{
    std::string clean;
    for (const char c : word) {
        const unsigned char u = static_cast<unsigned char>(c);
        if ((std::islower(u) || std::isdigit(u) || c == '_') && clean.size() < 40) clean += c;
    }
    return clean.empty() ? std::string("refused") : "refused: " + clean;
}

/** Adds this cup's refused weeks to `list`. */
inline void add_refused_weeks(const CupService::Cup& cup, json::Value& list)
{
    for (const CupService::Team& team : cup.teams) {
        if (team.place < 1 || team.place > 3) continue;
        std::set<std::string> told;  // somebody swapped out and back in is on both lists
        const auto add = [&](const CupService::Player& player) {
            if (!told.insert(player.id).second) return;
            const auto mark = cup.gifts.find(std::to_string(team.place) + ":" + player.id);
            if (mark == cup.gifts.end() || mark->second.rfind("refused", 0) != 0) return;
            json::Value one = json::Value::object();
            one.set("cupId", static_cast<long long>(cup.cupId));
            one.set("startsAt", cup.startsAt);
            one.set("place", static_cast<long long>(team.place));
            one.set("steamId", player.id);
            one.set("name", player.name);
            one.set("kind", cup.memberKind[team.place - 1]);
            one.set("why", mark->second.size() > 9 ? mark->second.substr(9) : std::string());
            list.push_back(std::move(one));
        };
        for (const CupService::Player& player : team.players) add(player);
        for (const CupService::Player& player : team.kept) add(player);
    }
}

}  // namespace cup_extras
}  // namespace cs
