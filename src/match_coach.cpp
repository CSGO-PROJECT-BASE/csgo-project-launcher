// The after-match coach: what went well, what did not and how to improve. What
// other files may use from here is listed in match_coach.hpp.

#include "csgo_project/match_coach.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <set>
#include <sstream>

#include "i18n_catalog.hpp"

namespace cs {
namespace match_coach {

namespace {

// One figure the coach judges against the spread. Each is only judged when
// there was enough of it on the map to mean something (minimum of `sample`).
struct Rule {
    const char* id;        // also the figure's name in the analysis and the spread
    bool higherIsBetter;
    bool canBeGood;
    bool canBeBad;
    const char* sample;    // the count that must reach `minimum` ("" = rounds)
    double minimum;
    const char* countKey;  // "count of total" figures; "" when not
    const char* totalKey;
};

// In order of importance: on a tie the earlier one is said first.
const Rule kRules[] = {
    {"openingWinPct", true, true, true, "openingAttempts", 4, "openingKills", "openingAttempts"},
    {"tradedDeathPct", true, true, true, "tradeableDeaths", 4, "tradedDeaths", "tradeableDeaths"},
    {"tradeKillPct", true, true, true, "tradeChances", 3, "tradeKills", "tradeChances"},
    {"adr", true, true, true, "", 8, "", ""},
    {"kast", true, true, true, "", 8, "", ""},
    {"unusedUtility", false, false, true, "deaths", 5, "", ""},
    {"utilityAdr", true, true, true, "", 8, "", ""},
    {"enemiesPerFlash", true, true, true, "flashesThrown", 4, "", ""},
    {"teamPerFlash", false, false, true, "flashesThrown", 4, "teamFlashed", "flashesThrown"},
    {"crosshairDegrees", false, true, true, "", 8, "", ""},
    {"counterStrafe", true, true, true, "", 8, "", ""},
    {"headshotPct", true, true, true, "kills", 8, "headshotKills", "kills"},
    {"sprayAccuracy", true, true, true, "", 8, "", ""},
    {"reactionMs", false, true, true, "", 8, "", ""},
    {"clutchWinPct", true, true, false, "clutches", 2, "clutchesWon", "clutches"},
    {"swing", true, true, false, "", 8, "", ""},
};

const Rule* rule_for(const std::string& id)
{
    for (const Rule& rule : kRules) {
        if (id == rule.id) return &rule;
    }
    return nullptr;
}

constexpr int kMostGood = 3;
constexpr int kMostWork = 4;   // a team kill and three more
constexpr int kMostMoments = 4;
constexpr int kGoodFrom = 7;   // better than 7 in 10 or more: did well
constexpr int kBadTo = 2;      // better than 2 in 10 or fewer: work on
constexpr double kSideGap = 0.35;
constexpr int kSideRounds = 5;
constexpr int kFormMaps = 3;   // own maps needed before "your usual" is said
constexpr double kFormGap = 0.15;
constexpr int kEcoBrokenEquipment = 2500;  // the same line the reader uses
constexpr int kFullBuy = 3500;

double figure(const json::Value& metrics, const std::string& key)
{
    if (key == "openingAttempts") {
        return metrics["openingKills"].as_number() + metrics["openingDeaths"].as_number();
    }
    return metrics[key].as_number();
}

bool has_figure(const json::Value& metrics, const std::string& key)
{
    return metrics.has(key) && metrics[key].is_number() && std::isfinite(metrics[key].as_number());
}

double round2(double value)
{
    return std::round(value * 100) / 100;
}

// ---------------------------------------------------------------------------
// The map from the player's point of view, one entry a round.
// ---------------------------------------------------------------------------

struct RoundView {
    int n = 0;
    bool played = false;
    bool won = false;
    std::string side;  // "T" or "CT"
    std::string buy;   // the player's team's buy: pistol, eco, force, full
    int k = 0;
    int d = 0;
    int a = 0;
    int dmg = 0;
    int equip = 0;
    bool survived = true;
    double swing = 0;
    double weight = 1;
    double firstKillT = -1;
    std::string firstKillPlace;
    bool openingKill = false;
    bool openingDeath = false;
    double deathT = -1;
    std::string deathPlace;
    bool deathTraded = false;
    bool teamKilled = false;  // died to a team-mate
};

std::string other_side(const std::string& side)
{
    return side == "T" ? "CT" : side == "CT" ? "T" : std::string();
}

// What each player did round by round.
std::vector<RoundView> round_views(const json::Value& player, const json::Value& rounds)
{
    std::vector<RoundView> out;
    const std::string steamId = player["steamId"].as_string();
    const long long team = player["team"].as_integer(-1);
    for (const json::Value& round : rounds.items()) {
        RoundView view;
        view.n = static_cast<int>(round["n"].as_integer(0));
        const json::Value& me = round["players"][steamId];
        if (me.is_object()) {
            view.played = true;
            view.side = me["side"].as_string();
            view.k = static_cast<int>(me["k"].as_integer(0));
            view.d = static_cast<int>(me["d"].as_integer(0));
            view.a = static_cast<int>(me["a"].as_integer(0));
            view.dmg = static_cast<int>(std::lround(me["dmg"].as_number()));
            view.equip = static_cast<int>(me["equip"].as_integer(0));
            view.survived = me["survived"].as_bool(view.d == 0);
            view.swing = me["swing"].as_number();
        }
        view.weight = round["weight"].as_number(1.0);
        const json::Value::Array& kills = round["kills"].items();
        bool openingSeen = false;
        for (std::size_t i = 0; i < kills.size(); ++i) {
            const json::Value& kill = kills[i];
            const bool opening = kill["opening"].as_bool() && !openingSeen;
            if (kill["opening"].as_bool()) {
                openingSeen = true;
            }
            const std::string& killer = kill["killer"].as_string();
            const std::string& victim = kill["victim"].as_string();
            if (killer == steamId && victim != steamId && !kill["teamKill"].as_bool()) {
                if (view.firstKillT < 0) {
                    view.firstKillT = kill["t"].as_number();
                    view.firstKillPlace = kill["kp"].as_string();
                }
                if (view.side.empty()) {
                    view.side = kill["killerSide"].as_string();
                }
                if (opening) {
                    view.openingKill = true;
                }
            }
            if (victim == steamId && view.deathT < 0) {
                view.played = true;
                view.deathT = kill["t"].as_number();
                view.deathPlace = kill["vp"].as_string();
                view.survived = false;
                view.teamKilled = kill["teamKill"].as_bool();
                if (view.side.empty() && !view.teamKilled) {
                    view.side = other_side(kill["killerSide"].as_string());
                }
                if (opening) {
                    view.openingDeath = true;
                }
                for (std::size_t j = i + 1; j < kills.size(); ++j) {
                    if (kills[j]["victim"].as_string() == killer && kills[j]["trade"].as_bool()) {
                        view.deathTraded = true;
                        break;
                    }
                }
            }
        }
        if (team >= 0 && round.has("winTeam")) {
            view.won = round["winTeam"].as_integer(-1) == team;
        } else {
            view.won = !view.side.empty() && round["winner"].as_string() == view.side;
        }
        if (view.side == "T") {
            view.buy = round["tBuy"].as_string();
        } else if (view.side == "CT") {
            view.buy = round["ctBuy"].as_string();
        }
        out.push_back(std::move(view));
    }
    return out;
}

// What is behind one point: the moments to watch, the rounds, and the places.
struct Evidence {
    std::vector<Moment> moments;
    std::vector<int> rounds;
    std::vector<std::string> places;
};

void add(Evidence& evidence, int round, double t, const std::string& place)
{
    evidence.moments.push_back({round, std::max(0.0, t)});
    evidence.rounds.push_back(round);
    if (!place.empty()) {
        evidence.places.push_back(place);
    }
}

const RoundView* view_of(const std::vector<RoundView>& views, int round)
{
    for (const RoundView& view : views) {
        if (view.n == round) return &view;
    }
    return nullptr;
}

Evidence from_review(const json::Value& player, const std::vector<RoundView>& views, const std::string& kind)
{
    Evidence evidence;
    std::set<int> seen;
    for (const json::Value& item : player["review"].items()) {
        if (item["kind"].as_string() != kind) continue;
        const int round = static_cast<int>(item["round"].as_integer(0));
        if (!seen.insert(round).second) continue;
        const RoundView* view = view_of(views, round);
        add(evidence, round, item["t"].as_number(), view != nullptr ? view->deathPlace : std::string());
    }
    return evidence;
}

// The rounds and moments behind a point. `good` says which way it went.
Evidence evidence_for(const std::string& id, bool good, const json::Value& player,
                      const std::vector<RoundView>& views, const std::string& spot)
{
    Evidence evidence;
    if (id == "openingWinPct") {
        for (const RoundView& view : views) {
            if (good && view.openingKill) add(evidence, view.n, view.firstKillT, view.firstKillPlace);
            if (!good && view.openingDeath) add(evidence, view.n, view.deathT, view.deathPlace);
        }
    } else if (id == "tradedDeathPct" && !good) {
        evidence = from_review(player, views, "isolatedDeath");
        if (evidence.rounds.empty()) {
            for (const RoundView& view : views) {
                if (view.deathT >= 0 && !view.deathTraded && !view.teamKilled) {
                    add(evidence, view.n, view.deathT, view.deathPlace);
                }
            }
        }
    } else if (id == "kast" && !good) {
        for (const RoundView& view : views) {
            if (view.played && view.k == 0 && view.a == 0 && !view.survived && !view.deathTraded) {
                add(evidence, view.n, view.deathT, view.deathPlace);
            }
        }
    } else if (id == "adr") {
        for (const RoundView& view : views) {
            if (good && view.dmg >= 100) add(evidence, view.n, view.firstKillT, view.firstKillPlace);
            if (!good && view.played && view.dmg == 0 && !view.survived) add(evidence, view.n, view.deathT, view.deathPlace);
        }
    } else if (id == "unusedUtility" && !good) {
        evidence = from_review(player, views, "unusedUtility");
    } else if ((id == "teamPerFlash" || id == "teamBlindDeaths") && !good) {
        evidence = from_review(player, views, "teamFlash");
    } else if (id == "teamKill") {
        evidence = from_review(player, views, "teamKill");
    } else if (id == "clutchWinPct" && good) {
        evidence = from_review(player, views, "clutchWon");
    } else if (id == "swing" && good) {
        std::vector<const RoundView*> best;
        for (const RoundView& view : views) {
            if (view.swing > 0 && view.k > 0) best.push_back(&view);
        }
        std::stable_sort(best.begin(), best.end(), [](const RoundView* a, const RoundView* b) { return a->swing > b->swing; });
        for (const RoundView* view : best) {
            add(evidence, view->n, view->firstKillT, view->firstKillPlace);
        }
    } else if (id == "weakT" || id == "weakCT") {
        const std::string side = id == "weakT" ? "T" : "CT";
        for (const RoundView& view : views) {
            if (view.side == side && view.deathT >= 0 && view.dmg < 50) add(evidence, view.n, view.deathT, view.deathPlace);
        }
    } else if (id == "ecoBroken") {
        for (const RoundView& view : views) {
            if (view.buy == "eco" && view.equip >= kEcoBrokenEquipment) add(evidence, view.n, 0, std::string());
        }
    } else if (id == "deathSpot") {
        // `spot` is "<side>|<place>".
        const std::size_t bar = spot.find('|');
        const std::string side = spot.substr(0, bar);
        const std::string where = bar == std::string::npos ? std::string() : spot.substr(bar + 1);
        for (const RoundView& view : views) {
            if (view.side == side && view.deathT >= 0 && !view.teamKilled && view.deathPlace == where) {
                add(evidence, view.n, view.deathT, view.deathPlace);
            }
        }
    }
    return evidence;
}

// Adds where and when it happened to a point.
void fill_from_evidence(Point& point, const Evidence& evidence, const std::vector<RoundView>& views)
{
    point.moments.assign(evidence.moments.begin(),
                         evidence.moments.begin() +
                             static_cast<std::ptrdiff_t>(std::min<std::size_t>(evidence.moments.size(), kMostMoments)));
    if (views.empty() || evidence.rounds.empty()) {
        return;
    }
    point.rounds = static_cast<int>(evidence.rounds.size());
    int lost = 0;
    int known = 0;
    for (const int round : evidence.rounds) {
        if (const RoundView* view = view_of(views, round)) {
            ++known;
            if (!view->won) ++lost;
        }
    }
    point.lostRounds = known == point.rounds ? lost : -1;
    // The place it happened most, when that is a real pattern.
    std::map<std::string, int> counts;
    for (const std::string& place : evidence.places) counts[place] += 1;
    for (const auto& [place, count] : counts) {
        if (count > point.where.count) point.where = {place, count, point.rounds};
    }
    if (point.where.count < 2 || point.where.of < 3 || point.where.count * 10 < point.where.of * 4) {
        point.where = Where{};
    }
}

std::string verdict_for(int better, double rating)
{
    if (better >= 0) {
        if (better >= 8) return "great";
        if (better >= 6) return "good";
        if (better >= 4) return "average";
        if (better >= 2) return "tough";
        return "rough";
    }
    if (rating >= 1.20) return "great";
    if (rating >= 1.05) return "good";
    if (rating >= 0.95) return "average";
    if (rating >= 0.80) return "tough";
    return "rough";
}

std::string number_text(double value, int places)
{
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.*f", places, value);
    return buffer;
}

// Which way is better for an id the coach can follow up on, and the player's
// figure for it on this map. False when it cannot be measured on this map.
bool value_of(const std::string& id, const json::Value& player, double& value, bool& higherIsBetter)
{
    const json::Value& metrics = player["metrics"];
    const double rounds = metrics["rounds"].as_number();
    if (const Rule* rule = rule_for(id)) {
        higherIsBetter = rule->higherIsBetter;
        if (!has_figure(metrics, id)) return false;
        value = metrics[id].as_number();
        return true;
    }
    if (id == "weakT" || id == "weakCT") {
        const json::Value& side = player[id == "weakT" ? "t" : "ct"];
        higherIsBetter = true;
        if (!has_figure(side, "rating") || side["rounds"].as_number() < kSideRounds) return false;
        value = side["rating"].as_number();
        return true;
    }
    higherIsBetter = false;
    if (id == "teamKill") {
        value = metrics["teamKills"].as_number();
        return rounds > 0;
    }
    if (id == "ecoBroken" || id == "bombLost" || id == "teamBlindDeaths" || id == "missedTrades") {
        if (!has_figure(metrics, id)) return false;
        value = metrics[id].as_number();
        return true;
    }
    if (id == "damageUnfinished") {
        if (!has_figure(metrics, id) || rounds <= 0) return false;
        value = metrics[id].as_number() / rounds;
        return true;
    }
    return false;
}

// The practice plan for one thing to work on, best drill first.
std::vector<Drill> drills_for(const std::string& id)
{
    if (id == "openingWinPct") return {{"dmPeeks", 10}, {"prefireMap", 10}};
    if (id == "tradedDeathPct") return {{"replayDeaths", 10}, {"buddyUp", 0}};
    if (id == "tradeKillPct" || id == "missedTrades") return {{"buddyUp", 0}, {"replayDeaths", 10}};
    if (id == "adr") return {{"nadeLineups", 15}, {"dmRifle", 10}};
    if (id == "kast") return {{"buddyUp", 0}, {"saveRule", 0}};
    if (id == "unusedUtility") return {{"utilityFirst", 0}, {"nadeLineups", 15}};
    if (id == "utilityAdr") return {{"nadeLineups", 15}};
    if (id == "enemiesPerFlash") return {{"popFlashes", 15}};
    if (id == "teamPerFlash" || id == "teamBlindDeaths") return {{"callFlashes", 0}, {"popFlashes", 15}};
    if (id == "crosshairDegrees") return {{"prefireMap", 10}, {"dmHeadLevel", 10}};
    if (id == "counterStrafe") return {{"dmStrafe", 10}};
    if (id == "headshotPct") return {{"dmHeadLevel", 10}, {"botsHeads", 10}};
    if (id == "sprayAccuracy") return {{"recoilWall", 10}};
    if (id == "reactionMs") return {{"botsReact", 10}, {"prefireMap", 10}};
    if (id == "weakT" || id == "weakCT") return {{"replaySide", 10}};
    if (id == "teamKill") return {{"checkTarget", 0}};
    if (id == "ecoBroken") return {{"saveRule", 0}};
    if (id == "bombLost") return {{"bombRule", 0}};
    if (id == "deathSpot") return {{"replaySpot", 10}, {"newAngle", 0}};
    if (id == "damageUnfinished") return {{"finishKills", 0}};
    return {};
}

}  // namespace

// A place name as people say it: "BombsiteA" -> "Bombsite A", "LongDoors" ->
// "Long Doors".
std::string place_name(const std::string& place)
{
    std::string out;
    for (std::size_t i = 0; i < place.size(); ++i) {
        const char c = place[i];
        if (c == '_') {
            if (!out.empty() && out.back() != ' ') out.push_back(' ');
            continue;
        }
        if (i > 0 && !out.empty() && out.back() != ' ') {
            const unsigned char u = static_cast<unsigned char>(c);
            const unsigned char prev = static_cast<unsigned char>(place[i - 1]);
            const bool nextLower = i + 1 < place.size() && std::islower(static_cast<unsigned char>(place[i + 1]));
            if ((std::isupper(u) && (std::islower(prev) || std::isdigit(prev) || (std::isupper(prev) && nextLower))) ||
                (std::isdigit(u) && std::isalpha(prev))) {
                out.push_back(' ');
            }
        }
        out.push_back(c);
    }
    if (out == "Snipers Nest") return "Sniper's Nest";
    // The game writes some names with a small "of": "TopofMid" -> "Top of Mid".
    for (std::size_t at = 1; (at = out.find("of ", at)) != std::string::npos; ++at) {
        if (std::islower(static_cast<unsigned char>(out[at - 1])) && at + 3 < out.size() &&
            std::isupper(static_cast<unsigned char>(out[at + 3]))) {
            out.insert(at, " ");
            ++at;
        }
    }
    return out;
}

// Better than how many in 10 (0..9), or -1 without a spread.
int better_than(double value, const std::vector<double>& deciles, bool higherIsBetter)
{
    if (deciles.size() != 9 || !std::isfinite(value)) {
        return -1;
    }
    int better = 0;
    for (const double edge : deciles) {
        if (higherIsBetter ? value > edge : value < edge) {
            ++better;
        }
    }
    return better;
}

// The deciles out of a community answer ({"deciles":{"adr":[...],...}}).
Deciles deciles_from(const json::Value& community)
{
    Deciles out;
    for (const auto& member : community["deciles"].members()) {
        std::vector<double> values;
        for (const json::Value& item : member.second.items()) {
            values.push_back(item.as_number());
        }
        if (values.size() == 9) {
            out[member.first] = std::move(values);
        }
    }
    return out;
}

// The same with the whole analysis, so the personal coach can see every player,
// the grenades and the reader's version.
Result build_full(const json::Value& player, const json::Value& root, const Deciles& deciles, double rating,
                  const std::string& against, const Context& context)
{
    Result result = build(player, root["rounds"], deciles, rating, against, context);
    if (result.ok) {
        personal(result, player, root, context);
        // Second read, answer 2: the older summary (its good and work lines,
        // focus and drills) is no longer on the screen, opens with the vague
        // weak side line and can disagree with the points. Best round and the
        // round that hurt most stay, for the fold-out. The focus stays: the
        // personal coach set it to its own first fix, and next map's follow-up
        // reads it.
        result.good.clear();
        result.work.clear();
        result.drills.clear();
    }
    return result;
}

Result build(const json::Value& player, const json::Value& rounds, const Deciles& deciles, double rating,
             const std::string& against)
{
    return build(player, rounds, deciles, rating, against, Context{});
}

// Works out what went well, what did not and the goal for the next match.
Result build(const json::Value& player, const json::Value& rounds, const Deciles& deciles, double rating,
             const std::string& against, const Context& context)
{
    Result result;
    const json::Value& metrics = player["metrics"];
    result.rounds = static_cast<int>(metrics["rounds"].as_integer(0));
    if (result.rounds <= 0) {
        return result;
    }
    result.ok = true;
    result.against = against;
    result.rating = rating;
    if (const auto found = deciles.find("rating"); found != deciles.end()) {
        result.ratingBetter = better_than(rating, found->second, true);
    }
    result.verdict = verdict_for(result.ratingBetter, rating);
    result.teamPlace = context.teamPlace;
    result.teamSize = context.teamSize;
    const bool haveForm = context.historyMaps >= kFormMaps;
    if (haveForm) {
        result.formMaps = context.historyMaps;
        if (const auto found = context.usual.find("rating"); found != context.usual.end()) {
            result.usualRating = found->second;
        }
        result.bestRating = context.bestRating;
    }

    const std::vector<RoundView> views = round_views(player, rounds);
    const auto usual_for = [&](const std::string& id, Point& point) {
        if (!haveForm) return;
        const std::string key = id == "weakT" ? "tRating" : id == "weakCT" ? "ctRating" : id;
        if (const auto found = context.usual.find(key); found != context.usual.end()) {
            point.hasUsual = true;
            point.usual = found->second;
        }
    };

    struct Candidate {
        Point point;
        int order = 0;
        int sortKey = 0;  // like `better`, also for points with no spread
        bool good = false;
        bool bad = false;
        bool fallbackOnly = false;  // only named when nothing else is weak
    };
    std::vector<Candidate> candidates;
    int order = 0;
    for (const Rule& rule : kRules) {
        ++order;
        if (!has_figure(metrics, rule.id)) {
            continue;
        }
        const double sample = rule.sample[0] == '\0' ? static_cast<double>(result.rounds) : figure(metrics, rule.sample);
        if (sample < rule.minimum) {
            continue;
        }
        const auto spread = deciles.find(rule.id);
        if (spread == deciles.end()) {
            continue;
        }
        Candidate candidate;
        candidate.order = order;
        candidate.point.id = rule.id;
        candidate.point.value = metrics[rule.id].as_number();
        candidate.point.better = better_than(candidate.point.value, spread->second, rule.higherIsBetter);
        candidate.sortKey = candidate.point.better;
        if (rule.countKey[0] != '\0') {
            candidate.point.count = static_cast<int>(std::lround(figure(metrics, rule.countKey)));
            candidate.point.total = static_cast<int>(std::lround(figure(metrics, rule.totalKey)));
        }
        candidate.good = rule.canBeGood && candidate.point.better >= kGoodFrom;
        candidate.bad = rule.canBeBad && candidate.point.better >= 0 && candidate.point.better <= kBadTo;
        // The goal for next match: the middle of the player's rank.
        if (rule.canBeBad && candidate.point.better >= 0 && candidate.point.better <= 4) {
            candidate.point.hasTarget = true;
            candidate.point.target = spread->second[4];
        }
        usual_for(rule.id, candidate.point);
        candidates.push_back(std::move(candidate));
    }

    // Mistakes that need no spread: they are mistakes whoever makes them.
    const auto absolute = [&](const char* id, double value, int sortKey, bool hasTarget, double target) {
        Candidate candidate;
        candidate.order = 100 + static_cast<int>(candidates.size());
        candidate.point.id = id;
        candidate.point.value = value;
        candidate.point.count = static_cast<int>(std::lround(value));
        candidate.point.hasTarget = hasTarget;
        candidate.point.target = target;
        candidate.sortKey = sortKey;
        candidate.bad = sortKey <= kBadTo;
        candidate.fallbackOnly = sortKey > kBadTo;
        candidates.push_back(std::move(candidate));
    };
    if (metrics["ecoBroken"].as_number() >= 2) {
        absolute("ecoBroken", metrics["ecoBroken"].as_number(), 1, true, 0);
    }
    if (metrics["teamBlindDeaths"].as_number() >= 1) {
        absolute("teamBlindDeaths", metrics["teamBlindDeaths"].as_number(), 1, true, 0);
    }
    if (metrics["bombLost"].as_number() >= 1) {
        absolute("bombLost", metrics["bombLost"].as_number(), 2, true, 0);
    }
    if (metrics["missedTrades"].as_number() >= 3) {
        const double missed = metrics["missedTrades"].as_number();
        absolute("missedTrades", missed, 2, true, std::floor(missed / 2));
    }
    if (const double unfinished = metrics["damageUnfinished"].as_number();
        unfinished >= 300 && unfinished / result.rounds >= 22) {
        absolute("damageUnfinished", unfinished / result.rounds, 3, false, 0);
        candidates.back().point.count = 0;
    }
    // One place on the map where the player kept dying, on one side.
    std::string spotKey;
    {
        std::map<std::string, int> sideDeaths;
        std::map<std::string, int> spot;
        for (const RoundView& view : views) {
            if (view.deathT < 0 || view.teamKilled || view.side.empty()) continue;
            sideDeaths[view.side] += 1;
            if (!view.deathPlace.empty()) spot[view.side + "|" + view.deathPlace] += 1;
        }
        int best = 0;
        for (const auto& [key, count] : spot) {
            const int of = sideDeaths[key.substr(0, key.find('|'))];
            if (count >= 3 && count * 10 >= of * 4 && count > best) {
                best = count;
                spotKey = key;
            }
        }
        if (!spotKey.empty()) {
            absolute("deathSpot", best, 2, false, 0);
            Point& point = candidates.back().point;
            point.side = spotKey.substr(0, spotKey.find('|'));
            point.total = sideDeaths[point.side];
        }
    }

    // Did well: the best few, strongest first.
    std::vector<const Candidate*> good;
    for (const Candidate& candidate : candidates) {
        if (candidate.good) good.push_back(&candidate);
    }
    std::stable_sort(good.begin(), good.end(), [](const Candidate* a, const Candidate* b) {
        return a->sortKey != b->sortKey ? a->sortKey > b->sortKey : a->order < b->order;
    });
    for (const Candidate* candidate : good) {
        if (static_cast<int>(result.good.size()) >= kMostGood) break;
        Point point = candidate->point;
        point.hasTarget = false;
        fill_from_evidence(point, evidence_for(point.id, true, player, views, std::string()), views);
        result.good.push_back(std::move(point));
    }
    // Flashes that led to kills, when there were plenty: a good habit to name.
    if (static_cast<int>(result.good.size()) < kMostGood && metrics["flashesLedToKill"].as_number() >= 3) {
        Point point;
        point.id = "flashesLedToKill";
        point.value = metrics["flashesLedToKill"].as_number();
        point.count = static_cast<int>(std::lround(point.value));
        point.total = static_cast<int>(std::lround(metrics["flashesThrown"].as_number()));
        result.good.push_back(std::move(point));
    }

    // Work on. Team kills first: there is never a good reason for one.
    {
        Point point;
        point.id = "teamKill";
        fill_from_evidence(point, evidence_for("teamKill", false, player, views, std::string()), views);
        if (!point.moments.empty()) {
            point.value = metrics["teamKills"].as_number(static_cast<double>(point.moments.size()));
            point.count = static_cast<int>(std::lround(point.value));
            point.hasTarget = true;
            point.target = 0;
            point.where = Where{};
            result.work.push_back(std::move(point));
        }
    }
    std::vector<Point> bad;
    // One side much weaker than the other.
    {
        const json::Value& t = player["t"];
        const json::Value& ct = player["ct"];
        if (t["rounds"].as_number() >= kSideRounds && ct["rounds"].as_number() >= kSideRounds &&
            has_figure(t, "rating") && has_figure(ct, "rating")) {
            const double tRating = t["rating"].as_number();
            const double ctRating = ct["rating"].as_number();
            if (std::fabs(tRating - ctRating) >= kSideGap) {
                Point point;
                point.id = tRating < ctRating ? "weakT" : "weakCT";
                point.side = tRating < ctRating ? "T" : "CT";
                point.value = std::min(tRating, ctRating);
                // The stronger side's rating, kept in count as hundredths.
                point.count = static_cast<int>(std::lround(std::max(tRating, ctRating) * 100));
                point.hasTarget = true;
                point.target = round2(std::max(tRating, ctRating) - 0.2);
                usual_for(point.id, point);
                bad.push_back(std::move(point));
            }
        }
    }
    std::vector<const Candidate*> weak;
    for (const Candidate& candidate : candidates) {
        if (candidate.bad) weak.push_back(&candidate);
    }
    std::stable_sort(weak.begin(), weak.end(), [](const Candidate* a, const Candidate* b) {
        return a->sortKey != b->sortKey ? a->sortKey < b->sortKey : a->order < b->order;
    });
    for (const Candidate* candidate : weak) {
        const std::string& id = candidate->point.id;
        bool same = false;  // the same thing said twice
        for (const Candidate* other : weak) {
            if (id == "missedTrades" && other->point.id == "tradeKillPct") same = true;
            if (id == "teamBlindDeaths" && other->point.id == "teamPerFlash") same = true;
        }
        if (!same) bad.push_back(candidate->point);
    }
    // Nothing clearly weak: still name the one thing that would help most,
    // as long as it is below the middle.
    if (bad.empty()) {
        const Candidate* weakest = nullptr;
        for (const Candidate& candidate : candidates) {
            const Rule* rule = rule_for(candidate.point.id);
            const bool canBeBad = rule == nullptr || rule->canBeBad;
            if (!canBeBad || candidate.sortKey < 0 || candidate.sortKey > 4) continue;
            if (weakest == nullptr || candidate.sortKey < weakest->sortKey) weakest = &candidate;
        }
        if (weakest != nullptr) {
            bad.push_back(weakest->point);
        }
    }
    const std::string spotPlace = spotKey.empty() ? std::string() : spotKey.substr(spotKey.find('|') + 1);
    for (Point& point : bad) {
        if (static_cast<int>(result.work.size()) >= kMostWork) break;
        if (point.id == "deathSpot") {
            fill_from_evidence(point, evidence_for(point.id, false, player, views, spotKey), views);
            point.where = {spotPlace, point.count, point.total};
        } else {
            fill_from_evidence(point, evidence_for(point.id, false, player, views, std::string()), views);
        }
        result.work.push_back(std::move(point));
    }
    // A death spot that another point already names as its place is not said twice.
    if (!spotPlace.empty()) {
        bool named = false;
        for (const Point& point : result.work) {
            named = named || (point.id != "deathSpot" && point.where.place == spotPlace);
        }
        if (named) {
            result.work.erase(std::remove_if(result.work.begin(), result.work.end(),
                                             [](const Point& point) { return point.id == "deathSpot"; }),
                              result.work.end());
        }
    }

    // Each place is named once, with the first point it belongs to.
    {
        std::set<std::string> named;
        for (Point& point : result.work) {
            if (point.where.place.empty()) continue;
            if (!named.insert(point.where.place).second && point.id != "deathSpot") point.where = Where{};
        }
    }

    // The focus: the first thing to work on that practice can fix.
    for (const Point& point : result.work) {
        if (point.id != "teamKill") {
            result.focus = point.id;
            break;
        }
    }
    if (result.focus.empty() && !result.work.empty()) {
        result.focus = result.work.front().id;
    }
    // The practice plan: the focus's drills, then one for each next point.
    {
        std::set<std::string> seen;
        const auto take = [&](const std::string& id, std::size_t most) {
            std::size_t taken = 0;
            for (const Drill& drill : drills_for(id)) {
                if (result.drills.size() >= 3 || taken >= most) break;
                if (seen.insert(drill.id).second) {
                    result.drills.push_back(drill);
                    ++taken;
                }
            }
        };
        take(result.focus, 2);
        for (const Point& point : result.work) {
            if (point.id != result.focus) take(point.id, 1);
        }
    }

    // How the player did on what the coach asked last time.
    if (context.hasLast && !context.lastFocus.empty()) {
        double now = 0;
        bool higherIsBetter = true;
        if (value_of(context.lastFocus, player, now, higherIsBetter)) {
            FollowUp& follow = result.followUp;
            follow.has = true;
            follow.id = context.lastFocus;
            follow.before = context.lastValue;
            follow.now = now;
            follow.hasTarget = context.lastHasTarget;
            follow.target = context.lastTarget;
            const double gain = higherIsBetter ? now - context.lastValue : context.lastValue - now;
            const double step = std::max(std::fabs(context.lastValue) * 0.06, 0.009);
            const bool met = follow.hasTarget && (higherIsBetter ? now >= follow.target : now <= follow.target);
            follow.state = met ? "met" : gain > step ? "better" : gain < -step ? "worse" : "same";
        }
    }

    // The coach's opening words: how this map compares, and the story of it.
    if (haveForm && result.usualRating > 0) {
        const double gap = rating - result.usualRating;
        if (context.historyMaps >= 5 && context.bestRating > 0 && rating > context.bestRating) {
            result.story.push_back({"bestInMaps", rating, result.usualRating, context.historyMaps + 1, 0});
        } else if (gap >= kFormGap) {
            result.story.push_back({"formUp", rating, result.usualRating, context.historyMaps, 0});
        } else if (gap <= -kFormGap) {
            result.story.push_back({"formDown", rating, result.usualRating, context.historyMaps, 0});
        }
    }
    if (context.teamPlace == 1 && context.teamSize >= 2 && result.verdict != "rough") {
        result.story.push_back({"topOfTeam", 0, 0, 1, context.teamSize});
    }
    {
        const double openers = metrics["openingKills"].as_number();
        const double converted = metrics["openingKillRoundsWon"].as_number();
        if (openers >= 4 && metrics.has("openingKillRoundsWon")) {
            const double share = converted / openers;
            if (share <= 0.4) {
                result.story.push_back({"notConverted", 0, 0, static_cast<int>(converted), static_cast<int>(openers)});
            } else if (share >= 0.8) {
                result.story.push_back({"converted", 0, 0, static_cast<int>(converted), static_cast<int>(openers)});
            }
        }
    }
    {
        double bigDamage = 0, restDamage = 0;
        int big = 0, rest = 0;
        for (const RoundView& view : views) {
            if (!view.played) continue;
            if (view.weight >= 1.3) {
                bigDamage += view.dmg;
                ++big;
            } else {
                restDamage += view.dmg;
                ++rest;
            }
        }
        if (big >= 4 && rest >= 4) {
            const double inBig = bigDamage / big;
            const double inRest = restDamage / rest;
            if (inBig - inRest >= 25) {
                result.story.push_back({"bigRoundsUp", std::round(inBig), std::round(inRest), big, 0});
            } else if (inRest - inBig >= 25) {
                result.story.push_back({"bigRoundsDown", std::round(inBig), std::round(inRest), big, 0});
            }
        }
    }
    {
        int pistols = 0, kills = 0, deaths = 0, won = 0;
        for (const RoundView& view : views) {
            if (!view.played || view.buy != "pistol") continue;
            ++pistols;
            kills += view.k;
            deaths += view.survived ? 0 : 1;
            won += view.won ? 1 : 0;
        }
        if (pistols >= 2 && kills >= 3) {
            result.story.push_back({"pistolsStrong", 0, 0, kills, pistols});
        } else if (pistols >= 2 && kills == 0 && deaths == pistols) {
            result.story.push_back({"pistolsWeak", 0, 0, won, pistols});
        }
    }
    if (result.story.size() > 3) {
        result.story.resize(3);
    }

    // Key rounds: the player's best round, and the lost round that hurt most.
    {
        const RoundView* best = nullptr;
        for (const RoundView& view : views) {
            if (view.k < 1) continue;
            if (best == nullptr || view.swing > best->swing ||
                (view.swing == best->swing && (view.k > best->k || (view.k == best->k && view.dmg > best->dmg)))) {
                best = &view;
            }
        }
        if (best != nullptr && (best->swing > 0 || best->k >= 2)) {
            KeyRound& out = result.bestRound;
            out.has = true;
            out.round = best->n;
            out.t = std::max(0.0, best->firstKillT);
            out.kills = best->k;
            out.damage = best->dmg;
            out.equip = best->equip;
            out.won = best->won;
        }
        std::set<int> alone;
        for (const json::Value& item : player["review"].items()) {
            if (item["kind"].as_string() == "isolatedDeath") alone.insert(static_cast<int>(item["round"].as_integer(0)));
        }
        const RoundView* worst = nullptr;
        double worstScore = 0;
        for (const RoundView& view : views) {
            if (view.won || view.deathT < 0 || view.teamKilled) continue;
            double score = view.swing;
            if (view.openingDeath) score -= 0.2;
            if (view.equip >= kFullBuy && view.dmg == 0) score -= 0.1;
            if (worst == nullptr || score < worstScore) {
                worst = &view;
                worstScore = score;
            }
        }
        if (worst != nullptr) {
            KeyRound& out = result.worstRound;
            out.has = true;
            out.round = worst->n;
            out.t = worst->deathT;
            out.kills = worst->k;
            out.damage = worst->dmg;
            out.equip = worst->equip;
            out.won = false;
            out.why = worst->openingDeath                              ? "diedFirst"
                      : (worst->equip >= kFullBuy && worst->dmg == 0)   ? "noDamage"
                      : (!worst->deathTraded && alone.count(worst->n)) ? "alone"
                                                                       : "down";
        }
    }
    return result;
}

// The coach's result as JSON.
json::Value to_json(const Result& result)
{
    json::Value out = json::Value::object();
    out.set("ok", result.ok);
    if (!result.ok) {
        return out;
    }
    out.set("version", result.version);
    out.set("verdict", result.verdict);
    out.set("rating", round2(result.rating));
    out.set("ratingBetter", result.ratingBetter);
    out.set("against", result.against);
    out.set("rounds", result.rounds);
    const auto moments_json = [](const std::vector<Moment>& list) {
        json::Value moments = json::Value::array();
        for (const Moment& moment : list) {
            json::Value m = json::Value::object();
            m.set("round", moment.round);
            m.set("t", std::round(moment.t * 10) / 10);
            moments.push_back(std::move(m));
        }
        return moments;
    };
    const auto points = [&](const std::vector<Point>& list) {
        json::Value array = json::Value::array();
        for (const Point& point : list) {
            json::Value item = json::Value::object();
            item.set("id", point.id);
            item.set("value", round2(point.value));
            item.set("better", point.better);
            if (point.count != 0 || point.total != 0) {
                item.set("count", point.count);
                item.set("total", point.total);
            }
            item.set("moments", moments_json(point.moments));
            if (point.hasUsual) item.set("usual", round2(point.usual));
            if (point.hasTarget) item.set("target", round2(point.target));
            if (point.rounds > 0) {
                item.set("rounds", point.rounds);
                if (point.lostRounds >= 0) item.set("lostRounds", point.lostRounds);
            }
            if (!point.side.empty()) item.set("side", point.side);
            if (!point.where.place.empty()) {
                json::Value where = json::Value::object();
                where.set("place", point.where.place);
                where.set("count", point.where.count);
                where.set("of", point.where.of);
                item.set("where", std::move(where));
            }
            array.push_back(std::move(item));
        }
        return array;
    };
    out.set("good", points(result.good));
    out.set("work", points(result.work));
    if (result.formMaps > 0) {
        out.set("formMaps", result.formMaps);
        out.set("usualRating", round2(result.usualRating));
        out.set("bestRating", round2(result.bestRating));
    }
    if (result.teamSize > 0) {
        out.set("teamPlace", result.teamPlace);
        out.set("teamSize", result.teamSize);
    }
    json::Value story = json::Value::array();
    for (const Story& line : result.story) {
        json::Value item = json::Value::object();
        item.set("id", line.id);
        item.set("value", round2(line.value));
        item.set("other", round2(line.other));
        item.set("count", line.count);
        item.set("total", line.total);
        story.push_back(std::move(item));
    }
    out.set("story", std::move(story));
    out.set("focus", result.focus);
    json::Value drills = json::Value::array();
    for (const Drill& drill : result.drills) {
        json::Value item = json::Value::object();
        item.set("id", drill.id);
        item.set("minutes", drill.minutes);
        drills.push_back(std::move(item));
    }
    out.set("drills", std::move(drills));
    if (result.followUp.has) {
        json::Value follow = json::Value::object();
        follow.set("id", result.followUp.id);
        follow.set("before", round2(result.followUp.before));
        follow.set("now", round2(result.followUp.now));
        if (result.followUp.hasTarget) follow.set("target", round2(result.followUp.target));
        follow.set("state", result.followUp.state);
        if (result.followUp.share) follow.set("share", true);
        out.set("followUp", std::move(follow));
    }
    const auto key_round = [](const KeyRound& round) {
        json::Value item = json::Value::object();
        item.set("round", round.round);
        item.set("t", std::round(round.t * 10) / 10);
        item.set("kills", round.kills);
        item.set("damage", round.damage);
        item.set("equip", round.equip);
        item.set("won", round.won);
        if (!round.why.empty()) item.set("why", round.why);
        return item;
    };
    if (result.bestRound.has) out.set("bestRound", key_round(result.bestRound));
    if (result.worstRound.has) out.set("worstRound", key_round(result.worstRound));
    // The personal coach (version 3).
    json::Value roles = json::Value::array();
    for (const RoleLine& line : result.roles) {
        json::Value item = json::Value::object();
        item.set("side", line.side);
        item.set("role", line.role);
        item.set("kind", line.kind);
        if (!line.other.empty()) item.set("other", line.other);
        if (!line.usual.empty()) item.set("usual", line.usual);
        if (!line.set.empty()) item.set("set", line.set);
        item.set("seen", line.seen);
        item.set("maps", line.maps);
        roles.push_back(std::move(item));
    }
    out.set("roles", std::move(roles));
    if (result.igl) out.set("igl", true);
    json::Value personalPoints = json::Value::array();
    for (const CoachPoint& p : result.points) {
        json::Value item = json::Value::object();
        item.set("id", p.id);
        item.set("kind", p.kind);
        item.set("side", p.side);
        item.set("role", p.role);
        item.set("tip", p.tip);
        item.set("value", round2(p.value));
        if (p.habit) item.set("habit", true);
        if (p.habitOf > 0) {
            item.set("habitMaps", p.habitMaps);
            item.set("habitOf", p.habitOf);
        }
        item.set("count", p.count);
        json::Value moment = json::Value::object();
        moment.set("round", p.moment.round);
        moment.set("t", std::round(p.moment.t * 10) / 10);
        item.set("moment", std::move(moment));
        if (!p.place.empty()) item.set("place", p.place);
        item.set("what", p.what);
        item.set("moments", moments_json(p.moments));
        if (!p.drill.empty()) item.set("drill", p.drill);
        if (p.before >= 0) item.set("before", p.before);
        if (p.now >= 0) item.set("now", p.now);
        if (!p.group.empty()) item.set("group", p.group);
        if (p.figure >= 0) item.set("figure", std::round(p.figure * 1000) / 1000);
        if (!p.vals.empty()) {
            json::Value vals = json::Value::object();
            for (const auto& [key, value] : p.vals) vals.set(key, value);
            item.set("vals", std::move(vals));
        }
        if (!p.proof.empty()) {
            json::Value proof = json::Value::array();
            for (const std::string& key : p.proof) proof.push_back(key);
            item.set("proof", std::move(proof));
        }
        if (p.still) item.set("still", true);
        personalPoints.push_back(std::move(item));
    }
    out.set("points", std::move(personalPoints));
    if (result.roleCheck.has) {
        json::Value check = json::Value::object();
        check.set("side", result.roleCheck.side);
        check.set("set", result.roleCheck.set);
        check.set("seen", result.roleCheck.seen);
        check.set("maps", result.roleCheck.maps);
        out.set("roleCheck", std::move(check));
    }
    out.set("facts", facts_to_json(result.facts));
    if (result.limited) out.set("limited", true);
    if (!result.note.empty()) out.set("note", result.note);
    return out;
}

// Reads that JSON back.
Result from_json(const json::Value& value)
{
    Result result;
    result.ok = value["ok"].as_bool();
    if (!result.ok) {
        return result;
    }
    result.version = static_cast<int>(value["version"].as_integer(1));
    result.verdict = value["verdict"].as_string();
    result.rating = value["rating"].as_number();
    result.ratingBetter = static_cast<int>(value["ratingBetter"].as_integer(-1));
    result.against = value["against"].as_string();
    result.rounds = static_cast<int>(value["rounds"].as_integer(0));
    const auto points = [](const json::Value& list) {
        std::vector<Point> out;
        for (const json::Value& item : list.items()) {
            Point point;
            point.id = item["id"].as_string();
            point.value = item["value"].as_number();
            point.better = static_cast<int>(item["better"].as_integer(-1));
            point.count = static_cast<int>(item["count"].as_integer(0));
            point.total = static_cast<int>(item["total"].as_integer(0));
            for (const json::Value& m : item["moments"].items()) {
                point.moments.push_back({static_cast<int>(m["round"].as_integer(0)), m["t"].as_number()});
            }
            point.hasUsual = item.has("usual");
            point.usual = item["usual"].as_number();
            point.hasTarget = item.has("target");
            point.target = item["target"].as_number();
            point.rounds = static_cast<int>(item["rounds"].as_integer(0));
            point.lostRounds = static_cast<int>(item["lostRounds"].as_integer(-1));
            point.side = item["side"].as_string();
            point.where.place = item["where"]["place"].as_string();
            point.where.count = static_cast<int>(item["where"]["count"].as_integer(0));
            point.where.of = static_cast<int>(item["where"]["of"].as_integer(0));
            out.push_back(std::move(point));
        }
        return out;
    };
    result.good = points(value["good"]);
    result.work = points(value["work"]);
    result.formMaps = static_cast<int>(value["formMaps"].as_integer(0));
    result.usualRating = value["usualRating"].as_number();
    result.bestRating = value["bestRating"].as_number();
    result.teamPlace = static_cast<int>(value["teamPlace"].as_integer(0));
    result.teamSize = static_cast<int>(value["teamSize"].as_integer(0));
    for (const json::Value& item : value["story"].items()) {
        result.story.push_back({item["id"].as_string(), item["value"].as_number(), item["other"].as_number(),
                                static_cast<int>(item["count"].as_integer(0)),
                                static_cast<int>(item["total"].as_integer(0))});
    }
    result.focus = value["focus"].as_string();
    for (const json::Value& item : value["drills"].items()) {
        result.drills.push_back({item["id"].as_string(), static_cast<int>(item["minutes"].as_integer(0))});
    }
    const json::Value& follow = value["followUp"];
    if (follow.is_object()) {
        result.followUp.has = true;
        result.followUp.id = follow["id"].as_string();
        result.followUp.before = follow["before"].as_number();
        result.followUp.now = follow["now"].as_number();
        result.followUp.hasTarget = follow.has("target");
        result.followUp.target = follow["target"].as_number();
        result.followUp.state = follow["state"].as_string();
    }
    const auto key_round = [](const json::Value& item, KeyRound& round) {
        if (!item.is_object()) return;
        round.has = true;
        round.round = static_cast<int>(item["round"].as_integer(0));
        round.t = item["t"].as_number();
        round.kills = static_cast<int>(item["kills"].as_integer(0));
        round.damage = static_cast<int>(item["damage"].as_integer(0));
        round.equip = static_cast<int>(item["equip"].as_integer(0));
        round.won = item["won"].as_bool();
        round.why = item["why"].as_string();
    };
    key_round(value["bestRound"], result.bestRound);
    key_round(value["worstRound"], result.worstRound);
    result.followUp.share = follow.is_object() && follow["share"].as_bool();
    for (const json::Value& item : value["roles"].items()) {
        RoleLine line;
        line.side = item["side"].as_string();
        line.role = item["role"].as_string();
        line.kind = item["kind"].as_string();
        line.other = item["other"].as_string();
        line.usual = item["usual"].as_string();
        line.set = item["set"].as_string();
        line.seen = item["seen"].as_string();
        line.maps = static_cast<int>(item["maps"].as_integer(0));
        result.roles.push_back(std::move(line));
    }
    result.igl = value["igl"].as_bool();
    for (const json::Value& item : value["points"].items()) {
        CoachPoint p;
        p.id = item["id"].as_string();
        p.kind = item["kind"].as_string();
        p.side = item["side"].as_string();
        p.role = item["role"].as_string();
        p.tip = item["tip"].as_string();
        p.value = item["value"].as_number();
        p.habit = item["habit"].as_bool();
        p.habitMaps = static_cast<int>(item["habitMaps"].as_integer(0));
        p.habitOf = static_cast<int>(item["habitOf"].as_integer(0));
        p.count = static_cast<int>(item["count"].as_integer(0));
        p.moment = {static_cast<int>(item["moment"]["round"].as_integer(0)), item["moment"]["t"].as_number()};
        p.place = item["place"].as_string();
        p.what = item["what"].as_string();
        for (const json::Value& m : item["moments"].items()) {
            p.moments.push_back({static_cast<int>(m["round"].as_integer(0)), m["t"].as_number()});
        }
        p.drill = item["drill"].as_string();
        p.before = static_cast<int>(item["before"].as_integer(-1));
        p.now = static_cast<int>(item["now"].as_integer(-1));
        p.group = item["group"].as_string();
        p.figure = item["figure"].as_number(-1);
        for (const auto& member : item["vals"].members()) {
            if (member.second.is_number()) p.vals[member.first] = static_cast<int>(member.second.as_integer(0));
        }
        for (const json::Value& key : item["proof"].items()) p.proof.push_back(key.as_string());
        p.still = item["still"].as_bool();
        result.points.push_back(std::move(p));
    }
    const json::Value& check = value["roleCheck"];
    if (check.is_object()) {
        result.roleCheck = {true, check["side"].as_string(), check["set"].as_string(), check["seen"].as_string(),
                            static_cast<int>(check["maps"].as_integer(0))};
    }
    result.facts = facts_from_json(value["facts"]);
    result.limited = value["limited"].as_bool();
    result.note = value["note"].as_string();
    return result;
}

namespace {

// Short names, for the one-line summary.
std::string short_name(const std::string& id)
{
    if (id == "openingWinPct") return "opening duels";
    if (id == "tradedDeathPct") return "dying where you can be traded";
    if (id == "tradeKillPct") return "trading team-mates";
    if (id == "adr") return "damage";
    if (id == "kast") return "being useful every round";
    if (id == "unusedUtility") return "using your grenades before you die";
    if (id == "utilityAdr") return "grenade damage";
    if (id == "enemiesPerFlash") return "flashes";
    if (id == "teamPerFlash") return "not flashing your team";
    if (id == "crosshairDegrees") return "crosshair placement";
    if (id == "counterStrafe") return "counter-strafing";
    if (id == "headshotPct") return "headshots";
    if (id == "sprayAccuracy") return "spray control";
    if (id == "reactionMs") return "reactions";
    if (id == "clutchWinPct") return "clutches";
    if (id == "swing") return "round-winning plays";
    if (id == "teamKill") return "team kills";
    if (id == "weakT") return "your T side";
    if (id == "weakCT") return "your CT side";
    if (id == "ecoBroken") return "saving with your team";
    if (id == "teamBlindDeaths") return "flashes that got team-mates killed";
    if (id == "bombLost") return "keeping the bomb alive";
    if (id == "missedTrades") return "trading team-mates";
    if (id == "deathSpot") return "dying in the same spot";
    if (id == "damageUnfinished") return "finishing your kills";
    if (id == "flashesLedToKill") return "flashes for your team";
    return id;
}

std::string verdict_en(const std::string& verdict)
{
    if (verdict == "great") return "Great map";
    if (verdict == "good") return "Good map";
    if (verdict == "average") return "Average map";
    if (verdict == "tough") return "Tough map";
    return "Rough map";
}

std::string better_en(int better)
{
    return better >= 0 ? " (better than " + std::to_string(better) + " in 10)" : std::string();
}

// A good point in English, for the phone and the host.
std::string good_en(const Point& p)
{
    const std::string of = p.total > 0 ? std::to_string(p.count) + " of " + std::to_string(p.total) : std::string();
    if (p.id == "openingWinPct") return "You won " + of + " opening duels.";
    if (p.id == "tradedDeathPct") return "Your team could trade you when you died (" + of + " deaths traded).";
    if (p.id == "tradeKillPct") return "You traded your team-mates well (" + of + " chances taken).";
    if (p.id == "adr") return "You did " + number_text(p.value, 0) + " damage a round.";
    if (p.id == "kast") return "You were useful in " + number_text(p.value, 0) + "% of rounds.";
    if (p.id == "utilityAdr") return "Your grenades did " + number_text(p.value, 1) + " damage a round.";
    if (p.id == "enemiesPerFlash") return "Your flashes blinded " + number_text(p.value, 1) + " enemies each.";
    if (p.id == "crosshairDegrees") return "Your crosshair was close to where enemies appeared.";
    if (p.id == "counterStrafe") return "You stopped before shooting " + number_text(p.value, 0) + "% of the time.";
    if (p.id == "headshotPct") return number_text(p.value, 0) + "% of your kills were headshots.";
    if (p.id == "sprayAccuracy") return "Your spray control was strong.";
    if (p.id == "reactionMs") return "You reacted fast (" + number_text(p.value, 0) + " ms).";
    if (p.id == "clutchWinPct") return "You won " + of + " clutches.";
    if (p.id == "swing") return "Your plays swung rounds your team's way.";
    if (p.id == "flashesLedToKill") return std::to_string(p.count) + " of your flashes led straight to a kill.";
    return short_name(p.id);
}

// A point to work on, in English.
std::string work_en(const Point& p)
{
    const std::string of = p.total > 0 ? std::to_string(p.count) + " of " + std::to_string(p.total) : std::string();
    if (p.id == "teamKill") return "You killed a team-mate. Check your target before you shoot.";
    if (p.id == "weakT") return "Your T side (" + number_text(p.value, 2) + ") was much weaker than your CT side.";
    if (p.id == "weakCT") return "Your CT side (" + number_text(p.value, 2) + ") was much weaker than your T side.";
    if (p.id == "openingWinPct") return "You lost most opening duels (" + of + " won). Let a flash go first, or hold an angle and let them come to you.";
    if (p.id == "tradedDeathPct") return "You often died where nobody could trade you (" + of + " traded). Stay closer to a team-mate.";
    if (p.id == "tradeKillPct") return "You missed chances to trade team-mates (" + of + " taken). Swing straight away when one dies near you.";
    if (p.id == "adr") return "Low damage (" + number_text(p.value, 0) + " a round). Throw an HE or fire before fights and play spots with early contact.";
    if (p.id == "kast") return "Too many rounds with no kill, assist, trade or survival. Stay near your team and save lost rounds.";
    if (p.id == "unusedUtility") return "You died holding grenades (worth $" + number_text(p.value, 0) + " on average). Throw them before you peek.";
    if (p.id == "utilityAdr") return "Your grenades did little damage. Use HEs and fires on common spots before a fight.";
    if (p.id == "enemiesPerFlash") return "Your flashes mostly missed. Learn a pop flash for your main spots.";
    if (p.id == "teamPerFlash") return "You flashed your own team. Call your flashes and do not throw them in front of a team-mate.";
    if (p.id == "crosshairDegrees") return "Your crosshair was far from where enemies appeared. Keep it at head height on the corner you clear.";
    if (p.id == "counterStrafe") return "You often shot while moving. Tap the opposite key to stop before you shoot.";
    if (p.id == "headshotPct") return "Few headshots. Keep your crosshair at head height as you move.";
    if (p.id == "sprayAccuracy") return "Your sprays went wide. Practise the first ten bullets of the AK and M4 spray.";
    if (p.id == "reactionMs") return "You were slow to react. Pre-aim the spots enemies come from.";
    if (p.id == "ecoBroken") return "You bought on " + std::to_string(p.count) + " rounds your team saved. Buy with your team, or save with them.";
    if (p.id == "teamBlindDeaths") return std::to_string(p.count) + " team-mates died blinded by your flash. Call your flashes.";
    if (p.id == "bombLost") return "You died with the bomb where your team could not get it back. Play safer with it, or pass it on.";
    if (p.id == "missedTrades") return "You missed " + std::to_string(p.count) + " chances to trade a team-mate. Swing straight away when one dies near you.";
    if (p.id == "deathSpot") return "You died around " + place_name(p.where.place) + " " + std::to_string(p.count) + " times on " + p.side + " side. Change how you play that spot.";
    if (p.id == "damageUnfinished") return "You did " + number_text(p.value, 0) + " damage a round that finished nobody. Follow up on hurt enemies.";
    return short_name(p.id);
}

std::string target_en(const Point& p)
{
    if (!p.hasTarget) return std::string();
    const Rule* rule = rule_for(p.id);
    const bool higher = rule != nullptr ? rule->higherIsBetter : (p.id == "weakT" || p.id == "weakCT");
    if (!higher && p.target == 0) return "none at all";
    const int places = (p.id == "weakT" || p.id == "weakCT") ? 2
                       : (p.id == "enemiesPerFlash" || p.id == "utilityAdr" || p.id == "crosshairDegrees") ? 1
                                                                                                           : 0;
    std::string number = number_text(p.target, places);
    if (p.id.find("Pct") != std::string::npos || p.id == "kast" || p.id == "counterStrafe" || p.id == "sprayAccuracy") {
        number += "%";
    }
    if (p.id == "unusedUtility") number = "$" + number;
    if (p.id == "reactionMs") number += " ms";
    return number + (higher ? " or more" : " or less");
}

// A drill, in English.
std::string drill_en(const Drill& d)
{
    if (d.id == "dmPeeks") return "Deathmatch: peek off a wide angle, take one shot, step back. Never re-peek the same way.";
    if (d.id == "prefireMap") return "Offline on this map: walk your usual routes and aim at head height on every corner before you reach it.";
    if (d.id == "replayDeaths") return "Watch your deaths in the 2D replay. For each one ask: who could have traded me?";
    if (d.id == "buddyUp") return "Next match: pick one team-mate and play within a few steps of them.";
    if (d.id == "nadeLineups") return "Offline: learn two HE or fire lineups for spots enemies hold on this map.";
    if (d.id == "dmRifle") return "Deathmatch with rifles only, aiming for damage in every fight.";
    if (d.id == "saveRule") return "Next match: when your team saves, save too. Buy together.";
    if (d.id == "utilityFirst") return "Next match: before each peek, throw a grenade first.";
    if (d.id == "popFlashes") return "Offline: learn one pop flash for each site you play.";
    if (d.id == "callFlashes") return "Next match: say \"flashing\" before every flash.";
    if (d.id == "dmHeadLevel") return "Deathmatch: keep your crosshair at head height at all times, even while running.";
    if (d.id == "dmStrafe") return "Deathmatch: stop dead before every shot.";
    if (d.id == "botsHeads") return "Offline with bots: headshots only.";
    if (d.id == "recoilWall") return "Offline: spray the first 10 bullets of the AK and M4 at a wall, then at bots.";
    if (d.id == "botsReact") return "Offline with bots: hold an angle and shoot as soon as one appears.";
    if (d.id == "replaySide") return "Watch three rounds of your weaker side in the 2D replay.";
    if (d.id == "checkTarget") return "Next match: check who is in front of you before you shoot.";
    if (d.id == "bombRule") return "Next match: with the bomb, stay behind your entry players.";
    if (d.id == "replaySpot") return "Watch your deaths at that spot in the 2D replay.";
    if (d.id == "newAngle") return "Next match: play that spot from a different angle.";
    if (d.id == "finishKills") return "Next match: after you hurt someone, re-peek with a team-mate or throw an HE.";
    return d.id;
}

std::string catalog_en(const std::string& key)
{
    for (const cs_i18n::Entry& entry : cs_i18n::kEntries) {
        if (key == entry.key) return entry.text[2];  // "en" is third in kLanguageCodes
    }
    return std::string();
}

std::string fill_en(std::string text, const std::map<std::string, std::string>& values)
{
    for (const auto& [name, value] : values) {
        const std::string mark = "{" + name + "}";
        for (std::size_t at = 0; (at = text.find(mark, at)) != std::string::npos;) {
            text.replace(at, mark.size(), value);
            at += value.size();
        }
    }
    return text;
}

std::string role_en(const std::string& role)
{
    const std::string name = catalog_en("st.role." + role);
    if (name.empty()) return role;
    // "Entry fragger" reads "entry fragger" mid-sentence; "AWPer" stays as it is.
    std::string lower = name;
    if (lower.size() > 1 && std::islower(static_cast<unsigned char>(lower[1]))) {
        lower[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(lower[0])));
    }
    return lower;
}

}  // namespace

// One point as plain English, the way the coach screen says it.
std::string point_en(const CoachPoint& p)
{
    const std::string where = p.place.empty() ? std::string() : fill_en(catalog_en("coach.at"), {{"place", place_name(p.place)}});
    std::map<std::string, std::string> values = {{"round", std::to_string(p.moment.round)}, {"where", where}, {"side", p.side}};
    for (const auto& [key, value] : p.vals) values[key] = std::to_string(value);
    std::string out;
    if (p.kind != "teamKill" && p.kind != "aim" && !p.role.empty() && p.role != "allround") {
        out = fill_en(catalog_en("coach.point.as"), {{"role", role_en(p.role)}}) + ": ";
    }
    if (p.kind == "praise" && p.group != "round" && p.group != "good") {
        const std::string thing = catalog_en("coach.thing." + p.id);
        values["thing"] = thing;
        values["now"] = std::to_string(p.now);
        if (p.group == "own") {
            out += fill_en(catalog_en(p.now >= 0 ? "coach.praise.up" : "coach.praise.upPlain"), values);
        } else {
            out += fill_en(catalog_en(p.group == "lobby" ? "coach.praise.lobby" : "coach.praise.strong"), values);
        }
        out += " ";
    }
    out += fill_en(catalog_en("coach.moment." + p.what), values);
    if (p.still) {
        // The same point as last map: one line, no tip again.
        out += " " + catalog_en("coach.still");
        return out;
    }
    for (const std::string& key : p.proof) {
        const std::string proof = catalog_en("coach.proof." + key);
        if (!proof.empty()) out += " " + fill_en(proof, values);
    }
    const std::string tip = catalog_en("coach.tip." + p.tip);
    if (!tip.empty()) out += " " + tip;
    return out;
}

// One line for a phone notification, such as "Good map (1.18). Well done:
// opening duels. Next match: trading team-mates.".
std::string summary_en(const Result& result)
{
    if (!result.ok) {
        return std::string();
    }
    // The personal coach ran (it always names the roles): its first point.
    if (result.version >= 3 && !result.roles.empty()) {
        if (result.points.empty()) {
            // Too short, a clean map, or no clear mistake (coach check, changes 9 and 11).
            const std::string note = catalog_en("coach.note." + (result.note.empty() ? std::string("noClear") : result.note));
            return note.empty() ? catalog_en("coach.nothing") : note;
        }
        // A rough day leads with a good round, then "pick just this" (change 10).
        if (result.note == "rough" && result.points.front().kind == "praise" && result.points.size() > 1) {
            return point_en(result.points.front()) + " " + catalog_en("coach.note.rough") + " " + point_en(result.points[1]);
        }
        return point_en(result.points.front());
    }
    std::string out = verdict_en(result.verdict) + " (" + number_text(result.rating, 2) + ").";
    for (const Story& line : result.story) {
        if (line.id == "bestInMaps") {
            out += " Your best in " + std::to_string(line.count) + " maps.";
            break;
        }
    }
    if (!result.good.empty()) {
        out += " Well done: " + short_name(result.good.front().id) + ".";
    }
    if (!result.focus.empty()) {
        out += " Next match: " + short_name(result.focus) + ".";
    }
    return out;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::vector<std::string> lines_en(const Result& result)
{
    std::vector<std::string> out;
    if (!result.ok) {
        return out;
    }
    for (const RoleLine& line : result.roles) {
        out.push_back(line.side + ": " + line.role + " (" + line.kind + (line.set.empty() ? "" : ", seen " + line.seen) + ")");
    }
    for (const CoachPoint& p : result.points) {
        out.push_back("> " + point_en(p) + (p.drill.empty() ? "" : " [drill " + p.drill + "]") + " {" +
                      number_text(p.value, 2) + " rounds" + (p.habit ? ", habit" : "") + "}");
    }
    out.push_back(verdict_en(result.verdict) + ": rating " + number_text(result.rating, 2) + better_en(result.ratingBetter));
    if (result.formMaps > 0) {
        out.push_back("Your usual over " + std::to_string(result.formMaps) + " maps: " + number_text(result.usualRating, 2));
    }
    if (result.followUp.has) {
        out.push_back("Last focus, " + short_name(result.followUp.id) + ": " + number_text(result.followUp.before, 2) +
                      " -> " + number_text(result.followUp.now, 2) + " (" + result.followUp.state + ")");
    }
    for (const Point& point : result.good) {
        out.push_back("+ " + good_en(point));
    }
    for (const Point& point : result.work) {
        std::string line = "- " + work_en(point);
        if (point.lostRounds >= 0 && point.rounds > 0) {
            line += " Team lost " + std::to_string(point.lostRounds) + " of those " + std::to_string(point.rounds) + " rounds.";
        }
        if (!point.where.place.empty() && point.id != "deathSpot") {
            line += " Mostly around " + place_name(point.where.place) + ".";
        }
        out.push_back(line);
    }
    for (const Point& point : result.work) {
        if (point.id == result.focus && point.hasTarget) {
            out.push_back("Focus for next match: " + short_name(point.id) + ", " + target_en(point));
        }
    }
    for (const Drill& drill : result.drills) {
        out.push_back("* " + (drill.minutes > 0 ? std::to_string(drill.minutes) + " min: " : std::string()) + drill_en(drill));
    }
    if (result.bestRound.has) {
        out.push_back("Best round: " + std::to_string(result.bestRound.round) + " (" + std::to_string(result.bestRound.kills) +
                      " kills, " + std::to_string(result.bestRound.damage) + " damage)");
    }
    if (result.worstRound.has) {
        out.push_back("Round that hurt most: " + std::to_string(result.worstRound.round) + " (" + result.worstRound.why + ")");
    }
    return out;
}

}  // namespace match_coach
}  // namespace cs
