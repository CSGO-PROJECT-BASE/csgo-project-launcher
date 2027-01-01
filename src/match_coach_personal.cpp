// The personal coach (22 Dec 2026). See match_coach.hpp.
//
// the owner: "this needs to feel like actual individual coaching based off your
// gameplay and your habits as well as your role. There is no point telling an
// entry fragger to sit back for example."
//
// What happens here, for one player and one map:
//   1. side_counts: the map's counts for each side (also kept by the host, so
//      the last 15 maps can be added up for roles and habits).
//   2. roles: the role the player set, else this map's role when it is clear,
//      else the role over their last 15 maps (main, leaning or flex), else
//      all-round. One role per side.
//   3. points: every possible point for each side, said in that role's words,
//      with the moments behind it. A point the role table says never to say to
//      that role is dropped before anything else.
//   4. value: the rounds each point cost (the swing of the moments behind it,
//      times how much a fix would win back). Habits count 1.5 times. A one-off
//      needs a whole round; nothing under kFloor is said.
//   5. at most five (22 Dec 2026): one praise (only for a real step up, or the best in the
//      lobby, or 8 in 10 against their group), a team kill always first, then
//      the biggest fixes.
//
// Nothing here touches rating or ranks.

#include "csgo_project/match_coach.hpp"
#include "csgo_project/player_role.hpp"

#include <algorithm>
#include <cmath>
#include <set>

