// Works out a player's usual role from their playstyle. What other files may
// use from here is listed in player_role.hpp.

#include "csgo_project/player_role.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

namespace cs::player_role {
namespace {

double n(const Counts& counts, const char* key)
{
    const auto found = counts.find(key);
    return found != counts.end() && std::isfinite(found->second) ? found->second : 0.0;
}

std::optional<double> div(double a, double b)
{
    if (b > 0.0) {
        return a / b;
    }
    return std::nullopt;
}

// Places a figure between a "not at all" mark and a "very much so" mark, as
// 0 to 1. A figure that is not known counts as 0, like the launcher.
double scale(const std::optional<double>& value, double from, double to)
{
    if (!value) {
        return 0.0;
    }
    return std::max(0.0, std::min(1.0, (*value - from) / (to - from)));
}

}  // namespace

// How well the counts fit each role, best first. `community` is everybody's
// counts added together; pass nullptr when there are too few of them.
std::map<std::string, int> fits(const Counts& c, const Counts* community)
{
    const auto awpShare = div(n(c, "awpKills"), n(c, "killsTimed"));
    const auto tOpening = div(n(c, "tOpeningKills") + n(c, "tOpeningDeaths"), n(c, "tRounds"));
    const auto ctOpening = div(n(c, "ctOpeningKills") + n(c, "ctOpeningDeaths"), n(c, "ctRounds"));
    const auto tFirstFight = div(n(c, "tFirstSum"), n(c, "tFirstN"));
    const auto isolatedShare = div(n(c, "tIsolatedDeaths"), n(c, "tDeaths"));
    const auto lastAliveShare = div(n(c, "tLastAlive"), n(c, "tRounds"));
    const auto lateKillShare = div(n(c, "tLateKills"), n(c, "tKillsTimed"));
    const auto utilityPerRound =
        div(n(c, "flashesThrown") + n(c, "smokesThrown") + n(c, "heThrown") + n(c, "firesThrown"), n(c, "rounds"));
    const auto flashAssistsPerMap = div(n(c, "flashAssists"), n(c, "maps"));
    const auto tradeShare = div(n(c, "tradeKills"), n(c, "tradeChances"));
    const auto spotShare = n(c, "ctPlaceEvents") >= 5 ? div(n(c, "ctPlaceTop"), n(c, "ctPlaceEvents")) : std::nullopt;
    const auto ctSurvived = div(n(c, "ctSurvived"), n(c, "ctRounds"));
    const auto tMateDist = div(n(c, "tMateDistSum"), n(c, "tMateDistN"));

    double awper = scale(awpShare, 0.1, 0.45);
    double entry = 0.65 * scale(tOpening, 0.15, 0.35) + 0.35 * scale(tFirstFight, 48, 24);
    double lurker = 0.35 * scale(isolatedShare, 0.15, 0.45) + 0.35 * scale(lastAliveShare, 0.12, 0.32) +
                    0.3 * scale(lateKillShare, 0.2, 0.5);
    double anchor = 0.5 * scale(spotShare, 0.25, 0.55) + 0.25 * scale(ctOpening, 0.3, 0.1) +
                    0.25 * scale(ctSurvived, 0.25, 0.5);
    double support = 0.4 * scale(utilityPerRound, 1.2, 2.8) + 0.25 * scale(flashAssistsPerMap, 0.5, 3) +
                     0.2 * scale(tradeShare, 0.15, 0.45) + 0.15 * scale(tOpening, 0.25, 0.1);
    if (community != nullptr && tMateDist) {
        const auto others = div(n(*community, "tMateDistSum"), n(*community, "tMateDistN"));
        if (others && *others > 0.0) {
            lurker = 0.6 * lurker + 0.4 * scale(*tMateDist / *others, 1.0, 1.5);
        }
    }
    const auto pct = [](double value) { return static_cast<int>(std::lround(value * 100.0)); };
    return {{"awper", pct(awper)},
            {"entry", pct(entry)},
            {"lurker", pct(lurker)},
            {"anchor", pct(anchor)},
            {"support", pct(support)}};
}

// The role to show and balance on: "" not enough rounds yet, so nothing is said
// "allround" enough rounds, but no role fits clearly otherwise the best fitting
// role, when it scores 50 or more.
std::string main_role(const Counts& counts, const Counts* community)
{
    if (n(counts, "rounds") < kMinRounds) {
        return std::string();
    }
    // Best first; on a tie the launcher keeps the order awper, entry, lurker,
    // anchor, support, so the same order is used here.
    static const char* const kOrder[] = {"awper", "entry", "lurker", "anchor", "support"};
    const std::map<std::string, int> scores = fits(counts, community);
    std::string best;
    int bestScore = -1;
    for (const char* id : kOrder) {
        const int score = scores.at(id);
        if (score > bestScore) {
            bestScore = score;
            best = id;
        }
    }
    return bestScore >= 50 ? best : std::string("allround");
}

}  // namespace cs::player_role

