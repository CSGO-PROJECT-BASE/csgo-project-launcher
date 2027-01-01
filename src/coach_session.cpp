// The Sunday coaching session (22 Dec 2026): the UK clock, the week, and the
// session made from a week of notes. See coach_session.hpp and design
// sections 6 to 8 ("Coach check, five points and Sunday session design.md").
//
// Never said: anything the week notes do not show, progress on fewer than 8
// chances or a move under 1 in 10, another player's name, a focus dropped
// without the reason, or a key round used before.

#include "csgo_project/coach_session.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace cs::coach_session {

namespace {

// Days since 1970-01-01 for a date, and back (Howard Hinnant's civil calendar).
long long days_from_civil(int y, int m, int d)
{
    y -= m <= 2 ? 1 : 0;
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const long long yoe = y - era * 400;
    const long long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const long long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

void civil_from_days(long long z, int& y, int& m, int& d)
{
    z += 719468;
    const long long era = (z >= 0 ? z : z - 146096) / 146097;
    const long long doe = z - era * 146097;
    const long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const long long mp = (5 * doy + 2) / 153;
    d = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    m = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
    y = static_cast<int>(yoe + era * 400 + (m <= 2 ? 1 : 0));
}

long long floor_div(long long a, long long b)
{
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}

// The last Sunday of a month, as days since 1970.
long long last_sunday(int year, int month)
{
    const int nextYear = month == 12 ? year + 1 : year;
    const int nextMonth = month == 12 ? 1 : month + 1;
    const long long last = days_from_civil(nextYear, nextMonth, 1) - 1;
    const long long weekday = ((last % 7) + 7 + 4) % 7;  // 1970-01-01 was a Thursday (4)
    return last - weekday;
}

double num(const json::Value& value, double fallback = 0.0)
{
    return value.is_number() && std::isfinite(value.as_number()) ? value.as_number() : fallback;
}

int whole(const json::Value& value, int fallback = 0)
{
    return static_cast<int>(std::lround(num(value, fallback)));
}

}  // namespace

// ---------------------------------------------------------------------------
// The UK clock.
// ---------------------------------------------------------------------------

bool uk_summer_time(long long unixSeconds)
{
    int y = 1970, m = 1, d = 1;
    civil_from_days(floor_div(unixSeconds, 86400), y, m, d);
    const long long start = last_sunday(y, 3) * 86400 + 3600;   // 01:00 UTC
    const long long end = last_sunday(y, 10) * 86400 + 3600;
    return unixSeconds >= start && unixSeconds < end;
}

UkTime uk_time(long long unixSeconds)
{
    const long long local = unixSeconds + (uk_summer_time(unixSeconds) ? 3600 : 0);
    const long long days = floor_div(local, 86400);
    const long long rest = local - days * 86400;
    UkTime out;
    civil_from_days(days, out.year, out.month, out.day);
    out.hour = static_cast<int>(rest / 3600);
    out.minute = static_cast<int>((rest % 3600) / 60);
    out.weekday = static_cast<int>(((days % 7) + 7 + 4) % 7);
    return out;
}

long long uk_to_unix(int year, int month, int day, int hour, int minute)
{
    const long long local = days_from_civil(year, month, day) * 86400 + hour * 3600LL + minute * 60LL;
    // Summer time first, so a time that comes twice in October gives the first.
    const long long summer = local - 3600;
    if (uk_summer_time(summer)) {
        const UkTime back = uk_time(summer);
        if (back.hour == hour && back.minute == minute && back.day == day) return summer;
    }
    return local;
}

namespace {

// The UK date of a moment, as days since 1970.
long long uk_days(long long unixSeconds)
{
    const UkTime t = uk_time(unixSeconds);
    return days_from_civil(t.year, t.month, t.day);
}

long long at_uk(long long days, int hour, int minute)
{
    int y = 1970, m = 1, d = 1;
    civil_from_days(days, y, m, d);
    return uk_to_unix(y, m, d, hour, minute);
}

}  // namespace

long long week_start(long long unixSeconds)
{
    const UkTime t = uk_time(unixSeconds);
    long long sunday = uk_days(unixSeconds) - t.weekday;
    long long start = at_uk(sunday, 17, 0);
    if (start > unixSeconds) start = at_uk(sunday - 7, 17, 0);
    return start;
}

long long week_end(long long weekStart)
{
    return at_uk(uk_days(weekStart) + 7, 17, 0);
}

long long week_ready(long long weekStart)
{
    return at_uk(uk_days(weekStart) + 7, 18, 0);
}

long long week_catch_up(long long weekStart)
{
    return at_uk(uk_days(weekStart) + 9, 18, 0);
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool quiet_hours(long long unixSeconds)
{
    const UkTime t = uk_time(unixSeconds);
    return t.hour >= 22 || t.hour < 9;
}

// ---------------------------------------------------------------------------
// "What you could try" (game-designer, 22 Dec 2026, table 1). Role first, then
// side: a role with its own lines never gets the plain ones. Nothing for a
// point the role table never says to that role (a lurker never hears
// "untraded"). Caught out by what was in hand; the CT "died ahead" line only
// when the bomb was not down. key is the key round (held, bombDown), or null.
// ---------------------------------------------------------------------------

// The lines a key round's "what you could try" may use (sun.try.<id>), best fit
// first. key is the key round (its "held" and "bombDown"), or null.
std::vector<std::string> try_lines(const std::string& point, const std::string& side, const std::string& role,
                                   const json::Value& key)
{
    using List = std::vector<std::string>;
    if (match_coach::tip_for(point, role).empty()) return {};
    const bool t = side == "T";
    if (point == "openingDuels") {
        if (role == "entry" && t) return {"openingDuels.entry.a", "openingDuels.entry.b"};
        if (role == "aggressor" && !t) return {"openingDuels.aggressor.a", "openingDuels.aggressor.b"};
        if (role == "awper") return {"openingDuels.awper", "openingDuels.awper.b"};
        if (role == "rotator" && !t) return {"openingDuels.rotator"};
        if (role == "anchor" && !t) return {"openingDuels.anchor"};
        if (role == "second" && t) return {"openingDuels.second"};
        if (role == "support" && t) return {"openingDuels.support"};
        return {"openingDuels.a", "openingDuels.b"};
    }
    if (point == "untraded") {
        if (role == "entry" && t) return {"untraded.entry"};
        if (role == "aggressor" && !t) return {"untraded.aggressor"};
        if (role == "awper") return {"untraded.awper"};
        if (role == "anchor" && !t) return {"untraded.anchor"};
        if (role == "rotator" && !t) return {"untraded.rotator"};
        if (role == "lurker") return {};
        return {"untraded.a", "untraded.b"};
    }
    if (point == "diedAhead") {
        if (role == "entry" && t) return {"diedAhead.entry"};
        if (role == "aggressor" && !t) return {"diedAhead.aggressor"};
        if (role == "lurker" && t) return {"diedAhead.lurker"};
        if (!t && !key["bombDown"].as_bool()) return {"diedAhead.ct", "diedAhead.a", "diedAhead.b"};
        return {"diedAhead.a", "diedAhead.b"};
    }
    if (point == "caughtOut") {
        const std::string held = key["held"].as_string();
        if (held == "Knife" || held == "knife") return {"caughtOut.a"};
        if (!held.empty()) return {"caughtOut.b"};
        return {};  // not known what was in hand: say nothing
    }
    if (point == "awpStay") return {"awpStay.a", "awpStay.b"};
    if (point == "awpNoPick") return {"awpNoPick", "awpNoPick.b"};
    if (point == "repeek") return {"repeek.a", "repeek.b"};
    if (point == "teamFlash") return {"teamFlash", "teamFlash.b"};
    if (point == "unusedUtility") {
        if (role == "support" && t) return {"unused.support"};
        if (role == "anchor" && !t) return {"unused.anchor"};
        return {"unused"};
    }
    if (point == "noUtility") {
        if (role == "awper") return {"noUtility.awper"};
        if (role == "support" && t) return {"noUtility.support"};
        return {"noUtility"};
    }
    if (point == "missedTrade") {
        if (role == "second" && t) return {"missedTrade.second"};
        if (role == "support" && t) return {"missedTrade.support"};
        return {"missedTrade"};
    }
    if (point == "lurkEarly" && t) return {"lurkEarly", "lurkEarly.b"};
    if (point == "anchorEarly" && !t) return {"anchorEarly", "anchorEarly.b"};
    if (point == "rotateLate" && !t) return {"rotateLate", "rotateLate.b"};
    if (point == "deathSpot") return role == "anchor" && !t ? List{"deathSpot.anchor"} : List{"deathSpot"};
    if (point == "bombLost" && t) return role == "entry" ? List{"bombLost.entry"} : List{"bombLost"};
    if (point == "flashNoFollow") {
        return role == "support" && t ? List{"flashNoFollow.support"} : List{"flashNoFollow"};
    }
    if (point == "teamAfterFirst") return t ? List{"teamAfterFirst"} : List{"teamAfterFirst.ct"};
    return {};
}

// ---------------------------------------------------------------------------
// The session.
// ---------------------------------------------------------------------------

namespace {

using match_coach::Counts;

void add(Counts& into, const Counts& from)
{
    for (const auto& [key, value] : from) into[key] += value;
}

std::string role_of(const Input& in, const std::string& side)
{
    const std::string& r = side == "CT" ? in.roleCT : in.roleT;
    return r.empty() ? std::string("allround") : r;
}

// Sunday third read (23 Dec 2026): missed trades are judged as after a
// match, by the trades taken of the chances, not missed trades a round.
std::string sunday_habit(const std::string& point, const std::string& role)
{
    if (point == "missedTrade") return "tradeKill";
    return match_coach::habit_for_point(point, role);
}

// The after-match line for trades: 8 or more chances, 1 in 8 or fewer taken.
bool sunday_bad(const std::string& habitId, const std::string& side, const std::string& role, double value,
                double bottom, const Input& in)
{
    if (habitId == "tradeKill") return bottom >= 8 && value * 8 <= 1.0 + 1e-9;
    // Fourth read: team flashes from 0.25 a flash (2 seconds or longer) over
    // 20 or more flashes, about twice the usual, on either side.
    if (habitId == "teamFlash") return bottom >= 20 && value >= 0.25 - 1e-9;
    return match_coach::habit_is_bad(habitId, side, role, value, in.spread, in.tier);
}

// A focus measured this week: a habit share (or figure), or, for a kind of
// point with no habit figure, how many times a match from the real count in
// the coach's facts (game-designer fault 3).
struct Measure {
    bool ok = false;
    bool habit = false;
    std::string habitId;
    double value = 0;   // share, figure, or times per match
    double chances = 0; // the habit's bottom, or the rounds on that side
    double top = 0;     // the count behind the value
    bool higherIsBetter = false;
    bool share = false;
    bool per20 = false; // counted "of 20": a share, or team-mates flashed per flash (fault 5)
};

struct Week {
    std::vector<const WeekMatch*> full;
    match_coach::SideFacts sum;
    int version = 9;
    std::map<std::string, double> sideRounds;
};

// The count in the facts for a point with no habit figure ("" = none kept).
const char* count_key(const std::string& point)
{
    if (point == "diedAhead") return "ahead";
    if (point == "caughtOut") return "caught";
    if (point == "bombLost") return "bombDied";
    if (point == "deathSpot") return "spotTop";
    if (point == "noUtility") return "noUtilRounds";
    if (point == "rotateLate") return "lateRot";
    return "";
}

// Team-mates blinded per flash is not a share, but it is a count over flashes:
// shown, aimed at and judged per 20 flashes.
bool per_flash(const std::string& habitId)
{
    return habitId == "teamFlash";
}

// Counts one habit in a week of matches.
Measure measure(const Week& week, const std::string& point, const std::string& side, const std::string& role)
{
    Measure m;
    const std::string habitId = sunday_habit(point, role);
    if (!habitId.empty()) {
        double value = 0, bottom = 0;
        if (!match_coach::habit_figure(habitId, week.sum.side(side), week.version, value, bottom)) return m;
        m.ok = true;
        m.habit = true;
        m.habitId = habitId;
        m.value = value;
        m.chances = bottom;
        m.share = match_coach::habit_is_share(habitId);
        m.per20 = m.share || per_flash(habitId);
        m.top = m.per20 ? value * bottom : value;
        m.higherIsBetter = match_coach::habit_higher_is_better(habitId);
        return m;
    }
    // Times a match, from the count kept for every map (never from which
    // points happened to be shown). Only maps whose facts have the counts.
    const std::string key = count_key(point);
    if (key.empty()) return m;
    double times = 0, rounds = 0;
    int matches = 0;
    for (const WeekMatch* match : week.full) {
        const match_coach::Counts& c = match->facts.side(side);
        if (!c.count("sv") || !c.count("rounds")) continue;
        ++matches;
        const auto it = c.find(key);
        times += it != c.end() ? it->second : 0.0;
        rounds += c.at("rounds");
    }
    if (matches == 0) return m;
    m.ok = true;
    m.value = times / matches;
    m.top = times;
    m.chances = rounds;
    m.higherIsBetter = false;
    return m;
}

// The goal in a number (design 6.3: "Aim for 6 of your next 20"). habit names
// the line the page uses (sun.goal.<habit>).
json::Value goal_for(const Measure& m)
{
    json::Value goal = json::Value::object();
    if (m.habit) goal.set("habit", m.habitId);
    if (m.habit && m.per20) {
        goal.set("kind", "of20");
        // Fourth read: goals in reach. Fewer is better: 30% fewer than now, at
        // least one fewer, never under 1 in 20. More is better: 2 more in 20.
        const long long now20 = static_cast<long long>(std::lround(m.value * 20));
        const long long g = m.higherIsBetter
                                ? std::min(20LL, now20 + 2)
                                : std::max(1LL, std::min(static_cast<long long>(std::lround(m.value * 20 * 0.7)), now20 - 1));
        goal.set("g", static_cast<int>(g));
        goal.set("up", m.higherIsBetter);
    } else if (m.habit) {
        goal.set("kind", "figure");
        const double target = m.higherIsBetter ? m.value * 1.25 : m.value * 0.75;
        // Money to the nearest 50 (third read: $350, not $349).
        // Never "$0" (fourth read): at least $50.
        goal.set("g", m.habitId == "unused" ? static_cast<int>(std::max(50L, std::lround(target / 50.0) * 50))
                                            : static_cast<int>(std::lround(target)));
        goal.set("up", m.higherIsBetter);
    } else {
        goal.set("kind", "perMatch");
        goal.set("g", m.value >= 2 ? std::max(1, static_cast<int>(std::floor(m.value / 3))) : 0);
        goal.set("up", false);
    }
    return goal;
}

bool goal_met(const json::Value& goal, const Measure& m)
{
    const double g = num(goal["g"]);
    const bool up = goal["up"].as_bool();
    const std::string kind = goal["kind"].as_string();
    // Fifth read: out of 20 on the same whole number the page shows.
    const double now = kind == "of20" ? static_cast<double>(std::lround(m.value * 20)) : m.value;
    return up ? now >= g : now <= g;
}

// Is the change real? Never on fewer than 8 chances or a move under 1 in 10
// (2 in 20 for counts over flashes).
std::string progress(const Measure& now, double before)
{
    if (now.chances < kFewChances) return "few";
    // Fourth read: out of 20, judged on the same whole numbers the page shows,
    // so "4 in 20, now 2 in 20" is never called "about the same".
    if (now.per20) {
        const long long was = std::lround(before * 20), is = std::lround(now.value * 20);
        const long long gain20 = now.higherIsBetter ? is - was : was - is;
        if (gain20 >= 2) return "better";
        if (gain20 <= -2) return "worse";
        return "same";
    }
    const double step = now.per20 ? kRealStep : std::max(0.5, std::fabs(before) * 0.1);
    const double gain = now.higherIsBetter ? now.value - before : before - now.value;
    if (gain >= step) return "better";
    if (gain <= -step) return "worse";
    return "same";
}

// What the coach found on a map: every fix before the limits ("seen", from
// 23 Dec 2026), or the shown points for a note saved before that.
const json::Value& found_on(const WeekMatch& match)
{
    return match.note.has("seen") ? match.note["seen"] : match.note["points"];
}

std::string drill_of(const Week& week, const std::string& point, const std::string& side)
{
    for (auto it = week.full.rbegin(); it != week.full.rend(); ++it) {
        for (const json::Value& p : found_on(**it).items()) {
            if (p["id"].as_string() == point && p["side"].as_string() == side && !p["drill"].as_string().empty()) {
                return p["drill"].as_string();
            }
        }
    }
    return std::string();
}

std::string role_drill(const std::string& role)
{
    if (role == "entry") return "prefire";
    if (role == "awper") return "awphold";
    if (role == "support") return "nadr";
    if (role == "anchor") return "defender";
    if (role == "rotator") return "retake";
    if (role == "lurker") return "clutch";
    if (role == "second") return "trade";
    if (role == "aggressor") return "duels";
    return "prefire";
}

}  // namespace

// The session body, or a null value when there is no session this week: no full
// match, or fewer than 3 for the first session ever.
json::Value build(const Input& in)
{
    Week week;
    for (const WeekMatch& match : in.matches) {
        if (whole(match.note["rounds"]) < kFullRounds) continue;  // ended early: not a full match
        week.full.push_back(&match);
        add(week.sum.t, match.facts.t);
        add(week.sum.ct, match.facts.ct);
        week.version = std::min(week.version, whole(match.note["v"], 0));
        week.sideRounds["T"] += match.facts.t.count("rounds") ? match.facts.t.at("rounds") : 0;
        week.sideRounds["CT"] += match.facts.ct.count("rounds") ? match.facts.ct.at("rounds") : 0;
    }
    week.sum.version = week.version;
    const int full = static_cast<int>(week.full.size());
    // Design 6.2: no full match, no session and no message. The first session ever needs 3.
    if (full == 0) return json::Value();
    if (in.earlier.empty() && full < kFullMatches) return json::Value();
    const bool shortWeek = full < kFullMatches;

    json::Value body = json::Value::object();
    body.set("v", kVersion);
    body.set("week", in.weekStart);
    body.set("kind", shortWeek ? "short" : "full");
    // Parts that need the new recording reader are left out for older matches.
    if (week.version < 9) body.set("readerOld", true);

    // --- 1. Your week ---------------------------------------------------------
    {
        json::Value w = json::Value::object();
        int wins = 0, above = 0;
        double ratingSum = 0;
        for (const WeekMatch* match : week.full) {
            if (match->note["won"].as_bool()) ++wins;
            const double rating = num(match->note["rating"]);
            ratingSum += rating;
            if (rating >= 1.0) ++above;
        }
        w.set("matches", full);
        w.set("wins", wins);
        w.set("rating", static_cast<int>(std::lround(ratingSum / full * 100)));
        w.set("above", above);
        if (in.lastRatings.size() >= 5) {
            double usual = 0;
            for (double r : in.lastRatings) usual += r;
            w.set("usual", static_cast<int>(std::lround(usual / in.lastRatings.size() * 100)));
        }
        const bool lostWeek = wins * 2 < full;
        if (lostWeek) w.set("lost", true);
        // One true good thing, from the notes (after a losing week it comes first: the page puts it first).
        json::Value good = json::Value::object();
        for (const char* side : {"T", "CT"}) {
            int ok = 0, okWon = 0;
            for (const WeekMatch* match : week.full) {
                ok += whole(match->note[std::string("ok") + side]);
                okWon += whole(match->note[std::string("okWon") + side]);
            }
            if (ok >= 6 && okWon * 10 >= ok * 6 && !good.has("id")) {
                good.set("id", "openings");
                good.set("side", side);
                good.set("m", okWon);
                good.set("n", ok);
            }
        }
        if (!good.has("id")) {
            int won = 0, all = 0;
            for (const WeekMatch* match : week.full) {
                won += whole(match->note["clutchesWon"]);
                all += whole(match->note["clutches"]);
            }
            // Third read: good only with one won against 2 or more (and still 4
            // in 10, the second read), or 7 in 10 of 4 or more. A 1 against 1
            // is won 63% of the time anyway.
            int wonBig = 0;
            for (const WeekMatch* match : week.full) wonBig += whole(match->note["clutchesWonBig"]);
            if ((wonBig >= 1 && won * 10 >= all * 4) || (all >= 4 && won * 10 >= all * 7)) {
                good.set("id", "clutches");
                good.set("m", won);
                good.set("n", all);
            }
        }
        if (!good.has("id") && w.has("usual") && ratingSum / full * 100 >= num(w["usual"]) + 10) {
            good.set("id", "rating");
        }
        // "Your best match" only with 2 or more full matches (fourth read).
        if (!good.has("id") && full >= 2) {
            const WeekMatch* best = week.full.front();
            for (const WeekMatch* match : week.full) {
                if (num(match->note["rating"]) > num(best->note["rating"])) best = match;
            }
            if (num(best->note["rating"]) >= 1.0) {
                good.set("id", "bestMatch");
                good.set("map", best->note["map"].as_string());
                good.set("rating", static_cast<int>(std::lround(num(best->note["rating"]) * 100)));
            } else {
                const WeekMatch* most = week.full.front();
                for (const WeekMatch* match : week.full) {
                    if (num(match->note["kills"]) > num(most->note["kills"])) most = match;
                }
                good.set("id", "mostKills");
                good.set("map", most->note["map"].as_string());
                good.set("n", whole(most->note["kills"]));
            }
        }
        if (good.has("id")) w.set("good", std::move(good));
        body.set("yourWeek", std::move(w));
    }

    // --- Candidates for the focus: seen in 2 or more matches, 8 or more
    // chances, allowed by the role table, and worse than the middle player.
    struct Candidate {
        std::string id, side, role;
        double cost = 0;
        int matches = 0;
        Measure m;
    };
    std::map<std::string, Candidate> byKey;
    for (const WeekMatch* match : week.full) {
        std::set<std::string> inThis;
        for (const json::Value& p : found_on(*match).items()) {
            const std::string key = p["id"].as_string() + "|" + p["side"].as_string();
            Candidate& c = byKey[key];
            c.id = p["id"].as_string();
            c.side = p["side"].as_string();
            c.role = role_of(in, c.side);
            c.cost += num(p["value"]);
            if (inThis.insert(key).second) ++c.matches;
        }
    }
    // A focus rested in the last 4 weeks is not picked again (fault 4).
    std::set<std::string> rested;
    for (const Earlier& e : in.earlier) {
        if (in.weekStart - e.weekStart > kTryWeeks * 7LL * 86400) continue;
        const json::Value& l = e.body["last"];
        if (l["ended"].as_string() == "rest") rested.insert(l["id"].as_string() + "|" + l["side"].as_string());
    }
    std::vector<Candidate> candidates;
    for (auto& [key, c] : byKey) {
        if (c.side.empty() || c.id == "teamKill" || c.id == "ecoBroken") continue;
        if (rested.count(key)) continue;
        if (c.id == "teamAfterFirst" && !in.igl) continue;  // the in-game leader's point only
        if (match_coach::tip_for(c.id, c.role).empty()) continue;  // never said to this role
        c.m = measure(week, c.id, c.side, c.role);
        if (!c.m.ok || c.m.chances < kFewChances || c.matches < 2) continue;
        if (c.m.habit && !sunday_bad(c.m.habitId, c.side, c.role, c.m.value, c.m.chances, in)) continue;
        if (!c.m.habit && c.m.value < 1.0) continue;  // less than once a match is not a habit
        candidates.push_back(c);
    }
    std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) { return a.cost > b.cost; });

