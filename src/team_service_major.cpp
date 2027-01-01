// TeamService, part five: the Major (10 Nov 2026).
//
// When a League season ends, its best teams are seeded into a
// knockout bracket (include/csgo_project/major_rules.hpp has the rules
// and the arithmetic, and tools/major_rules_tests.cpp checks them). Then:
//
//   1. Each qualified team's captain (the owner or a manager) ticks the hours
//      the team can play on a calendar of the Major's days, on the launcher's
//      Major page. They have major_times_days (3) to do it.
//   2. As soon as both teams of a match are known and have given their times
//      (or the time to give them is up), the match is put at the earliest
//      time both are free for long enough, with enough notice and rest. No
//      shared time: the fallback time (19:00 UK) on the first day that fits,
//      which an admin can move.
//   3. major_readyup_minutes before the time, the match opens: each team
//      presses LEAGUE with five of its players and the queue pairs
//      the two of them (validate_team_queue -> major_queue_info_locked). The
//      lobby is called "major-<season>-<match>-..."; a best of 3 bans and
//      picks its maps, the better seed first.
//   4. The plugin's series_result moves the winner on. A team that never
//      queued by major_noshow_forfeit_minutes after the time loses; when
//      neither did, an admin decides -- nobody goes through on seed alone
//      (the lesson of the 10 Nov Weekly Cup). A lobby that falls through
//      before the match opens the match again for another go.
//   5. The final's result places everyone and pays the Major's prize table
//      (Admin -> Major) through the same ledger the season rewards use.
//
// The whole Major is one JSON document per season in the majors table, read
// and written under mutex_, the way the Weekly Cup keeps its cups.

#include "csgo_project/major_notice_text.hpp"
#include "csgo_project/match_due.hpp"
#include "csgo_project/team_service.hpp"

#include "csgo_project/missions.hpp"
#include "csgo_project/team_config.hpp"
#include "csgo_project/team_rewards.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <map>
#include <set>