namespace cs {
namespace match_coach {

namespace {

// ---------------------------------------------------------------------------
// Numbers the advice is ranked by (design section 5.1). Swings are the
// change in the round's win chance the reader already gives each kill.
// ---------------------------------------------------------------------------

constexpr int kMostPoints = 5;          // the owner, 22 Dec 2026: "I think 5 points per game"
// The design said 0.4 and 1.0, but real kill swings are small (a first death
// is worth 0.1 to 0.2 of a round), so on the 8 real matches those bars left
// nearly every map, and the design's own worked examples, with nothing to
// say. Scaled to the real swings (22 Dec 2026): same order, same factors.
constexpr double kFloor = 0.2;          // nothing under this many rounds is said
constexpr double kOneOff = 0.25;
constexpr double kOneOffSeveral = 0.15;  // second read, answer 3: for points that need 2 or more moments anyway         // a point that is not a habit needs this many
constexpr double kHabitWeight = 1.5;
constexpr int kHabitWindow = 5;         // a habit: on 3 of the last 5 maps
constexpr int kHabitNeeded = 3;
constexpr int kPraiseChances = 20;      // praise needs this many chances in each window
constexpr double kPraiseShareGain = 0.15;
constexpr double kPraiseGain = 0.10;    // 10% better on other figures
constexpr int kGroupMaps = 40;          // a group's spread needs this many player maps
constexpr double kFarUnits = 1000.0;    // further than this from the nearest team-mate: nobody could trade
constexpr double kEarly = 25.0;         // seconds: an early death or fight
constexpr double kAnchorEarly = 20.0;
constexpr double kRepeekSeconds = 10.0;
constexpr double kRepeekMin = 1.5;      // sooner than this is the same fight, not a second peek
constexpr double kRepeekUnits = 300.0;
constexpr double kRepeekDegrees = 30.0;
constexpr int kShortMatch = 12;         // fewer rounds than this: too short to judge (change 9)
constexpr double kRoughDay = 0.60;      // under this rating: at most three points, gently (change 10)
constexpr int kRoughPoints = 3;
constexpr double kCleanRating = 1.10;   // "nothing cost you rounds" needs this and fewer deaths than kills (change 11)
constexpr int kMostOnOneSide = 3;       // design section 4
constexpr double kFlashBefore = 3.0;    // a team flash this long before a first duel helped it
constexpr double kFlashUnits = 1500.0;
constexpr int kFullBuy = 3500;
constexpr int kEcoBroken = 2500;

// Fallback swings where a kill has none (real-match averages, design 5.1):
// a first kill wins the round 67% of the time and a first death 33%.
constexpr double kFirstDuelSwing = 0.34;
constexpr double kDeathSwing = 0.15;

// How much of a moment's swing a fix would win back.
constexpr double kWinBackFirstDuel = 0.5;
constexpr double kWinBackUntraded = 0.3;
constexpr double kWinBackAwpLost = 0.6;
constexpr double kAwpNextBuy = 0.2;
constexpr double kWinBackTeamFlash = 1.0;
constexpr double kWinBackUnused = 0.2;
constexpr double kWinBackEco = 0.5;
constexpr double kWinBackMissedTrade = 0.3;
constexpr double kWinBackRepeek = 0.5;
constexpr double kWinBackEarly = 0.5;
constexpr double kFlashNoFollow = 0.12;  // each flash that blinded two or more and led to nothing

double num(const json::Value& value, double fallback = 0.0)
{
    return value.is_number() && std::isfinite(value.as_number()) ? value.as_number() : fallback;
}

double cnt(const Counts& c, const std::string& key)
{
    const auto found = c.find(key);
    return found != c.end() && std::isfinite(found->second) ? found->second : 0.0;
}

bool is_awp(const std::string& weapon)
{
    return weapon == "AWP" || weapon == "awp" || weapon == "weapon_awp";
}

// ---------------------------------------------------------------------------
// The map from one player's point of view, round by round.
// ---------------------------------------------------------------------------

struct MyKill {
    double t = 0;
    double x = 0, y = 0;     // where the player stood
    double vx = 0, vy = 0;   // where the one they killed stood
    std::string place;
    std::string weapon;
    double swing = 0;
    bool opening = false;
};

struct Round {
    int n = 0;
    bool played = false;
    std::string side;
    bool won = false;
    std::string buy;
    int k = 0, d = 0, dmg = 0, equip = 0;
    bool survived = true;
    double seconds = 0;
    // version 9
    std::string mw;
    double fc = -1;
    std::string p20;
    double left = -1;
    // the player's death
    double deathT = -1;
    std::string deathPlace;
    double deathX = 0, deathY = 0;
    double deathSwing = 0;
    std::string deathHeld;
    std::string deathWeapon;     // what killed them
    double killerX = 0, killerY = 0;
    std::string killer;
    int deathMate = -2;  // -2 not known, -1 nobody alive
    int matesAlive = -1;         // team-mates alive when they died (-1 not known)
    int enemiesAlive = -1;       // enemies alive when they died
    bool traded = false;
    bool teamKilled = false;
    bool openingDeath = false;
    std::vector<MyKill> kills;
    // first duel help
    bool openingFlashed = false;
    bool awp = false;            // the AWP was in their hands this round (main gun, died with it, or a kill with it)
};

// What a player did round by round, with who was still alive.
std::vector<Round> my_rounds(const json::Value& player, const json::Value& root)
{
    std::vector<Round> out;
    const std::string me = player["steamId"].as_string();
    const long long team = player["team"].as_integer(-1);
    for (const json::Value& round : root["rounds"].items()) {
        Round r;
        r.n = static_cast<int>(round["n"].as_integer(0));
        r.seconds = num(round["seconds"]);
        const json::Value& mine = round["players"][me];
        if (mine.is_object()) {
            r.played = true;
            r.side = mine["side"].as_string();
            r.k = static_cast<int>(mine["k"].as_integer(0));
            r.d = static_cast<int>(mine["d"].as_integer(0));
            r.dmg = static_cast<int>(std::lround(num(mine["dmg"])));
            r.equip = static_cast<int>(mine["equip"].as_integer(0));
            r.survived = mine["survived"].as_bool(r.d == 0);
            r.mw = mine["mw"].as_string();
            r.fc = mine.has("fc") ? num(mine["fc"], -1) : -1;
            r.p20 = mine["p20"].as_string();
            r.left = mine.has("left") ? num(mine["left"], -1) : -1;
        }
        const json::Value::Array& kills = round["kills"].items();
        bool openingSeen = false;
        for (std::size_t i = 0; i < kills.size(); ++i) {
            const json::Value& kill = kills[i];
            const bool opening = kill["opening"].as_bool() && !openingSeen;
            if (kill["opening"].as_bool()) openingSeen = true;
            const std::string killer = kill["killer"].as_string();
            const std::string victim = kill["victim"].as_string();
            if (killer == me && victim != me && !kill["teamKill"].as_bool()) {
                MyKill mk;
                mk.t = num(kill["t"]);
                mk.x = num(kill["kx"]);
                mk.y = num(kill["ky"]);
                mk.vx = num(kill["vx"]);
                mk.vy = num(kill["vy"]);
                mk.place = kill["kp"].as_string();
                mk.weapon = kill["weapon"].as_string();
                mk.swing = num(kill["swing"]);
                mk.opening = opening;
                r.kills.push_back(mk);
                if (r.side.empty()) r.side = kill["killerSide"].as_string();
            }
            if (victim == me && r.deathT < 0) {
                r.played = true;
                r.deathT = num(kill["t"]);
                r.deathPlace = kill["vp"].as_string();
                r.deathX = num(kill["vx"]);
                r.deathY = num(kill["vy"]);
                r.deathSwing = num(kill["swing"]);
                r.deathHeld = kill["vw"].as_string();
                r.deathWeapon = kill["weapon"].as_string();
                r.killerX = num(kill["kx"]);
                r.killerY = num(kill["ky"]);
                r.killer = killer;
                // Who was still alive on each side (the round's player list, less earlier deaths).
                if (r.side.empty()) r.side = round["players"][me]["side"].as_string();
                // Second read, change 2: never more than 5 a side. A listed
                // player who did nothing all round (no kill, death or damage:
                // the one who left, or a stand-in) is left out first; if a side
                // still has more than 5, the count is not known and the points
                // that need it say nothing.
                int listedOurs = 0, listedTheirs = 0, idleOurs = 0, idleTheirs = 0;
                int mates = 0, enemies = 0, idleMatesAlive = 0, idleEnemiesAlive = 0;
                for (const auto& member : round["players"].members()) {
                    const bool ours = member.second["side"].as_string() == r.side;
                    const bool idle = member.first != me && member.second["k"].as_integer(0) == 0 &&
                                      member.second["d"].as_integer(0) == 0 && num(member.second["dmg"]) == 0;
                    (ours ? listedOurs : listedTheirs) += 1;
                    if (idle) (ours ? idleOurs : idleTheirs) += 1;
                    if (member.first == me) continue;
                    bool dead = false;
                    for (std::size_t j = 0; j < i; ++j) {
                        if (kills[j]["victim"].as_string() == member.first) dead = true;
                    }
                    if (dead) continue;
                    if (ours) {
                        ++mates;
                        if (idle) ++idleMatesAlive;
                    } else {
                        ++enemies;
                        if (idle) ++idleEnemiesAlive;
                    }
                }
                const int extraOurs = std::max(0, listedOurs - 5);
                const int extraTheirs = std::max(0, listedTheirs - 5);
                const bool clear = extraOurs <= idleOurs && extraTheirs <= idleTheirs;
                if (!r.side.empty() && clear) {
                    r.matesAlive = mates - std::min(extraOurs, idleMatesAlive);
                    r.enemiesAlive = enemies - std::min(extraTheirs, idleEnemiesAlive);
                }
                r.teamKilled = kill["teamKill"].as_bool();
                r.survived = false;
                if (kill.has("vmd")) r.deathMate = static_cast<int>(kill["vmd"].as_integer(-2));
                r.openingDeath = opening;
                for (std::size_t j = i + 1; j < kills.size(); ++j) {
                    if (kills[j]["victim"].as_string() == killer && kills[j]["trade"].as_bool()) {
                        r.traded = true;
                        break;
                    }
                }
            }
        }
        if (team >= 0 && round.has("winTeam")) {
            r.won = round["winTeam"].as_integer(-1) == team;
        } else {
            r.won = !r.side.empty() && round["winner"].as_string() == r.side;
        }
        r.buy = r.side == "T" ? round["tBuy"].as_string() : r.side == "CT" ? round["ctBuy"].as_string() : std::string();
        r.awp = is_awp(r.mw) || is_awp(r.deathHeld);
        for (const MyKill& mk : r.kills) {
            if (is_awp(mk.weapon)) r.awp = true;
        }
        // Did a team flash help this player's first duel? One of their side's
        // flashes went off shortly before, near the fight, and blinded an enemy.
        double duelT = -1, duelX = 0, duelY = 0;
        for (const MyKill& mk : r.kills) {
            if (mk.opening) {
                duelT = mk.t;
                duelX = mk.x;
                duelY = mk.y;
            }
        }
        if (r.openingDeath) {
            duelT = r.deathT;
            duelX = r.deathX;
            duelY = r.deathY;
        }
        if (duelT >= 0) {
            for (const json::Value& nade : round["nades"].items()) {
                if (nade["type"].as_string() != "flash" || nade["side"].as_string() != r.side) continue;
                if (nade["enemies"].as_integer(0) < 1) continue;
                const double went = nade.has("t1") ? num(nade["t1"]) : num(nade["t"]) + 1.5;
                if (went > duelT || went < duelT - kFlashBefore) continue;
                if (std::hypot(num(nade["x"]) - duelX, num(nade["y"]) - duelY) > kFlashUnits) continue;
                r.openingFlashed = true;
                break;
            }
        }
        out.push_back(std::move(r));
    }
    return out;
}

bool opening_kill(const Round& r)
{
    for (const MyKill& mk : r.kills) {
        if (mk.opening) return true;
    }
    return false;
}

// The direction from (x, y) to (tx, ty), in degrees.
double heading(double x, double y, double tx, double ty)
{
    return std::atan2(ty - y, tx - x) * 180.0 / 3.14159265358979;
}

double angle_between(double a, double b)
{
    double d = std::fmod(std::fabs(a - b), 360.0);
    return d > 180.0 ? 360.0 - d : d;
}

// The same angle peeked again (coach check, change 1). Only when all are true:
// the death came 1.5 to 10 seconds after one of their kills, within 300 units
// of where they made it, from the same direction (within 30 degrees), a
// team-mate was still alive and the round was not over. The game-designer
// found the old rule true in 2 of 19: most were the same fight, a shot from
// another direction, the last one alive, or a round already lost.
bool repeek_death(const Round& r)
{
    if (r.deathT < 0 || r.teamKilled) return false;
    if (r.matesAlive == 0 || r.deathMate == -1) return false;  // the last one alive
    if (r.enemiesAlive == 0) return false;                      // nobody left to fight: the round was over
    if (r.seconds > 0 && r.deathT > r.seconds) return false;
    if (r.killerX == 0 && r.killerY == 0) return false;         // no killer position: cannot tell the direction
    for (const MyKill& mk : r.kills) {
        const double gap = r.deathT - mk.t;
        if (gap < kRepeekMin || gap > kRepeekSeconds) continue;
        if (std::hypot(mk.x - r.deathX, mk.y - r.deathY) > kRepeekUnits) continue;
        const double killedTowards = heading(mk.x, mk.y, mk.vx, mk.vy);
        const double shotFrom = heading(r.deathX, r.deathY, r.killerX, r.killerY);
        if (angle_between(killedTowards, shotFrom) <= kRepeekDegrees) return true;
    }
    return false;
}

// Fire, grenades and the bomb: no aim duel to coach.
bool fire_or_blast(const std::string& weapon)
{
    return weapon == "Incendiary Grenade" || weapon == "Molotov" || weapon == "HE Grenade" || weapon == "C4" ||
           weapon == "inferno" || weapon == "molotov" || weapon == "hegrenade" || weapon == "World";
}

// A knife or a grenade in hand when they died (coach check, "caught out").
bool not_a_gun(const std::string& held)
{
    return held == "Knife" || held == "knife" || held == "Flashbang" || held == "Smoke Grenade" ||
           held == "HE Grenade" || held == "Incendiary Grenade" || held == "Molotov" || held == "Decoy Grenade";
}

// Bombsites and spawns are where the job is: never "you keep dying there" (change 8).
bool job_place(const std::string& place)
{
    return place.find("Bombsite") != std::string::npos || place.find("Spawn") != std::string::npos ||
           place.find("bombsite") != std::string::npos || place.find("spawn") != std::string::npos;
}

std::set<int> review_rounds(const json::Value& player, const char* kind)
{
    std::set<int> out;
    for (const json::Value& item : player["review"].items()) {
        if (item["kind"].as_string() == kind) out.insert(static_cast<int>(item["round"].as_integer(0)));
    }
    return out;
}

const Round* round_of(const std::vector<Round>& rounds, int n)
{
    for (const Round& r : rounds) {
        if (r.n == n) return &r;
    }
    return nullptr;
}

}  // namespace

// ---------------------------------------------------------------------------
// 1. The counts of each side.
// ---------------------------------------------------------------------------

// One player's counts for each side of a map (root: the whole analysis).
SideFacts side_counts(const json::Value& player, const json::Value& root)
{
    SideFacts facts;
    facts.version = static_cast<int>(root["version"].as_integer(0));
    const bool v9 = facts.version >= 9;
    const std::vector<Round> rounds = my_rounds(player, root);
    const std::set<int> isolated = review_rounds(player, "isolatedDeath");
    const std::string me = player["steamId"].as_string();
    for (const char* sideName : {"T", "CT"}) {
        const std::string side = sideName;
        Counts& c = side == "T" ? facts.t : facts.ct;
        const json::Value& m = player[side == "T" ? "t" : "ct"];
        std::map<std::string, int> places;      // CT kill and death places
        std::map<std::string, int> spots20;     // places 20 s in
        for (const Round& r : rounds) {
            if (!r.played || r.side != side) continue;
            c["rounds"] += 1;
            c["dmg"] += r.dmg;
            c["survived"] += r.survived ? 1 : 0;
            c["kills"] += static_cast<double>(r.kills.size());
            const bool ok = opening_kill(r);
            if (ok) c["oK"] += 1;
            if (r.openingDeath) c["oD"] += 1;
            if (ok || r.openingDeath) {
                if (r.openingFlashed) {
                    c["oFlashN"] += 1;
                    if (ok) c["oFlashW"] += 1;
                } else {
                    c["oDryN"] += 1;
                    if (ok) c["oDryW"] += 1;
                }
            }
            if (r.openingDeath && r.traded) c["oDeathTraded"] += 1;
            // First contact: the reader's own (version 9), else the first kill or death.
            double first = r.fc;
            if (first < 0) {
                first = r.deathT;
                for (const MyKill& mk : r.kills) {
                    if (first < 0 || mk.t < first) first = mk.t;
                }
            }
            if (first >= 0) {
                c["firstSum"] += first;
                c["firstN"] += 1;
            }
            if (r.deathT >= 0 && !r.teamKilled) {
                c["deaths"] += 1;
                if (!r.traded) c["untraded"] += 1;
                if (isolated.count(r.n)) c["isolated"] += 1;
                if (r.deathT < kAnchorEarly) c["early20"] += 1;
                if (v9 && r.deathMate >= 0) {
                    c["mateN"] += 1;
                    if (r.deathMate > kFarUnits) c["far"] += 1;
                }
                const bool alone = v9 && r.deathMate >= 0 ? r.deathMate > kFarUnits : isolated.count(r.n) > 0;
                if (r.deathT < kEarly && alone) c["earlyAlone"] += 1;
                if (is_awp(r.deathHeld)) c["awpLost"] += 1;
                if (repeek_death(r)) c["repeek"] += 1;
                if (side == "CT" && !r.deathPlace.empty()) places[r.deathPlace] += 1;
            }
            for (const MyKill& mk : r.kills) {
                if (is_awp(mk.weapon)) {
                    c["awpK"] += 1;
                    if (mk.opening) c["awpOpenK"] += 1;
                }
                if (side == "T" && mk.t >= 60.0) c["lateKills"] += 1;
                if (r.seconds > 0 && mk.t >= r.seconds - 40.0) c["endKills"] += 1;
                if (side == "CT" && !mk.place.empty()) places[mk.place] += 1;
            }
            if (r.equip >= kFullBuy) {
                c["buyRounds"] += 1;
                if (r.deathT >= 0 && r.dmg == 0 && !r.teamKilled) c["noDamageDeaths"] += 1;
            }
            if (r.buy == "eco" && r.equip >= kEcoBroken) c["ecoBroken"] += 1;
            if (v9 && !r.mw.empty()) {
                if (r.equip >= kFullBuy) {
                    c["mwBuyN"] += 1;
                    if (is_awp(r.mw)) c["awpRounds"] += 1;
                }
            }
            if (v9 && !r.p20.empty() && r.p20 != "-") {
                c["p20N"] += 1;
                spots20[r.p20] += 1;
                if (r.left >= 0 && (r.deathT < 0 || r.left < r.deathT)) c["leftN"] += 1;
            }
        }
        if (cnt(c, "rounds") <= 0) {
            c.clear();
            continue;
        }
        int top = 0, events = 0;
        for (const auto& [place, n] : places) {
            events += n;
            top = std::max(top, n);
        }
        c["placeTop"] = top;
        c["placeEvents"] = events;
        int top20 = 0;
        for (const auto& [place, n] : spots20) top20 = std::max(top20, n);
        c["held20"] = top20;
        // From the reader's own side figures.
        c["tradeK"] = num(m["tradeKills"]);
        c["tradeC"] = num(m["tradeChances"]);
        c["missed"] = num(m["missedTrades"]);
        c["mateDistSum"] = num(m["mateDistSum"]);
        c["mateDistN"] = num(m["mateDistN"]);
        c["flashes"] = num(m["flashesThrown"]);
        c["util"] = num(m["flashesThrown"]) + num(m["smokesThrown"]) + num(m["heThrown"]) + num(m["firesThrown"]);
        c["enemiesFlashed"] = num(m["enemiesFlashed"]);
        c["flashAssists"] = num(m["flashAssists"]);
        c["flashLed"] = num(m["flashesLedToKill"]);
        c["teamFlashed"] = num(m["teamFlashed"]);
        // Sunday third read (23 Dec 2026): team-mates blinded 2 seconds or
        // longer, the same count the after-match coach names (the review's
        // teamFlash items). The reader's own figure counts every blink.
        if (v9) {
            double longBlind = 0;
            for (const json::Value& item : player["review"].items()) {
                if (item["kind"].as_string() != "teamFlash") continue;
                const Round* r = round_of(rounds, static_cast<int>(item["round"].as_integer(0)));
                if (r != nullptr && r->side == side) longBlind += num(item["n"]);
            }
            c["teamFlashed"] = longBlind;
        }
        c["teamBlind"] = num(m["teamBlindDeaths"]);
        c["teamKills"] = num(m["teamKills"]);
        c["utilDmg"] = num(m["utilityDamage"]);
        c["unusedSum"] = num(m["unusedUtility"]) * cnt(c, "deaths");
        // The Sunday session (22 Dec 2026, game-designer fault 3): a real count
        // of each point that has no habit figure, with the same tests the coach
        // uses to raise the point, so a week is never judged on which points
        // happened to be shown after a match. "sv" marks facts that have them.
        {
            std::map<std::string, int> deathPlaces;
            for (const Round& r : rounds) {
                if (!r.played || r.side != side) continue;
                if (cnt(c, "util") == 0 && r.equip >= kFullBuy) c["noUtilRounds"] += 1;
                if (r.deathT < 0 || r.teamKilled) continue;
                if (not_a_gun(r.deathHeld)) c["caught"] += 1;
                if (side == "T" && r.deathHeld == "C4") c["bombDied"] += 1;
                if (!r.deathPlace.empty() && !job_place(r.deathPlace)) deathPlaces[r.deathPlace] += 1;
                if (r.traded || r.matesAlive < 0 || r.enemiesAlive <= 0 || r.matesAlive + 1 <= r.enemiesAlive) continue;
                if (fire_or_blast(r.deathWeapon)) continue;
                bool killedFirst = false;
                for (const MyKill& mk : r.kills) {
                    if (mk.t <= r.deathT) killedFirst = true;
                }
                if (!killedFirst) c["ahead"] += 1;
            }
            int spotTop = 0;
            for (const auto& [place, n] : deathPlaces) spotTop = std::max(spotTop, n);
            c["spotTop"] = spotTop;
            if (v9) {
                for (const json::Value& round : root["rounds"].items()) {
                    const Round* r = round_of(rounds, static_cast<int>(round["n"].as_integer(0)));
                    if (r == nullptr || !r->played || r->side != side) continue;
                    for (const json::Value& nade : round["nades"].items()) {
                        if (nade["type"].as_string() != "flash" || nade["by"].as_string() != me) continue;
                        if (nade["enemies"].as_integer(0) >= 2 && nade["led"].as_string().empty()) c["flashNoFol"] += 1;
                    }
                    if (side != "CT" || r->won || !round["planted"].as_bool()) continue;
                    const double plant = num(round["plantTime"], -1);
                    if (plant < 0 || r->p20.empty() || r->p20 == "-") continue;
                    if (r->left >= 0 && r->left <= plant + 10.0) continue;
                    if (r->deathT >= 0 && r->deathT <= plant + 10.0) continue;
                    c["lateRot"] += 1;
                }
            }
            c["sv"] = 1;
        }
        // Good points, "better than last time" (23 Dec 2026, game-designer part C):
        // the figures next map is compared with, counted the designer's way
        // (every death, team kills too). "gv" marks facts that have them.
        {
            const std::set<int> held = review_rounds(player, "unusedUtility");
            std::map<std::string, int> anyPlace;
            for (const Round& r : rounds) {
                if (!r.played || r.side != side) continue;
                if (is_awp(r.mw) || (r.deathT >= 0 && is_awp(r.deathHeld))) {
                    c["awpR"] += 1;
                    if (r.deathT >= 0 && is_awp(r.deathHeld)) c["awpLostR"] += 1;
                }
                if (held.count(r.n)) c["heldNades"] += 1;
                if (r.deathT < 0) continue;
                c["deathsAll"] += 1;
                if (not_a_gun(r.deathHeld)) c["caughtAll"] += 1;
                if (!r.deathPlace.empty()) anyPlace[r.deathPlace] += 1;
            }
            int top = 0;
            for (const auto& [place, n] : anyPlace) top = std::max(top, n);
            c["spotAll"] = top;
            c["gv"] = 1;
        }
        // Each side's last-alive rounds.
        for (const json::Value& round : root["rounds"].items()) {
            const json::Value& mine = round["players"][me];
            if (!mine.is_object() || mine["side"].as_string() != side) continue;
            std::map<std::string, double> diedAt;
            for (const json::Value& kill : round["kills"].items()) {
                const std::string v = kill["victim"].as_string();
                if (!v.empty() && !diedAt.count(v)) diedAt[v] = num(kill["t"]);
            }
            int mates = 0;
            bool last = true;
            const auto mineAt = diedAt.find(me);
            for (const auto& member : round["players"].members()) {
                if (member.first == me || member.second["side"].as_string() != side) continue;
                ++mates;
                const auto theirs = diedAt.find(member.first);
                if (theirs == diedAt.end() || (mineAt != diedAt.end() && theirs->second >= mineAt->second)) last = false;
            }
            if (last && mates >= 2) c["lastAlive"] += 1;
        }
    }
    return facts;
}

json::Value facts_to_json(const SideFacts& facts)
{
    json::Value out = json::Value::object();
    out.set("v", facts.version);
    for (const char* side : {"T", "CT"}) {
        json::Value one = json::Value::object();
        for (const auto& [key, value] : facts.side(side)) {
            if (value != 0.0 && std::isfinite(value)) one.set(key, std::round(value * 100) / 100);
        }
        out.set(side, std::move(one));
    }
    return out;
}

SideFacts facts_from_json(const json::Value& value)
{
    SideFacts facts;
    facts.version = static_cast<int>(value["v"].as_integer(0));
    for (const char* side : {"T", "CT"}) {
        Counts& c = std::string(side) == "T" ? facts.t : facts.ct;
        for (const auto& member : value[side].members()) {
            if (member.second.is_number()) c[member.first] = member.second.as_number();
        }
    }
    return facts;
}

// ---------------------------------------------------------------------------
// 2. Habits: one figure per thing a role does, judged the role's own way.
// ---------------------------------------------------------------------------

namespace {

struct Habit {
    const char* id;
    const char* top;      // count key
    const char* bottom;   // out of this key ("rounds" ...)
    bool higherIsBetter;
    double minimum;       // the bottom must reach this on a map to be judged
    double badT;          // worse than this on a T side shows the habit (without a group spread)
    double badCT;         // the same on CT
    bool share;           // a 0 to 1 share (for "x in 10")
    bool needsV9;
};

// The bars without a group (coach check, change 16): the worst 3 in 10 of the
// 80 real player maps of 8 to 20 Dec 2026, side by side. Before, "same angle"
// showed on 53% of sides and "no flash" on 82%, so normal play was called a
// habit. Where the worst 3 in 10 is already 0 for a figure where more is
// better, a habit cannot show (badT or badCT of 0 is never beaten).
// dryDuels, earlyAlone, unused and repeek could not be worked out from the
// reader's figures alone and keep the earlier bars (repeek lowered for its
// stricter rule).
const Habit kHabits[] = {
    {"firstDuelWin", "oK", "oDuels", true, 3, 0.40, 0.40, true, false},
    {"dryDuels", "oDryN", "oDuels", false, 3, 0.70, 0.70, true, false},
    {"untraded", "untraded", "deaths", false, 4, 0.833, 0.857, true, false},
    {"tradeKill", "tradeK", "tradeC", true, 3, 0.083, 0.125, true, false},
    {"missedTrades", "missed", "rounds", false, 8, 0.20, 0.125, true, true},
    {"farDeaths", "far", "mateN", false, 4, 0.286, 0.455, true, true},
    {"earlyAlone", "earlyAlone", "deaths", false, 4, 0.30, 0.30, true, false},
    {"early20", "early20", "rounds", false, 8, 0.20, 0.20, true, false},
    {"lateKills", "endKills", "rounds", true, 8, 0.40, 0.462, true, false},
    {"flashLed", "flashLed", "flashes", true, 4, 0.0, 0.0, true, false},
    {"enemiesPerFlash", "enemiesFlashed", "flashes", true, 4, 0.40, 0.25, false, false},
    {"teamFlash", "teamFlashed", "flashes", false, 4, 0.333, 0.333, false, false},
    {"unused", "unusedSum", "deaths", false, 4, 400, 400, false, false},
    {"awpLost", "awpLost", "awpRounds", false, 3, 0.667, 0.50, true, true},
    {"repeek", "repeek", "deaths", false, 4, 0.10, 0.10, true, false},
    {"firstPicks", "awpOpenK", "awpRounds", true, 3, 0.0, 0.0, true, true},
    {"noDamage", "noDamageDeaths", "buyRounds", false, 6, 0.20, 0.25, true, false},
};

// Praise needs a decent level as well as a step up (change 14): first duels 5
// in 10, trades 3 in 10. The others are the middle of the 80 maps or better.
double praise_level(const std::string& id)
{
    if (id == "firstDuelWin") return 0.5;
    if (id == "tradeKill") return 0.3;
    if (id == "firstPicks") return 0.3;
    if (id == "enemiesPerFlash") return 0.6;
    if (id == "flashLed") return 0.15;
    if (id == "lateKills") return 0.6;
    if (id == "early20") return 0.13;  // lower is better
    if (id == "untraded") return 0.75; // lower is better
    return 0.0;
}

bool reaches_level(const std::string& id, double value, bool higherIsBetter)
{
    const double level = praise_level(id);
    return higherIsBetter ? value >= level : value <= level;
}

const Habit* habit(const std::string& id)
{
    for (const Habit& h : kHabits) {
        if (id == h.id) return &h;
    }
    return nullptr;
}

double bottom_of(const Counts& c, const char* key)
{
    if (std::string(key) == "oDuels") return cnt(c, "oK") + cnt(c, "oD");
    return cnt(c, key);
}

// The figure on one map (or several added up), or nothing when too little.
bool habit_value(const Habit& h, const Counts& c, double& value, double& bottom, int version = 9)
{
    if (h.needsV9 && version < 9) return false;
    bottom = bottom_of(c, h.bottom);
    if (bottom < h.minimum || bottom <= 0) return false;
    value = cnt(c, h.top) / bottom;
    return true;
}

}  // namespace

// The habit spreads out of many player maps: (rank letter, that map's counts).
HabitSpread habit_spread(const std::vector<std::pair<std::string, SideFacts>>& rows)
{
    std::map<std::string, std::map<std::string, std::vector<double>>> values;
    for (const auto& [tier, facts] : rows) {
        for (const char* side : {"T", "CT"}) {
            const Counts& c = facts.side(side);
            if (cnt(c, "rounds") < player_role::kSideRoundsMin) continue;
            const player_role::SideRole role = player_role::map_role(c, side);
            const std::string r = role.role.empty() ? std::string("allround") : role.role;
            for (const Habit& h : kHabits) {
                double value = 0, bottom = 0;
                if (!habit_value(h, c, value, bottom, facts.version)) continue;
                for (const std::string& key : {std::string(side) + "|" + r + "|" + tier, std::string(side) + "|" + r + "|",
                                               std::string(side) + "||" + tier, std::string(side) + "||"}) {
                    values[key][h.id].push_back(value);
                }
            }
        }
    }
    HabitSpread out;
    for (auto& [group, byHabit] : values) {
        for (auto& [id, list] : byHabit) {
            if (static_cast<int>(list.size()) < kGroupMaps) continue;
            std::sort(list.begin(), list.end());
            std::vector<double> deciles;
            for (int i = 1; i <= 9; ++i) {
                const std::size_t at = std::min(list.size() - 1, static_cast<std::size_t>(list.size() * i / 10));
                deciles.push_back(list[at]);
            }
            out[group][id] = std::move(deciles);
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// 3. The role table (design 5.3). For each point and role: the catalog line
// it is said with, or nothing when it must never be said to that role.
// ---------------------------------------------------------------------------

namespace {

struct TableRow {
    const char* point;
    const char* role;
    const char* tip;  // "" = never said to this role
};

// Roles not listed for a point get the point's plain line (role "*"), when
// there is one.
const TableRow kRoleTable[] = {
    // First duels lost.
    {"openingDuels", "entry", "openingDuels.entry"},
    {"openingDuels", "second", "openingDuels.second"},
    {"openingDuels", "lurker", ""},  // said as lurkEarly instead, only when early and alone
    {"openingDuels", "support", "openingDuels.support"},
    {"openingDuels", "awper", "openingDuels.awper"},
    {"openingDuels", "anchor", "openingDuels.anchor"},
    {"openingDuels", "rotator", "openingDuels.rotator"},
    {"openingDuels", "aggressor", "openingDuels.aggressor"},
    {"openingDuels", "*", "openingDuels"},
    // Untraded deaths.
    {"untraded", "entry", "untraded.entry"},
    {"untraded", "second", "untraded.second"},
    {"untraded", "lurker", ""},
    {"untraded", "support", "untraded.support"},
    {"untraded", "awper", "untraded.awper"},
    {"untraded", "anchor", "untraded.anchor"},
    {"untraded", "rotator", "untraded.rotator"},
    {"untraded", "aggressor", "untraded.aggressor"},
    {"untraded", "*", "untraded"},
    // Missed trades (needs the reader's list of them).
    {"missedTrade", "lurker", ""},
    {"missedTrade", "anchor", ""},
    {"missedTrade", "awper", ""},
    {"missedTrade", "second", "missedTrade.second"},
    {"missedTrade", "support", "missedTrade.support"},
    {"missedTrade", "*", "missedTrade"},
    // Grenades never thrown.
    {"unusedUtility", "support", "unusedUtility.support"},
    {"unusedUtility", "anchor", "unusedUtility.anchor"},
    {"unusedUtility", "*", "unusedUtility"},
    // No grenades bought at all.
    {"noUtility", "awper", "noUtility.awper"},
    {"noUtility", "support", "noUtility.support"},
    {"noUtility", "*", "noUtility"},
    // The AWP, split in two (coach check, change 3). Both only on rounds with the AWP in hand.
    {"awpStay", "*", "awpStay"},
    {"awpNoPick", "*", "awpNoPick"},
    {"repeek", "awper", "repeek.awper"},
    {"repeek", "entry", "repeek.entry"},
    {"repeek", "aggressor", "repeek.entry"},
    {"repeek", "*", "repeek"},
    // Lurker, anchor, rotator, support only.
    {"lurkEarly", "lurker", "lurkEarly"},
    {"lurkEarly", "*", ""},
    {"anchorEarly", "anchor", "anchorEarly"},
    {"anchorEarly", "*", ""},
    {"rotateLate", "rotator", "rotateLate"},
    {"rotateLate", "allround", "rotateLate"},
    {"rotateLate", "*", ""},
    {"flashNoFollow", "support", "flashNoFollow.support"},
    {"flashNoFollow", "second", "flashNoFollow"},
    {"flashNoFollow", "allround", "flashNoFollow"},
    {"flashNoFollow", "*", ""},
    // Mistakes whoever makes them.
    {"teamFlash", "*", "teamFlash"},
    {"teamKill", "*", "teamKill"},
    {"ecoBroken", "*", "ecoBroken"},
    {"deathSpot", "anchor", "deathSpot.anchor"},
    {"deathSpot", "*", "deathSpot"},
    // New kinds (coach check, design section 4).
    {"diedAhead", "entry", "diedAhead.entry"},
    {"diedAhead", "aggressor", "diedAhead.entry"},
    {"diedAhead", "*", "diedAhead"},
    {"caughtOut", "*", "caughtOut"},
    {"bombLost", "*", "bombLost"},
    // For a player who set IGL (role "igl" is checked on top of their role).
    {"untraded", "igl", ""},
    {"teamAfterFirst", "igl", "teamAfterFirst"},
    {"teamAfterFirst", "*", ""},
};

const std::vector<std::string> kTableRoles = {"entry",  "second",  "lurker",    "support", "awper",
                                              "anchor", "rotator", "aggressor", "allround", "igl"};

}  // namespace

std::string tip_for(const std::string& point, const std::string& role)
{
    for (const TableRow& row : kRoleTable) {
        if (point == row.point && role == row.role) return row.tip;
    }
    if (role == "igl") return "-";  // no IGL line: whatever their own role says
    for (const TableRow& row : kRoleTable) {
        if (point == row.point && std::string(row.role) == "*") return row.tip;
    }
    return std::string();
}

const std::vector<std::string>& table_points()
{
    static const std::vector<std::string> points = [] {
        std::vector<std::string> out;
        for (const TableRow& row : kRoleTable) {
            if (std::find(out.begin(), out.end(), row.point) == out.end()) out.push_back(row.point);
        }
        return out;
    }();
    return points;
}

const std::vector<std::string>& table_roles()
{
    return kTableRoles;
}

const std::vector<std::string>& never_say(const std::string& role)
{
    static const std::map<std::string, std::vector<std::string>> lines = {
        {"entry", {"sit back", "stay back", "hold an angle and let them come", "let them come to you",
                   "don't take the first fight", "do not take the first fight", "play behind your team",
                   "let your entry go first", "let the entry go first"}},
        {"aggressor", {"sit back", "stay back", "hold an angle and let them come", "let them come to you",
                       "don't take the first fight", "do not take the first fight"}},
        {"awper", {"buy a rifle instead", "stop awping", "stop using the awp", "don't buy the awp",
                   "do not buy the awp"}},
        {"lurker", {"stay with your team", "play closer to team-mates", "stay close to your team",
                    "stay near your team", "within a few steps of a team-mate", "play closer to your team"}},
        {"support", {"take more first fights", "play for kills", "get more kills", "take the first fight"}},
        {"anchor", {"push for info alone", "rotate early", "leave the site", "leave your site"}},
        {"igl", {"get more kills", "more kills", "die less", "you died too much", "you died too often"}},
    };
    static const std::vector<std::string> none;
    const auto found = lines.find(role);
    return found != lines.end() ? found->second : none;
}

// ---------------------------------------------------------------------------
// 4 and 5. The points.
// ---------------------------------------------------------------------------

namespace {

// One moment behind a point.
struct Ev {
    int round = 0;
    double t = 0;
    std::string place;
    double cost = 0;
    double best = 0;    // how clearly this round shows the point (bigger is clearer)
    bool won = false;   // the player's team won the round
    bool awp = false;   // the AWP was in their hands
    std::map<std::string, int> v;  // numbers for this moment's line, used when it is the one named
    std::string what;              // this moment's own line, when it differs from the point's
};

struct Candidate {
    CoachPoint point;
    double raw = 0;  // rounds before the habit weight
    bool canOneOff = true;
    std::size_t minCount = 1;  // the moments the point needs at least
    // Third read, C: the moments in the order they would be named, and the
    // point's own words before a moment changed them, so a point whose round
    // is taken can name its next clearest one.
    std::vector<Ev> evidence;
    std::string baseWhat;
};

Ev ev_of(const Round& r, double t, const std::string& place, double cost, double best = 0)
{
    Ev e;
    e.round = r.n;
    e.t = t;
    e.place = place;
    e.cost = cost;
    e.best = best;
    e.won = r.won;
    e.awp = r.awp;
    return e;
}

// The round named (coach check, change 6): the one that shows the point best,
// then a lost round before a won one, then the biggest swing. Swings are
// nearly all 0.2, so by swing alone the pick was close to random, and 20 of
// 44 untraded points named a round the team won.
void sort_evidence(std::vector<Ev>& evidence)
{
    std::stable_sort(evidence.begin(), evidence.end(), [](const Ev& a, const Ev& b) {
        if (a.best != b.best) return a.best > b.best;
        if (a.won != b.won) return !a.won;
        return a.cost > b.cost;
    });
}

void fill_moments(CoachPoint& p, std::vector<Ev> evidence)
{
    sort_evidence(evidence);
    p.count = static_cast<int>(evidence.size());
    if (!evidence.empty()) {
        p.moment = {evidence.front().round, evidence.front().t};
        p.place = evidence.front().place;
        for (const auto& [key, value] : evidence.front().v) p.vals[key] = value;
        if (!evidence.front().what.empty()) p.what = evidence.front().what;
    }
    for (std::size_t i = 0; i < evidence.size() && i < 4; ++i) {
        p.moments.push_back({evidence[i].round, std::max(0.0, evidence[i].t)});
    }
}

double total_cost(const std::vector<Ev>& evidence)
{
    double sum = 0;
    for (const Ev& e : evidence) sum += e.cost;
    return sum;
}

double swing_or(double swing, double fallback)
{
    return swing > 0.0 ? swing : fallback;
}

// Which warm-up drill helps with this point.
std::string drill_for(const std::string& point, const std::string& role, const std::string& side)
{
    if (point == "openingDuels") {
        if (role == "entry") return "nadr:flash";
        if (role == "second") return "trade";
        if (role == "support") return "nadr:flash";
        if (role == "awper") return "awphold";
        if (role == "anchor") return "defender";
        if (role == "rotator") return "retake";
        if (role == "aggressor") return "duels";
        return "duels";
    }
    if (point == "untraded") {
        if (role == "entry") return "prefire";
        if (role == "awper") return "awphold";
        if (role == "anchor") return "xfire";
        if (role == "aggressor") return "repeek";
        if (role == "rotator") return "retake";
        return "trade";
    }
    if (point == "missedTrade") return "trade";
    if (point == "unusedUtility") return "nadr";
    if (point == "noUtility") return role == "awper" ? "nadr:fire" : "nadr";
    if (point == "awpStay") return "awphold";
    if (point == "awpNoPick") return "awpflick";
    if (point == "diedAhead") return role == "entry" || role == "aggressor" ? "trade" : "defender";
    if (point == "caughtOut") return "prefire";
    if (point == "bombLost") return "prefire";
    if (point == "repeek") return role == "awper" ? "quickscope" : "repeek";
    // ("angles" is called Entry Frag on the Warm-up page: never for a lurker.)
    if (point == "lurkEarly") return "clutch";
    if (point == "anchorEarly") return "defender";
    if (point == "rotateLate") return "retake";
    if (point == "flashNoFollow" || point == "teamFlash") return "nadr:flash";
    if (point == "deathSpot") return side == "CT" ? "defender" : "prefire";
    if (point == "teamAfterFirst") return "retake";
    return std::string();
}

// The group a habit is measured against (design 4.3).
const std::vector<double>* group_spread(const Context& context, const std::string& side, const std::string& role,
                                        const std::string& habitId, std::string& group)
{
    if (context.spread == nullptr) return nullptr;
    const std::vector<std::pair<std::string, std::string>> order = {
        {side + "|" + role + "|" + context.tier, "roleRank"},
        {side + "|" + role + "|", "role"},
        {side + "||" + context.tier, "rank"},
        {side + "||", "all"},
    };
    for (const auto& [key, name] : order) {
        if (name == "roleRank" && context.tier.empty()) continue;
        if (name == "rank" && context.tier.empty()) continue;
        const auto g = context.spread->find(key);
        if (g == context.spread->end()) continue;
        const auto h = g->second.find(habitId);
        if (h == g->second.end() || h->second.size() != 9) continue;
        group = name;
        return &h->second;
    }
    return nullptr;
}

// Was this habit there on a map: worse than 7 in 10 of the group, or past the
// plain line when there is no group.
bool shows(const Habit& h, double value, const std::vector<double>* spread, const std::string& side)
{
    if (spread != nullptr) {
        return better_than(value, *spread, h.higherIsBetter) <= 2;
    }
    const double bar = side == "CT" ? h.badCT : h.badT;
    return h.higherIsBetter ? value < bar : value > bar;
}

// How many of the last five maps (this one first) showed the habit.
void habit_maps(const Habit& h, const SideFacts& now, const Context& context, const std::string& side,
                const std::vector<double>* spread, int& shown, int& of)
{
    shown = 0;
    of = 0;
    std::vector<const SideFacts*> maps = {&now};
    for (const SideFacts& old : context.history) maps.push_back(&old);
    for (const SideFacts* facts : maps) {
        if (of >= kHabitWindow) break;
        double value = 0, bottom = 0;
        if (!habit_value(h, facts->side(side), value, bottom, facts->version)) continue;
        ++of;
        if (shows(h, value, spread, side)) ++shown;
    }
}

// The habit behind each point.
const char* habit_of(const std::string& point, const std::string& role)
{
    if (point == "openingDuels") return role == "entry" || role == "aggressor" ? "dryDuels" : "firstDuelWin";
    if (point == "untraded") return "farDeaths";  // untraded now means nobody close (change 4)
    if (point == "missedTrade") return "missedTrades";
    if (point == "lurkEarly") return "earlyAlone";
    if (point == "anchorEarly") return "early20";
    if (point == "flashNoFollow") return "flashLed";
    if (point == "teamFlash") return "teamFlash";
    if (point == "unusedUtility") return "unused";
    if (point == "awpStay" || point == "awpNoPick") return "awpLost";
    if (point == "repeek") return "repeek";
    return "";
}

// The praise habits for each role (design 4.1): the figure that IS the job.
std::vector<const char*> praise_habits(const std::string& role)
{
    if (role == "entry" || role == "aggressor") return {"firstDuelWin"};
    if (role == "second") return {"tradeKill"};
    if (role == "support") return {"enemiesPerFlash", "flashLed"};
    if (role == "awper") return {"firstPicks"};
    if (role == "lurker") return {"lateKills"};
    if (role == "anchor") return {"early20"};
    if (role == "rotator") return {"untraded"};
    return {"firstDuelWin", "tradeKill"};
}

void add_counts(Counts& into, const Counts& from)
{
    for (const auto& [key, value] : from) into[key] += value;
}

// ---------------------------------------------------------------------------
// Good points (23 Dec 2026). the owner: "coaches also point out good things too
// tho?"
// A good point is a full point: true, about
// this match, tied to a round or a number, and worth doing again.
// kGoodPoints false puts back the third read's single praise.
// ---------------------------------------------------------------------------

constexpr bool kGoodPoints = true;
constexpr int kGoodSideRounds = 5;      // a side needs this many rounds
constexpr double kGreatRating = 1.30;   // up to 3 good points
constexpr int kGoodRest = 3;            // the same kind rests for this many maps
constexpr double kBetterStep = 0.15;    // "better than last time": moved by 15 in 100

struct Good {
    std::string kind;   // one of each kind a map: trade, firstDuels ... aim, role, better
    double score = 0;
    int round = 0;      // 0: it names no round
    int against = 0;    // a clutch against 3 or more is never rested
    CoachPoint point;
};

// Who clashes with what (part B): never praise and correct the same thing.
const std::vector<std::string>& good_clashes(const std::string& kind)
{
    static const std::map<std::string, std::vector<std::string>> table = {
        {"trade", {"missedTrade"}},
        {"firstDuels", {"openingDuels"}},
        {"flashLed", {"teamFlash", "flashNoFollow"}},
        {"nadeDamage", {"unusedUtility", "noUtility"}},
        {"nadesUsed", {"unusedUtility", "noUtility"}},
        {"leadKept", {"diedAhead"}},
        {"awp", {"awpNoPick", "awpStay"}},
        // Built coach read, 1: "move after an AWP kill" is the same thing.
        {"moved", {"repeek", "deathSpot", "awpStay"}},
    };
    static const std::vector<std::string> none;
    const auto found = table.find(kind);
    return found == table.end() ? none : found->second;
}

// Makes a good point.
Good good_of(const std::string& kind, const std::string& side, double score, int round, double t,
             const std::string& what, const std::string& tip, std::map<std::string, int> vals,
             const std::string& place = std::string())
{
    Good g;
    g.kind = kind;
    g.score = score;
    g.round = round;
    CoachPoint& p = g.point;
    p.id = "good." + kind;
    p.kind = "praise";
    p.group = "good";
    p.side = side;
    p.role = "allround";
    p.what = what;
    p.tip = tip;
    p.vals = std::move(vals);
    p.place = place;
    p.count = 1;
    if (round > 0) {
        p.moment = {round, std::max(0.0, t)};
        p.moments = {p.moment};
    }
    return g;
}

// Every good point this map could give, each kind with its rounds in the
// order the designer names them (part B). The pick is done in personal().
std::vector<Good> good_points(const json::Value& player, const json::Value& root, const std::vector<Round>& rounds,
                              const std::map<std::string, std::string>& roleOf, double rating, bool aimFix)
{
    std::vector<Good> out;
    const std::string me = player["steamId"].as_string();
    std::map<int, const json::Value*> roundJson;
    for (const json::Value& round : root["rounds"].items()) {
        roundJson[static_cast<int>(round["n"].as_integer(0))] = &round;
    }
    const auto sideOf = [](const json::Value& round, const std::string& id) {
        return round["players"][id]["side"].as_string();
    };
    const auto flashTime = [](const json::Value& nade) { return nade.has("t1") ? num(nade["t1"]) : num(nade["t"]); };
    std::map<int, const json::Value*> clutches;
    for (const json::Value& clutch : player["clutches"].items()) {
        if (clutch["won"].as_bool()) clutches[static_cast<int>(clutch["round"].as_integer(0))] = &clutch;
    }

    for (const char* sideName : {"T", "CT"}) {
        const std::string side = sideName;
        const std::string other = side == "T" ? "CT" : "T";
        std::vector<const Round*> mine;
        for (const Round& r : rounds) {
            if (r.played && r.side == side && roundJson.count(r.n)) mine.push_back(&r);
        }
        if (static_cast<int>(mine.size()) < kGoodSideRounds) continue;
        const auto roleFound = roleOf.find(side);
        const std::string role = roleFound != roleOf.end() ? roleFound->second : std::string("allround");
        const json::Value& q = player[side == "T" ? "t" : "ct"];
        const int sideRounds = static_cast<int>(mine.size());

        // Trades: 3 or more taken from 6 or more chances, T 25%, CT 33%.
        {
            const double taken = num(q["tradeKills"]), chances = num(q["tradeChances"]);
            const double bar = side == "T" ? 0.25 : 0.33;
            if (taken >= 3 && chances >= 6 && taken / chances >= bar) {
                struct One {
                    bool lost;
                    double gap;
                    int n;
                    double t;
                    std::string place;
                };
                std::vector<One> found;
                for (const Round* r : mine) {
                    const json::Value::Array& kills = (*roundJson[r->n])["kills"].items();
                    for (std::size_t i = 0; i < kills.size(); ++i) {
                        const json::Value& k = kills[i];
                        if (!k["trade"].as_bool() || k["killer"].as_string() != me) continue;
                        const double t = num(k["t"]);
                        double gap = -1;
                        for (std::size_t j = 0; j < i; ++j) {
                            const double g = t - num(kills[j]["t"]);
                            if (kills[j]["killer"].as_string() == k["victim"].as_string() && g >= 0 && g <= 5) gap = g;
                        }
                        if (gap >= 0 && gap <= 3) found.push_back({!r->won, gap, r->n, t, k["kp"].as_string()});
                    }
                }
                std::stable_sort(found.begin(), found.end(), [](const One& a, const One& b) {
                    if (a.lost != b.lost) return !a.lost;
                    if (a.gap != b.gap) return a.gap < b.gap;
                    return a.n < b.n;
                });
                const double score = 1 + (taken / chances) / bar * 0.5 + (role == "second" || role == "support" ? 0.5 : 0);
                for (const One& one : found) {
                    const int seconds = std::max(1, static_cast<int>(std::ceil(one.gap)));
                    out.push_back(good_of("trade", side, score, one.n, one.t, seconds <= 1 ? "good.trade.one" : "good.trade",
                                          role == "second" ? "good.trade.second" : "good.trade",
                                          {{"k", static_cast<int>(taken)}, {"n", static_cast<int>(chances)}, {"s", seconds}},
                                          one.place));
                }
            }
        }

        // First duels: 3 or more won, T 60%, CT 66%, and the team won at least
        // half of those rounds. Not for support, anchor or second.
        {
            const double won = num(q["openingKills"]), lost = num(q["openingDeaths"]);
            const double bar = side == "T" ? 0.60 : 0.66;
            const bool roleOk = role == "entry" || role == "aggressor" || role == "awper" || role == "allround" ||
                                role == "rotator";
            if (won >= 3 && won / (won + lost) >= bar && roleOk) {
                std::vector<std::pair<const Round*, const MyKill*>> rows;
                int teamWon = 0;
                for (const Round* r : mine) {
                    for (const MyKill& mk : r->kills) {
                        if (!mk.opening) continue;
                        rows.push_back({r, &mk});
                        if (r->won) ++teamWon;
                        break;
                    }
                }
                if (!rows.empty() && teamWon * 2 >= static_cast<int>(rows.size())) {
                    std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
                        return a.second->swing > b.second->swing;
                    });
                    const double share = won / (won + lost);
                    const double score = 1.3 + share * 0.5 + (role == "entry" || role == "aggressor" ? 0.5 : 0);
                    const std::string tip = role == "entry"       ? "good.firstDuels.entry"
                                            : role == "aggressor" ? "good.firstDuels.aggressor"
                                            : role == "awper"     ? "good.firstDuels.awper"
                                                                  : "good.firstDuels";
                    const bool all = teamWon == static_cast<int>(rows.size());
                    for (const auto& [r, mk] : rows) {
                        if (!r->won) continue;
                        out.push_back(good_of("firstDuels", side, score, r->n, mk->t,
                                              all ? "good.firstDuels.all" : "good.firstDuels", tip,
                                              {{"k", static_cast<int>(won)},
                                               {"n", static_cast<int>(won + lost)},
                                               {"w", teamWon},
                                               {"wr", static_cast<int>(rows.size())}},
                                              mk->place));
                    }
                }
            }
        }

        // Flashes that led to a kill: 2 or more, or 1 that blinded 2 or more in a won round.
        {
            struct One {
                const Round* r;
                const json::Value* nade;
            };
            std::vector<One> led;
            int thrown = 0;
            bool bigOne = false;
            for (const Round* r : mine) {
                for (const json::Value& nade : (*roundJson[r->n])["nades"].items()) {
                    if (nade["type"].as_string() != "flash" || nade["by"].as_string() != me) continue;
                    ++thrown;
                    if (nade["led"].as_string().empty()) continue;
                    led.push_back({r, &nade});
                    if ((*led.back().nade)["enemies"].as_integer(1) >= 2 && r->won) bigOne = true;
                }
            }
            if (led.size() >= 2 || bigOne) {
                std::stable_sort(led.begin(), led.end(), [](const One& a, const One& b) {
                    if (a.r->won != b.r->won) return a.r->won;
                    return (*a.nade)["enemies"].as_integer(1) > (*b.nade)["enemies"].as_integer(1);
                });
                const double score = 1.2 + 0.3 * static_cast<double>(led.size()) + (role == "support" ? 0.4 : 0);
                for (const One& one : led) {
                    const bool own = (*one.nade)["led"].as_string() == me;
                    const int enemies = static_cast<int>((*one.nade)["enemies"].as_integer(1));
                    std::map<std::string, int> vals = {{"e", enemies}};
                    Good g = good_of("flashLed", side, score, one.r->n, flashTime(*one.nade),
                                     std::string(own ? "good.flashLed.own" : "good.flashLed.mate") + (enemies > 1 ? "" : ".one"),
                                     own ? "good.flashLed.own" : "good.flashLed.mate", vals);
                    if (led.size() >= 2) {
                        g.point.vals["led"] = static_cast<int>(led.size());
                        g.point.vals["fl"] = thrown;
                        g.point.proof = {"good.flashLed"};
                    }
                    out.push_back(g);
                }
            }
        }

        // Grenade damage: T 100, CT 150, and one grenade of 40 or more.
        {
            const double damage = num(q["utilityDamage"]);
            const double bar = side == "T" ? 100 : 150;
            if (damage >= bar) {
                std::vector<std::pair<const Round*, const json::Value*>> big;
                for (const Round* r : mine) {
                    for (const json::Value& nade : (*roundJson[r->n])["nades"].items()) {
                        if (nade["by"].as_string() == me && num(nade["damage"]) >= 40) big.push_back({r, &nade});
                    }
                }
                std::stable_sort(big.begin(), big.end(), [](const auto& a, const auto& b) {
                    return num((*a.second)["damage"]) > num((*b.second)["damage"]);
                });
                const double score = 1 + damage / bar * 0.25 + (role == "anchor" || role == "support" ? 0.4 : 0);
                for (const auto& [r, nade] : big) {
                    const std::string type = (*nade)["type"].as_string();
                    out.push_back(good_of("nadeDamage", side, score, r->n, flashTime(*nade),
                                          type == "he" ? "good.nadeDamage.he" : type == "fire" ? "good.nadeDamage.fire"
                                                                                               : "good.nadeDamage.other",
                                          "good.nadeDamage",
                                          {{"d", static_cast<int>(std::lround(damage))},
                                           {"n", sideRounds},
                                           {"x", static_cast<int>(std::lround(num((*nade)["damage"])))}}));
                }
            }
        }

        // The lead kept: the team got more alive while they were alive; they
        // lived and the team won in 4 or more, and in 65% of them.
        {
            int ahead = 0;
            std::vector<const Round*> kept;
            for (const Round* r : mine) {
                const json::Value& round = *roundJson[r->n];
                if (round["players"].members().size() > 10) continue;
                const double died = r->deathT >= 0 ? r->deathT : 1e9;
                int us = 5, them = 5;
                bool lead = false;
                for (const json::Value& k : round["kills"].items()) {
                    if (num(k["t"]) >= died) break;
                    const std::string victimSide = sideOf(round, k["victim"].as_string());
                    if (victimSide == side) --us;
                    else if (victimSide == other) --them;
                    if (us > them && them > 0) lead = true;
                }
                if (!lead) continue;
                ++ahead;
                if (r->deathT < 0 && r->won) kept.push_back(r);
            }
            if (kept.size() >= 4 && static_cast<double>(kept.size()) >= 0.65 * ahead) {
                std::stable_sort(kept.begin(), kept.end(),
                                 [](const Round* a, const Round* b) { return a->kills.size() > b->kills.size(); });
                const double score = 1 + static_cast<double>(kept.size()) / ahead * 0.4;
                for (const Round* r : kept) {
                    out.push_back(good_of("leadKept", side, score, r->n, r->kills.empty() ? 0.0 : r->kills.front().t,
                                          "good.leadKept", "good.leadKept",
                                          {{"n", ahead}, {"k", static_cast<int>(kept.size())}}));
                }
            }
        }

        // The AWP: 4 or more rounds with it, an AWP kill in 60%, lost in no more than 1 in 3.
        {
            std::vector<const Round*> held, withKill;
            int lostRounds = 0;
            for (const Round* r : mine) {
                const bool lost = r->deathT >= 0 && is_awp(r->deathHeld);
                if (!is_awp(r->mw) && !lost) continue;
                held.push_back(r);
                if (lost) ++lostRounds;
                for (const MyKill& mk : r->kills) {
                    if (is_awp(mk.weapon)) {
                        withKill.push_back(r);
                        break;
                    }
                }
            }
            const int n = static_cast<int>(held.size());
            const int k = static_cast<int>(withKill.size());
            if (n >= 4 && k * 10 >= n * 6 && lostRounds * 3 <= n) {
                std::vector<const Round*> show;
                for (const Round* r : withKill) {
                    if (!(r->deathT >= 0 && is_awp(r->deathHeld))) show.push_back(r);
                }
                std::stable_sort(show.begin(), show.end(), [](const Round* a, const Round* b) {
                    if (a->won != b->won) return a->won;
                    return a->kills.size() > b->kills.size();
                });
                const std::string lostWord = lostRounds == 0 ? "never" : lostRounds == 1 ? "once" : "times";
                for (const Round* r : show) {
                    double t = 0;
                    for (const MyKill& mk : r->kills) {
                        if (is_awp(mk.weapon)) {
                            t = mk.t;
                            break;
                        }
                    }
                    out.push_back(good_of("awp", side, 1.6, r->n, t,
                                          std::string("good.awp.") + (k == n ? "all." : "") + lostWord, "good.awp",
                                          {{"n", n}, {"k", k}, {"l", lostRounds}}));
                }
            }
        }

        // Moved between kills: 3 or more kills in a won round, from 3 spots
        // each over 300 units apart.
        for (const Round* r : mine) {
            if (!r->won || r->kills.size() < 3) continue;
            std::vector<std::pair<double, double>> spots;
            for (const MyKill& mk : r->kills) {
                bool far = true;
                for (const auto& [x, y] : spots) far = far && std::hypot(mk.x - x, mk.y - y) > 300.0;
                if (far) spots.push_back({mk.x, mk.y});
            }
            if (spots.size() < 3) continue;
            out.push_back(good_of("moved", side, 0.8 + 0.1 * static_cast<double>(r->kills.size()), r->n,
                                  r->kills.front().t, "good.moved", "good.moved",
                                  {{"k", static_cast<int>(r->kills.size())}, {"p", static_cast<int>(spots.size())}}));
        }

        // Clutches won against 2 or more (against 1 only in a bad match).
        for (const Round* r : mine) {
            const auto found = clutches.find(r->n);
            if (found == clutches.end()) continue;
            const int against = static_cast<int>((*found->second)["against"].as_integer(0));
            if (against < (rating < kRoughDay ? 1 : 2)) continue;
            const json::Value& round = *roundJson[r->n];
            double lastMate = 0;
            for (const json::Value& k : round["kills"].items()) {
                const std::string victim = k["victim"].as_string();
                if (victim != me && sideOf(round, victim) == side) lastMate = std::max(lastMate, num(k["t"]));
            }
            std::vector<double> times;
            for (const json::Value& k : round["kills"].items()) {
                if (k["killer"].as_string() == me && k["victim"].as_string() != me && num(k["t"]) >= lastMate - 0.01) {
                    times.push_back(num(k["t"]));
                }
            }
            double gap = -1;
            for (std::size_t i = 1; i < times.size(); ++i) {
                const double g = times[i] - times[i - 1];
                if (gap < 0 || g < gap) gap = g;
            }
            const std::string reason = round["reason"].as_string();
            const bool objective = reason == "bomb" || reason == "defuse" || reason == "defused" || reason == "time" ||
                                   reason == "exploded";
            const int count = static_cast<int>(times.size());
            std::string what, tip;
            double score = 0;
            if (gap >= 2) {
                what = "good.clutch.apart";
                tip = "good.clutch.apart";
                score = 1.5;
            } else if (objective && count < against) {
                what = reason == "time" ? "good.clutch.clock" : side == "T" ? "good.clutch.bomb" : "good.clutch.defuse";
                tip = "good.clutch.bomb";
                score = 1.4;
            } else if (gap >= 0) {
                what = "good.clutch.quick";
                tip = "good.clutch.quick";
                score = 1.2;
            } else {
                what = "good.clutch.plain";
                tip = "good.clutch.plain";
                score = 1.0;
            }
            Good g = good_of("clutch", side, score + 0.3 * against, r->n, times.empty() ? 0.0 : times.back(), what, tip,
                             {{"n", against}, {"s", gap >= 0 ? static_cast<int>(gap) : 0}, {"k", count}});
            g.against = against;
            out.push_back(g);
        }

        // A gun saved from a lost round, 2 or more players down.
        if (num(q["gunsSaved"]) >= 1) {
            static const std::map<std::string, std::string> kGuns = {
                {"AK-47", "ak"},  {"M4A4", "m4a4"},    {"M4A1", "m4a1s"}, {"M4A1-S", "m4a1s"},
                {"AWP", "awp"},   {"SG 553", "sg553"}, {"AUG", "aug"},
            };
            for (const Round* r : mine) {
                const auto gun = kGuns.find(r->mw);
                if (r->won || !r->survived || r->deathT >= 0 || gun == kGuns.end()) continue;
                const json::Value& round = *roundJson[r->n];
                int us = 5, them = 5;
                for (const json::Value& k : round["kills"].items()) {
                    const std::string victimSide = sideOf(round, k["victim"].as_string());
                    if (victimSide == side) --us;
                    else if (victimSide == other) --them;
                }
                if (them - us < 2) continue;
                out.push_back(good_of("saved", side, 1.2, r->n, 0.0, "good.saved." + gun->second, "good.saved",
                                      {{"us", us}, {"them", them}}));
            }
        }

        // Grenades all used: support, anchor or second, T 21 or CT 22 thrown,
        // none held at any death, 5 or more deaths.
        if (role == "support" || role == "anchor" || role == "second") {
            int thrown = 0;
            for (const Round* r : mine) {
                for (const json::Value& nade : (*roundJson[r->n])["nades"].items()) {
                    if (nade["by"].as_string() == me) ++thrown;
                }
            }
            if (thrown >= (side == "T" ? 21 : 22) && q.has("unusedUtility") && num(q["unusedUtility"], 1) == 0 &&
                num(q["deaths"]) >= 5) {
                out.push_back(good_of("nadesUsed", side, 1.3, 0, 0.0, "good.nadesUsed", "good.nadesUsed",
                                      {{"n", thrown}, {"r", sideRounds}}));
            }
        }
    }

    // Aim, one at most and only with no aim fix: about the top 2 in 10 of the
    // 70 full test maps (the designer's bars).
    const json::Value& metrics = player["metrics"];
    if (!aimFix && num(metrics["shots"]) >= 60) {
        struct Bar {
            const char* id;
            bool higherIsBetter;
            double bar;
            double usual;
        };
        static const Bar kBars[] = {
            {"counterStrafe", true, 75.68, 67},
            {"headshotPct", true, 53.85, 44},
            {"sprayAccuracy", true, 24.77, 21},
            {"crosshairDegrees", false, 3.56, 5},
        };
        double best = -1;
        Good pick;
        for (const Bar& b : kBars) {
            if (!metrics[b.id].is_number()) continue;
            if (std::string(b.id) == "headshotPct" && num(metrics["kills"]) < 12) continue;
            const double v = num(metrics[b.id]);
            if (b.higherIsBetter ? v < b.bar : v > b.bar) continue;
            const double how = std::fabs(v - b.usual) / std::fabs(b.bar - b.usual);
            if (how <= best) continue;
            best = how;
            pick = good_of("aim", std::string(), 0.6, 0, 0.0, std::string("good.aim.") + b.id,
                           std::string("good.aim.") + b.id, {{"v", static_cast<int>(std::lround(v))}});
            pick.point.id = std::string("good.aim.") + b.id;
        }
        if (best >= 0) out.push_back(pick);
    }
    return out;
}

// The old role praise counts as the matching new kind (built coach read, 4):
// for the rest, one of each kind and the clashes.
std::string good_kind_of_role(const std::string& habitId)
{
    if (habitId == "firstDuelWin" || habitId == "firstPicks") return "firstDuels";
    if (habitId == "tradeKill") return "trade";
    if (habitId == "flashLed" || habitId == "enemiesPerFlash") return "flashLed";
    return "role";
}

// The id a point rests under: "good.<kind>" (aim by its figure), the old role
// praise under its matching kind.
std::string rest_id(const std::string& id)
{
    if (id.compare(0, 5, "good.") == 0) return id;
    const std::string kind = good_kind_of_role(id);
    return kind == "role" ? id : "good." + kind;
}

// "Better than last time" (part C): the figure for last map's first fix.
// up: higher is better. Needs facts with "gv".
bool better_figure(const std::string& fix, const Counts& c, int& a, int& n, bool& up, int& need, double& line,
                   std::string& key)
{
    if (cnt(c, "gv") <= 0) return false;
    const auto whole = [&](const char* name) { return static_cast<int>(std::lround(cnt(c, name))); };
    if (fix == "missedTrade") {
        a = whole("tradeK"), n = whole("tradeC"), up = true, need = 6, line = 0.17, key = "trade";
    } else if (fix == "openingDuels") {
        a = whole("oK"), n = whole("oK") + whole("oD"), up = true, need = 3, line = 0.5, key = "firstDuel";
    } else if (fix == "unusedUtility") {
        a = whole("heldNades"), n = whole("deathsAll"), up = false, need = 5, line = 0.1, key = "nades";
    } else if (fix == "caughtOut") {
        a = whole("caughtAll"), n = whole("deathsAll"), up = false, need = 5, line = 0.1, key = "gunOut";
    } else if (fix == "awpNoPick" || fix == "awpStay") {
        a = whole("awpLostR"), n = whole("awpR"), up = false, need = 4, line = 0.5, key = "awp";
    } else if (fix == "deathSpot") {
        a = whole("spotAll"), n = whole("deathsAll"), up = false, need = 5, line = 0.3, key = "spot";
    } else {
        return false;
    }
    return true;
}

}  // namespace

// Works the personal part (roles, up to five points, the role check) into a
// result build() made. Called by build().
void personal(Result& result, const json::Value& player, const json::Value& root, const Context& context)
{
    const SideFacts facts = side_counts(player, root);
    result.facts = facts;
    result.igl = context.igl;
    result.limited = context.limited;
    const std::vector<Round> rounds = my_rounds(player, root);
    const bool v9 = facts.version >= 9;
    const json::Value& metrics = player["metrics"];

    // --- Roles ---------------------------------------------------------------
    std::map<std::string, std::string> roleOf;
    for (const char* sideName : {"T", "CT"}) {
        const std::string side = sideName;
        const Counts& now = facts.side(side);
        if (cnt(now, "rounds") <= 0) continue;
        std::vector<Counts> window = {now};
        for (const SideFacts& old : context.history) window.push_back(old.side(side));
        const player_role::SideRole thisMap = player_role::map_role(now, side);
        const player_role::SideRole usual = player_role::window_role(window, side);
        const std::string& set = side == "T" ? context.setT : context.setCT;
        const player_role::SideRole used = player_role::coach_role(set, thisMap, usual, now, side);
        RoleLine line;
        line.side = side;
        line.role = used.role.empty() ? std::string("allround") : used.role;
        line.kind = used.kind.empty() ? std::string("allround") : used.kind;
        line.other = used.other;
        line.maps = usual.maps;
        line.set = player_role::is_side_role(side, set) ? set : std::string();
        // What the coach thinks they play (the owner: always shown beside a set role).
        line.seen = usual.kind == "main" || usual.kind == "leaning" || usual.kind == "flex" ? usual.role
                    : thisMap.kind == "map"                                               ? thisMap.role
                                                                                          : std::string("allround");
        if (used.kind == "map" && (usual.kind == "main" || usual.kind == "leaning") && usual.role != thisMap.role &&
            line.set.empty()) {
            line.usual = usual.role;
        }
        roleOf[side] = line.role;
        result.roles.push_back(line);

        // Set role and play disagree on five maps in a row: ask once.
        if (!line.set.empty() && !result.roleCheck.has) {
            std::string seen;
            int run = 0;
            for (const Counts& one : window) {
                const player_role::SideRole r = player_role::map_role(one, side);
                if (r.kind != "map" || r.role == line.set) break;
                if (!seen.empty() && r.role != seen) break;
                seen = r.role;
                ++run;
            }
            if (run >= 5) {
                result.roleCheck = {true, side, line.set, seen, run};
            }
        }
    }

    // --- The match as a whole ------------------------------------------------
    int played = 0;
    for (const Round& r : rounds) {
        if (r.played) ++played;
    }
    const bool shortMatch = played < kShortMatch;                       // change 9
    const bool rough = !shortMatch && result.rating < kRoughDay;         // change 10
    const std::string me = player["steamId"].as_string();

    // The same point on the last map is said in one line, not again in full
    // (coach check: 20 of 39 back-to-back maps repeated a kind of point in the
    // same words). After two still lines in a row the full tip may come back.
    const auto still_now = [&](const std::string& key) {
        if (context.recent.empty()) return false;
        const auto has = [&](const std::vector<std::string>& list, const std::string& what) {
            return std::find(list.begin(), list.end(), what) != list.end();
        };
        if (!has(context.recent.front(), key) && !has(context.recent.front(), key + "|still")) return false;
        int stillRun = 0;
        for (const std::vector<std::string>& one : context.recent) {
            if (!has(one, key + "|still")) break;
            ++stillRun;
        }
        return stillRun < 2;
    };

    // --- Every possible point ------------------------------------------------
    std::vector<Candidate> candidates;
    std::map<std::string, std::vector<Ev>> quietTeamFlashes;  // fourth read: Sunday rounds only
    const auto say = [&](const std::string& point, const std::string& role) -> std::string {
        if (context.igl) {
            const std::string igl = tip_for(point, "igl");
            if (igl.empty()) return std::string();
        }
        return tip_for(point, role);
    };
    using Vals = std::map<std::string, int>;
    using Proof = std::vector<std::string>;
    const auto propose_one = [&](const std::string& point, const std::string& side, const std::string& role,
                                 const std::string& what, std::vector<Ev> evidence, double weight, Vals vals,
                                 const Proof& proof, std::size_t minCount = 1) {
        if (evidence.empty()) return;
        const std::string tip = say(point, role);
        if (tip.empty()) return;  // the role table: never said to this role
        Candidate c;
        c.point.id = point;
        c.point.kind = point == "teamKill" ? "teamKill" : "fix";
        c.point.side = side;
        c.point.role = role;
        c.point.tip = tip;
        c.point.what = what;
        c.point.drill = drill_for(point, role, side);
        c.raw = total_cost(evidence) * weight;
        c.minCount = minCount;
        vals["m"] = static_cast<int>(evidence.size());
        c.point.vals = std::move(vals);
        c.point.proof = proof;
        c.baseWhat = what;
        sort_evidence(evidence);
        c.evidence = evidence;
        fill_moments(c.point, std::move(evidence));
        if (const Habit* h = habit(habit_of(point, role)); h != nullptr && !side.empty()) {
            std::string group;
            const std::vector<double>* spread = group_spread(context, side, role, h->id, group);
            habit_maps(*h, facts, context, side, spread, c.point.habitMaps, c.point.habitOf);
            c.point.habit = c.point.habitMaps >= kHabitNeeded;
            if (!c.point.habit && spread != nullptr) {
                // The 15-map figure against their group.
                Counts all = facts.side(side);
                int used = 1;
                for (const SideFacts& old : context.history) {
                    if (used >= player_role::kWindowMaps) break;
                    if (h->needsV9 && old.version < 9) continue;
                    add_counts(all, old.side(side));
                    ++used;
                }
                double value = 0, bottom = 0;
                if (used >= kHabitWindow && habit_value(*h, all, value, bottom) &&
                    better_than(value, *spread, h->higherIsBetter) <= 3) {
                    c.point.habit = true;
                }
            }
            c.point.group = group;
            double value = 0, bottom = 0;
            if (habit_value(*h, facts.side(side), value, bottom, facts.version)) c.point.figure = value;
        }
        c.point.value = c.raw * (c.point.habit ? kHabitWeight : 1.0);
        if (c.point.kind == "fix" && still_now(point + "|" + side)) {
            c.point.still = true;
            c.point.value *= 0.5;  // the space goes to something new first
        }
        candidates.push_back(std::move(c));
    };
    // AWPer words only for rounds with the AWP in hand (coach check, change 2):
    // every AWPer line about untraded deaths named a round without the AWP.
    // The other rounds are said in the all-round words.
    const auto propose = [&](const std::string& point, const std::string& side, const std::string& what,
                             const std::vector<Ev>& evidence, double weight, const Vals& vals = {},
                             const Proof& proof = {}, std::size_t minCount = 1) {
        if (evidence.size() < minCount || evidence.empty()) return;
        const std::string role = side.empty() ? std::string("allround")
                                              : (roleOf.count(side) ? roleOf[side] : std::string("allround"));
        // A team flash is said in the words of THAT round's role (design
        // change 7), so it is split like the others.
        const bool wholeSide = point == "noUtility" || point == "teamKill" || point == "ecoBroken" ||
                               point == "awpStay" || point == "awpNoPick";
        if (role != "awper" || wholeSide) {
            propose_one(point, side, role, what, evidence, weight, vals, proof, minCount);
            return;
        }
        std::vector<Ev> withAwp, without;
        for (const Ev& e : evidence) (e.awp ? withAwp : without).push_back(e);
        if (!withAwp.empty() && withAwp.size() >= minCount) {
            propose_one(point, side, "awper", what, withAwp, weight, vals, proof, minCount);
        }
        if (!without.empty() && without.size() >= minCount) {
            propose_one(point, side, "allround", what, without, weight, vals, proof, minCount);
        }
    };

    for (const char* sideName : {"T", "CT"}) {
        const std::string side = sideName;
        if (!roleOf.count(side)) continue;
        const std::string role = roleOf[side];
        const Counts& c = facts.side(side);
        const bool entryLike = role == "entry" || role == "aggressor";
        const int deaths = static_cast<int>(cnt(c, "deaths"));

        // First duels lost. Entries and CT aggressors: the dry ones (no flash).
        // A death with a knife or grenade out was not a duel (coach check).
        {
            std::vector<Ev> ev;
            for (const Round& r : rounds) {
                if (r.side != side || !r.openingDeath || r.teamKilled) continue;
                if (not_a_gun(r.deathHeld)) continue;
                if (entryLike && r.openingFlashed) continue;
                ev.push_back(ev_of(r, r.deathT, r.deathPlace, swing_or(r.deathSwing, kFirstDuelSwing) * kWinBackFirstDuel));
            }
            // An entry who wins their first duels without flashes is doing the
            // job. Flashed against dry is judged over the whole map (design 7.1).
            const double dryN = cnt(facts.t, "oDryN") + cnt(facts.ct, "oDryN");
            const double dryW = cnt(facts.t, "oDryW") + cnt(facts.ct, "oDryW");
            const double dryWin = dryN > 0 ? dryW / dryN : 1;
            const double flashN = cnt(facts.t, "oFlashN") + cnt(facts.ct, "oFlashN");
            const double flashW = cnt(facts.t, "oFlashW") + cnt(facts.ct, "oFlashW");
            const double flashWin = flashN > 0 ? flashW / flashN : -1;
            const bool worthIt = !entryLike || (ev.size() >= 2 && (dryWin < 0.45 || (flashWin >= 0 && flashWin > dryWin)));
            if (worthIt) {
                Vals vals = {{"n", static_cast<int>(cnt(c, "oK") + cnt(c, "oD"))}};
                Proof proof = {entryLike ? "openingDry" : "openingDuels"};
                // "With a flash you won 3 of 4. Without one, 3 of 8." (design section 4)
                if (flashN >= 3 && dryN >= 1 && flashWin > dryWin) {
                    vals["fw"] = static_cast<int>(flashW);
                    vals["fn"] = static_cast<int>(flashN);
                    vals["dw"] = static_cast<int>(dryW);
                    vals["dn"] = static_cast<int>(dryN);
                    proof.push_back("openingFlash");
                }
                // The first duel is the entry's job, so it counts for more there.
                // Third read, B3: an entry or CT aggressor needs 2 moments, but
                // only when half or more of their first duels on this side were
                // lost with no flash; otherwise one is enough, as before.
                const int duels = static_cast<int>(cnt(c, "oK") + cnt(c, "oD"));
                const std::size_t need = entryLike && duels > 0 && static_cast<int>(ev.size()) * 2 >= duels ? 2 : 1;
                propose("openingDuels", side, entryLike ? "diedFirstDry" : "diedFirst", ev, role == "entry" ? 1.5 : 1.0,
                        vals, proof, need);
            }
            if (role == "lurker") {
                std::vector<Ev> early;
                for (const Round& r : rounds) {
                    if (r.side != side || r.deathT < 0 || r.teamKilled || r.deathT >= kEarly) continue;
                    const bool alone = v9 && r.deathMate >= 0 ? r.deathMate > kFarUnits
                                                              : review_rounds(player, "isolatedDeath").count(r.n) > 0;
                    if (!alone) continue;
                    early.push_back(ev_of(r, r.deathT, r.deathPlace, swing_or(r.deathSwing, kDeathSwing) * kWinBackEarly,
                                          r.deathMate > 0 ? r.deathMate / 1000.0 : 0));
                }
                propose("lurkEarly", side, "diedEarlyAlone", early, 1.0, {{"n", deaths}}, {"lurkEarly"});
            }
            if (role == "anchor") {
                std::vector<Ev> early;
                for (const Round& r : rounds) {
                    if (r.side != side || r.deathT < 0 || r.teamKilled || r.deathT >= kAnchorEarly) continue;
                    early.push_back(ev_of(r, r.deathT, r.deathPlace, swing_or(r.deathSwing, kDeathSwing) * kWinBackEarly,
                                          kAnchorEarly - r.deathT));
                }
                propose("anchorEarly", side, "diedEarly", early, 1.0, {{"n", deaths}}, {"anchorEarly"});
            }
        }
        // Nobody close enough to help (coach check, change 4). Only deaths with
        // the nearest living team-mate more than 1,000 units away, no kill in
        // that round, not killed by fire or a grenade, and at least 3 on the
        // side. Never when a team-mate was close: 18 of 44 old lines had one
        // within trading distance. Without the reader's distance: left out.
        if (v9) {
            std::vector<Ev> ev;
            for (const Round& r : rounds) {
                if (r.side != side || r.deathT < 0 || r.teamKilled || r.traded) continue;
                if (r.deathMate <= kFarUnits) continue;  // close, nobody alive (-1) or not known (-2)
                if (!r.kills.empty() || fire_or_blast(r.deathWeapon)) continue;
                // An entry's first death is the first-duel point, not this one.
                if (entryLike && r.openingDeath) continue;
                ev.push_back(ev_of(r, r.deathT, r.deathPlace, swing_or(r.deathSwing, kDeathSwing) * kWinBackUntraded,
                                   r.deathMate / 1000.0));
            }
            // Third read, B4: only when it is 9 in 20 of the deaths on this side
            // or more. About 1 in 3 is normal for everyone.
            if (static_cast<int>(ev.size()) * 20 >= deaths * 9) {
                propose("untraded", side, "nobodyClose", ev, 1.0, {{"n", deaths}}, {}, 3);
            }
        }
        // Missed trades, each one named (version 9).
        if (v9) {
            std::vector<Ev> ev;
            for (const json::Value& item : player["review"].items()) {
                if (item["kind"].as_string() != "missedTrade") continue;
                const int n = static_cast<int>(item["round"].as_integer(0));
                const Round* r = round_of(rounds, n);
                if (r == nullptr || r->side != side) continue;
                double swing = 0;
                bool gotLater = false;  // the player killed that killer later in the round
                for (const json::Value& round : root["rounds"].items()) {
                    if (round["n"].as_integer(0) != n) continue;
                    std::string killer;
                    for (const json::Value& kill : round["kills"].items()) {
                        if (kill["victim"].as_string() == item["other"].as_string()) {
                            swing = num(kill["swing"]);
                            killer = kill["killer"].as_string();
                        }
                    }
                    for (const json::Value& kill : round["kills"].items()) {
                        if (!killer.empty() && kill["killer"].as_string() == me && kill["victim"].as_string() == killer &&
                            num(kill["t"]) >= num(item["t"])) {
                            gotLater = true;
                        }
                    }
                }
                ev.push_back(ev_of(*r, num(item["t"]), item["place"].as_string(),
                                   swing_or(swing, kDeathSwing) * kWinBackMissedTrade));
                // Sunday third read: never named as a round to learn from.
                if (gotLater) ev.back().v["gotLater"] = 1;
            }
            // Third read, A1: "You took 4 of your 20 T chances to trade", and
            // only for 8 chances or more with 1 in 8 or fewer taken. The middle
            // player takes 1 in 6, so less than that is normal trading.
            const int chances = static_cast<int>(cnt(c, "tradeC"));
            const int took = static_cast<int>(cnt(c, "tradeK"));
            if (chances >= 8 && took * 8 <= chances) {
                // Trading is the second job of a support and the whole job of a second.
                propose("missedTrade", side, "missedTrade", ev, role == "support" || role == "second" ? 1.5 : 1.0,
                        {{"n", chances}, {"took", took}}, {"missedTrade"}, 2);
            }
        }
        // The AWP, in two (coach check, change 3). Before, AWPers were told
        // "after a kill" when 13 of 18 had no AWP kill in the 10 seconds before.
        {
            int awpRounds = 0;
            std::vector<Ev> stayed, noPick, other;  // other: died with it after a kill, but moved on
            for (const Round& r : rounds) {
                if (r.side != side || !r.awp) continue;
                ++awpRounds;
                if (r.deathT < 0 || r.teamKilled || !is_awp(r.deathHeld)) continue;
                const double cost = swing_or(r.deathSwing, kDeathSwing) * kWinBackAwpLost + kAwpNextBuy;
                int awpKills = 0;
                const MyKill* last = nullptr;
                for (const MyKill& mk : r.kills) {
                    if (!is_awp(mk.weapon) || mk.t > r.deathT) continue;
                    ++awpKills;
                    last = &mk;
                }
                if (awpKills == 0 || last == nullptr) {
                    noPick.push_back(ev_of(r, r.deathT, r.deathPlace, cost));
                    continue;
                }
                // Stayed: an AWP kill, then died within 10 seconds and 300 units of it.
                if (r.deathT - last->t <= kRepeekSeconds &&
                    std::hypot(last->x - r.deathX, last->y - r.deathY) <= kRepeekUnits) {
                    Ev e = ev_of(r, r.deathT, last->place.empty() ? r.deathPlace : last->place, cost, awpKills);
                    e.v["kills"] = awpKills;
                    e.v["secs"] = static_cast<int>(std::lround(r.deathT - last->t));
                    e.what = awpKills >= 2 ? "awpStayMany" : "awpStay";
                    stayed.push_back(e);
                } else {
                    other.push_back(ev_of(r, r.deathT, r.deathPlace, cost));
                }
            }
            // Second read, answer 1: every AWP lost on this side is added up,
            // whichever kind, when it is at least 2 and at least half of the
            // AWP rounds. The round named is a lost one (change 5): a stayed
            // round when there is one, else a round with no pick.
            const std::size_t lost = stayed.size() + noPick.size() + other.size();
            if (lost >= 2 && static_cast<int>(lost) * 2 >= awpRounds) {
                bool stayedLost = false;
                for (const Ev& e : stayed) stayedLost = stayedLost || !e.won;
                std::vector<Ev> all;
                for (Ev e : stayed) {
                    if (e.won) e.best = -1;  // never named
                    e.what = e.what == "awpStayMany" ? "awpLostStayMany" : "awpLostStay";
                    all.push_back(e);
                }
                for (Ev e : noPick) {
                    if (e.won) e.best = -1;
                    else if (stayedLost) e.best = 0;
                    all.push_back(e);
                }
                for (Ev e : other) {
                    e.best = e.won ? -1 : 0;  // counted, but a stayed round is the one named
                    all.push_back(e);
                }
                if (stayedLost) {
                    // No proof line: the moment already says "in {m} of your {n}".
                    propose("awpStay", side, "awpLostStay", all, 1.0, {{"n", awpRounds}}, {}, 2);
                } else if (noPick.size() >= 2) {
                    // Only the rounds with no AWP kill: "died without a kill in {m}".
                    std::vector<Ev> lostOnly;
                    for (Ev e : noPick) {
                        if (e.won) e.best = -1;
                        lostOnly.push_back(e);
                    }
                    propose("awpNoPick", side, "awpNoPick", lostOnly, 1.0, {{"n", awpRounds}}, {}, 2);
                }
            }
        }
        // The same angle peeked again, at least twice (change 1).
        {
            std::vector<Ev> again;
            for (const Round& r : rounds) {
                if (r.side != side || !repeek_death(r)) continue;
                again.push_back(ev_of(r, r.deathT, r.deathPlace, swing_or(r.deathSwing, kDeathSwing) * kWinBackRepeek));
            }
            propose("repeek", side, "repeeked", again, 1.0, {}, {}, 2);
        }
        // Grenades never thrown, weighted by how much the role is about them.
        {
            const double weight = role == "support" || role == "anchor" ? 1.5
                                  : role == "entry" || role == "lurker" || role == "awper" ? 0.5
                                                                                           : 1.0;
            std::vector<Ev> ev;
            for (const json::Value& item : player["review"].items()) {
                if (item["kind"].as_string() != "unusedUtility") continue;
                const int n = static_cast<int>(item["round"].as_integer(0));
                const Round* r = round_of(rounds, n);
                if (r == nullptr || r->side != side) continue;
                const double value = num(item["n"]);
                ev.push_back(ev_of(*r, num(item["t"]), r->deathPlace,
                                   swing_or(r->deathSwing, kDeathSwing) * kWinBackUnused * std::min(2.0, value / 600.0) + 0.05,
                                   value));
            }
            // Third read, B5: only when it is 1 in 5 of the deaths on this side or more.
            if (static_cast<int>(ev.size()) * 5 >= deaths) {
                propose("unusedUtility", side, "unused", ev, weight, {{"n", deaths}}, {"unused"}, 2);
            }
        }
        // No grenades at all on bought rounds, a whole half (design 7.2 and section 4).
        if (cnt(c, "util") == 0 && cnt(c, "buyRounds") >= 6) {
            std::vector<Ev> ev;
            for (const Round& r : rounds) {
                if (r.side != side || r.equip < kFullBuy) continue;
                ev.push_back(ev_of(r, r.deathT >= 0 ? r.deathT : 0.0, r.deathPlace, r.won ? 0.02 : 0.08));
            }
            // Grenades are the support's and anchor's job, and buy the AWPer time (design 7.2).
            const double weight = role == "support" || role == "anchor" || role == "awper" ? 1.5 : 1.0;
            propose("noUtility", side, "noUtility", ev, weight, {{"n", static_cast<int>(cnt(c, "rounds"))}});
        }
        // Flashes that blinded two or more and nobody swung (version 9 names who did).
        if (v9) {
            std::vector<Ev> ev;
            for (const json::Value& round : root["rounds"].items()) {
                const int n = static_cast<int>(round["n"].as_integer(0));
                const Round* r = round_of(rounds, n);
                if (r == nullptr || r->side != side) continue;
                for (const json::Value& nade : round["nades"].items()) {
                    if (nade["type"].as_string() != "flash" || nade["by"].as_string() != me) continue;
                    if (nade["enemies"].as_integer(0) < 2 || !nade["led"].as_string().empty()) continue;
                    ev.push_back(ev_of(*r, nade.has("t1") ? num(nade["t1"]) : num(nade["t"]), std::string(),
                                       kFlashNoFollow * static_cast<double>(nade["enemies"].as_integer(0)) / 2.0,
                                       static_cast<double>(nade["enemies"].as_integer(0))));
                    // Sunday rounds say how many it blinded (23 Dec 2026).
                    ev.back().v["enemies"] = static_cast<int>(nade["enemies"].as_integer(0));
                }
            }
            propose("flashNoFollow", side, "flashNoFollow", ev, 1.0, {{"n", static_cast<int>(cnt(c, "flashes"))}},
                    {"flashNoFollow"}, 2);
        }
        // CT rotators: left their spot late on rounds the other site was hit.
        if (v9 && side == "CT") {
            std::vector<Ev> ev;
            for (const json::Value& round : root["rounds"].items()) {
                const int n = static_cast<int>(round["n"].as_integer(0));
                const Round* r = round_of(rounds, n);
                if (r == nullptr || r->side != side || r->won || !round["planted"].as_bool()) continue;
                const double plant = num(round["plantTime"], -1);
                if (plant < 0 || r->p20.empty() || r->p20 == "-") continue;
                // Still where they stood 20 s in, ten seconds after the plant.
                if (r->left >= 0 && r->left <= plant + 10.0) continue;
                if (r->deathT >= 0 && r->deathT <= plant + 10.0) continue;
                ev.push_back(ev_of(*r, plant, r->p20, kDeathSwing));
            }
            propose("rotateLate", side, "rotateLate", ev, 1.0, {}, {}, 2);
        }
        // One place they kept dying on this side. Never a bombsite or a spawn:
        // dying on a bombsite as T is the job (change 8).
        {
            std::map<std::string, std::vector<Ev>> byPlace;
            for (const Round& r : rounds) {
                if (r.side != side || r.deathT < 0 || r.teamKilled) continue;
                if (!r.deathPlace.empty() && !job_place(r.deathPlace)) {
                    byPlace[r.deathPlace].push_back(
                        ev_of(r, r.deathT, r.deathPlace, swing_or(r.deathSwing, kDeathSwing) * kWinBackUntraded));
                }
            }
            for (auto& [place, ev] : byPlace) {
                if (ev.size() >= 3 && static_cast<int>(ev.size()) * 10 >= deaths * 4) {
                    // Third read, B2: the same spot already needs 3 deaths.
                    propose("deathSpot", side, "diedSameSpot", ev, 1.0, {{"n", deaths}}, {}, 3);
                }
            }
        }
        // Died while ahead (design section 4): no kill yet that round, not
        // traded, and more of their team alive than enemies.
        {
            std::vector<Ev> ev;
            for (const Round& r : rounds) {
                if (r.side != side || r.deathT < 0 || r.teamKilled || r.traded || r.won) continue;
                if (r.matesAlive < 0 || r.enemiesAlive <= 0 || r.matesAlive + 1 <= r.enemiesAlive) continue;
                if (fire_or_blast(r.deathWeapon)) continue;
                bool killedFirst = false;
                for (const MyKill& mk : r.kills) {
                    if (mk.t <= r.deathT) killedFirst = true;
                }
                if (killedFirst) continue;
                // Third read, A4: on T with the bomb not down the words are "go in
                // with a team-mate", so a round with one already under 600 units
                // away is left out.
                if (side == "T" && r.deathMate >= 0 && r.deathMate < 600) {
                    bool bombDown = false;
                    for (const json::Value& round : root["rounds"].items()) {
                        if (round["n"].as_integer(0) != r.n) continue;
                        const double plant = num(round["plantTime"], -1);
                        bombDown = round["planted"].as_bool() && plant >= 0 && plant <= r.deathT;
                    }
                    if (!bombDown) continue;
                }
                Ev e = ev_of(r, r.deathT, r.deathPlace, swing_or(r.deathSwing, kDeathSwing) * kWinBackEarly,
                             r.matesAlive + 1 - r.enemiesAlive);
                e.v["us"] = r.matesAlive + 1;
                e.v["them"] = r.enemiesAlive;
                ev.push_back(e);
            }
            const std::size_t before = candidates.size();
            propose("diedAhead", side, "diedAhead", ev, 1.0, {}, {}, 2);
            // On T with the bomb not down, "make them come to you" is CT advice
            // (second read, change 3): go in two at a time instead.
            for (std::size_t k = before; k < candidates.size(); ++k) {
                CoachPoint& point = candidates[k].point;
                if (side != "T" || point.tip != "diedAhead") continue;
                bool bombDown = false;
                for (const json::Value& round : root["rounds"].items()) {
                    if (round["n"].as_integer(0) != point.moment.round) continue;
                    const double plant = num(round["plantTime"], -1);
                    bombDown = round["planted"].as_bool() && plant >= 0 && plant <= point.moment.t;
                }
                if (!bombDown) point.tip = "diedAhead.push";
            }
        }
        // Caught out: a knife or a grenade in hand (design section 4). Five of
        // the old "low damage" lines had this as the real lesson.
        {
            std::vector<Ev> ev;
            for (const Round& r : rounds) {
                if (r.side != side || r.deathT < 0 || r.teamKilled || !not_a_gun(r.deathHeld)) continue;
                Ev e = ev_of(r, r.deathT, r.deathPlace, swing_or(r.deathSwing, kDeathSwing) * kWinBackEarly);
                e.what = r.deathHeld == "Knife" || r.deathHeld == "knife" ? "caughtKnife" : "caughtNade";
                ev.push_back(e);
            }
            propose("caughtOut", side, "caughtKnife", ev, 1.0, {}, {}, 2);
        }
        // Lost the bomb, 2 or more times (T only): died with it in hand.
        if (side == "T" && num(player["t"]["bombLost"]) >= 2) {
            std::vector<Ev> ev;
            for (const Round& r : rounds) {
                if (r.side != side || r.deathT < 0 || r.teamKilled || r.deathHeld != "C4") continue;
                ev.push_back(ev_of(r, r.deathT, r.deathPlace, swing_or(r.deathSwing, kDeathSwing) * kWinBackEarly + 0.1));
            }
            propose("bombLost", side, "bombLost", ev, 1.0, {{"n", static_cast<int>(num(player["t"]["bombLost"]))}},
                    {"bombLost"}, 2);
        }
        // IGL: how the team did after losing the first duel.
        if (context.igl) {
            std::vector<Ev> ev;
            for (const json::Value& round : root["rounds"].items()) {
                const int n = static_cast<int>(round["n"].as_integer(0));
                const Round* r = round_of(rounds, n);
                if (r == nullptr || r->side != side || r->won) continue;
                for (const json::Value& kill : round["kills"].items()) {
                    if (!kill["opening"].as_bool()) continue;
                    if (kill["killerSide"].as_string() != side) {
                        ev.push_back(ev_of(*r, num(kill["t"]), kill["vp"].as_string(), 0.08));
                    }
                    break;
                }
            }
            propose("teamAfterFirst", side, "teamAfterFirst", ev, 1.0, {}, {}, 4);
        }
    }

    // Mistakes whoever makes them.
    {
        std::vector<Ev> kills;
        std::vector<Ev> eco;
        for (const json::Value& item : player["review"].items()) {
            if (item["kind"].as_string() != "teamKill") continue;
            const Round* r = round_of(rounds, static_cast<int>(item["round"].as_integer(0)));
            if (r != nullptr) kills.push_back(ev_of(*r, num(item["t"]), std::string(), 1.0));
        }
        for (const Round& r : rounds) {
            if (r.buy == "eco" && r.equip >= kEcoBroken) eco.push_back(ev_of(r, 0.0, std::string(), 0.3 * kWinBackEco));
        }
        if (!kills.empty()) {
            propose("teamKill", round_of(rounds, kills.front().round)->side, "teamKill", kills, 1.0);
        }
        if (eco.size() >= 2) propose("ecoBroken", round_of(rounds, eco.front().round)->side, "ecoBroken", eco, 1.0);

        // Team flashes (change 7, second read change 1). Only team-mates
        // blinded for 2 seconds or longer count: the reader's review list
        // ("teamFlash", n = how many). "And they died" only from the reader's
        // own count (teamBlindDeaths on that side), never more. A flash that
        // blinded more enemies than team-mates is left out. Needs 3 or more
        // team-mates blinded that long in the map, or one real death. Named
        // with the side and role of THAT round.
        struct Flash {
            const Round* r;
            double went;
            int mates;
            int nearDeaths;
        };
        std::vector<Flash> found;
        for (const json::Value& item : player["review"].items()) {
            if (item["kind"].as_string() != "teamFlash") continue;
            const int n = static_cast<int>(item["round"].as_integer(0));
            const Round* r = round_of(rounds, n);
            const int mates = static_cast<int>(item["n"].as_integer(0));
            if (r == nullptr || r->side.empty() || mates < 1) continue;
            const double went = num(item["t"]);
            int enemies = 0;
            int nearDeaths = 0;
            for (const json::Value& round : root["rounds"].items()) {
                if (round["n"].as_integer(0) != n) continue;
                for (const json::Value& nade : round["nades"].items()) {
                    if (nade["type"].as_string() != "flash" || nade["by"].as_string() != me) continue;
                    const double t1 = nade.has("t1") ? num(nade["t1"]) : num(nade["t"]) + 1.5;
                    if (std::fabs(t1 - went) <= 0.5) enemies = static_cast<int>(nade["enemies"].as_integer(0));
                }
                for (const json::Value& kill : round["kills"].items()) {
                    const double t = num(kill["t"]);
                    const std::string victim = kill["victim"].as_string();
                    if (t < went || t > went + 4.0 || victim == me) continue;
                    if (round["players"][victim]["side"].as_string() == r->side) ++nearDeaths;
                }
            }
            if (enemies > mates) continue;
            found.push_back({r, went, mates, std::min(nearDeaths, mates)});
        }
        // The reader's deaths, given to the flashes most likely to have caused them.
        std::map<std::string, int> deathsLeft = {{"T", static_cast<int>(num(player["t"]["teamBlindDeaths"]))},
                                                 {"CT", static_cast<int>(num(player["ct"]["teamBlindDeaths"]))}};
        std::vector<std::size_t> order(found.size());
        for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::stable_sort(order.begin(), order.end(),
                         [&found](std::size_t a, std::size_t b) { return found[a].nearDeaths > found[b].nearDeaths; });
        std::vector<int> died(found.size(), 0);
        for (std::size_t i : order) {
            int& left = deathsLeft[found[i].r->side];
            died[i] = std::min(found[i].nearDeaths, left);
            left -= died[i];
        }
        std::vector<Ev> flashes;
        int blinded = 0;
        bool anyDied = false;
        for (std::size_t i = 0; i < found.size(); ++i) {
            const Flash& f = found[i];
            const int mates = f.mates;
            const int dead = died[i];
            blinded += mates;
            anyDied = anyDied || dead > 0;
            Ev e = ev_of(*f.r, f.went, std::string(), 0.1 * mates + 0.3 * dead * kWinBackTeamFlash, dead * 10.0 + mates);
            e.v["mates"] = mates;
            e.v["died"] = dead;
            e.what = mates == 1 ? (dead > 0 ? "teamFlashOneDied" : "teamFlashOne") : (dead > 0 ? "teamFlashDied" : "teamFlash");
            flashes.push_back(e);
        }
        if (!flashes.empty() && !(blinded >= 3 || anyDied)) {
            // Fourth read: under the after-match bar, so never said after the
            // match, but kept for Sunday so a team flash focus has a round.
            for (const Ev& e : flashes) {
                const Round* fr = round_of(rounds, e.round);
                if (fr != nullptr && !fr->side.empty()) quietTeamFlashes[fr->side].push_back(e);
            }
        }
        if (!flashes.empty() && (blinded >= 3 || anyDied)) {
            const Ev* best = &flashes.front();
            for (const Ev& e : flashes) {
                if (e.best > best->best || (e.best == best->best && !e.won && best->won)) best = &e;
            }
            const Round* r = round_of(rounds, best->round);
            const std::size_t before = candidates.size();
            // Built coach read, 3: the count is of the named side's flashes only.
            int sideFlashes = 0;
            for (const Flash& f : found) {
                if (r != nullptr && f.r->side == r->side) ++sideFlashes;
            }
            propose("teamFlash", r != nullptr ? r->side : std::string(), "teamFlash", flashes, 1.0, {{"n", sideFlashes}},
                    sideFlashes >= 2 ? Proof{"teamFlash"} : Proof{});
            // Three ways to say it (second read, change 7), by the round named.
            for (std::size_t k = before; k < candidates.size(); ++k) {
                CoachPoint& point = candidates[k].point;
                if (point.tip != "teamFlash") continue;
                const int pick = point.moment.round % 3;
                point.tip = pick == 0 ? "teamFlash" : pick == 1 ? "teamFlash.b" : "teamFlash.c";
            }
        }
    }

    // --- The fixes worth saying -----------------------------------------------
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const Candidate& a, const Candidate& b) { return a.point.value > b.point.value; });
    // Everything found, before the bars and the limit of five (Sunday session
    // faults, 23 Dec 2026): the week adds these up, not the shown points.
    result.seen.clear();
    for (const Candidate& c : candidates) {
        if (c.point.kind != "fix" || c.point.side.empty()) continue;
        SeenPoint s;
        s.id = c.point.id;
        s.side = c.point.side;
        s.role = c.point.role;
        s.drill = c.point.drill;
        s.value = c.raw;
        s.count = c.point.count;
        for (const Ev& e : c.evidence) {
            if (s.moments.size() >= 5) break;
            s.moments.push_back({e.round, std::max(0.0, e.t), e.cost, e.v, e.place});
        }
        result.seen.push_back(std::move(s));
    }
    for (const auto& [side, evidence] : quietTeamFlashes) {
        bool have = false;
        for (const SeenPoint& s : result.seen) have = have || (s.id == "teamFlash" && s.side == side);
        if (have) continue;
        SeenPoint s;
        s.id = "teamFlash";
        s.side = side;
        s.role = roleOf.count(side) ? roleOf[side] : std::string("allround");
        s.value = 0;  // no cost counted for the week's choice: rounds only
        s.count = static_cast<int>(evidence.size());
        for (const Ev& e : evidence) {
            if (s.moments.size() >= 5) break;
            s.moments.push_back({e.round, std::max(0.0, e.t), e.cost, e.v, e.place});
        }
        result.seen.push_back(std::move(s));
    }
    std::vector<CoachPoint> fixes;
    std::vector<CoachPoint> teamKills;
    std::set<std::string> seenIds;
    std::map<std::string, const Candidate*> fixFrom;  // one of each kind, so by id
    for (const Candidate& c : candidates) {
        const double full = c.raw * (c.point.habit ? kHabitWeight : 1.0);  // before a still line was halved
        // The bar is the same for a still line: halving only moves it down the list.
        if (c.point.kind != "teamKill") {
            // Third read, B1: the lower bar for points that need 2 or more
            // moments is checked here too; kFloor threw them out first.
            if (full < (c.minCount >= 2 ? kOneOffSeveral : kFloor)) continue;
            if (!c.point.habit && c.raw < (c.minCount >= 2 ? kOneOffSeveral : kOneOff)) continue;
        }
        // One of each kind (design section 4), on the side where it cost most.
        if (!seenIds.insert(c.point.id).second) continue;
        if (c.point.kind == "teamKill") {
            teamKills.push_back(c.point);
            continue;
        }
        fixes.push_back(c.point);
        fixFrom[c.point.id] = &c;
    }
    const auto has = [&](const char* id) {
        return std::any_of(fixes.begin(), fixes.end(), [&](const CoachPoint& p) { return p.id == id; });
    };
    if (has("lurkEarly") && has("untraded")) {
        fixes.erase(std::remove_if(fixes.begin(), fixes.end(), [](const CoachPoint& p) { return p.id == "untraded"; }),
                    fixes.end());
    }
    {
        // One round, one point: a round that heads two points keeps the bigger
        // one. Third read, C: the smaller one names its next clearest lost
        // round that is still free, and is dropped only when it has none. Its
        // "{m} of your {n}" stays the whole map's. "No grenades" is about a
        // whole half, so it neither gives way nor uses up a round.
        std::set<std::pair<int, std::string>> named;
        std::vector<CoachPoint> kept;
        for (CoachPoint p : fixes) {
            if (p.id == "noUtility") {
                kept.push_back(p);
                continue;
            }
            if (named.insert({p.moment.round, p.side}).second) {
                kept.push_back(p);
                continue;
            }
            const auto from = fixFrom.find(p.id);
            if (from == fixFrom.end()) continue;
            const Ev* next = nullptr;
            for (const Ev& e : from->second->evidence) {
                if (e.best < 0 || e.won || named.count({e.round, p.side})) continue;
                next = &e;
                break;
            }
            if (next == nullptr) continue;
            const Ev& head = from->second->evidence.front();
            for (const auto& entry : head.v) p.vals.erase(entry.first);
            for (const auto& [key, value] : next->v) p.vals[key] = value;
            p.what = next->what.empty() ? from->second->baseWhat : next->what;
            p.moment = {next->round, next->t};
            p.place = next->place;
            std::vector<Moment> moments = {{next->round, std::max(0.0, next->t)}};
            for (const Moment& m : p.moments) {
                if (m.round != next->round && moments.size() < 4) moments.push_back(m);
            }
            p.moments = std::move(moments);
            named.insert({next->round, p.side});
            kept.push_back(p);
        }
        fixes.swap(kept);
    }
    // New points first, still lines after them.
    std::stable_sort(fixes.begin(), fixes.end(), [](const CoachPoint& a, const CoachPoint& b) {
        if (a.still != b.still) return !a.still;
        return a.value > b.value;
    });