    // --- 4. Your habits, with proof (full sessions): two or three over the
    // last 15 maps, and at least one good one. Worked out before the focus,
    // so a week never says "no clear habit" above habits to work on. Judged
    // against the worst 3 in 10 of the group's own 15-map figures (in.spread).
    json::Value habits = json::Value::array();
    Week window;
    for (const match_coach::SideFacts& f : in.window) {
        add(window.sum.t, f.t);
        add(window.sum.ct, f.ct);
        window.version = std::min(window.version, f.version);
    }
    window.sum.version = window.version;
    if (!shortWeek) {
        const Counts& sumT = window.sum.t;
        const Counts& sumCT = window.sum.ct;
        const int version = window.version;
        std::set<std::string> habitSeen;
        static const char* const kPointsWithHabits[] = {"openingDuels", "untraded",      "missedTrade", "lurkEarly",
                                                        "anchorEarly",  "flashNoFollow", "teamFlash",   "unusedUtility",
                                                        "awpStay",      "repeek"};
        for (const char* side : {"T", "CT"}) {
            const std::string role = role_of(in, side);
            const Counts& sum = std::string(side) == "T" ? sumT : sumCT;
            for (const char* point : kPointsWithHabits) {
                if (habits.items().size() >= 3) break;
                if (match_coach::tip_for(point, role).empty()) continue;
                const std::string habitId = sunday_habit(point, role);
                if (habitId.empty() || !habitSeen.insert(habitId + side).second) continue;
                double value = 0, bottom = 0;
                if (!match_coach::habit_figure(habitId, sum, version, value, bottom) || bottom < kFewChances) continue;
                if (!sunday_bad(habitId, side, role, value, bottom, in)) continue;
                json::Value one = json::Value::object();
                one.set("id", point);
                one.set("habit", habitId);
                one.set("side", side);
                one.set("share", match_coach::habit_is_share(habitId));
                one.set("m", static_cast<int>(std::lround(match_coach::habit_is_share(habitId) || per_flash(habitId) ? value * bottom : value)));
                one.set("n", static_cast<int>(std::lround(bottom)));
                one.set("maps", static_cast<int>(in.window.size()));
                one.set("v", std::round(value * 100) / 100);
                habits.push_back(std::move(one));
            }
        }
        // At least one good one.
        json::Value goodOne;
        for (const char* side : {"T", "CT"}) {
            if (goodOne.is_object()) break;
            const std::string role = role_of(in, side);
            const Counts& sum = std::string(side) == "T" ? sumT : sumCT;
            for (const std::string& habitId : match_coach::praise_habits_for(role)) {
                double value = 0, bottom = 0;
                if (!match_coach::habit_figure(habitId, sum, version, value, bottom) || bottom < kFewChances) continue;
                if (!match_coach::habit_is_good(habitId, value)) continue;
                // Third read: 6 of 12 first duels is average. 10 or more, and 55%.
                if (habitId == "firstDuelWin" && (bottom < 10 || value < 0.55)) continue;
                // Never praised and worked on at once, on the same side.
                bool alsoBad = false;
                for (const json::Value& h : habits.items()) {
                    if (h["habit"].as_string() == habitId && h["side"].as_string() == side) alsoBad = true;
                }
                if (alsoBad) continue;
                goodOne = json::Value::object();
                goodOne.set("good", true);
                goodOne.set("habit", habitId);
                goodOne.set("side", side);
                goodOne.set("share", match_coach::habit_is_share(habitId));
                goodOne.set("m", static_cast<int>(std::lround(match_coach::habit_is_share(habitId) || per_flash(habitId) ? value * bottom : value)));
                goodOne.set("n", static_cast<int>(std::lround(bottom)));
                goodOne.set("maps", static_cast<int>(in.window.size()));
                goodOne.set("v", std::round(value * 100) / 100);
                break;
            }
        }
        if (!goodOne.is_object()) {
            int won = 0, all = 0;
            for (const WeekMatch* match : week.full) {
                won += whole(match->note["clutchesWon"]);
                all += whole(match->note["clutches"]);
            }
            // Clutches as in "Your week" (third read).
            int wonBig = 0;
            for (const WeekMatch* match : week.full) wonBig += whole(match->note["clutchesWonBig"]);
            if ((wonBig >= 1 && won * 10 >= all * 4) || (all >= 4 && won * 10 >= all * 7)) {
                goodOne = json::Value::object();
                goodOne.set("good", true);
                goodOne.set("habit", "clutches");
                goodOne.set("m", won);
                goodOne.set("n", all);
                goodOne.set("maps", static_cast<int>(in.window.size()));
            }
        }
        if (goodOne.is_object()) habits.push_back(std::move(goodOne));
    }