namespace cs {

namespace {

constexpr long long kHour = 3600;
constexpr long long kDay = 86400;
// A Major lobby that ended (played) waits this long for its series result.
constexpr long long kMajorResultGraceSeconds = 10 * 60;
// Both teams queued but no lobby formed (no free server): more time, this often.
constexpr int kMajorMaxExtensions = 3;
constexpr long long kMajorExtensionSeconds = 15 * 60;
// Lobbies that fall through before the match (ready check, veto, server).
constexpr int kMajorMaxLobbyFails = 4;
// 10 Nov 2026 (round 2): "Playing now" with no lobby and nobody from either
// team on a game server for this long: the match is opened again.
constexpr long long kMajorOrphanSeconds = 10 * 60;
// How old matchmaking's view may be and still be believed.
constexpr long long kMajorLiveViewSeconds = 90;
// How far ahead a captain's ticked times may go, at most, past the final's day.
constexpr std::size_t kMajorMaxRanges = 400;

unsigned long long major_id_of(const json::Value& value)
{
    if (value.is_string()) {
        return std::strtoull(value.as_string().c_str(), nullptr, 10);
    }
    if (value.is_number()) {
        return static_cast<unsigned long long>(value.as_integer(0));
    }
    return 0;
}

// "Tue 28 Oct, 20:00 UK time" -- the notifications are text, so they carry
// the community's clock; the launcher shows each player their own time.
std::string major_uk_text(long long when)
{
    static const char* kDays[] = {"Thu", "Fri", "Sat", "Sun", "Mon", "Tue", "Wed"};
    static const char* kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    const long long local = when + mission_uk_offset(when);
    const long long days = local / 86400;
    const long long secondsOfDay = local % 86400;
    long long z = days + 719468;
    const long long era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned day = doy - (153 * mp + 2) / 5 + 1;
    const unsigned month = mp < 10 ? mp + 3 : mp - 9;
    char text[64];
    std::snprintf(text, sizeof(text), "%s %u %s, %02lld:%02lld UK time", kDays[((days % 7) + 7) % 7], day,
                  kMonths[month - 1], secondsOfDay / 3600, (secondsOfDay % 3600) / 60);
    return text;
}

json::Value ranges_json(const std::vector<major::Range>& ranges)
{
    json::Value list = json::Value::array();
    for (const major::Range& range : ranges) {
        json::Value entry = json::Value::object();
        entry.set("start", range.start);
        entry.set("end", range.end);
        list.push_back(std::move(entry));
    }
    return list;
}

std::vector<major::Range> ranges_from(const json::Value& list)
{
    std::vector<major::Range> out;
    for (const json::Value& entry : list.items()) {
        out.push_back(major::Range{entry["start"].as_integer(0), entry["end"].as_integer(0)});
    }
    return out;
}

bool major_open(const std::string& status)
{
    return status == "times" || status == "running";
}

}  // namespace

// ---------------------------------------------------------------------------
// Storage
// ---------------------------------------------------------------------------

// Writes a Major down to save it.
json::Value TeamService::major_to_json(const Major& major)
{
    json::Value root = json::Value::object();
    root.set("seasonId", std::to_string(major.seasonId));
    root.set("seasonName", major.seasonName);
    root.set("status", major.status);
    root.set("createdAt", major.createdAt);
    root.set("anchorAt", major.anchorAt);
    root.set("timesDeadline", major.timesDeadline);
    root.set("quarterBy", major.quarterBy);
    root.set("semiBy", major.semiBy);
    root.set("finalBy", major.finalBy);
    root.set("rounds", major.rounds);
    root.set("paid", major.paid);
    root.set("note", major.note);
    json::Value teams = json::Value::array();
    for (const MajorTeam& team : major.teams) {
        json::Value entry = json::Value::object();
        entry.set("seed", team.seed);
        entry.set("teamId", std::to_string(team.teamId));
        entry.set("name", team.name);
        entry.set("tag", team.tag);
        entry.set("times", ranges_json(team.times));
        entry.set("timesBy", std::to_string(team.timesBy));
        entry.set("timesAt", team.timesAt);
        entry.set("remindedTimes", team.remindedTimes);
        entry.set("out", team.out);
        entry.set("place", team.place);
        teams.push_back(std::move(entry));
    }
    root.set("teams", std::move(teams));
    json::Value matches = json::Value::array();
    for (const MajorMatch& match : major.matches) {
        json::Value entry = json::Value::object();
        entry.set("matchNo", match.matchNo);
        entry.set("round", match.round);
        entry.set("slot", match.slot);
        entry.set("seedA", match.seedA);
        entry.set("seedB", match.seedB);
        entry.set("bye", match.bye);
        entry.set("bestOf", match.bestOf);
        entry.set("status", match.status);
        entry.set("scheduledAt", match.scheduledAt);
        entry.set("fallback", match.fallback);
        entry.set("windowClosesAt", match.windowClosesAt);
        entry.set("presentA", match.presentA);
        entry.set("presentB", match.presentB);
        entry.set("reminders", match.reminders);
        entry.set("extensions", match.extensions);
        entry.set("lobbyFails", match.lobbyFails);
        entry.set("lobbyId", match.lobbyId);
        entry.set("lobbyEndedAt", match.lobbyEndedAt);
        entry.set("orphanSince", match.orphanSince);
        entry.set("winner", match.winner);
        entry.set("scoreA", match.scoreA);
        entry.set("scoreB", match.scoreB);
        entry.set("finishedAt", match.finishedAt);
        entry.set("note", match.note);
        matches.push_back(std::move(entry));
    }
    root.set("matches", std::move(matches));
    return root;
}

// Reads a saved Major back.
TeamService::Major TeamService::major_from_json(const json::Value& root)
{
    Major major;
    major.seasonId = major_id_of(root["seasonId"]);
    major.seasonName = root["seasonName"].as_string();
    major.status = root["status"].as_string_or("times");
    major.createdAt = root["createdAt"].as_integer(0);
    major.anchorAt = root["anchorAt"].as_integer(0);
    major.timesDeadline = root["timesDeadline"].as_integer(0);
    major.quarterBy = root["quarterBy"].as_integer(0);
    major.semiBy = root["semiBy"].as_integer(0);
    major.finalBy = root["finalBy"].as_integer(0);
    major.rounds = static_cast<int>(root["rounds"].as_integer(0));
    major.paid = root["paid"].as_bool(false);
    major.note = root["note"].as_string();
    for (const json::Value& entry : root["teams"].items()) {
        MajorTeam team;
        team.seed = static_cast<int>(entry["seed"].as_integer(0));
        team.teamId = major_id_of(entry["teamId"]);
        team.name = entry["name"].as_string();
        team.tag = entry["tag"].as_string();
        team.times = ranges_from(entry["times"]);
        team.timesBy = major_id_of(entry["timesBy"]);
        team.timesAt = entry["timesAt"].as_integer(0);
        team.remindedTimes = entry["remindedTimes"].as_bool(false);
        team.out = entry["out"].as_bool(false);
        team.place = static_cast<int>(entry["place"].as_integer(0));
        major.teams.push_back(std::move(team));
    }
    for (const json::Value& entry : root["matches"].items()) {
        MajorMatch match;
        match.matchNo = static_cast<int>(entry["matchNo"].as_integer(0));
        match.round = static_cast<int>(entry["round"].as_integer(1));
        match.slot = static_cast<int>(entry["slot"].as_integer(0));
        match.seedA = static_cast<int>(entry["seedA"].as_integer(0));
        match.seedB = static_cast<int>(entry["seedB"].as_integer(0));
        match.bye = entry["bye"].as_bool(false);
        match.bestOf = static_cast<int>(entry["bestOf"].as_integer(1));
        match.status = entry["status"].as_string_or("waiting");
        match.scheduledAt = entry["scheduledAt"].as_integer(0);
        match.fallback = entry["fallback"].as_bool(false);
        match.windowClosesAt = entry["windowClosesAt"].as_integer(0);
        match.presentA = entry["presentA"].as_integer(0);
        match.presentB = entry["presentB"].as_integer(0);
        match.reminders = static_cast<int>(entry["reminders"].as_integer(0));
        match.extensions = static_cast<int>(entry["extensions"].as_integer(0));
        match.lobbyFails = static_cast<int>(entry["lobbyFails"].as_integer(0));
        match.lobbyId = entry["lobbyId"].as_string();
        match.lobbyEndedAt = entry["lobbyEndedAt"].as_integer(0);
        match.orphanSince = entry["orphanSince"].as_integer(0);
        match.winner = static_cast<int>(entry["winner"].as_integer(0));
        match.scoreA = static_cast<int>(entry["scoreA"].as_integer(0));
        match.scoreB = static_cast<int>(entry["scoreB"].as_integer(0));
        match.finishedAt = entry["finishedAt"].as_integer(0);
        match.note = entry["note"].as_string();
        major.matches.push_back(std::move(match));
    }
    return major;
}

bool TeamService::load_major_locked(unsigned long long seasonId, Major& majorOut, bool& foundOut)
{
    std::string text;
    std::string status;
    if (!repository_.get_major(seasonId, text, status, foundOut)) {
        return false;
    }
    if (foundOut) {
        std::string parseError;
        majorOut = major_from_json(json::parse(text, parseError));
        majorOut.seasonId = seasonId;
        majorOut.status = status.empty() ? majorOut.status : status;
    }
    return true;
}

bool TeamService::save_major_locked(const Major& major, long long now)
{
    if (!repository_.save_major(major.seasonId, major.status, major_to_json(major).serialize(), now)) {
        log("Major " + std::to_string(major.seasonId) + " could not be saved: " + repository_.last_error());
        return false;
    }
    return true;
}

// The Major a player-facing read means: the newest one (any status).
bool TeamService::current_major_locked(Major& majorOut, bool& foundOut)
{
    unsigned long long seasonId = 0;
    std::string text;
    if (!repository_.latest_major(seasonId, text, foundOut)) {
        return false;
    }
    if (foundOut) {
        return load_major_locked(seasonId, majorOut, foundOut);
    }
    return true;
}

TeamService::MajorTeam* TeamService::major_team(Major& major, int seed)
{
    for (MajorTeam& team : major.teams) {
        if (team.seed == seed && seed != 0) return &team;
    }
    return nullptr;
}

const TeamService::MajorTeam* TeamService::major_team(const Major& major, int seed) const
{
    for (const MajorTeam& team : major.teams) {
        if (team.seed == seed && seed != 0) return &team;
    }
    return nullptr;
}

std::string TeamService::major_round_name(const Major& major, const MajorMatch& match) const
{
    const std::string key = major::round_key(match.round, major.rounds);
    if (key == "final") return "final";
    if (key == "semi") return "semi-final";
    if (key == "quarter") return "quarter-final";
    return "round " + std::to_string(match.round) + " match";
}

void TeamService::notify_major_match_locked(const Major& major, const MajorMatch& match, const std::string& kind,
                                            const std::string& title, const std::string& detail, long long now)
{
    for (const int seed : {match.seedA, match.seedB}) {
        if (const MajorTeam* team = major_team(major, seed)) {
            json::Value payload = json::Value::object();
            payload.set("seasonId", std::to_string(major.seasonId));
            payload.set("matchNo", match.matchNo);
            notify_team_locked(team->teamId, false, kind, title, detail, payload.serialize(), now);
        }
    }
}

// ---------------------------------------------------------------------------
// Making the Major
// ---------------------------------------------------------------------------

// Made at the season's end (or by an admin): seeds, bracket, notifications.
bool TeamService::create_major_locked(const TeamSeasonRow& season, long long now, Major& majorOut,
                                      std::string& errorOut)
{
    errorOut.clear();
    Config config;
    load_config_locked(config);
    std::vector<TeamSeasonPointsRow> rows;
    std::map<unsigned long long, int> ranks;
    if (!leaderboard_locked(config, season.seasonId, rows, ranks)) {
        errorOut = "The leaderboard could not be read: " + repository_.last_error();
        return false;
    }
    // Who qualifies: in leaderboard order, an active team with five or more
    // players and at least the matches the season's prizes ask for.
    const long long minMatches = config.i("team_reward_min_matches");
    std::vector<TeamSeasonPointsRow> qualified;
    for (const TeamSeasonPointsRow& row : rows) {
        if (row.disbandedAt != 0 || row.memberCount < 5 || row.matchesPlayed < minMatches) continue;
        TeamRow team;
        bool found = false;
        if (!repository_.get_team(row.teamId, team, found) || !found || team.disbanded()) continue;
        qualified.push_back(row);
    }
    Major major;
    major.seasonId = season.seasonId;
    major.seasonName = season.name;
    major.createdAt = now;
    // The days count from the season's end; a Major an admin makes later
    // counts from now, so no deadline is already in the past.
    major.anchorAt = now - season.endsAt < 6 * kHour && season.endsAt <= now ? season.endsAt : now;
    major.timesDeadline = major.anchorAt + config.i("major_times_days") * kDay;
    major.quarterBy = major.anchorAt + config.i("major_quarter_by_day") * kDay;
    major.semiBy = std::max(major.quarterBy, major.anchorAt + config.i("major_semi_by_day") * kDay);
    major.finalBy = std::max(major.semiBy, major.anchorAt + config.i("major_final_by_day") * kDay);

    const int playing = major::teams_that_play(static_cast<int>(qualified.size()));
    const long long minTeams = std::max<long long>(2, config.i("major_min_teams"));
    if (playing < minTeams) {
        major.status = "cancelled";
        major.note = "Only " + std::to_string(qualified.size()) + " team(s) qualified (five players and " +
                     std::to_string(minMatches) + " matches), so there is no Major this season.";
        bool created = false;
        if (!repository_.insert_major(season.seasonId, major.status, major_to_json(major).serialize(), now, created)) {
            errorOut = "The Major could not be saved: " + repository_.last_error();
            return false;
        }
        log("season '" + season.name + "': " + major.note);
        majorOut = major;
        if (!created) {
            errorOut = season.name + " already has a Major.";
            return false;
        }
        return true;
    }
    for (int i = 0; i < playing; ++i) {
        MajorTeam team;
        team.seed = i + 1;
        team.teamId = qualified[static_cast<std::size_t>(i)].teamId;
        team.name = qualified[static_cast<std::size_t>(i)].name;
        team.tag = qualified[static_cast<std::size_t>(i)].tag;
        major.teams.push_back(std::move(team));
    }
    int rounds = 0;
    const std::vector<major::Slot> slots = major::bracket(playing, rounds);
    major.rounds = rounds;
    int matchNo = 0;
    for (const major::Slot& slot : slots) {
        MajorMatch match;
        match.matchNo = ++matchNo;
        match.round = slot.round;
        match.slot = slot.slot;
        match.seedA = slot.seedA;
        match.seedB = slot.seedB;
        match.bestOf = major::best_of(slot.round, rounds);
        match.bye = slot.round == 1 && (slot.seedA == 0 || slot.seedB == 0);
        major.matches.push_back(match);
    }
    major.status = "times";
    for (MajorMatch& match : major.matches) {
        if (match.bye) {
            advance_major_locked(major, match, match.seedA != 0 ? match.seedA : match.seedB, 0, 0,
                                 "A bye into the next round.", now);
        }
    }
    bool created = false;
    if (!repository_.insert_major(season.seasonId, major.status, major_to_json(major).serialize(), now, created)) {
        errorOut = "The Major could not be saved: " + repository_.last_error();
        return false;
    }
    if (!created) {
        errorOut = season.name + " already has a Major.";
        return false;
    }
    repository_.set_season_major(season.seasonId, season.seasonId);
    for (const MajorTeam& team : major.teams) {
        notify_team_locked(team.teamId, false, "major_qualified", "Your team is in the " + season.name + " Major",
                           team.name + " is seed " + std::to_string(team.seed) + " of " +
                               std::to_string(major.teams.size()) + ". Your captain has until " +
                               major_uk_text(major.timesDeadline) +
                               " to tick the times you can play on the Major page. Matches are played from then until " +
                               major_uk_text(major.finalBy) + ".",
                           "{}", now);
    }
    log("Major for '" + season.name + "' made: " + std::to_string(major.teams.size()) + " teams, " +
        std::to_string(rounds) + " round(s); times due " + major_uk_text(major.timesDeadline));
    json::Value payload = json::Value::object();
    payload.set("seasonId", std::to_string(major.seasonId));
    broadcast_locked("major", payload);
    majorOut = major;
    return true;
}

// ---------------------------------------------------------------------------
// The bracket moving on
// ---------------------------------------------------------------------------

// A match of the Major is over: the winner goes on.
void TeamService::advance_major_locked(Major& major, MajorMatch& match, int winnerSeed, int scoreA, int scoreB,
                                       const std::string& note, long long now)
{
    match.status = "done";
    match.winner = winnerSeed;
    match.scoreA = scoreA;
    match.scoreB = scoreB;
    match.finishedAt = now;
    match.lobbyEndedAt = 0;
    if (!note.empty()) match.note = note;
    const int loserSeed = match.bye ? 0 : (match.seedA == winnerSeed ? match.seedB : match.seedA);

    // Places: the final's winner 1st and loser 2nd; semi-final losers 3rd and
    // 4th, quarter-final losers 5th to 8th, the better seed ahead each time
    // (the prize table pays one row per place, as Admin -> Major sets it).
    if (MajorTeam* loser = major_team(major, loserSeed)) {
        loser->out = true;
    }
    for (int round = 1; round <= major.rounds; ++round) {
        std::vector<int> losers;
        for (const MajorMatch& done : major.matches) {
            if (done.round != round || done.status != "done" || done.bye) continue;
            losers.push_back(done.seedA == done.winner ? done.seedB : done.seedA);
        }
        std::sort(losers.begin(), losers.end());
        const int fromFinal = major.rounds - round;
        const int firstPlace = fromFinal == 0 ? 2 : (1 << fromFinal) + 1;   // final 2, semi 3, quarter 5
        for (std::size_t i = 0; i < losers.size(); ++i) {
            if (MajorTeam* team = major_team(major, losers[i])) team->place = firstPlace + static_cast<int>(i);
        }
    }
    if (match.round == major.rounds) {
        if (MajorTeam* winner = major_team(major, winnerSeed)) {
            winner->place = 1;
            winner->out = true;
        }
        finish_major_locked(major, now);
        return;
    }
    for (MajorMatch& next : major.matches) {
        if (next.round != match.round + 1 || next.slot != match.slot / 2) continue;
        (match.slot % 2 == 0 ? next.seedA : next.seedB) = winnerSeed;
    }
}

// Ends the Major and pays its prizes.
void TeamService::finish_major_locked(Major& major, long long now)
{
    major.status = "finished";
    const MajorTeam* champion = nullptr;
    for (const MajorTeam& team : major.teams) {
        if (team.place == 1) champion = &team;
    }
    if (!major.paid) {
        TeamSeasonRow season;
        bool found = false;
        repository_.get_season(major.seasonId, season, found);
        if (found) {
            std::map<unsigned long long, int> placements;
            for (const MajorTeam& team : major.teams) {
                if (team.place > 0) placements[team.teamId] = team.place;
            }
            json::Value summary;
            std::string error;
            if (pay_rewards_locked(kTeamRewardKindMajor, season, placements, {}, 0, now, summary, error)) {
                major.paid = true;
                log("Major '" + major.seasonName + "' prizes: " + summary.serialize());
            } else {
                log("Major '" + major.seasonName + "' prizes NOT paid (Admin -> Major -> Pay out can run it): " +
                    error);
            }
        }
    }
    for (const MajorTeam& team : major.teams) {
        notify_team_locked(team.teamId, false, "major_finished", "The " + major.seasonName + " Major is over",
                           (champion != nullptr ? champion->name + " won it. " : std::string()) + team.name +
                               " finished " +
                               (team.place == 1   ? std::string("1st")
                                : team.place == 2 ? std::string("2nd")
                                : team.place == 3 ? std::string("3rd")
                                                  : std::to_string(team.place) + "th") +
                               ".",
                           "{}", now);
    }
    log("Major '" + major.seasonName + "' finished" + (champion != nullptr ? ": " + champion->name + " won" : ""));
}

// ---------------------------------------------------------------------------
// Finding a time
// ---------------------------------------------------------------------------

// Finds a time both teams can play and plans the match.
void TeamService::schedule_match_locked(Major& major, MajorMatch& match, const Config& config, long long now)
{
    MajorTeam* a = major_team(major, match.seedA);
    MajorTeam* b = major_team(major, match.seedB);
    if (a == nullptr || b == nullptr) return;
    const bool timesIn = (!a->times.empty() && !b->times.empty()) || now >= major.timesDeadline;
    if (!timesIn) return;

    // Not before the times are in, enough notice, and enough rest after
    // either team's last match.
    long long earliest = std::max(major.timesDeadline, now + config.i("major_min_notice_hours") * kHour);
    for (const MajorMatch& other : major.matches) {
        if (other.status != "done" || other.bye || &other == &match) continue;
        const bool shares = other.seedA == match.seedA || other.seedB == match.seedA ||
                            other.seedA == match.seedB || other.seedB == match.seedB;
        if (shares) earliest = std::max(earliest, other.finishedAt + config.i("major_rest_hours") * kHour);
    }
    const std::string key = major::round_key(match.round, major.rounds);
    const long long by = key == "final" ? major.finalBy : key == "semi" ? major.semiBy : major.quarterBy;
    const long long need =
        (match.bestOf >= 3 ? config.i("major_slot_hours_bo3") : config.i("major_min_slot_hours")) * kHour;
    const long long slot = major::first_slot(major::overlap(a->times, b->times), earliest, by - need, need);
    if (slot >= 0) {
        match.scheduledAt = slot;
        match.fallback = false;
        match.note = "Set where both teams are free.";
    } else {
        int hour = 19;
        int minute = 0;
        major::parse_clock(config.s("major_fallback_slot"), hour, minute);
        match.scheduledAt = major::next_uk_time(earliest, hour, minute);
        match.fallback = true;
        match.note = (a->times.empty() || b->times.empty())
                         ? std::string("A team gave no times, so the usual time was used. An admin can move it.")
                         : std::string("The two teams are never free together, so the usual time was used. "
                                       "An admin can move it.");
        log("Major '" + major.seasonName + "' match " + std::to_string(match.matchNo) + ": no shared time, set to " +
            major_uk_text(match.scheduledAt));
    }
    match.status = "scheduled";
    match.windowClosesAt = match.scheduledAt + config.i("major_noshow_forfeit_minutes") * 60;
    match.presentA = 0;
    match.presentB = 0;
    match.extensions = 0;
    // Too close for the day-before reminder: count it as sent.
    match.reminders = match.scheduledAt - now <= kDay ? 1 : 0;
    notify_major_match_locked(major, match, "major_scheduled",
                              "Major " + major_round_name(major, match) + ": " + major_uk_text(match.scheduledAt),
                              major_notice::scheduled_detail(a->name, b->name, match.bestOf,
                                                             config.i("major_readyup_minutes"),
                                                             config.i("major_noshow_forfeit_minutes")),
                              now);
    log("Major '" + major.seasonName + "' match " + std::to_string(match.matchNo) + " (" + a->name + " vs " +
        b->name + ") set for " + major_uk_text(match.scheduledAt));
}

// ---------------------------------------------------------------------------
// The clock
// ---------------------------------------------------------------------------

// Times, reminders, windows, no-shows, results that never came.
void TeamService::maintain_majors_locked(long long now)
{
    std::vector<std::pair<unsigned long long, std::string>> open;
    if (!repository_.list_open_majors(open) || open.empty()) {
        return;
    }
    Config config;
    load_config_locked(config);
    for (const auto& entry : open) {
        std::string parseError;
        Major major = major_from_json(json::parse(entry.second, parseError));
        major.seasonId = entry.first;
        const std::string before = major_to_json(major).serialize();
        maintain_major_locked(major, config, now);
        if (major_to_json(major).serialize() != before) {
            save_major_locked(major, now);
            json::Value payload = json::Value::object();
            payload.set("seasonId", std::to_string(major.seasonId));
            broadcast_locked("major", payload);
        }
    }
}

bool TeamService::maintain_major_locked(Major& major, const Config& config, long long now)
{
    if (!major_open(major.status)) return false;

    // A day before the times are due: a nudge to captains who have not ticked any.
    if (major.status == "times" && now >= major.timesDeadline - kDay && now < major.timesDeadline) {
        for (MajorTeam& team : major.teams) {
            if (!team.times.empty() || team.remindedTimes) continue;
            team.remindedTimes = true;
            notify_team_locked(team.teamId, true, "major_times", "Tick your Major times",
                               "Your team has not said when it can play in the " + major.seasonName +
                                   " Major. Tick your times on the Major page before " +
                                   major_uk_text(major.timesDeadline) + ", or your matches get the usual time.",
                               "{}", now);
        }
    }
    if (major.status == "times" && now >= major.timesDeadline) {
        major.status = "running";
    }

    const long long readyUp = config.i("major_readyup_minutes") * 60;
    for (MajorMatch& match : major.matches) {
        if (match.status == "waiting" && !match.bye && match.seedA != 0 && match.seedB != 0) {
            schedule_match_locked(major, match, config, now);
        }
        if (match.status == "scheduled") {
            const MajorTeam* a = major_team(major, match.seedA);
            const MajorTeam* b = major_team(major, match.seedB);
            const std::string names = (a ? a->name : std::string("?")) + " vs " + (b ? b->name : std::string("?"));
            if ((match.reminders & 1) == 0 && now >= match.scheduledAt - kDay) {
                match.reminders |= 1;
                notify_major_match_locked(major, match, "major_reminder",
                                          "Major " + major_round_name(major, match) + " tomorrow",
                                          names + " at " + major_uk_text(match.scheduledAt) + ".", now);
            }
            if ((match.reminders & 2) == 0 && now >= match.scheduledAt - kHour) {
                match.reminders |= 3;
                notify_major_match_locked(major, match, "major_reminder",
                                          "Major " + major_round_name(major, match) + " in an hour",
                                          names + " at " + major_uk_text(match.scheduledAt) +
                                              ". Get your five players together.",
                                          now);
            }
            if ((match.reminders & 4) == 0 && now >= match.scheduledAt - readyUp) {
                match.reminders |= 7;
                notify_major_match_locked(major, match, "major_open",
                                          "Your Major " + major_round_name(major, match) + " is open",
                                          major_notice::open_detail(names, major_uk_text(match.windowClosesAt)),
                                          now);
            }
            // 10 Nov 2026 (round 2): a team that pressed LEAGUE before
            // the match opened is still searching as a plain league team. Once
            // the match is open it counts as here, and its search is switched
            // over to the Major match (the tick sends that to matchmaking).
            const bool liveViewFresh = majorLiveAt_ > 0 && now - majorLiveAt_ <= kMajorLiveViewSeconds;
            if (liveViewFresh && now >= match.scheduledAt - readyUp && now < match.windowClosesAt && a != nullptr &&
                b != nullptr) {
                const std::string key = std::to_string(major.seasonId) + "-" + std::to_string(match.matchNo);
                for (int side = 0; side < 2; ++side) {
                    const MajorTeam* team = side == 0 ? a : b;
                    const MajorTeam* other = side == 0 ? b : a;
                    const std::string teamId = std::to_string(team->teamId);
                    for (const auto& searching : majorLive_.searchingTeams) {
                        if (searching.first != teamId) continue;
                        long long& present = side == 0 ? match.presentA : match.presentB;
                        if (present == 0) {
                            log("Major '" + major.seasonName + "' match " + std::to_string(match.matchNo) + ": " +
                                team->name + " was already searching, so it counts as here");
                        }
                        present = now;
                        if (searching.second != key) {
                            MajorRetag retag;
                            retag.teamId = teamId;
                            retag.opponentTeamId = std::to_string(other->teamId);
                            retag.majorKey = key;
                            retag.bestOf = match.bestOf;
                            retag.seed = side == 0 ? match.seedA : match.seedB;
                            pendingMajorRetags_.push_back(std::move(retag));
                        }
                        break;
                    }
                }
            }
            if (now >= match.windowClosesAt) {
                const bool hereA = match.presentA != 0;
                const bool hereB = match.presentB != 0;
                if (hereA != hereB) {
                    const int winner = hereA ? match.seedA : match.seedB;
                    const MajorTeam* absent = major_team(major, hereA ? match.seedB : match.seedA);
                    const int wins = match.bestOf / 2 + 1;
                    advance_major_locked(major, match, winner, hereA ? wins : 0, hereA ? 0 : wins,
                                         (absent != nullptr ? absent->name : std::string("A team")) +
                                             " never queued for the match, so it was lost by forfeit.",
                                         now);
                    log("Major '" + major.seasonName + "' match " + std::to_string(match.matchNo) +
                        " won by forfeit by seed " + std::to_string(winner));
                } else if (!hereA) {
                    match.status = "stuck";
                    match.note = "Neither team queued for the match. An admin needs to set the winner or a new time.";
                    log("Major '" + major.seasonName + "' match " + std::to_string(match.matchNo) +
                        " is stuck: neither team queued");
                } else if (match.extensions < kMajorMaxExtensions) {
                    // Both queued and no lobby came of it (no free server, most likely).
                    match.extensions += 1;
                    match.windowClosesAt = now + kMajorExtensionSeconds;
                    match.note = "Both teams queued but the match has not started yet: keep searching.";
                } else {
                    match.status = "stuck";
                    match.note = "Both teams queued but the match never started. An admin needs to set a new time.";
                    log("Major '" + major.seasonName + "' match " + std::to_string(match.matchNo) +
                        " is stuck: both teams queued, no lobby");
                }
            }
        }
        if (match.status == "live" && match.lobbyEndedAt > 0 && now - match.lobbyEndedAt > kMajorResultGraceSeconds) {
            match.status = "stuck";
            match.note = "The match ended but its result never reached the host. An admin needs to set the winner.";
            log("Major '" + major.seasonName + "' match " + std::to_string(match.matchNo) + " is stuck: no result");
        }
        // 10 Nov 2026 (round 2): "Playing now" with nothing behind it. This
        // happens after a host restart mid-match (the lobby is gone) or when a
        // ready check falls through a moment after the lobby forms (the "fell
        // through" message can arrive before the "live" one and is ignored).
        // After kMajorOrphanSeconds with no lobby here and nobody from either
        // team on a game server, the match is opened again (nothing about the
        // result is decided: both teams keep counting as here) and the admins
        // are told. Never when the lobby ended (a result is on its way), when
        // a result is in, or when the game servers could not be checked.
        if (match.status == "live" && match.lobbyEndedAt == 0 && match.winner == 0 && match.finishedAt == 0) {
            if (major_match_has_game_locked(major, match, now)) {
                match.orphanSince = 0;
            } else if (match.orphanSince == 0) {
                match.orphanSince = now;
            } else if (now - match.orphanSince >= kMajorOrphanSeconds) {
                const MajorTeam* a = major_team(major, match.seedA);
                const MajorTeam* b = major_team(major, match.seedB);
                const std::string names = (a ? a->name : std::string("?")) + " vs " + (b ? b->name : std::string("?"));
                const long long minutes = (now - match.orphanSince) / 60;
                match.status = "scheduled";
                match.orphanSince = 0;
                match.extensions = 0;
                match.windowClosesAt =
                    std::max(match.windowClosesAt, now + config.i("major_noshow_forfeit_minutes") * 60);
                match.note = major_notice::open_again_note(major_uk_text(match.windowClosesAt));
                notify_major_match_locked(major, match, "major_open", "Your Major match is open again",
                                          major_notice::open_again_detail(names, major_uk_text(match.windowClosesAt)),
                                          now);
                notify_major_admins_locked(
                    "Major match " + std::to_string(match.matchNo) + " was opened again",
                    names + " (" + major.seasonName + " Major) showed Playing now for " + std::to_string(minutes) +
                        " minutes with no lobby and nobody from either team on a game server, so the host opened it "
                        "again for the teams to ready up. No result was decided. Check the Major page; use Set time "
                        "or Team won if it needs more.",
                    now);
                log("Major '" + major.seasonName + "' match " + std::to_string(match.matchNo) +
                    " showed live with no game behind it for " + std::to_string(minutes) +
                    " minutes: opened again, admins told (lobby was '" + match.lobbyId + "')");
            }
        } else if (match.orphanSince != 0) {
            match.orphanSince = 0;
        }
    }
    return true;
}

bool TeamService::major_match_has_game_locked(const Major& major, const MajorMatch& match, long long now)
{
    // Without a fresh look at matchmaking nothing can be proved: assume a game.
    if (majorLiveAt_ <= 0 || now - majorLiveAt_ > kMajorLiveViewSeconds) {
        return true;
    }
    // Its own lobby, or any newer lobby for the same Major match.
    const std::string prefix = "major-" + std::to_string(major.seasonId) + "-" + std::to_string(match.matchNo) + "-";
    for (const std::string& lobbyId : majorLive_.majorLobbyIds) {
        if (lobbyId == match.lobbyId || lobbyId.rfind(prefix, 0) == 0) {
            return true;
        }
    }
    // A game server still playing it (a host restart forgets the lobby, not the
    // match): anyone from either team on a game server counts.
    if (!majorLive_.serversChecked) {
        return true;
    }
    const std::set<std::string> onServers(majorLive_.onServers.begin(), majorLive_.onServers.end());
    for (int seed : {match.seedA, match.seedB}) {
        const MajorTeam* team = major_team(major, seed);
        if (team == nullptr) continue;
        std::vector<TeamMemberRow> members;
        if (!repository_.list_members(team->teamId, members)) {
            return true;  // the roster could not be read: assume a game
        }
        for (const TeamMemberRow& member : members) {
            if (onServers.count(std::to_string(member.steamId)) != 0) {
                return true;
            }
        }
    }
    return false;
}

void TeamService::notify_major_admins_locked(const std::string& title, const std::string& detail, long long now)
{
    // The admins who run the Major: the same ones the Major page treats as admins.
    std::vector<DbRow> rows;
    if (!repository_.database().query("SELECT steam_id FROM admin_whitelist WHERE can_spawn_items = 1", {}, rows)) {
        log("Major: the admins could not be told (" + repository_.database().last_error() + "): " + title);
        return;
    }
    for (const DbRow& row : rows) {
        if (row.columns.empty() || !row.columns[0]) continue;
        notify_locked(std::strtoull(row.columns[0]->c_str(), nullptr, 10), "major_admin", title, detail, "{}", now);
    }
}

// ---------------------------------------------------------------------------
// The queue, the lobby and the result
// ---------------------------------------------------------------------------

// This team's Major match that is open right now, without marking anybody
// present.
bool TeamService::major_match_open_locked(unsigned long long teamId, long long now)
{
    Major major;
    bool found = false;
    if (!current_major_locked(major, found) || !found || !major_open(major.status)) {
        return false;
    }
    Config config;
    load_config_locked(config);
    const long long readyUp = config.i("major_readyup_minutes") * 60;
    for (const MajorMatch& match : major.matches) {
        if (match.status != "scheduled" && match.status != "live") continue;
        if (now < match.scheduledAt - readyUp || now >= match.windowClosesAt) continue;
        const MajorTeam* a = major_team(major, match.seedA);
        const MajorTeam* b = major_team(major, match.seedB);
        if (a != nullptr && b != nullptr && (a->teamId == teamId || b->teamId == teamId)) {
            return true;
        }
    }
    return false;
}

// Does this player have a planned match soon? Then they can't search for
// another.
std::string TeamService::match_due(unsigned long long steamId, long long now, long long withinSeconds)
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::string error;
    TeamMemberRow me;
    bool onTeam = false;
    // What cannot be read is not held against the player.
    if (withinSeconds <= 0 || !repository_.ensure_connected(error) || !repository_.membership_of(steamId, me, onTeam) ||
        !onTeam) {
        return std::string();
    }
    const std::string after = " You can duel again after it.";
    Major major;
    bool found = false;
    if (current_major_locked(major, found) && found && major_open(major.status)) {
        for (const MajorMatch& match : major.matches) {
            if (match.status != "scheduled" && match.status != "live") continue;
            const MajorTeam* a = major_team(major, match.seedA);
            const MajorTeam* b = major_team(major, match.seedB);
            if ((a == nullptr || a->teamId != me.teamId) && (b == nullptr || b->teamId != me.teamId)) continue;
            if (match_due::league_is_due(match.scheduledAt, match.windowClosesAt, match.status == "live", now,
                                         withinSeconds)) {
                return "Your team has a Major match at " + major_uk_text(match.scheduledAt) + "." + after;
            }
        }
    }
    // Booked League matches went on 24 Dec 2026, so a Major match is the only one.
    return std::string();
}

