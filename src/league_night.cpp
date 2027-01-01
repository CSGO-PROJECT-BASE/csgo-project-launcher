// League night, the rules only. See league_night.hpp.

#include "csgo_project/league_night.hpp"

#include "csgo_project/elo_service.hpp"
#include "csgo_project/league_record.hpp"
#include "csgo_project/missions.hpp"

#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>

namespace cs {
namespace league_night {

namespace {

std::string tidy(const std::string& text)
{
    std::string out;
    for (const char c : text) {
        if (!std::isspace(static_cast<unsigned char>(c))) {
            out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    return out;
}

bool number(const std::string& text, int low, int high, int& out)
{
    if (text.empty() || text.size() > 6 ||
        !std::all_of(text.begin(), text.end(), [](unsigned char c) { return std::isdigit(c) != 0; })) {
        return false;
    }
    const int value = std::stoi(text);
    if (value < low || value > high) {
        return false;
    }
    out = value;
    return true;
}

bool yes_no(const std::string& text, bool& out)
{
    int value = 0;
    if (!number(text, 0, 1, value)) {
        return false;
    }
    out = value == 1;
    return true;
}

// "18:00", up to "24:00" (the end of the day).
bool clock(const std::string& text, int& out)
{
    const std::size_t colon = text.find(':');
    int hours = 0;
    int minutes = 0;
    if (colon == std::string::npos || !number(text.substr(0, colon), 0, 24, hours) ||
        text.size() - colon != 3 || !number(text.substr(colon + 1), 0, 59, minutes) ||
        hours * 60 + minutes > 24 * 60) {
        return false;
    }
    out = hours * 60 + minutes;
    return true;
}

bool weekday(const std::string& text, int& out)
{
    static const char* const kDays[] = {"monday", "tuesday", "wednesday", "thursday", "friday", "saturday", "sunday"};
    for (int day = 0; day < 7; ++day) {
        if (text == kDays[day]) {
            out = day;
            return true;
        }
    }
    return false;
}

std::string five_text(const LeagueSide& side)
{
    std::vector<unsigned long long> ids;
    for (const LeagueSeat& seat : side.players) {
        ids.push_back(seat.steamId);
    }
    std::sort(ids.begin(), ids.end());
    std::string text;
    for (const unsigned long long id : ids) {
        text += (text.empty() ? "" : ",") + std::to_string(id);
    }
    return text;
}

}  // namespace

// Reads the settings file.
Settings parse_settings(const std::string& text, std::string& problemOut)
{
    Settings settings;
    problemOut.clear();
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        line = tidy(line.substr(0, line.find('#')));
        if (line.rfind("\xEF\xBB\xBF", 0) == 0) {
            line.erase(0, 3);  // Notepad's mark at the start of a file
        }
        if (line.empty()) {
            continue;
        }
        const std::size_t equals = line.find('=');
        const std::string key = line.substr(0, equals);
        const std::string value = equals == std::string::npos ? std::string() : line.substr(equals + 1);
        bool good = false;
        if (key == "enabled") good = yes_no(value, settings.enabled);
        else if (key == "day") good = weekday(value, settings.weekday);
        else if (key == "start") good = clock(value, settings.startMinute);
        else if (key == "end") good = clock(value, settings.endMinute);
        else if (key == "cases") good = number(value, 0, 10, settings.cases);
        else if (key == "case_band") {
            good = value == "cheap" || value == "medium" || value == "expensive";
            settings.caseBand = value;
        }
        else if (key == "double_xp") {
            good = value == "match" || value == "rounds" || value == "off";
            settings.doubleXp = value == "match" ? DoubleXp::Match : value == "rounds" ? DoubleXp::Rounds : DoubleXp::Off;
        }
        else if (key == "needs_team") good = yes_no(value, settings.needsTeam);
        else if (key == "min_rounds") good = number(value, 0, 60, settings.minRounds);
        else if (key == "pay_who_gives_up") good = yes_no(value, settings.payWhoGivesUp);
        else if (key == "same_five_a_day") good = number(value, 0, 100, settings.sameFiveADay);
        else if (key == "matches_a_day") good = number(value, 0, 100, settings.matchesADay);
        if (!good && problemOut.empty()) {
            problemOut = "the line \"" + line.substr(0, 80) + "\" cannot be used";
        }
    }
    if (problemOut.empty() && settings.startMinute >= settings.endMinute) {
        problemOut = "the start is not before the end";
    }
    if (!problemOut.empty()) {
        settings.enabled = false;
    }
    return settings;
}

bool counts_at(const Settings& settings, long long foundAt)
{
    if (!settings.enabled || foundAt <= 0) {
        return false;
    }
    const long long local = foundAt + mission_uk_offset(foundAt);
    const int day = static_cast<int>((local / 86400 + 3) % 7);  // 1 January 1970 was a Thursday
    const int minute = static_cast<int>(local % 86400 / 60);
    return day == settings.weekday && minute >= settings.startMinute && minute < settings.endMinute;
}

long long uk_day(long long at)
{
    return (at + mission_uk_offset(at)) / 86400;
}

// Who gets the extras for this map. Empty, with whyNot filled in, when nobody
// does.
std::vector<Earner> earners(const Settings& settings, const EloMatchReport& report, const LeagueLobbyRecord& lobby,
                            int xpPerRound, std::string& whyNot)
{
    std::vector<Earner> list;
    whyNot.clear();
    if (report.mode != "competitive" || report.matchId.rfind("mm-", 0) != 0) {
        whyNot = "not a normal 5v5 match";
        return list;
    }
    if (!counts_at(settings, lobby.formedAt)) {
        whyNot = "not found during League night";
        return list;
    }
    if (report.teamRounds[0] + report.teamRounds[1] < settings.minRounds) {
        whyNot = "fewer than " + std::to_string(settings.minRounds) + " rounds";
        return list;
    }
    if (lobby.sameTeam) {
        whyNot = "the same team is on both sides";
        return list;
    }
    whyNot = "nobody queued as five";
    for (int s = 0; s < 2; ++s) {
        const LeagueSide& side = lobby.sides[static_cast<std::size_t>(s)];
        const LeagueSide& other = lobby.sides[static_cast<std::size_t>(1 - s)];
        if (!side.oneParty || side.players.size() != 5 || (settings.needsTeam && side.teamId == 0)) {
            continue;
        }
        if (report.forfeit && report.winnerTeam != s && !settings.payWhoGivesUp) {
            whyNot = "the five gave up";
            continue;
        }
        for (const LeagueSeat& seat : side.players) {
            const auto line = std::find_if(report.players.begin(), report.players.end(),
                                           [&](const EloMatchReport::PlayerLine& one) { return one.steamId == seat.steamId; });
            if (seat.steamId == 0 || line == report.players.end() || line->disconnected || line->team != s) {
                continue;  // left, or was not in the match at the end
            }
            Earner earner;
            earner.steamId = seat.steamId;
            earner.roundsXp = settings.doubleXp == DoubleXp::Off ? 0 : std::clamp(report.teamRounds[s], 0, 60) * std::max(xpPerRound, 0);
            earner.opponents = other.oneParty ? five_text(other) : std::string();
            list.push_back(std::move(earner));
        }
    }
    if (!list.empty()) {
        whyNot.clear();
    }
    return list;
}

bool same_five(const std::string& a, const std::string& b)
{
    std::set<std::string> first;
    std::istringstream listA(a);
    std::istringstream listB(b);
    std::string id;
    while (std::getline(listA, id, ',')) {
        first.insert(id);
    }
    int same = 0;
    while (std::getline(listB, id, ',')) {
        same += static_cast<int>(first.erase(id));
    }
    return same >= 3;
}

// Adds the extra XP of a league night.
int add_xp(progression::State& state, progression::Grant& grant, int roundsXp, bool bonusToo, long long weekKey)
{
    if (roundsXp <= 0) {
        return 0;
    }
    int bonus = 0;
    bool shown = false;
    for (progression::Line& line : grant.lines) {
        // Inside the game's own two lines, which every game version knows.
        if (line.category == progression::kCategoryEarned) {
            line.xp += roundsXp;
            shown = true;
        } else if (line.category == progression::kCategoryWeeklyBonus && bonusToo) {
            bonus = line.xp;
            line.xp += bonus;
        }
    }
    if (!shown) {
        grant.lines.insert(grant.lines.begin(), progression::Line{progression::kCategoryEarned, roundsXp});
    }
    // grant_watch is "XP straight to the levels": no weekly bonus, no weekly limit.
    const progression::Grant more =
        progression::grant_watch(state, progression::Settings{}, roundsXp + bonus, weekKey);
    grant.total += more.total;
    grant.prestigesReached.insert(grant.prestigesReached.end(), more.prestigesReached.begin(),
                                  more.prestigesReached.end());
    return more.total;
}

}  // namespace league_night
}  // namespace cs