    // --- Third read, change 1: Sunday never disagrees with the after-match
    // coach. A fix it named after at least half of the week's full matches,
    // and after 3 or more, is the focus whatever the group line says. Both
    // sides count together; the side named more often is the one worked on.
    if (!shortWeek) {
        std::map<std::string, int> namedMatches;
        std::map<std::string, std::map<std::string, int>> namedSides;
        for (const WeekMatch* match : week.full) {
            std::set<std::string> idsHere;
            for (const json::Value& p : match->note["points"].items()) {
                const std::string id = p["id"].as_string();
                const std::string side = p["side"].as_string();
                if (id.empty() || side.empty()) continue;
                namedSides[id][side] += 1;
                if (idsHere.insert(id).second) namedMatches[id] += 1;
            }
        }
        std::vector<Candidate> named;
        for (const auto& [id, count] : namedMatches) {
            // Fourth read: two thirds of the full matches, and at least 3.
            if (count < 3 || count * 3 < full * 2 || id == "teamKill" || id == "ecoBroken") continue;
            if (id == "teamAfterFirst" && !in.igl) continue;
            const int t = namedSides[id]["T"], ct = namedSides[id]["CT"];
            std::string side = ct > t ? "CT" : "T";
            // Fifth read: when only one side is a listed habit, that side.
            bool badT = false, badCT = false;
            for (const json::Value& h : habits.items()) {
                if (h["good"].as_bool() || h["id"].as_string() != id) continue;
                (h["side"].as_string() == "CT" ? badCT : badT) = true;
            }
            if (badT != badCT) {
                side = badT ? "T" : "CT";
            } else if (ct == t) {
                const auto a = byKey.find(id + "|T"), b = byKey.find(id + "|CT");
                const double costT = a != byKey.end() ? a->second.cost : 0, costCT = b != byKey.end() ? b->second.cost : 0;
                side = costCT > costT ? "CT" : "T";
            }
            if (rested.count(id + "|" + side)) continue;
            Candidate c;
            c.id = id;
            c.side = side;
            c.role = role_of(in, side);
            if (match_coach::tip_for(c.id, c.role).empty()) continue;
            c.m = measure(week, id, side, c.role);
            if (!c.m.ok || c.m.chances < kFewChances) c.m = measure(window, id, side, c.role);
            if (!c.m.ok) continue;
            for (const char* sd : {"T", "CT"}) {
                const auto it = byKey.find(id + "|" + sd);
                if (it != byKey.end()) c.cost += it->second.cost;
            }
            c.matches = count;
            named.push_back(c);
        }
        std::stable_sort(named.begin(), named.end(), [](const Candidate& a, const Candidate& b) {
            return a.matches != b.matches ? a.matches > b.matches : a.cost > b.cost;
        });
        for (auto it = named.rbegin(); it != named.rend(); ++it) {
            candidates.erase(std::remove_if(candidates.begin(), candidates.end(),
                                            [&](const Candidate& c) { return c.id == it->id && c.side == it->side; }),
                             candidates.end());
            candidates.insert(candidates.begin(), *it);
        }
    }

