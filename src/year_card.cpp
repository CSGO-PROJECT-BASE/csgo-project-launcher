// "Your 2026" card rules (22 Dec 2026). See year_card.hpp and the
// game-designer's "Design 3b - Build list, Your 2026", parts 1, 2 and 4.

#include "csgo_project/year_card.hpp"

#include "csgo_project/coach_session.hpp"  // the UK clock

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
#include <tuple>

namespace cs::year_card {

namespace {

// Not guns: the knife, the Zeus, the bomb, the world, and every grenade.
bool is_gun(const std::string& name)
{
    static const std::set<std::string> notGuns = {"Knife", "Zeus x27", "C4", "World", "HE Grenade", "Molotov",
                                                  "Incendiary Grenade", "Flashbang", "Smoke Grenade", "Decoy Grenade",
                                                  ""};
    if (notGuns.count(name)) return false;
    return name.find("Grenade") == std::string::npos && name.find("Molotov") == std::string::npos &&
           name.find("Flashbang") == std::string::npos && name.find("Decoy") == std::string::npos;
}

long long whole(double value)
{
    return static_cast<long long>(std::llround(value));
}

json::Value pair(const std::string& a, long long b)
{
    json::Value out = json::Value::array();
    out.push_back(a);
    out.push_back(b);
    return out;
}

json::Value pair(const std::string& a, const std::string& b)
{
    json::Value out = json::Value::array();
    out.push_back(a);
    out.push_back(b);
    return out;
}

json::Value pair(long long a, long long b)
{
    json::Value out = json::Value::array();
    out.push_back(a);
    out.push_back(b);
    return out;
}

// Year recap (24 Dec 2026, design part 2): the days played and the fun facts
// of a small or full card, from the match list only. Nothing that shames: no
// losses, deaths or rates. `kind` is in time order.
void add_recap_facts(const std::vector<Match>& kind, json::Value& card)
{
    std::map<std::string, long long> perDay;
    long long run = 0, bestRun = 0, mvps = 0, rounds = 0, headshots = 0;
    for (const Match& m : kind) {
        perDay[uk_date(m.timestamp)] += 1;
        run = m.roundsWon > m.roundsLost ? run + 1 : 0;
        bestRun = std::max(bestRun, run);
        mvps += m.mvps;
        rounds += m.roundsWon + m.roundsLost;
        headshots += m.headshots;
    }
    if (perDay.size() >= 2) card.set("daysPlayed", static_cast<long long>(perDay.size()));
    // Busiest day: most matches; level, the later day (as ops count 2).
    std::string busiest;
    long long busiestCount = 0;
    for (const auto& [day, count] : perDay) {
        if (count >= busiestCount) {
            busiest = day;
            busiestCount = count;
        }
    }
    json::Value facts = json::Value::array();
    const auto add = [&facts](const char* name, long long n, const std::string& date) {
        if (facts.items().size() >= static_cast<std::size_t>(kFactsShown)) return;
        json::Value fact = json::Value::object();
        fact.set("fact", name);
        fact.set("n", n);
        if (!date.empty()) fact.set("date", date);
        facts.push_back(std::move(fact));
    };
    if (busiestCount >= kFactBusiestDay) add("busiestDay", busiestCount, busiest);
    if (bestRun >= kFactWinsInRow) add("winsInRow", bestRun, "");
    if (mvps >= kFactMvps) add("mvps", mvps, "");
    if (static_cast<long long>(kind.size()) >= kFactRoundsMatches) add("rounds", rounds, "");
    if (headshots >= kFactHeadshots) add("headshots", headshots, "");
    if (!facts.items().empty()) card.set("facts", std::move(facts));
}

json::Value with_why(const char* card, const char* why)
{
    json::Value out = json::Value::object();
    out.set("card", card);
    out.set("why", why);
    return out;
}

}  // namespace

std::string uk_date(long long unixSeconds)
{
    const coach_session::UkTime t = coach_session::uk_time(unixSeconds);
    char text[16];
    std::snprintf(text, sizeof text, "%04d-%02d-%02d", t.year, t.month, t.day);
    return text;
}

// Check 2 (settled 23 Dec 2026, build list part 4b): only the map is
// compared. The counts found 13 in 100 matches where kills or deaths differ
// for known reasons (restored rounds, players a recording could not name),
// and elo_history counts for everything but gun and clutch.
bool records_agree(const Match& match, const Read& read)
{
    return read.map == match.map;
}

std::string gun_name(const std::string& recorded)
{
    return recorded == "M4A1" ? std::string("M4A1-S") : recorded;
}

json::Value make_card(const Input& input)
{
    // 1. The year's matches, in time order.
    std::vector<Match> all;
    for (const Match& m : input.matches) {
        if (m.timestamp >= input.from && m.timestamp < input.to) all.push_back(m);
    }
    std::stable_sort(all.begin(), all.end(), [](const Match& a, const Match& b) {
        return a.timestamp != b.timestamp ? a.timestamp < b.timestamp : a.id < b.id;
    });
    if (all.empty()) return with_why("none", "no matches");
    if (input.banned) return with_why("none", "banned");

    // 2. 5v5 (with League and Cup) or Wingman, whichever has more. Level: 5v5.
    std::vector<Match> five, wingman;
    for (const Match& m : all) (m.mode == "wingman" ? wingman : five).push_back(m);
    const bool isWingman = wingman.size() > five.size();
    const std::vector<Match>& kind = isWingman ? wingman : five;
    const long long n = static_cast<long long>(kind.size());

    // Check 2 (records_agree, the one place it lives).
    long long readCount = 0;
    long long readKills = 0;     // the recordings' kills on the matches read (check 3)
    long long historyKills = 0;  // elo_history's kills on the same matches (check 2c)
    std::map<std::string, double> figures;
    for (const Match& m : kind) {
        const auto read = input.read.find(m.id);
        if (read != input.read.end() && !records_agree(m, read->second)) {
            return with_why("held", "records disagree");
        }
        const auto style = input.style.find(m.id);
        if (style != input.style.end()) {
            ++readCount;
            historyKills += m.kills;
            readKills += read != input.read.end() ? read->second.kills : m.kills;
            for (const auto& [key, value] : style->second) figures[key] += value;
        }
    }

    json::Value card = json::Value::object();
    card.set("kind", isWingman ? "wingman" : "5v5");
    card.set("matches", n);

    // Best match: most kills, matches left early too, as on the Stats page.
    // Level: most damage, then most recent.
    const Match* best = nullptr;
    for (const Match& m : kind) {
        if (best == nullptr ||
            std::make_tuple(m.kills, m.damage, m.timestamp) > std::make_tuple(best->kills, best->damage, best->timestamp)) {
            best = &m;
        }
    }
    if (best != nullptr) {
        json::Value b = json::Value::object();
        b.set("kills", best->kills);
        b.set("map", best->map);
        // The score only for a win they did not leave, and never on "I was here".
        if (n >= kSmallMatches && !best->disconnected && best->roundsWon > best->roundsLost) {
            b.set("won", pair(best->roundsWon, best->roundsLost));
        }
        card.set("best", std::move(b));
    }

    long long won = 0;
    if (n >= kSmallMatches) {
        // Won: counted as the Stats page does, so a match left early that the team won counts.
        std::set<std::string> wins;
        for (const Match& m : kind) {
            if (m.roundsWon > m.roundsLost) wins.insert(m.id);
        }
        won = static_cast<long long>(wins.size());
        card.set("won", won);
        // Favourite map: most matches. Level: most wins, then the most recent. At least 2.
        struct Count {
            long long matches = 0, wins = 0, last = 0;
        };
        std::map<std::string, Count> maps;
        for (const Match& m : kind) {
            if (m.map.empty()) continue;
            Count& c = maps[m.map];
            c.matches += 1;
            c.wins += wins.count(m.id) ? 1 : 0;
            c.last = std::max(c.last, m.timestamp);
        }
        const std::pair<const std::string, Count>* top = nullptr;
        for (const auto& entry : maps) {
            if (top == nullptr || std::make_tuple(entry.second.matches, entry.second.wins, entry.second.last) >
                                      std::make_tuple(top->second.matches, top->second.wins, top->second.last)) {
                top = &entry;
            }
        }
        if (top != nullptr && top->second.matches >= 2) card.set("map", pair(top->first, top->second.matches));
        // Check 4: never more wins or map matches than matches.
        if (won > n || (top != nullptr && top->second.matches > n)) return with_why("held", "does not add up");
        add_recap_facts(kind, card);
    }

    if (n < kFullMatches) {
        card.set("card", n >= kSmallMatches ? "small" : "here");
        card.set("first", pair(uk_date(kind.front().timestamp), kind.front().map));
        return card;
    }

    card.set("card", "full");
    long long headshots = 0;
    std::set<std::string> days;
    for (const Match& m : kind) {
        headshots += m.headshots;
        days.insert(uk_date(m.timestamp));
    }
    std::vector<std::pair<const char*, long long>> spares = {{"headshots", headshots},
                                                             {"days", static_cast<long long>(days.size())}};

    // Gun and clutch need at least 8 in 10 of the card's matches read, and
    // (check 2c) the recordings' kills within 1 in 10 of elo_history's on them.
    json::Value gun, clutch;
    const long long killGap = readKills > historyKills ? readKills - historyKills : historyKills - readKills;
    if (5 * readCount >= 4 * n && 10 * killGap <= historyKills) {
        struct Gun {
            std::string name;
            long long kills = 0, hs = 0;
        };
        std::vector<Gun> guns;
        long long gunKills = 0;
        for (const auto& [key, value] : figures) {
            if (key.size() < 5 || key.compare(0, 2, "g|") != 0 || key.compare(key.size() - 2, 2, "|k") != 0) continue;
            const std::string name = key.substr(2, key.size() - 4);
            if (!is_gun(name)) continue;
            const auto hs = figures.find("g|" + name + "|hs");
            guns.push_back({name, whole(value), hs == figures.end() ? 0 : whole(hs->second)});
            gunKills += whole(value);
        }
        // Check 3: kills with guns never more than all kills in the recordings on the matches read.
        if (gunKills > readKills) return with_why("held", "does not add up");
        std::sort(guns.begin(), guns.end(), [](const Gun& a, const Gun& b) {
            if (a.kills != b.kills) return a.kills > b.kills;
            if (a.hs != b.hs) return a.hs > b.hs;
            return a.name < b.name;
        });
        if (!guns.empty() && guns.front().kills >= kGunMinKills) gun = pair(gun_name(guns.front().name), guns.front().kills);
        long long biggest = 0, clutches = 0;
        for (int k = 1; k <= 5; ++k) {
            const auto found = figures.find("c" + std::to_string(k) + "W");
            const long long wonHere = found == figures.end() ? 0 : whole(found->second);
            if (wonHere > 0) biggest = k;
            clutches += wonHere;
        }
        if (biggest > 0) clutch = pair(biggest, clutches);
    }
    std::size_t spare = 0;
    // No favourite map (no map played twice): its box takes a spare too, so a
    // full card always has its boxes (review r2).
    if (!card.has("map") && spare < spares.size()) {
        card.set(spares[spare].first, spares[spare].second);
        ++spare;
    }
    const std::pair<const char*, const json::Value*> picked[] = {{"gun", &gun}, {"clutch", &clutch}};
    for (const auto& [name, value] : picked) {
        if (value->is_array()) {
            card.set(name, *value);
        } else if (spare < spares.size()) {
            card.set(spares[spare].first, spares[spare].second);
            ++spare;
        }
    }
    return card;
}

}  // namespace cs::year_card