    // How many points this map, and how many fixes fit.
    const int most = rough ? kRoughPoints : kMostPoints;
    std::vector<CoachPoint> chosen;
    {
        std::map<std::string, int> perSide;
        const int room = most - static_cast<int>(teamKills.size());
        for (const CoachPoint& p : fixes) {
            if (static_cast<int>(chosen.size()) >= std::max(0, room)) break;
            if (!p.side.empty() && perSide[p.side] >= kMostOnOneSide) continue;
            ++perSide[p.side];
            chosen.push_back(p);
        }
    }
    // Rounds the fixes use: praise never uses the same round (change 14).
    std::set<int> fixRounds;
    for (const CoachPoint& p : chosen) {
        fixRounds.insert(p.moment.round);
        for (const Moment& m : p.moments) fixRounds.insert(m.round);
    }
    for (const CoachPoint& p : teamKills) fixRounds.insert(p.moment.round);

    // --- Praise: only when it is real ---------------------------------------
    CoachPoint praise;
    bool havePraise = false;
    for (const char* sideName : {"T", "CT"}) {
        if (havePraise || shortMatch) break;
        const std::string side = sideName;
        if (!roleOf.count(side)) continue;
        const std::string role = roleOf[side];
        for (const char* id : praise_habits(role)) {
            const Habit* h = habit(id);
            if (h == nullptr) continue;
            const std::string pid = id;
            // a) The last 5 maps against the 10 before.
            Counts recent = facts.side(side), before;
            int maps = 1, recentMaps = 1;
            for (const SideFacts& old : context.history) {
                if (maps >= player_role::kWindowMaps) break;
                if (maps < kHabitWindow) {
                    add_counts(recent, old.side(side));
                    ++recentMaps;
                } else {
                    add_counts(before, old.side(side));
                }
                ++maps;
            }
            double now = 0, then = 0, nowN = 0, thenN = 0;
            const bool a = habit_value(*h, recent, now, nowN, facts.version) &&
                           habit_value(*h, before, then, thenN, facts.version) && nowN >= kPraiseChances &&
                           thenN >= kPraiseChances;
            const double gain = h->higherIsBetter ? now - then : then - now;
            // A step up AND a decent level: "your trades went up to 2 in 10" is still low.
            const bool better = a && reaches_level(pid, now, h->higherIsBetter) &&
                                (h->share ? gain >= kPraiseShareGain : (then != 0 && gain / std::fabs(then) >= kPraiseGain));
            double mapValue = 0, mapN = 0;
            const bool onMap = habit_value(*h, facts.side(side), mapValue, mapN, facts.version);
            std::string group;
            const std::vector<double>* spread = group_spread(context, side, role, h->id, group);
            const bool strong = onMap && spread != nullptr && better_than(mapValue, *spread, h->higherIsBetter) >= 8 &&
                                reaches_level(pid, mapValue, h->higherIsBetter);
            // b) The best in the lobby this map, on the same side, with a clear
            // lead (at least 2 more and a third more than the next).
            bool lobby = false;
            if (onMap && !better && !strong && h->higherIsBetter && cnt(facts.side(side), h->top) >= 3 &&
                reaches_level(pid, mapValue, true)) {
                int others = 0;
                double next = 0;
                const double mine = cnt(facts.side(side), h->top);
                for (const json::Value& other : root["players"].items()) {
                    if (other["steamId"].as_string() == me || other["bot"].as_bool()) continue;
                    const SideFacts theirs = side_counts(other, root);
                    if (cnt(theirs.side(side), "rounds") <= 0) continue;
                    ++others;
                    next = std::max(next, cnt(theirs.side(side), h->top));
                }
                lobby = others >= 3 && mine >= next + 2 && mine >= next * 4 / 3;
            }
            if (!better && !strong && !lobby) continue;
            // Never praise first duels on a side where losing them is a point.
            if ((pid == "firstDuelWin" || pid == "firstPicks") &&
                std::any_of(chosen.begin(), chosen.end(), [&](const CoachPoint& q) { return q.id == "openingDuels" && q.side == side; })) {
                continue;
            }
            CoachPoint p;
            p.id = id;
            p.kind = "praise";
            p.side = side;
            p.role = role;
            p.tip = std::string("praise.") + id;
            p.group = better ? "own" : strong ? group : "lobby";
            p.what = pid == "firstDuelWin" || pid == "firstPicks" || pid == "tradeKill" || pid == "lateKills"
                         ? "praise." + pid
                     : pid == "enemiesPerFlash" || pid == "flashLed" ? std::string("praise.flash")
                                                                     : std::string("praise.kill");
            if (better && h->share) {
                p.before = static_cast<int>(std::lround(then * 10));
                p.now = static_cast<int>(std::lround(now * 10));
            } else if (h->share) {
                p.now = static_cast<int>(std::lround(mapValue * 10));
            }
            p.vals["maps"] = recentMaps;
            // "Winning rounds" only when those rounds were won (change 14).
            if (pid == "firstDuelWin") {
                int openRounds = 0, openWon = 0;
                for (const Round& r : rounds) {
                    if (r.side != side || !opening_kill(r)) continue;
                    ++openRounds;
                    if (r.won) ++openWon;
                }
                if (openWon * 2 <= openRounds) p.tip = "praise.firstDuelWin.plain";
            }
            // The moment that shows it best, never a round a fix already uses.
            std::vector<Ev> ev;
            for (const Round& r : rounds) {
                if (r.side != side || fixRounds.count(r.n)) continue;
                for (const MyKill& mk : r.kills) {
                    if ((pid == "firstDuelWin" && mk.opening) || (pid == "firstPicks" && mk.opening && is_awp(mk.weapon)) ||
                        (pid == "lateKills" && r.seconds > 0 && mk.t >= r.seconds - 40.0) || pid == "tradeKill" ||
                        p.what == "praise.kill") {
                        ev.push_back(ev_of(r, mk.t, mk.place, mk.swing));
                    }
                }
            }
            if (pid == "enemiesPerFlash" || pid == "flashLed") {
                for (const json::Value& round : root["rounds"].items()) {
                    const Round* r = round_of(rounds, static_cast<int>(round["n"].as_integer(0)));
                    if (r == nullptr || r->side != side || fixRounds.count(r->n)) continue;
                    for (const json::Value& nade : round["nades"].items()) {
                        if (nade["type"].as_string() != "flash" || nade["by"].as_string() != me) continue;
                        ev.push_back(ev_of(*r, nade.has("t1") ? num(nade["t1"]) : num(nade["t"]), std::string(),
                                           static_cast<double>(nade["enemies"].as_integer(0)),
                                           static_cast<double>(nade["enemies"].as_integer(0))));
                    }
                }
            }
            // Praise names the clearest round, preferring one the team won.
            for (Ev& e : ev) e.won = !e.won;
            fill_moments(p, ev);
            p.count = static_cast<int>(std::lround(cnt(facts.side(side), h->top)));
            if (p.moments.empty()) continue;  // no round to name: say nothing
            praise = p;
            havePraise = true;
            break;
        }
    }
    // A good round (design section 4): a clutch won against two or more, or
    // three kills in a round won. Only when no role praise was earned.
    // Good points (23 Dec 2026): clutches and good rounds are kinds of their own.
    if (!kGoodPoints && !havePraise && !shortMatch) {
        std::vector<Ev> ev;
        for (const json::Value& clutch : player["clutches"].items()) {
            const int n = static_cast<int>(clutch["round"].as_integer(0));
            const int against = static_cast<int>(clutch["against"].as_integer(0));
            const Round* r = round_of(rounds, n);
            if (r == nullptr || !clutch["won"].as_bool() || against < (rough ? 1 : 2) || fixRounds.count(n)) continue;
            double t = 0;
            for (const MyKill& mk : r->kills) t = std::max(t, mk.t);
            Ev e = ev_of(*r, t, std::string(), 0, 10.0 + against);
            e.v["against"] = against;
            e.what = "praise.clutch";
            ev.push_back(e);
        }
        for (const Round& r : rounds) {
            if (!r.won || r.kills.size() < 3 || fixRounds.count(r.n)) continue;
            double swing = 0;
            for (const MyKill& mk : r.kills) swing += mk.swing;
            Ev e = ev_of(r, r.kills.front().t, r.kills.front().place, swing, static_cast<double>(r.kills.size()));
            e.v["kills"] = static_cast<int>(r.kills.size());
            bool onePlace = true;
            for (const MyKill& mk : r.kills) onePlace = onePlace && mk.place == r.kills.front().place;
            e.what = onePlace ? "praise.multi" : "praise.multiStart";
            ev.push_back(e);
        }
        if (!ev.empty()) {
            for (Ev& e : ev) e.won = false;
            CoachPoint p;
            p.id = "goodRound";
            p.kind = "praise";
            p.group = "round";
            fill_moments(p, ev);
            p.count = 1;
            p.moments.resize(1);
            const Round* r = round_of(rounds, p.moment.round);
            p.side = r != nullptr ? r->side : std::string();
            p.role = roleOf.count(p.side) ? roleOf[p.side] : std::string("allround");
            // praise.clutch or praise.multi; "starting at" shares the multi tip.
            p.tip = p.what == "praise.multiStart" ? std::string("praise.multi") : p.what;
            praise = p;
            havePraise = true;
        }
    }