    // --- 2. Last week's focus, and 5. this week's focus ----------------------
    // Only the newest session's focus carries on (fault 4): an ended focus
    // never comes back by itself after a week with none.
    json::Value lastFocus;
    if (!in.earlier.empty()) {
        const json::Value& newest = in.earlier.front().body["focus"];
        if (newest.is_object() && !newest["none"].as_bool() && !newest["id"].as_string().empty()) lastFocus = newest;
    }
    json::Value last = json::Value::object();
    json::Value focus = json::Value::object();
    // Never start a focus whose goal is already met by today's number
    // (design, 23 Dec 2026): it could end in two weeks without getting better.
    const auto already_met = [](const Measure& m) { return goal_met(goal_for(m), m); };
    const auto set_new_focus = [&](const Candidate& c) {
        focus = json::Value::object();
        focus.set("id", c.id);
        focus.set("side", c.side);
        focus.set("role", c.role);
        focus.set("value", std::round(c.m.value * 1000) / 1000);
        focus.set("chances", static_cast<int>(std::lround(c.m.chances)));
        focus.set("top", static_cast<int>(std::lround(c.m.top)));
        focus.set("share", c.m.per20);
        focus.set("habit", c.m.habit);
        focus.set("inMatches", c.matches);
        focus.set("matches", full);
        focus.set("goal", goal_for(c.m));
        focus.set("since", in.weekStart);
        focus.set("met", 0);
        focus.set("same", 0);
        const std::string drill = drill_of(week, c.id, c.side);
        if (!drill.empty()) focus.set("drill", drill);
    };
    std::string endedId;
    if (!lastFocus.is_object()) {
        // "first" only on a player's very first session; "none" when the
        // last session had no focus (the page shows nothing for it).
        last.set("state", in.earlier.empty() ? "first" : "none");
    } else {
        const std::string id = lastFocus["id"].as_string();
        const std::string side = lastFocus["side"].as_string();
        const std::string role = lastFocus["role"].as_string();
        const Measure now = measure(week, id, side, role);
        last.set("id", id);
        last.set("side", side);
        last.set("before", num(lastFocus["value"]));
        last.set("share", lastFocus["share"].as_bool());
        last.set("habit", lastFocus["habit"].as_bool());
        if (!now.ok) {
            last.set("state", "few");
        } else {
            last.set("now", std::round(now.value * 1000) / 1000);
            last.set("chances", static_cast<int>(std::lround(now.chances)));
            last.set("top", static_cast<int>(std::lround(now.top)));
            last.set("state", progress(now, num(lastFocus["value"])));
        }
        const std::string state = last["state"].as_string();
        const bool met = now.ok && now.chances >= kFewChances && goal_met(lastFocus["goal"], now);
        if (met) last.set("met", true);
        const int metRun = met ? whole(lastFocus["met"]) + 1 : 0;
        // A goal met is never "three weeks without a change" (fourth read).
        const int sameRun = met ? 0 : state == "same" ? whole(lastFocus["same"]) + 1 : (state == "few" ? whole(lastFocus["same"]) : 0);
        // Fourth read: a goal met is said as that, never "about the same".
        if (met) {
            // Still within the goal, but the number moved the wrong way: said as
            // that, not "you hit your goal" (design pass, 23 Dec 2026). Still met.
            const double before = num(lastFocus["value"]);
            bool wrongWay = false;
            if (now.per20) {
                const long long was = std::lround(before * 20), is = std::lround(now.value * 20);
                wrongWay = now.higherIsBetter ? is < was : is > was;
            } else {
                wrongWay = now.higherIsBetter ? now.value < before : now.value > before;
            }
            last.set("state", wrongWay ? "within" : "hit");
        }
        // The cost of the old focus this week, against the biggest other one.
        double oldCost = 0;
        for (const Candidate& c : candidates) {
            if (c.id == id && c.side == side) oldCost = c.cost;
        }
        const Candidate* bigger = nullptr;
        for (const Candidate& c : candidates) {
            // Only one that could be picked (review, 23 Dec 2026).
            if (!(c.id == id && c.side == side) && !already_met(c.m)) {
                bigger = &c;
                break;
            }
        }
        std::string ended;
        if (metRun >= 2) {
            ended = "met";            // the goal met two Sundays running
            // Closing on a "within" week has its own words (design, 23 Dec 2026).
            if (last["state"].as_string() == "within") last.set("endedInside", true);
        } else if (sameRun >= 3) {
            ended = "rest";           // three weeks without change
        } else if (!shortWeek && bigger != nullptr && bigger->cost > 2 * oldCost && oldCost > 0) {
            ended = "parked";         // something else now costs more than twice as many rounds
        }
        if (ended.empty()) {
            // The focus stays, with this week's numbers and the next drill.
            focus = lastFocus;
            if (now.ok) {
                focus.set("value", std::round(now.value * 1000) / 1000);
                focus.set("chances", static_cast<int>(std::lround(now.chances)));
                focus.set("top", static_cast<int>(std::lround(now.top)));
                // The goal is set once when the focus starts and never worked out
                // again while it runs (design, 23 Dec 2026): better, worse or the same.
            }
            focus.set("met", metRun);
            focus.set("same", sameRun);
            focus.set("kept", true);
            focus.set("matches", full);
            int inMatches = 0;
            for (const Candidate& c : candidates) {
                if (c.id == id && c.side == side) inMatches = c.matches;
            }
            focus.set("inMatches", inMatches);
        } else {
            last.set("ended", ended);
            endedId = id + "|" + side;
            if (ended == "parked" && bigger != nullptr) last.set("parkedFor", bigger->id);
        }
    }
    if (!focus.has("id")) {
        const Candidate* pick = nullptr;
        for (const Candidate& c : candidates) {
            if (c.id + "|" + c.side == endedId) continue;
            if (already_met(c.m)) continue;
            pick = &c;
            break;
        }
        // No point cost enough rounds this week, but a habit to work on is
        // listed: that habit is the focus (second read: never "no clear
        // habit" right under habits to work on). Measured on this week when
        // there were enough chances, else over the habit's own 15 maps.
        Candidate fromHabit;
        if (pick == nullptr && !shortWeek) {
            for (const json::Value& h : habits.items()) {
                if (h["good"].as_bool()) continue;
                const std::string id = h["id"].as_string();
                const std::string side = h["side"].as_string();
                if (rested.count(id + "|" + side) || id + "|" + side == endedId) continue;
                if (id == "teamAfterFirst" && !in.igl) continue;
                fromHabit.id = id;
                fromHabit.side = side;
                fromHabit.role = role_of(in, side);
                fromHabit.m = measure(week, id, side, fromHabit.role);
                if (!fromHabit.m.ok || fromHabit.m.chances < kFewChances) fromHabit.m = measure(window, id, side, fromHabit.role);
                if (!fromHabit.m.ok || already_met(fromHabit.m)) continue;
                const auto known = byKey.find(id + "|" + side);
                fromHabit.matches = known != byKey.end() ? known->second.matches : 0;
                pick = &fromHabit;
                break;
            }
        }
        if (pick != nullptr && !shortWeek) {
            set_new_focus(*pick);
        } else if (!shortWeek) {
            // A short week picks no new focus and says nothing about one.
            focus = json::Value::object();
            focus.set("none", true);  // "No clear habit held you back this week"
            // Fourth read: when the after-match coach did point things out,
            // name the costliest one. A pointer only: not tracked, and never
            // "last week's focus" (it stays a "none" focus).
            std::map<std::string, double> cost;
            for (const WeekMatch* match : week.full) {
                for (const json::Value& p : match->note["points"].items()) {
                    const std::string id = p["id"].as_string();
                    if (id.empty() || p["side"].as_string().empty() || id == "teamKill" || id == "ecoBroken") continue;
                    if (id == "teamAfterFirst" && !in.igl) continue;
                    cost[id + "|" + p["side"].as_string()] += num(p["value"]);
                }
            }
            std::string top;
            for (const auto& [key, c] : cost) {
                if (top.empty() || c > cost[top]) top = key;
            }
            if (!top.empty()) {
                json::Value pointer = json::Value::object();
                pointer.set("id", top.substr(0, top.find('|')));
                pointer.set("side", top.substr(top.find('|') + 1));
                const std::string pointerDrill = drill_of(week, top.substr(0, top.find('|')), top.substr(top.find('|') + 1));
                if (!pointerDrill.empty()) pointer.set("drill", pointerDrill);  // the plan follows it (fifth read)
                focus.set("pointer", std::move(pointer));
            }
        }
    }