// The open Major match this team should be paired for right now, if any.
bool TeamService::major_queue_info_locked(unsigned long long teamId, long long now, TeamQueueInfo& infoOut)
{
    Major major;
    bool found = false;
    if (!current_major_locked(major, found) || !found || !major_open(major.status)) {
        return false;
    }
    Config config;
    load_config_locked(config);
    const long long readyUp = config.i("major_readyup_minutes") * 60;
    for (MajorMatch& match : major.matches) {
        if (match.status != "scheduled" && match.status != "live") continue;
        if (now < match.scheduledAt - readyUp || now >= match.windowClosesAt) continue;
        const MajorTeam* a = major_team(major, match.seedA);
        const MajorTeam* b = major_team(major, match.seedB);
        if (a == nullptr || b == nullptr) continue;
        if (a->teamId != teamId && b->teamId != teamId) continue;
        const bool isA = a->teamId == teamId;
        infoOut.challengeTeamId = std::to_string(isA ? b->teamId : a->teamId);
        infoOut.majorKey = std::to_string(major.seasonId) + "-" + std::to_string(match.matchNo);
        infoOut.majorBestOf = match.bestOf;
        infoOut.majorSeed = isA ? match.seedA : match.seedB;
        long long& present = isA ? match.presentA : match.presentB;
        if (present == 0) {
            log("Major '" + major.seasonName + "' match " + std::to_string(match.matchNo) + ": " +
                (isA ? a->name : b->name) + " queued");
        }
        present = now;
        save_major_locked(major, now);
        return true;
    }
    return false;
}