    // --- One aim figure, the weakest of five (design section 4) -------------
    // Only in the bottom 2 in 10 of the 80 real maps, and only with enough
    // shots to judge. It names no round: the one exception to that rule.
    CoachPoint aim;
    bool haveAim = false;
    if (!shortMatch && num(metrics["shots"]) >= 60) {
        struct AimBar {
            const char* id;
            bool higherIsBetter;
            double bar;     // the bottom 2 in 10
            double middle;  // half the maps were better than this
            const char* drill;
        };
        static const AimBar kAim[] = {
            {"counterStrafe", true, 56.76, 66.67, "dm"},
            {"headshotPct", true, 33.33, 43.75, "aimbotz"},
            {"sprayAccuracy", true, 15.89, 21.13, "recoil"},
            {"crosshairDegrees", false, 7.02, 4.97, "prefire"},
            {"reactionMs", false, 312.5, 281.25, "duels"},
        };
        double worst = 0;
        for (const AimBar& b : kAim) {
            if (!metrics[b.id].is_number()) continue;
            if (std::string(b.id) == "headshotPct" && num(metrics["kills"]) < 8) continue;
            const double v = num(metrics[b.id]);
            const double below = b.higherIsBetter ? b.bar - v : v - b.bar;
            if (below <= 0) continue;
            const double score = 1.0 + below / std::fabs(b.middle - b.bar);
            if (score <= worst) continue;
            worst = score;
            aim = CoachPoint{};
            aim.id = "aim";
            aim.kind = "aim";
            aim.role = "allround";
            aim.what = std::string("aim.") + b.id;
            aim.tip = b.id;
            aim.drill = b.drill;
            aim.vals["value"] = static_cast<int>(std::lround(v));
            haveAim = true;
        }
    }