    // --- 3. Key rounds: two to learn from (one in a short week), never used before.
    std::set<std::string> usedRounds;
    // Try lines (fault 7): never one from the session straight before; else
    // the one used longest ago (never used first).
    std::map<std::string, long long> usedLines;  // try line -> the newest week it was used
    std::set<std::string> lastSessionLines;
    for (std::size_t i = 0; i < in.earlier.size(); ++i) {
        const Earlier& e = in.earlier[i];
        for (const json::Value& k : e.body["key"].items()) {
            usedRounds.insert(k["match"].as_string() + "|" + std::to_string(k["r"].as_integer(0)));
            const std::string line = k["try"].as_string();
            if (line.empty()) continue;
            if (!usedLines.count(line) || usedLines[line] < e.weekStart) usedLines[line] = e.weekStart;
            if (i == 0) lastSessionLines.insert(line);
        }
        const json::Value& proud = e.body["proud"];
        if (proud.is_object()) usedRounds.insert(proud["match"].as_string() + "|" + std::to_string(proud["r"].as_integer(0)));
    }
    std::set<std::string> wanted;  // the focus and the habits this week
    if (focus.has("id")) wanted.insert(focus["id"].as_string() + "|" + focus["side"].as_string());
    for (const Candidate& c : candidates) wanted.insert(c.id + "|" + c.side);
    // The focus first, then this week's habits, then any other lost round
    // the coach found (second read: most sessions had no rounds to learn from).
    struct KeyPick {
        const WeekMatch* match;
        const json::Value* key;
        double score;
        int order;  // 0 the focus, 1 a habit this week, 2 another lost round
    };
    std::vector<KeyPick> picks;
    for (const WeekMatch* match : week.full) {
        for (const json::Value& k : match->note["key"].items()) {
            const std::string id = k["id"].as_string() + "|" + k["side"].as_string();
            if (k["id"].as_string() == "teamKill" || k["id"].as_string() == "ecoBroken") continue;
            if (usedRounds.count(match->matchKey + "|" + std::to_string(k["r"].as_integer(0)))) continue;
            const bool isFocus =
                (focus.has("id") && id == focus["id"].as_string() + "|" + focus["side"].as_string()) ||
                (focus.has("pointer") && id == focus["pointer"]["id"].as_string() + "|" + focus["pointer"]["side"].as_string());
            // Fourth read: won rounds only for the focus, after its lost ones.
            const bool won = k["won"].as_bool();
            if (won && !isFocus) continue;
            picks.push_back({match, &k, num(k["cost"]) - (won ? 1000.0 : 0.0), isFocus ? 0 : wanted.count(id) ? 1 : 2});
        }
    }
    std::stable_sort(picks.begin(), picks.end(), [](const KeyPick& a, const KeyPick& b) {
        if (a.order != b.order) return a.order < b.order;
        return a.score > b.score;
    });
    json::Value keys = json::Value::array();
    {
        // One round in a week with no focus (third read), as in a short week.
        const std::size_t want = shortWeek || focus["none"].as_bool() ? 1 : 2;
        std::set<std::string> fromMatch;
        std::set<std::string> linesNow;
        int shownAfterMatch = 0;
        // Two passes: first from different matches, then any.
        for (int pass = 0; pass < 2 && keys.items().size() < want; ++pass) {
            for (const KeyPick& p : picks) {
                if (keys.items().size() >= want) break;
                const json::Value& k = *p.key;
                const std::string roundKey = p.match->matchKey + "|" + std::to_string(k["r"].as_integer(0));
                bool already = false;
                for (const json::Value& have : keys.items()) {
                    if (have["match"].as_string() + "|" + std::to_string(have["r"].as_integer(0)) == roundKey) already = true;
                }
                if (already) continue;
                if (pass == 0 && fromMatch.count(p.match->matchKey)) continue;
                // At most one round already shown after a match (design section 4).
                if (k["shown"].as_bool() && shownAfterMatch >= 1) continue;
                // Not twice in this session or the one before; then the
                // line used longest ago (best fit first among equals).
                std::string line;
                long long lineUsed = 0;
                for (const std::string& option :
                     try_lines(k["id"].as_string(), k["side"].as_string(), k["role"].as_string(), k)) {
                    if (linesNow.count(option) || lastSessionLines.count(option)) continue;
                    const auto used = usedLines.find(option);
                    const long long when = used == usedLines.end() ? -1 : used->second;
                    if (line.empty() || when < lineUsed) {
                        line = option;
                        lineUsed = when;
                    }
                }
                if (line.empty()) continue;
                json::Value one = k;
                one.set("match", p.match->matchKey);
                one.set("map", p.match->note["map"].as_string());
                one.set("at", p.match->createdAt);
                one.set("try", line);
                keys.push_back(std::move(one));
                fromMatch.insert(p.match->matchKey);
                linesNow.insert(line);
                if (k["shown"].as_bool()) ++shownAfterMatch;
            }
        }
    }
    body.set("key", std::move(keys));