void TeamService::on_major_lobby_ended(const std::string& lobbyId, const std::string& state,
                                       const std::string& reason)
{
    // "major-<season>-<match>-..."
    unsigned long long seasonId = 0;
    int matchNo = 0;
    if (std::sscanf(lobbyId.c_str(), "major-%llu-%d-", &seasonId, &matchNo) != 2) {
        return;
    }
    BroadcastLock lock(*this);
    std::string error;
    if (!repository_.ensure_connected(error)) {
        log("Major lobby " + lobbyId + " ended (" + state + ") but the database is unavailable: " + error);
        return;
    }
    Major major;
    bool found = false;
    if (!load_major_locked(seasonId, major, found) || !found) return;
    const long long now = static_cast<long long>(std::time(nullptr));
    Config config;
    load_config_locked(config);
    for (MajorMatch& match : major.matches) {
        if (match.matchNo != matchNo || match.lobbyId != lobbyId || match.status != "live") continue;
        if (state == "ended") {
            match.lobbyEndedAt = now;   // the series result is on its way
        } else {
            match.lobbyFails += 1;
            if (match.lobbyFails >= kMajorMaxLobbyFails) {
                match.status = "stuck";
                match.note = "The match fell through " + std::to_string(match.lobbyFails) +
                             " times before it started (" + reason + "). An admin needs to set a new time.";
            } else {
                match.status = "scheduled";
                match.windowClosesAt =
                    std::max(match.windowClosesAt, now + config.i("major_noshow_forfeit_minutes") * 60);
                match.note = major_notice::fell_through_note(reason);
                notify_major_match_locked(major, match, "major_open", "Your Major match did not start",
                                          major_notice::fell_through_detail(reason, major_uk_text(match.windowClosesAt)),
                                          now);
            }
            log("Major lobby " + lobbyId + " " + state + ": " + reason);
        }
        save_major_locked(major, now);
        json::Value payload = json::Value::object();
        payload.set("seasonId", std::to_string(major.seasonId));
        broadcast_locked("major", payload);
        return;
    }
}