    // --- At most five -----------------------------------------------------------
    bool betterShown = false;
    for (CoachPoint& p : chosen) {
        if (!teamKills.empty()) break;
        p.still = false;
        break;
    }
    // Team kill, the costliest fix, praise, the other fixes (still lines last),
    // aim last. On a rough day at most three, a good round first
    // (change 10). Never padded: a map with three says three.
    if (shortMatch) {
        // Too short to judge (change 9): a team kill is still said.
        result.points = teamKills;
        result.note = "short";
    } else if (kGoodPoints) {
        // Good points (23 Dec 2026, part A): a team kill first, then the main
        // fix, then good points and fixes take turns, "work on your aim" last.
        // Never more than 5 and never filled up to reach 5.
        std::vector<CoachPoint> fixList;
        for (const CoachPoint& p : teamKills) {
            if (static_cast<int>(fixList.size()) < most) fixList.push_back(p);
        }
        for (const CoachPoint& p : chosen) fixList.push_back(p);
        // Good aim only when the aim line to work on would not be said (part B):
        // it is said when there is one, the map is not bad and there is room.
        const bool aimSaid = haveAim && !rough && static_cast<int>(fixList.size()) < most;
        std::vector<Good> goods = good_points(player, root, rounds, roleOf, result.rating, aimSaid);
        // The old role praise (last 5 maps against the 10 before, or top 2 in
        // 10 of the group) is one more kind, scored 1.0 (part A.3).
        if (havePraise) {
            Good g;
            g.kind = good_kind_of_role(praise.id);
            g.score = 1.0;
            g.round = praise.moment.round;
            g.point = praise;
            goods.push_back(g);
        }
        std::set<std::string> fixIds;
        std::set<int> fixHeads;
        for (const CoachPoint& p : fixList) {
            fixIds.insert(p.id);
            if (p.moment.round > 0) fixHeads.insert(p.moment.round);
        }
        // Better than last time (part C): last map's first fix, the same side,
        // moved by 15 in 100 or more and now past the line. Not when the same
        // fix is said again today.
        betterShown = false;
        if (context.hasLastMap && !context.lastFirst.empty() && !context.lastFirstSide.empty() &&
            !fixIds.count(context.lastFirst)) {
            int a = 0, n = 0, k = 0, m = 0, need = 0;
            bool up = true;
            double line = 0;
            std::string key;
            const std::string& side = context.lastFirstSide;
            if (better_figure(context.lastFirst, context.lastMap.side(side), a, n, up, need, line, key) &&
                better_figure(context.lastFirst, facts.side(side), k, m, up, need, line, key) && n >= need && m >= need) {
                const double then = static_cast<double>(a) / n, now = static_cast<double>(k) / m;
                const bool better = up ? now - then >= kBetterStep - 1e-9 && now >= line - 1e-9
                                       : then - now >= kBetterStep - 1e-9 && now <= line + 1e-9;
                if (better) {
                    Good g = good_of("better", side, 9.0, 0, 0.0, "good.better." + key,
                                     context.lastFirst == "awpStay" ? std::string("good.better.awpStay")
                                                                    : "good.better." + key,
                                     {{"a", a}, {"b", n}, {"k", k}, {"n", m}});
                    goods.push_back(g);
                }
            }
        }
        std::stable_sort(goods.begin(), goods.end(), [](const Good& a, const Good& b) { return a.score > b.score; });
        // Each kind rests for the player's next 3 maps; "better" and a clutch
        // against 3 or more are let through.
        const auto rested = [&](const Good& g) {
            if (g.kind == "better" || (g.kind == "clutch" && g.against >= 3)) return false;
            const std::string mine = rest_id(g.point.id);
            for (std::size_t i = 0; i < context.recent.size() && i < static_cast<std::size_t>(kGoodRest); ++i) {
                for (const std::string& key : context.recent[i]) {
                    if (key.compare(0, 7, "praise:") != 0) continue;
                    if (rest_id(key.substr(7, key.find('|') - 7)) == mine) return true;
                }
            }
            return false;
        };
        const bool great = result.rating >= kGreatRating;
        int limit = rough ? 1 : great ? 3 : 2;
        limit = std::min(limit, most - std::min(static_cast<int>(fixList.size()), 1));
        std::vector<CoachPoint> picked;
        std::set<std::string> kindsIn;
        std::set<int> roundsIn;
        std::set<std::string> nadeSides;  // grenade damage and grenades used are never on one side together
        for (const Good& g : goods) {
            if (static_cast<int>(picked.size()) >= limit) break;
            if (rested(g)) continue;
            bool clash = false;
            for (const std::string& id : good_clashes(g.kind)) clash = clash || fixIds.count(id) > 0;
            if (clash) continue;
            if (g.round > 0 && (fixHeads.count(g.round) || roundsIn.count(g.round))) continue;
            if (kindsIn.count(g.kind)) continue;
            if ((g.kind == "nadeDamage" || g.kind == "nadesUsed") && nadeSides.count(g.point.side)) continue;
            picked.push_back(g.point);
            kindsIn.insert(g.kind);
            if (g.round > 0) roundsIn.insert(g.round);
            if (g.kind == "nadeDamage" || g.kind == "nadesUsed") nadeSides.insert(g.point.side);
            if (g.kind == "better") betterShown = true;
        }
        const int fixRoom = most - static_cast<int>(picked.size());
        std::vector<CoachPoint> fixesIn(fixList.begin(),
                                        fixList.begin() + std::min<std::size_t>(fixList.size(), std::max(0, fixRoom)));
        std::size_t fi = 0, gi = 0;
        while (fi < fixesIn.size() && fixesIn[fi].kind == "teamKill") result.points.push_back(fixesIn[fi++]);
        if (fi < fixesIn.size()) result.points.push_back(fixesIn[fi++]);
        while (fi < fixesIn.size() || gi < picked.size()) {
            if (gi < picked.size()) result.points.push_back(picked[gi++]);
            if (fi < fixesIn.size()) result.points.push_back(fixesIn[fi++]);
        }
        if (haveAim && !rough && static_cast<int>(result.points.size()) < most) result.points.push_back(aim);
        const bool anyFix = std::any_of(result.points.begin(), result.points.end(),
                                        [](const CoachPoint& p) { return p.kind != "praise"; });
        if (rough && anyFix) {
            result.note = "rough";
        } else if (!anyFix) {
            const bool clean = result.rating >= kCleanRating && num(metrics["deaths"]) < num(metrics["kills"]);
            result.note = clean ? "nothing" : "noClear";
        }
    } else {
        for (const CoachPoint& p : teamKills) {
            if (static_cast<int>(result.points.size()) < most) result.points.push_back(p);
        }
        const int fixRoom = most - static_cast<int>(result.points.size()) - (havePraise ? 1 : 0);
        const bool praiseRoom = havePraise && static_cast<int>(result.points.size()) < most;
        if (praiseRoom && (rough || chosen.empty())) result.points.push_back(praise);
        int fixesIn = 0;
        for (const CoachPoint& p : chosen) {
            if (fixesIn >= fixRoom) break;
            result.points.push_back(p);
            ++fixesIn;
            if (fixesIn == 1 && praiseRoom && !rough) result.points.push_back(praise);
        }
        if (praiseRoom && !rough && !chosen.empty() && fixesIn == 0) result.points.push_back(praise);
        if (haveAim && !rough && static_cast<int>(result.points.size()) < most) result.points.push_back(aim);
        const bool anyFix = std::any_of(result.points.begin(), result.points.end(),
                                        [](const CoachPoint& p) { return p.kind != "praise"; });
        if (rough && anyFix) {
            result.note = "rough";
        } else if (!anyFix) {
            // "Nothing cost you rounds" only for a clean map (change 11).
            const bool clean = result.rating >= kCleanRating && num(metrics["deaths"]) < num(metrics["kills"]);
            result.note = clean ? "nothing" : "noClear";
        }
    }
    // A "better than last time" point says how the focus went: no second line for it.
    const bool hideFollowUp = betterShown && context.lastFocus == context.lastFirst;
    // The focus for next map: the first fix that practice can help.
    result.focus.clear();
    for (const CoachPoint& p : result.points) {
        if (p.kind == "fix") {
            result.focus = p.id;
            break;
        }
    }
    // How they did on last map's focus, by the same habit figure.
    if (context.hasLast && !context.lastSide.empty() && !context.lastRole.empty() && context.lastValue >= 0) {
        const Habit* h = habit(habit_of(context.lastFocus, context.lastRole));
        double value = 0, bottom = 0;
        if (h != nullptr && habit_value(*h, facts.side(context.lastSide), value, bottom, facts.version)) {
            FollowUp& follow = result.followUp;
            follow = FollowUp{};
            follow.has = true;
            follow.id = context.lastFocus;
            follow.before = context.lastValue;
            follow.now = value;
            const double gain = h->higherIsBetter ? value - context.lastValue : context.lastValue - value;
            const double step = h->share ? 0.1 : std::max(std::fabs(context.lastValue) * 0.1, 0.01);
            follow.state = gain > step ? "better" : gain < -step ? "worse" : "same";
            follow.share = h->share;
        }
    }
    if (hideFollowUp) result.followUp = FollowUp{};
}

}  // namespace match_coach
}  // namespace cs