    // --- The round to be proud of ----------------------------------------------
    {
        const WeekMatch* bestMatch = nullptr;
        const json::Value* best = nullptr;
        const auto score = [](const json::Value& g) {
            return (g["kind"].as_string() == "clutch" ? 100.0 + num(g["against"]) * 10 : 0.0) + num(g["kills"]);
        };
        for (const WeekMatch* match : week.full) {
            const json::Value& g = match->note["good"];
            if (!g.is_object()) continue;
            if (usedRounds.count(match->matchKey + "|" + std::to_string(g["r"].as_integer(0)))) continue;
            if (best == nullptr || score(g) > score(*best)) {
                best = &g;
                bestMatch = match;
            }
        }
        if (best != nullptr) {
            json::Value proud = *best;
            proud.set("match", bestMatch->matchKey);
            proud.set("map", bestMatch->note["map"].as_string());
            proud.set("at", bestMatch->createdAt);
            body.set("proud", std::move(proud));
        }
    }

    if (!shortWeek) {
        body.set("habits", std::move(habits));
    }

    body.set("last", std::move(last));
    // An empty focus (a short week with none to carry on) is left out: the
    // page printed "Your focus (undefined)" for it (second read).
    if (focus.is_object() && (focus.has("id") || focus["none"].as_bool())) body.set("focus", std::move(focus));