// The plugin's series_result for a Major lobby ("major-..."): moves the bracket
// on. False when it could not be saved (it is then sent again; a repeat changes
// nothing).
bool TeamService::on_major_series_result(const EloSeriesResult& result)
{
    unsigned long long seasonId = 0;
    int matchNo = 0;
    if (std::sscanf(result.matchId.c_str(), "major-%llu-%d-", &seasonId, &matchNo) != 2) {
        return true;
    }
    BroadcastLock lock(*this);
    std::string error;
    if (!repository_.ensure_connected(error)) {
        log("Major series " + result.matchId + " could not be stored yet: " + error);
        return false;
    }
    Major major;
    bool found = false;
    if (!load_major_locked(seasonId, major, found)) {
        log("Major series " + result.matchId + " could not be stored yet: " + repository_.last_error());
        return false;
    }
    if (!found) return true;
    const long long now = static_cast<long long>(std::time(nullptr));
    for (MajorMatch& match : major.matches) {
        if (match.matchNo != matchNo || match.status == "done") continue;
        if (match.lobbyId != result.matchId) {
            log("Major series " + result.matchId + " ignored: match " + std::to_string(matchNo) + " is on lobby '" +
                match.lobbyId + "'");
            return true;
        }
        // Which team was lobby team 1: the team lobby record says.
        TeamLobbyRow lobby;
        bool lobbyFound = false;
        if (!repository_.get_lobby(result.matchId, lobby, lobbyFound)) {
            // Guessing here could put the losing team through.
            log("Major series " + result.matchId + " could not be stored yet: " + repository_.last_error());
            return false;
        }
        const MajorTeam* a = major_team(major, match.seedA);
        const bool aIsTeam1 = !lobbyFound || a == nullptr || lobby.teamAId == a->teamId;
        if (result.winner < 0) {
            match.status = "stuck";
            match.note = "The match ended with no winner. An admin needs to set the winner.";
        } else {
            const int team1Seed = aIsTeam1 ? match.seedA : match.seedB;
            const int team2Seed = aIsTeam1 ? match.seedB : match.seedA;
            const int winner = result.winner == 0 ? team1Seed : team2Seed;
            const int scoreA = aIsTeam1 ? result.seriesScore[0] : result.seriesScore[1];
            const int scoreB = aIsTeam1 ? result.seriesScore[1] : result.seriesScore[0];
            advance_major_locked(major, match, winner, scoreA, scoreB,
                                 result.forfeit ? std::string("Won by forfeit.") : std::string(), now);
            const MajorTeam* w = major_team(major, winner);
            const MajorTeam* ta = major_team(major, match.seedA);
            const MajorTeam* tb = major_team(major, match.seedB);
            if (w != nullptr && ta != nullptr && tb != nullptr) {
                notify_major_match_locked(major, match, "major_result",
                                          "Major " + major_round_name(major, match) + ": " + w->name + " win",
                                          ta->name + " " + std::to_string(scoreA) + " - " + std::to_string(scoreB) +
                                              " " + tb->name + ".",
                                          now);
            }
            log("Major '" + major.seasonName + "' match " + std::to_string(matchNo) + " won by seed " +
                std::to_string(winner) + " " + std::to_string(scoreA) + "-" + std::to_string(scoreB));
        }
        const bool saved = save_major_locked(major, now);
        json::Value payload = json::Value::object();
        payload.set("seasonId", std::to_string(major.seasonId));
        broadcast_locked("major", payload);
        return saved;
    }
    return true;
}