// ---------------------------------------------------------------------------
// Roles by side (22 Dec 2026, the personal coach).
// ---------------------------------------------------------------------------

namespace cs::player_role {
namespace {

double ratio(const Counts& c, const char* a, const char* b)
{
    const double below = n(c, b);
    return below > 0.0 ? n(c, a) / below : -1.0;
}

std::optional<double> opt(double value)
{
    if (value < 0.0) {
        return std::nullopt;
    }
    return value;
}

}  // namespace

const std::vector<std::string>& side_roles(const std::string& side)
{
    // The AWP first: an AWPer who also opens rounds is still the AWPer.
    static const std::vector<std::string> t = {"awper", "entry", "second", "lurker", "support"};
    static const std::vector<std::string> ct = {"awper", "anchor", "rotator", "aggressor"};
    static const std::vector<std::string> none;
    return side == "T" ? t : side == "CT" ? ct : none;
}

bool is_side_role(const std::string& side, const std::string& role)
{
    const auto& roles = side_roles(side);
    return std::find(roles.begin(), roles.end(), role) != roles.end();
}

// How well one side's counts fit each of that side's roles, 0 to 100.
std::map<std::string, int> side_fits(const Counts& c, const std::string& side)
{
    std::map<std::string, int> out;
    const double rounds = n(c, "rounds");
    if (rounds <= 0.0 || (side != "T" && side != "CT")) {
        return out;
    }
    const auto openShare = opt((n(c, "oK") + n(c, "oD")) / rounds);
    const auto firstFight = opt(ratio(c, "firstSum", "firstN"));
    const auto tradeShare = opt(ratio(c, "tradeK", "tradeC"));
    const auto mateDist = opt(ratio(c, "mateDistSum", "mateDistN"));
    const auto utilityPerRound = opt(n(c, "util") / rounds);
    // The AWP: the share of kills made with it, or (reader version 9) the
    // share of bought rounds it was the gun held most.
    double awper = scale(opt(ratio(c, "awpK", "kills")), 0.1, 0.45);
    if (n(c, "mwBuyN") >= 3) {
        awper = std::max(awper, scale(opt(ratio(c, "awpRounds", "mwBuyN")), 0.2, 0.5));
    }
    // AWPer needs proof (coach check, 22 Dec 2026): 3 AWP rounds and 3 AWP
    // kills on the side, or 5 AWP rounds. A side with 1 AWP kill and no AWP
    // rounds, and one with no AWP kills at all, were named AWPer before.
    // Without the main-gun figure (reader before version 9): 3 AWP kills.
    const bool awpProof = n(c, "mwBuyN") > 0
                              ? (n(c, "awpRounds") >= 5 || (n(c, "awpRounds") >= 3 && n(c, "awpK") >= 3))
                              : n(c, "awpK") >= 3;
    if (!awpProof) awper = 0.0;
    const auto pct = [](double value) { return static_cast<int>(std::lround(std::max(0.0, std::min(1.0, value)) * 100.0)); };
    if (side == "T") {
        const double entry = 0.65 * scale(openShare, 0.15, 0.35) + 0.35 * scale(firstFight, 48, 24);
        const double second = 0.45 * scale(tradeShare, 0.15, 0.40) + 0.30 * scale(openShare, 0.25, 0.12) +
                              0.25 * scale(mateDist, 1100, 600);
        const double lurker = 0.30 * scale(opt(ratio(c, "isolated", "deaths")), 0.15, 0.45) +
                              0.25 * scale(opt(n(c, "lastAlive") / rounds), 0.12, 0.32) +
                              0.20 * scale(opt(ratio(c, "lateKills", "kills")), 0.2, 0.5) +
                              0.25 * scale(mateDist, 750, 1300);
        const double support = 0.40 * scale(utilityPerRound, 1.2, 2.8) +
                               0.25 * scale(opt((n(c, "flashAssists") + n(c, "flashLed")) / rounds), 0.03, 0.2) +
                               0.20 * scale(tradeShare, 0.15, 0.45) + 0.15 * scale(openShare, 0.25, 0.1);
        out = {{"entry", pct(entry)}, {"second", pct(second)}, {"lurker", pct(lurker)},
               {"support", pct(support)}, {"awper", pct(awper)}};
    } else {
        // Where they stood 20 s in (reader version 9) is the best sign of an
        // anchor; before that, where their CT kills and deaths were.
        const bool haveSpots = n(c, "p20N") >= 5;
        const auto spot = haveSpots ? opt(ratio(c, "held20", "p20N"))
                                    : (n(c, "placeEvents") >= 5 ? opt(ratio(c, "placeTop", "placeEvents")) : std::nullopt);
        const double anchor = 0.5 * scale(spot, 0.25, 0.55) + 0.25 * scale(openShare, 0.3, 0.1) +
                              0.25 * scale(opt(n(c, "survived") / rounds), 0.25, 0.5);
        const double moved = haveSpots ? scale(opt(ratio(c, "leftN", "p20N")), 0.35, 0.75)
                                       : 0.8 * scale(spot, 0.45, 0.15);
        const double rotator = 0.45 * scale(utilityPerRound, 1.0, 2.4) + 0.55 * moved;
        const double aggressor = 0.65 * scale(openShare, 0.15, 0.35) + 0.35 * scale(firstFight, 40, 20);
        out = {{"anchor", pct(anchor)}, {"rotator", pct(rotator)}, {"aggressor", pct(aggressor)}, {"awper", pct(awper)}};
    }
    return out;
}

namespace {

// The best and second best role of a side, in the side's tie order.
void best_two(const std::map<std::string, int>& fits, const std::string& side, std::string& best, int& bestFit,
              std::string& next, int& nextFit)
{
    best.clear();
    next.clear();
    bestFit = -1;
    nextFit = -1;
    for (const std::string& role : side_roles(side)) {
        const auto found = fits.find(role);
        if (found == fits.end()) continue;
        if (found->second > bestFit) {
            next = best;
            nextFit = bestFit;
            best = role;
            bestFit = found->second;
        } else if (found->second > nextFit) {
            next = role;
            nextFit = found->second;
        }
    }
}

}  // namespace

// This map's role on one side: named when the best fit is kMapFit or more.
SideRole map_role(const Counts& oneMap, const std::string& side)
{
    SideRole out;
    if (n(oneMap, "rounds") < kSideRoundsMin) {
        return out;
    }
    std::string best, next;
    int bestFit = 0, nextFit = 0;
    best_two(side_fits(oneMap, side), side, best, bestFit, next, nextFit);
    out.fit = std::max(0, bestFit);
    out.maps = 1;
    if (!best.empty() && bestFit >= kMapFit) {
        out.role = best;
        out.kind = "map";
    } else {
        out.role = "allround";
        out.kind = "allround";
    }
    return out;
}

// The role over the player's recent maps (newest first; the first kWindowMaps
// are used). Fewer than kLeaningMaps: nothing.
SideRole window_role(const std::vector<Counts>& maps, const std::string& side)
{
    SideRole out;
    Counts total;
    int used = 0;
    for (const Counts& one : maps) {
        if (used >= kWindowMaps) break;
        if (n(one, "rounds") <= 0.0) continue;
        for (const auto& [key, value] : one) {
            if (std::isfinite(value)) total[key] += value;
        }
        ++used;
    }
    out.maps = used;
    if (used < kLeaningMaps || n(total, "rounds") < kSideRoundsMin) {
        return out;
    }
    std::string best, next;
    int bestFit = 0, nextFit = 0;
    best_two(side_fits(total, side), side, best, bestFit, next, nextFit);
    out.fit = std::max(0, bestFit);
    const char* named = used >= kMainMaps ? "main" : "leaning";
    if (!best.empty() && bestFit >= kNameFit && bestFit - nextFit >= kNameGap) {
        out.role = best;
        out.kind = named;
    } else if (!best.empty() && !next.empty() && bestFit >= kFlexFit && nextFit >= kFlexFit) {
        out.role = best;
        out.other = next;
        out.kind = "flex";
    } else {
        out.role = "allround";
        out.kind = "allround";
    }
    return out;
}

// The role the coach speaks to: the one the player set, else this map's when it
// is clear, else the window's (for flex, whichever of the two fit this map
// better), else all-round.
SideRole coach_role(const std::string& setRole, const SideRole& thisMap, const SideRole& window,
                    const Counts& oneMap, const std::string& side)
{
    if (is_side_role(side, setRole)) {
        SideRole out;
        out.role = setRole;
        out.kind = "set";
        out.maps = window.maps;
        return out;
    }
    // The usual role wins unless this map's role is clearly different: at
    // least 15 ahead of the usual one on this map (coach check, 22 Dec 2026).
    if (thisMap.kind == "map" && (window.kind == "main" || window.kind == "leaning") && window.role != thisMap.role) {
        const std::map<std::string, int> fits = side_fits(oneMap, side);
        const auto mine = fits.find(thisMap.role);
        const auto usual = fits.find(window.role);
        const int usualFit = usual != fits.end() ? usual->second : 0;
        if (mine != fits.end() && mine->second - usualFit < kClearlyDifferent) {
            return window;
        }
    }
    if (thisMap.kind == "map") {
        return thisMap;
    }
    if (window.kind == "flex") {
        SideRole out = window;
        const std::map<std::string, int> fits = side_fits(oneMap, side);
        const auto a = fits.find(window.role);
        const auto b = fits.find(window.other);
        if (a != fits.end() && b != fits.end() && b->second > a->second) {
            std::swap(out.role, out.other);
        }
        return out;
    }
    if (window.kind == "main" || window.kind == "leaning") {
        return window;
    }
    SideRole out;
    out.role = "allround";
    out.kind = "allround";
    out.maps = window.maps;
    return out;
}

}  // namespace cs::player_role