    // --- 6. Your plan: three warm-ups of about 15 minutes, on the map they play most.
    if (!shortWeek) {
        std::map<std::string, int> maps;
        for (const WeekMatch* match : week.full) maps[match->note["map"].as_string()] += 1;
        std::string map;
        int most = 0;
        for (const auto& [name, count] : maps) {
            if (count > most) {
                most = count;
                map = name;
            }
        }
        // Design, 23 Dec 2026: on a tie for most played, the map of the first
        // round shown, if it is one of them. Otherwise the first by name.
        const json::Value& keyRounds = body["key"];
        const std::string firstMap =
            keyRounds.is_array() && !keyRounds.items().empty() ? keyRounds.items().front()["map"].as_string() : std::string();
        if (!firstMap.empty()) {
            const auto tied = maps.find(firstMap);
            if (tied != maps.end() && tied->second == most) map = firstMap;
        }
        json::Value plan = json::Value::object();
        plan.set("map", map);
        // Still another map than the round shown: the page says why.
        if (!firstMap.empty() && firstMap != map) plan.set("mostPlayed", true);
        json::Value drills = json::Value::array();
        drills.push_back("dm");
        std::set<std::string> have = {"dm"};
        // The plan follows a pointer the same way as a focus (fifth read).
        const json::Value& f = body["focus"].has("pointer") ? body["focus"]["pointer"] : body["focus"];
        const std::string focusDrill = f.is_object() ? f["drill"].as_string() : std::string();
        if (!focusDrill.empty() && have.insert(focusDrill.substr(0, focusDrill.find(':'))).second) drills.push_back(focusDrill);
        const std::string side = f.is_object() && !f["side"].as_string().empty() ? f["side"].as_string() : std::string("T");
        const std::string third = role_drill(role_of(in, side));
        if (have.insert(third).second) drills.push_back(third);
        if (drills.items().size() < 3 && have.insert("prefire").second) drills.push_back("prefire");
        plan.set("drills", std::move(drills));
        body.set("plan", std::move(plan));
    }
    // Fifth read: no session at all when it would hold no round, no round to
    // be proud of and no focus (a week with only a rating in it).
    const json::Value& sent = body["focus"];
    if (body["key"].items().empty() && !body.has("proud") &&
        !(sent.is_object() && (sent.has("id") || sent.has("pointer")))) {
        return json::Value();
    }
    return body;
}

}  // namespace cs::coach_session