// ---------------------------------------------------------------------------
// major_state: the Major page. {seasonId?} -> the newest Major (or that one).
// ---------------------------------------------------------------------------

// Request: how does the Major stand.
TeamHttpReply TeamService::act_major_state(const Caller& caller)
{
    Major major;
    bool found = false;
    const unsigned long long wanted = major_id_of(caller.params["seasonId"]);
    if (!(wanted != 0 ? load_major_locked(wanted, major, found) : current_major_locked(major, found))) {
        return fail(503, "The Major could not be read: " + repository_.last_error());
    }
    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    const bool captain = onTeam && (me.role == "owner" || me.role == "manager");
    const long long readyUp = caller.config.i("major_readyup_minutes") * 60;

    json::Value result = json::Value::object();
    result.set("now", caller.now);
    result.set("found", found);
    result.set("readyUpMinutes", caller.config.i("major_readyup_minutes"));
    result.set("forfeitMinutes", caller.config.i("major_noshow_forfeit_minutes"));
    result.set("timesDays", caller.config.i("major_times_days"));
    result.set("finalByDay", caller.config.i("major_final_by_day"));
    if (!found) {
        json::Value viewer = json::Value::object();
        viewer.set("seed", 0);
        viewer.set("canEditTimes", false);
        viewer.set("isAdmin", caller.admin.isAdmin && caller.admin.spawnItems);
        result.set("viewer", std::move(viewer));
        return ok(std::move(result));
    }
    json::Value root = major_to_json(major);
    int mySeed = 0;
    // Other teams' ticked times stay with them (and the admins).
    json::Value teams = json::Value::array();
    for (const MajorTeam& team : major.teams) {
        const bool mine = onTeam && team.teamId == me.teamId;
        if (mine) mySeed = team.seed;
        json::Value entry = json::Value::object();
        entry.set("seed", team.seed);
        entry.set("teamId", std::to_string(team.teamId));
        entry.set("name", team.name);
        entry.set("tag", team.tag);
        entry.set("timesGiven", !team.times.empty());
        entry.set("timesAt", team.timesAt);
        entry.set("out", team.out);
        entry.set("place", team.place);
        if (mine || caller.admin.isAdmin) {
            entry.set("times", ranges_json(team.times));
        }
        teams.push_back(std::move(entry));
    }
    root.set("teams", std::move(teams));
    json::Value matches = json::Value::array();
    for (const MajorMatch& match : major.matches) {
        json::Value entry = json::Value::object();
        entry.set("matchNo", match.matchNo);
        entry.set("round", match.round);
        entry.set("roundKey", major::round_key(match.round, major.rounds));
        entry.set("slot", match.slot);
        entry.set("seedA", match.seedA);
        entry.set("seedB", match.seedB);
        entry.set("bye", match.bye);
        entry.set("bestOf", match.bestOf);
        entry.set("status", match.status);
        entry.set("scheduledAt", match.scheduledAt);
        entry.set("fallback", match.fallback);
        entry.set("windowOpensAt", match.scheduledAt > 0 ? match.scheduledAt - readyUp : 0);
        entry.set("windowClosesAt", match.windowClosesAt);
        entry.set("open", (match.status == "scheduled" || match.status == "live") &&
                              caller.now >= match.scheduledAt - readyUp && caller.now < match.windowClosesAt);
        entry.set("queuedA", match.presentA != 0);
        entry.set("queuedB", match.presentB != 0);
        entry.set("winner", match.winner);
        entry.set("scoreA", match.scoreA);
        entry.set("scoreB", match.scoreB);
        entry.set("finishedAt", match.finishedAt);
        entry.set("note", match.note);
        matches.push_back(std::move(entry));
    }
    root.set("matches", std::move(matches));
    result.set("major", std::move(root));
    json::Value viewer = json::Value::object();
    viewer.set("seed", mySeed);
    const MajorTeam* myTeam = major_team(major, mySeed);
    viewer.set("canEditTimes", captain && myTeam != nullptr && !myTeam->out && major_open(major.status));
    viewer.set("isAdmin", caller.admin.isAdmin && caller.admin.spawnItems);
    result.set("viewer", std::move(viewer));
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// major_times_set: {ranges: [{start, end}]} -- the captain's ticked hours.
// ---------------------------------------------------------------------------

// Request: the times a team can play in the Major.
TeamHttpReply TeamService::act_major_times_set(const Caller& caller)
{
    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    if (!onTeam || (me.role != "owner" && me.role != "manager")) {
        return fail(403, "Only your team's owner or a manager can give the Major times.");
    }
    Major major;
    bool found = false;
    if (!current_major_locked(major, found)) {
        return fail(503, "The Major could not be read: " + repository_.last_error());
    }
    if (!found || !major_open(major.status)) {
        return fail(409, "There is no Major on right now.");
    }
    MajorTeam* team = nullptr;
    for (MajorTeam& candidate : major.teams) {
        if (candidate.teamId == me.teamId) team = &candidate;
    }
    if (team == nullptr) {
        return fail(403, "Your team is not in this Major.");
    }
    if (team->out) {
        return fail(409, "Your team is out of the Major.");
    }
    const json::Value& list = caller.params["ranges"];
    if (!list.is_array() || list.size() > kMajorMaxRanges) {
        return fail(400, "Send the times as a list of {start, end}.");
    }
    std::vector<major::Range> ranges;
    for (const json::Value& entry : list.items()) {
        major::Range range{entry["start"].as_integer(0), entry["end"].as_integer(0)};
        // Only the Major's days count.
        range.start = std::max(range.start, major.timesDeadline);
        range.end = std::min(range.end, major.finalBy);
        if (range.end > range.start) ranges.push_back(range);
    }
    team->times = major::merge(ranges);
    team->timesBy = caller.steamId;
    team->timesAt = caller.now;
    if (!save_major_locked(major, caller.now)) {
        return fail(503, "The times could not be saved: " + repository_.last_error());
    }
    long long hours = 0;
    for (const major::Range& range : team->times) hours += (range.end - range.start) / kHour;
    log("Major '" + major.seasonName + "': " + team->name + " gave " + std::to_string(hours) + " hour(s)");
    json::Value payload = json::Value::object();
    payload.set("seasonId", std::to_string(major.seasonId));
    broadcast_locked("major", payload);
    json::Value result = json::Value::object();
    result.set("hours", hours);
    result.set("message", hours == 0 ? std::string("Times cleared.") : std::string("Times saved."));
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// admin_major_action: {action, ...}
//   create      {seasonId?}       the Major of a finished season (the newest without one)
//   cancel      {reason?}
//   set_time    {matchNo, at}     a new time for a match (any match not done)
//   set_winner  {matchNo, seed}
// ---------------------------------------------------------------------------

// Staff request: change the Major by hand.
TeamHttpReply TeamService::act_admin_major_action(const Caller& caller)
{
    const std::string what = caller.params["action"].as_string();
    if (what == "create") {
        unsigned long long seasonId = major_id_of(caller.params["seasonId"]);
        TeamSeasonRow season;
        bool found = false;
        if (seasonId == 0) {
            std::vector<TeamSeasonRow> seasons;
            repository_.list_seasons(seasons);
            for (const TeamSeasonRow& candidate : seasons) {
                if (candidate.status != "finished") continue;
                std::string text, status;
                bool has = false;
                repository_.get_major(candidate.seasonId, text, status, has);
                if (has) continue;
                if (!found || candidate.endsAt > season.endsAt) {
                    season = candidate;
                    found = true;
                }
            }
            if (!found) return fail(404, "Every finished season already has a Major (or none has finished).");
        } else if (!repository_.get_season(seasonId, season, found) || !found) {
            return fail(404, "That team season does not exist.");
        }
        if (season.status != "finished") {
            return fail(409, season.name + " has not finished. The Major is made from the final leaderboard.");
        }
        // 20 Dec 2026: an old season's Major is called off for good.
        if (old_league_season_locked(caller.config, season)) {
            return fail(409, "There is no Major for " + season.name + ": it was a season of the old league. The prize "
                                 "pool goes on to the new league's first Major.");
        }
        // 24 Dec 2026: not from a table that can still change.
        {
            const auto mark = caller.config.values.find(league_close_key(season.seasonId));
            if (countingSeasons_.count(season.seasonId) != 0 ||
                (mark != caller.config.values.end() && mark->second == "counting")) {
                return fail(409, season.name + "'s last matches are still being counted; its Major is made by itself "
                                 "when they are, at the latest 4 hours after it ended.");
            }
        }
        Major major;
        std::string error;
        if (!create_major_locked(season, caller.now, major, error)) {
            return fail(409, error);
        }
        repository_.audit_admin_action(caller.steamId, "team_major_create", 0, "season=" + std::to_string(season.seasonId));
        json::Value result = json::Value::object();
        result.set("message", major.status == "cancelled"
                                  ? major.note
                                  : "The " + season.name + " Major is made with " + std::to_string(major.teams.size()) +
                                        " teams. Captains have until " + major_uk_text(major.timesDeadline) +
                                        " to give their times.");
        return ok(std::move(result));
    }

    Major major;
    bool found = false;
    if (!current_major_locked(major, found) || !found) {
        return fail(404, "There is no Major.");
    }
    if (!major_open(major.status)) {
        return fail(409, "The " + major.seasonName + " Major is already over.");
    }
    std::string message;
    if (what == "cancel") {
        major.status = "cancelled";
        major.note = caller.params["reason"].as_string_or("An admin called the Major off.");
        for (const MajorTeam& team : major.teams) {
            notify_team_locked(team.teamId, false, "major_cancelled", "The " + major.seasonName + " Major is off",
                               major.note, "{}", caller.now);
        }
        message = "The Major is called off.";
    } else if (what == "set_time" || what == "set_winner") {
        const int matchNo = static_cast<int>(caller.params["matchNo"].as_integer(0));
        MajorMatch* match = nullptr;
        for (MajorMatch& candidate : major.matches) {
            if (candidate.matchNo == matchNo) match = &candidate;
        }
        if (match == nullptr) return fail(404, "There is no such match.");
        if (match->status == "done") return fail(409, "That match is already decided.");
        if (match->seedA == 0 || match->seedB == 0) return fail(409, "Both teams of that match are not known yet.");
        if (what == "set_time") {
            // 10 Nov 2026 (round 2): not while it is being played. A match
            // stuck on Playing now with no game is opened again by the host
            // after 10 minutes; Team won still works at any time.
            if (match->status == "live") {
                return fail(409, "Match " + std::to_string(matchNo) +
                                     " is being played right now, so its time cannot be changed. Set a new time "
                                     "after it ends. If it shows Playing now but nobody is playing, the host opens "
                                     "it again by itself within about 10 minutes.");
            }
            const long long at = caller.params["at"].as_integer(0);
            if (at < caller.now - 60 || at > caller.now + 60 * kDay) {
                return fail(400, "Pick a time from now to 60 days ahead.");
            }
            match->scheduledAt = at;
            match->fallback = false;
            match->status = "scheduled";
            match->windowClosesAt = at + caller.config.i("major_noshow_forfeit_minutes") * 60;
            match->presentA = 0;
            match->presentB = 0;
            match->extensions = 0;
            match->lobbyFails = 0;
            match->lobbyEndedAt = 0;
            match->reminders = at - caller.now <= kDay ? 1 : 0;
            match->note = "Time set by an admin.";
            const MajorTeam* a = major_team(major, match->seedA);
            const MajorTeam* b = major_team(major, match->seedB);
            notify_major_match_locked(major, *match, "major_scheduled",
                                      "Major " + major_round_name(major, *match) + " moved to " + major_uk_text(at),
                                      (a ? a->name : std::string("?")) + " vs " + (b ? b->name : std::string("?")) +
                                          ". An admin set the new time.",
                                      caller.now);
            message = "Match " + std::to_string(matchNo) + " is set for " + major_uk_text(at) + ".";
        } else {
            const int seed = static_cast<int>(caller.params["seed"].as_integer(0));
            if (seed != match->seedA && seed != match->seedB) return fail(400, "That team is not in this match.");
            const int wins = match->bestOf / 2 + 1;
            advance_major_locked(major, *match, seed, seed == match->seedA ? wins : 0, seed == match->seedA ? 0 : wins,
                                 "Decided by an admin.", caller.now);
            message = "Match " + std::to_string(matchNo) + " decided.";
        }
    } else {
        return fail(400, "Unknown Major action.");
    }
    if (!save_major_locked(major, caller.now)) {
        return fail(503, "The Major could not be saved: " + repository_.last_error());
    }
    repository_.audit_admin_action(caller.steamId, "team_major_" + what, 0,
                                   "season=" + std::to_string(major.seasonId) + " " + caller.params.serialize());
    json::Value payload = json::Value::object();
    payload.set("seasonId", std::to_string(major.seasonId));
    broadcast_locked("major", payload);
    json::Value result = json::Value::object();
    result.set("message", message);
    return ok(std::move(result));
}

}  // namespace cs