// ---------------------------------------------------------------------------
// Shared with the Sunday session (coach_session.cpp), 22 Dec 2026.
// ---------------------------------------------------------------------------

#include "csgo_project/coach_session.hpp"

namespace cs {
namespace match_coach {

std::string habit_for_point(const std::string& point, const std::string& role)
{
    return habit_of(point, role);
}

bool habit_figure(const std::string& habitId, const Counts& counts, int version, double& value, double& bottom)
{
    const Habit* h = habit(habitId);
    return h != nullptr && habit_value(*h, counts, value, bottom, version);
}

bool habit_higher_is_better(const std::string& habitId)
{
    const Habit* h = habit(habitId);
    return h != nullptr && h->higherIsBetter;
}

bool habit_is_share(const std::string& habitId)
{
    const Habit* h = habit(habitId);
    return h != nullptr && h->share;
}

// True when a habit is really a bad one for this role and side.
bool habit_is_bad(const std::string& habitId, const std::string& side, const std::string& role, double value,
                  const HabitSpread* spread, const std::string& tier)
{
    const Habit* h = habit(habitId);
    if (h == nullptr) return false;
    // Sunday session faults (second read, 23 Dec 2026). "Nobody close" is
    // only a habit from 9 in 20 deaths, as after a match (third read, B4):
    // about 1 in 3 is normal for everyone.
    if (habitId == "farDeaths" && value < 0.45) return false;
    // Never past the plain line is never a habit, even when most of the group
    // has none at all (1 of 34 deaths was called a habit).
    const double bar = side == "CT" ? h->badCT : h->badT;
    if (h->higherIsBetter ? value >= bar : value <= bar) return false;
    Context context;
    context.spread = spread;
    context.tier = tier;
    std::string group;
    const std::vector<double>* line = group_spread(context, side, role, habitId, group);
    if (line == nullptr) return true;
    // The group's worst 3 in 10: strictly worse than 7 in 10 of them. A tie
    // with most of the group is not the worst (11 of 11 first duels without
    // a flash, when over half the group is the same).
    return h->higherIsBetter ? value < (*line)[2] : value > (*line)[6];
}

std::vector<std::string> praise_habits_for(const std::string& role)
{
    std::vector<std::string> out;
    for (const char* id : praise_habits(role)) out.push_back(id);
    return out;
}

bool habit_is_good(const std::string& habitId, double value)
{
    const Habit* h = habit(habitId);
    return h != nullptr && reaches_level(habitId, value, h->higherIsBetter);
}

// The same over players' whole windows (rank letter, that player's last maps):
// each player's maps added up first, so a figure over many maps is compared with
// others over many maps (Sunday session faults, 23 Dec 2026).
HabitSpread window_spread(const std::vector<std::pair<std::string, std::vector<SideFacts>>>& players)
{
    std::vector<std::pair<std::string, SideFacts>> pooled;
    for (const auto& [tier, maps] : players) {
        if (maps.empty()) continue;
        SideFacts sum;
        sum.version = 9;
        for (const SideFacts& f : maps) {
            add_counts(sum.t, f.t);
            add_counts(sum.ct, f.ct);
            sum.version = std::min(sum.version, f.version);
        }
        pooled.emplace_back(tier, std::move(sum));
    }
    return habit_spread(pooled);
}

}  // namespace match_coach

namespace coach_session {

// The week note (design 6.6): saved after every match for everyone, so Sunday
// only adds up small rows and never opens a full match again. The key rounds
// come only from the coach's own strict moments, so the session never says
// more than the recording shows. Their facts are what the recording holds:
// players alive, buys, time, place, the weapon, the nearest team-mate (reader
// version 9 only), and how long before the death the player's own last flash went off.
json::Value week_note(const match_coach::Result& result, const json::Value& player, const json::Value& root)
{
    using namespace match_coach;
    const std::vector<Round> rounds = my_rounds(player, root);
    const std::string me = player["steamId"].as_string();
    json::Value note = json::Value::object();
    note.set("v", static_cast<long long>(root["version"].as_integer(0)));
    note.set("map", root["map"].as_string());
    int played = 0, won = 0;
    for (const Round& r : rounds) {
        if (!r.played) continue;
        ++played;
        if (r.won) ++won;
    }
    note.set("rounds", played);
    note.set("wonRounds", won);
    note.set("won", won * 2 > played);
    note.set("rating", std::round(result.rating * 100) / 100);
    note.set("kills", static_cast<long long>(num(player["metrics"]["kills"])));
    note.set("deaths", static_cast<long long>(num(player["metrics"]["deaths"])));
    // The points the coach gave (fixes only): which habits showed in this match.
    json::Value points = json::Value::array();
    for (const CoachPoint& p : result.points) {
        if (p.kind != "fix") continue;
        json::Value one = json::Value::object();
        one.set("id", p.id);
        one.set("side", p.side);
        one.set("role", p.role);
        one.set("value", std::round(p.value * 100) / 100);
        one.set("count", p.count);
        if (!p.drill.empty()) one.set("drill", p.drill);
        points.push_back(std::move(one));
    }
    note.set("points", std::move(points));
    // Everything the coach found (Sunday session faults, 23 Dec 2026): the
    // week picks its focus and rounds from these counts, never from which
    // points happened to make the card.
    json::Value seenList = json::Value::array();
    for (const SeenPoint& s : result.seen) {
        json::Value one = json::Value::object();
        one.set("id", s.id);
        one.set("side", s.side);
        one.set("role", s.role);
        one.set("value", std::round(s.value * 100) / 100);
        one.set("count", s.count);
        if (!s.drill.empty()) one.set("drill", s.drill);
        seenList.push_back(std::move(one));
    }
    note.set("seen", std::move(seenList));
    // Possible key rounds: lost rounds behind those points, biggest cost first.
    struct Key {
        const SeenPoint* point;
        const SeenMoment* moment;
        bool shown;
    };
    std::vector<Key> keys;
    std::set<int> seen;
    for (const SeenPoint& s : result.seen) {
        // The round a shown point named (it was said after the match).
        int shownRound = -1;
        for (const CoachPoint& p : result.points) {
            if (p.kind == "fix" && p.id == s.id && p.side == s.side) shownRound = p.moment.round;
        }
        for (const SeenMoment& m : s.moments) keys.push_back({&s, &m, m.round == shownRound});
    }
    std::stable_sort(keys.begin(), keys.end(), [](const Key& a, const Key& b) { return a.moment->cost > b.moment->cost; });
    json::Value keyList = json::Value::array();
    // Fourth read: also one won round for each kind of point (at most 4), so
    // a Sunday focus always has a round to show when no lost one fits.
    int lostKept = 0;
    std::set<std::string> wonKept;
    for (const Key& k : keys) {
        const Round* r = round_of(rounds, k.moment->round);
        if (r == nullptr || r->side != k.point->side) continue;
        const std::string pointKey = k.point->id + "|" + k.point->side;
        if (r->won ? (wonKept.count(pointKey) || wonKept.size() >= 4) : lostKept >= kKeyRoundsKept) continue;
        // Sunday third read: a missed trade the player got back later in the
        // round is no example, and nor is an AWP round on a save.
        if (k.point->id == "missedTrade" && k.moment->v.count("gotLater")) continue;
        if ((k.point->id == "awpNoPick" || k.point->id == "awpStay") && r->buy == "eco") continue;
        // An AWP death after a kill where the player had moved on is not
        // "stayed there": only the real ones are examples.
        if (k.point->id == "awpStay" && !k.moment->v.count("secs")) continue;
        if (!seen.insert(k.moment->round).second) continue;
        json::Value one = json::Value::object();
        one.set("r", k.moment->round);
        one.set("side", r->side);
        one.set("id", k.point->id);
        one.set("role", k.point->role);
        one.set("cost", std::round(k.moment->cost * 100) / 100);
        if (k.shown) one.set("shown", true);
        // Game-designer fault 6: these points are about another moment than
        // the player's own death (a team-mate's death, a flash, a plant, the
        // first player lost). Their round keeps that moment's time and none of
        // the death's facts. The others are about the player's death.
        const std::string& pid = k.point->id;
        const bool ownDeath = !(pid == "missedTrade" || pid == "teamFlash" || pid == "flashNoFollow" ||
                                pid == "rotateLate" || pid == "teamAfterFirst") &&
                              r->deathT >= 0;
        one.set("own", ownDeath);
        one.set("t", std::round((ownDeath ? r->deathT : k.moment->t) * 10) / 10);
        if (ownDeath && !r->deathPlace.empty()) one.set("place", r->deathPlace);
        if (ownDeath && r->matesAlive >= 0) {
            one.set("us", r->matesAlive + 1);
            one.set("them", r->enemiesAlive);
        }
        if (ownDeath && r->openingDeath) one.set("first", true);
        one.set("buy", r->buy);
        for (const json::Value& round : root["rounds"].items()) {
            if (round["n"].as_integer(0) != k.moment->round) continue;
            one.set("buyThem", r->side == "T" ? round["ctBuy"].as_string() : round["tBuy"].as_string());
            // Was the bomb down when they died (picks the CT "died ahead" line).
            const double plant = num(round["plantTime"], -1);
            if (ownDeath && round["planted"].as_bool() && plant >= 0 && plant <= r->deathT) one.set("bombDown", true);
            if (!ownDeath) break;
            // How long before the death their own last flash went off.
            double lastFlash = -1;
            for (const json::Value& nade : round["nades"].items()) {
                if (nade["type"].as_string() != "flash" || nade["by"].as_string() != me) continue;
                const double went = nade.has("t1") ? num(nade["t1"]) : num(nade["t"]) + 1.5;
                if (r->deathT >= 0 && went <= r->deathT) lastFlash = std::max(lastFlash, went);
            }
            if (lastFlash >= 0) one.set("flashAgo", std::round((r->deathT - lastFlash) * 10) / 10);
        }
        if (ownDeath) {
            if (!r->deathWeapon.empty()) one.set("weapon", r->deathWeapon);
            if (!r->deathHeld.empty()) one.set("held", r->deathHeld);
            if (r->deathMate >= 0) one.set("mate", r->deathMate);
            if (r->traded) one.set("traded", true);
        }
        one.set("kills", static_cast<long long>(r->kills.size()));
        // This moment's own numbers. A team flash round says how many
        // team-mates it blinded and whether one was killed while blind
        // (second read: the round needs its facts).
        const auto& v = k.moment->v;
        if (pid == "teamFlash") {
            if (v.count("mates")) one.set("mates", v.at("mates"));
            if (v.count("died")) one.set("died", v.at("died"));
        } else if (pid == "flashNoFollow") {
            // How many enemies the flash blinded, with nobody going in on it.
            if (v.count("enemies")) one.set("enemies", v.at("enemies"));
        } else if (pid == "missedTrade") {
            // Where the team-mate died that was not traded.
            if (!k.moment->place.empty()) one.set("matePlace", k.moment->place);
        } else if (ownDeath) {
            for (const auto& [key, value] : v) {
                if (key == "secs" || key == "mates" || key == "died") one.set(key, value);
            }
        }
        if (r->won) {
            one.set("won", true);
            wonKept.insert(pointKey);
        } else {
            ++lostKept;
        }
        keyList.push_back(std::move(one));
    }
    note.set("key", std::move(keyList));
    // The round to be proud of: a clutch won, else the most kills in a round won.
    json::Value good;
    int clutchWon = 0, clutches = 0;
    for (const json::Value& clutch : player["clutches"].items()) {
        ++clutches;
        if (!clutch["won"].as_bool()) continue;
        ++clutchWon;
        const int against = static_cast<int>(clutch["against"].as_integer(0));
        if (against < 2) continue;
        if (good.is_object() && good["kind"].as_string() == "clutch" && good["against"].as_integer(0) >= against) continue;
        const Round* r = round_of(rounds, static_cast<int>(clutch["round"].as_integer(0)));
        if (r == nullptr) continue;
        good = json::Value::object();
        good.set("kind", "clutch");
        good.set("r", r->n);
        good.set("side", r->side);
        good.set("against", against);
        good.set("kills", static_cast<long long>(r->kills.size()));
        if (!r->kills.empty()) good.set("weapon", r->kills.back().weapon);
    }
    if (!good.is_object()) {
        const Round* best = nullptr;
        for (const Round& r : rounds) {
            if (r.won && r.kills.size() >= 3 && (best == nullptr || r.kills.size() > best->kills.size())) best = &r;
        }
        if (best != nullptr) {
            good = json::Value::object();
            good.set("kind", "multi");
            good.set("r", best->n);
            good.set("side", best->side);
            good.set("kills", static_cast<long long>(best->kills.size()));
            good.set("weapon", best->kills.front().weapon);
        }
    }
    if (good.is_object()) note.set("good", std::move(good));
    note.set("clutches", clutches);
    note.set("clutchesWon", clutchWon);
    // Sunday third read: clutches won against 2 or more (a 1 against 1 is
    // won 63% of the time anyway).
    int clutchWonBig = 0;
    for (const json::Value& clutch : player["clutches"].items()) {
        if (clutch["won"].as_bool() && clutch["against"].as_integer(0) >= 2) ++clutchWonBig;
    }
    note.set("clutchesWonBig", clutchWonBig);
    // Opening kills on each side and the rounds won after them (for "one true good thing").
    for (const char* side : {"T", "CT"}) {
        int ok = 0, okWon = 0;
        for (const Round& r : rounds) {
            if (r.side != side || !opening_kill(r)) continue;
            ++ok;
            if (r.won) ++okWon;
        }
        if (ok > 0) {
            note.set(std::string("ok") + side, ok);
            note.set(std::string("okWon") + side, okWon);
        }
    }
    return note;
}

}  // namespace coach_session
}  // namespace cs
