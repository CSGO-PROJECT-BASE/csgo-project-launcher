#include "csgo_project/cup_service.hpp"
#include "csgo_project/secret_compare.hpp"

#include "csgo_project/cup_rules.hpp"
#include "csgo_project/cup_extras.hpp"
#include "csgo_project/cup_extra_case_uids.hpp"
#include "csgo_project/cup_extras_view.hpp"
#include "csgo_project/cup_refused_weeks.hpp"
#include "csgo_project/database_settings.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <random>
#include <sstream>

// The Weekly Cup's host half (25 Oct 2026). See cup_service.hpp for the flow
// and cup_rules.hpp for the rules.

namespace cs {

namespace {

constexpr int kTickSeconds = 5;
// How many failed starts a match gets: cup::kMaxMissedChecks (real missed
// ready checks) and cup::kMaxStartFailures (no server and the like), counted
// apart since 10 Nov 2026 (round 2). See include/csgo_project/cup_rules.hpp.
constexpr long long kResultGraceSeconds = 180;  // a lobby that ended with no series result waits this long
constexpr long long kSubOnlineSeconds = 60;     // a sub's launcher must have checked in this recently
// 10 Nov 2026: the break between a team's matches. The next match used to be
// put up the second the last one ended, while every player was still in the
// game looking at the scoreboard, so nobody saw the accept and the final was
// handed out on seed at 0-0. Now both teams are told the time and get this
// long to get back to the launcher first.
constexpr long long kBreakSeconds = 180;
constexpr long long kShowFinishedSeconds = 18 * 3600;  // a finished cup stays on show this long after its start
constexpr long long kMaxCupCases = 200;  // cases a band per player, per place (4 Nov 2026: was 20)
// 24 Nov 2026: Stars per player, per place. Staff asked for no limit; this is
// only what one star_ledger row (an INT) can hold.
constexpr long long kMaxCupStars = 2000000000LL;

/** "500 Stars" -- the prize notification's words. */
std::string stars_words(long long stars)
{
    return std::to_string(stars) + (stars == 1 ? " Star" : " Stars");
}

std::string cell(const std::optional<std::string>& value)
{
    return value ? *value : std::string();
}

long long cell_ll(const std::optional<std::string>& value)
{
    return value ? std::strtoll(value->c_str(), nullptr, 10) : 0;
}

unsigned long long id_of(const json::Value& value)
{
    if (value.is_string()) {
        return std::strtoull(value.as_string().c_str(), nullptr, 10);
    }
    if (value.is_number()) {
        return static_cast<unsigned long long>(value.as_integer(0));
    }
    return 0;
}

const char* const kCupSchema[] = {
    // The admin's settings, one JSON document (25 Oct 2026).
    "CREATE TABLE IF NOT EXISTS cup_settings ("
    " settings_id TINYINT UNSIGNED NOT NULL DEFAULT 1,"
    " settings_json TEXT NOT NULL,"
    " updated_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (settings_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
    // One row per week's cup: everything about it, as one JSON document.
    // 24 Dec 2026: this table and cup_events_2v2 are never dropped or
    // emptied and their numbering is never reset, so a cup id is unique for
    // good, also between the two cups (gift refs and lobby names rely on it).
    "CREATE TABLE IF NOT EXISTS cup_events ("
    " cup_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " starts_at BIGINT NOT NULL,"
    " status VARCHAR(16) NOT NULL DEFAULT 'signup',"
    " state_json MEDIUMTEXT NOT NULL,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (cup_id),"
    " UNIQUE KEY uq_cup_events_start (starts_at),"
    " KEY ix_cup_events_status (status, starts_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
};

// The Wednesday 2v2 cup (24 Dec 2026): its own table, built like cup_events,
// so An older host (which reads cup_events without a kind) never sees a 2v2
// cup. Ids start at 1,000,000 so they never meet a 5v5 cup id. Never
// dropped or emptied, numbering never reset (see cup_events above). Its
// settings are row 2 of cup_settings: the old host only reads row 1.
const char* const kCup2v2Schema[] = {
    "CREATE TABLE IF NOT EXISTS cup_events_2v2 ("
    " cup_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " starts_at BIGINT NOT NULL,"
    " status VARCHAR(16) NOT NULL DEFAULT 'signup',"
    " state_json MEDIUMTEXT NOT NULL,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (cup_id),"
    " UNIQUE KEY uq_cup_events_2v2_start (starts_at),"
    " KEY ix_cup_events_2v2_status (status, starts_at)"
    ") ENGINE=InnoDB AUTO_INCREMENT=1000000 DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
};

json::Value players_json(const std::vector<CupService::Player>& players)
{
    json::Value list = json::Value::array();
    for (const CupService::Player& player : players) {
        json::Value entry = json::Value::object();
        entry.set("id", player.id);
        entry.set("name", player.name);
        entry.set("rating", static_cast<long long>(player.rating));
        list.push_back(std::move(entry));
    }
    return list;
}

std::vector<CupService::Player> players_from(const json::Value& list)
{
    std::vector<CupService::Player> out;
    for (const json::Value& entry : list.items()) {
        CupService::Player player;
        player.id = entry["id"].as_string();
        player.name = entry["name"].as_string();
        player.rating = static_cast<int>(entry["rating"].as_integer(1000));
        if (!player.id.empty()) {
            out.push_back(std::move(player));
        }
    }
    return out;
}

json::Value strings_json(const std::vector<std::string>& values)
{
    json::Value list = json::Value::array();
    for (const std::string& value : values) {
        list.push_back(value);
    }
    return list;
}

std::vector<std::string> strings_from(const json::Value& list)
{
    std::vector<std::string> out;
    for (const json::Value& entry : list.items()) {
        out.push_back(entry.as_string());
    }
    return out;
}

// "Sat 31 Oct, 18:00 UK time".
std::string uk_text(long long when)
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

constexpr const char* kDuelFirst = "You are in an honour duel. Check in when it's over.";

std::string clock_text(long long when)
{
    const long long local = when + mission_uk_offset(when);
    const long long secondsOfDay = ((local % 86400) + 86400) % 86400;
    char text[16];
    std::snprintf(text, sizeof(text), "%02lld:%02lld", secondsOfDay / 3600, (secondsOfDay % 3600) / 60);
    return text;
}

std::string place_word(int place)
{
    return place == 1 ? "1st" : place == 2 ? "2nd" : place == 3 ? "3rd" : std::to_string(place) + "th";
}

std::string round_name(const CupService::Cup& cup, const CupService::Match& match)
{
    if (match.third) return "Third place match";
    if (match.round == cup.rounds) return "Final";
    if (match.round == cup.rounds - 1) return "Semi-final";
    if (match.round == cup.rounds - 2) return "Quarter-final";
    return "Round " + std::to_string(match.round);
}

CupService::Team* team_by_no(CupService::Cup& cup, int teamNo)
{
    for (CupService::Team& team : cup.teams) {
        if (team.teamNo == teamNo) return &team;
    }
    return nullptr;
}

const CupService::Team* team_by_no(const CupService::Cup& cup, int teamNo)
{
    for (const CupService::Team& team : cup.teams) {
        if (team.teamNo == teamNo) return &team;
    }
    return nullptr;
}

/** Everyone who gets a placed team's prize: its players, and anyone an admin
 *  swapped out who keeps a prize (29 Nov 2026). */
std::vector<const CupService::Player*> prize_players(const CupService::Team& team)
{
    std::vector<const CupService::Player*> out;
    for (const CupService::Player& player : team.players) out.push_back(&player);
    for (const CupService::Player& player : team.kept) {
        bool twice = false;
        for (const CupService::Player* already : out) twice = twice || already->id == player.id;
        if (!twice) out.push_back(&player);
    }
    return out;
}

std::vector<std::string> team_ids(const CupService::Team* team)
{
    std::vector<std::string> ids;
    if (team != nullptr) {
        for (const CupService::Player& player : team->players) ids.push_back(player.id);
    }
    return ids;
}

}  // namespace

// ---------------------------------------------------------------------------
// JSON both ways
// ---------------------------------------------------------------------------

// JSON both ways, kept free so the tests can round-trip a cup.
json::Value cup_to_json(const CupService::Cup& cup)
{
    json::Value root = json::Value::object();
    root.set("cupId", std::to_string(cup.cupId));
    root.set("startsAt", cup.startsAt);
    root.set("status", cup.status);
    json::Value entries = json::Value::array();
    for (const CupService::Entry& entry : cup.entries) {
        json::Value value = json::Value::object();
        value.set("entryId", entry.entryId);
        value.set("signedUpAt", entry.signedUpAt);
        value.set("leaderId", entry.leaderId);
        value.set("players", players_json(entry.players));
        value.set("checkedIn", strings_json(std::vector<std::string>(entry.checkedIn.begin(), entry.checkedIn.end())));
        entries.push_back(std::move(value));
    }
    root.set("entries", std::move(entries));
    json::Value teams = json::Value::array();
    for (const CupService::Team& team : cup.teams) {
        json::Value value = json::Value::object();
        value.set("teamNo", static_cast<long long>(team.teamNo));
        value.set("name", team.name);
        value.set("players", players_json(team.players));
        value.set("average", static_cast<long long>(team.average));
        value.set("place", static_cast<long long>(team.place));
        value.set("out", team.out);
        if (!team.kept.empty()) value.set("kept", players_json(team.kept));
        teams.push_back(std::move(value));
    }
    root.set("teams", std::move(teams));
    root.set("subs", players_json(cup.subs));
    json::Value matches = json::Value::array();
    for (const CupService::Match& match : cup.matches) {
        json::Value value = json::Value::object();
        value.set("matchNo", static_cast<long long>(match.matchNo));
        value.set("round", static_cast<long long>(match.round));
        value.set("slot", static_cast<long long>(match.slot));
        value.set("third", match.third);
        value.set("teamA", static_cast<long long>(match.teamA));
        value.set("teamB", static_cast<long long>(match.teamB));
        value.set("bye", match.bye);
        value.set("maps", strings_json(match.maps));
        value.set("status", match.status);
        value.set("lobbyId", match.lobbyId);
        value.set("attempts", static_cast<long long>(match.attempts));
        value.set("missedChecks", static_cast<long long>(match.missedChecks));
        value.set("startFailures", static_cast<long long>(match.startFailures));
        value.set("winner", static_cast<long long>(match.winner));
        value.set("scoreA", static_cast<long long>(match.scoreA));
        value.set("scoreB", static_cast<long long>(match.scoreB));
        value.set("startedAt", match.startedAt);
        value.set("finishedAt", match.finishedAt);
        value.set("note", match.note);
        matches.push_back(std::move(value));
    }
    root.set("matches", std::move(matches));
    root.set("weekMap", cup.weekMap);
    root.set("rounds", static_cast<long long>(cup.rounds));
    root.set("prizeCents", cup.prizeCents);
    json::Value split = json::Value::array();
    for (int percent : cup.split) split.push_back(static_cast<long long>(percent));
    root.set("split", std::move(split));
    root.set("paid", cup.paid);
    json::Value expensive = json::Value::array();
    json::Value medium = json::Value::array();
    for (int i = 0; i < 3; ++i) {
        expensive.push_back(static_cast<long long>(cup.casesExpensive[i]));
        medium.push_back(static_cast<long long>(cup.casesMedium[i]));
    }
    root.set("casesExpensive", std::move(expensive));
    root.set("casesMedium", std::move(medium));
    json::Value stars = json::Value::array();
    for (long long count : cup.stars) stars.push_back(count);
    root.set("stars", std::move(stars));
    root.set("starsGiven", strings_json(std::vector<std::string>(cup.starsGiven.begin(), cup.starsGiven.end())));
    root.set("starsDone", cup.starsDone);
    root.set("starAttempts", static_cast<long long>(cup.starAttempts));
    // 4 Nov 2026: marks a cup saved after the ten-times rewards came in, so
    // a cup still taking sign-ups from before is moved up once (see
    // current_cup_locked) and never again.
    root.set("rewardsX10", true);
    json::Value rolls = json::Value::object();
    for (const auto& roll : cup.caseRolls) rolls.set(roll.first, strings_json(roll.second));
    root.set("caseRolls", std::move(rolls));
    root.set("casesGiven", strings_json(std::vector<std::string>(cup.casesGiven.begin(), cup.casesGiven.end())));
    root.set("casesDone", cup.casesDone);
    root.set("caseAttempts", static_cast<long long>(cup.caseAttempts));
    // Extras (24 Dec 2026, cup_extras.hpp).
    {
        json::Value bonus = json::Value::array();
        json::Value days = json::Value::array();
        json::Value kinds = json::Value::array();
        for (int i = 0; i < 3; ++i) {
            bonus.push_back(static_cast<long long>(cup.bonus[i]));
            days.push_back(static_cast<long long>(cup.memberDays[i]));
            kinds.push_back(cup.memberKind[i]);
        }
        root.set("bonus", std::move(bonus));
        root.set("memberDays", std::move(days));
        root.set("memberKind", std::move(kinds));
        root.set("paidAt", cup.paidAt);
        json::Value levels = json::Value::object();
        for (const auto& level : cup.paidLevel) levels.set(level.first, level.second);
        root.set("paidLevel", std::move(levels));
        root.set("paidNextAt", cup.paidNextAt);
        root.set("extraGiven", strings_json(std::vector<std::string>(cup.extraGiven.begin(), cup.extraGiven.end())));
        json::Value gifts = json::Value::object();
        for (const auto& gift : cup.gifts) gifts.set(gift.first, gift.second);
        root.set("gifts", std::move(gifts));
        root.set("giftNextAt", cup.giftNextAt);
        root.set("extrasDone", cup.extrasDone);
        root.set("extraFails", static_cast<long long>(cup.extraFails));
    }
    root.set("note", cup.note);
    root.set("entryCounter", static_cast<long long>(cup.entryCounter));
    root.set("notified", strings_json(cup.notified));
    return root;
}

// Reads a cup back from its saved form.
CupService::Cup cup_from_json(const json::Value& root)
{
    CupService::Cup cup;
    cup.cupId = id_of(root["cupId"]);
    cup.startsAt = root["startsAt"].as_integer(0);
    cup.status = root["status"].as_string_or("signup");
    for (const json::Value& value : root["entries"].items()) {
        CupService::Entry entry;
        entry.entryId = value["entryId"].as_string();
        entry.signedUpAt = value["signedUpAt"].as_integer(0);
        entry.leaderId = value["leaderId"].as_string();
        entry.players = players_from(value["players"]);
        for (const std::string& id : strings_from(value["checkedIn"])) entry.checkedIn.insert(id);
        cup.entries.push_back(std::move(entry));
    }
    for (const json::Value& value : root["teams"].items()) {
        CupService::Team team;
        team.teamNo = static_cast<int>(value["teamNo"].as_integer(0));
        team.name = value["name"].as_string();
        team.players = players_from(value["players"]);
        team.average = static_cast<int>(value["average"].as_integer(0));
        team.place = static_cast<int>(value["place"].as_integer(0));
        team.out = value["out"].as_bool(false);
        team.kept = players_from(value["kept"]);
        cup.teams.push_back(std::move(team));
    }
    cup.subs = players_from(root["subs"]);
    for (const json::Value& value : root["matches"].items()) {
        CupService::Match match;
        match.matchNo = static_cast<int>(value["matchNo"].as_integer(0));
        match.round = static_cast<int>(value["round"].as_integer(1));
        match.slot = static_cast<int>(value["slot"].as_integer(0));
        match.third = value["third"].as_bool(false);
        match.teamA = static_cast<int>(value["teamA"].as_integer(0));
        match.teamB = static_cast<int>(value["teamB"].as_integer(0));
        match.bye = value["bye"].as_bool(false);
        match.maps = strings_from(value["maps"]);
        match.status = value["status"].as_string_or("waiting");
        match.lobbyId = value["lobbyId"].as_string();
        match.attempts = static_cast<int>(value["attempts"].as_integer(0));
        match.missedChecks = static_cast<int>(value["missedChecks"].as_integer(0));
        match.startFailures = static_cast<int>(value["startFailures"].as_integer(0));
        match.winner = static_cast<int>(value["winner"].as_integer(0));
        match.scoreA = static_cast<int>(value["scoreA"].as_integer(0));
        match.scoreB = static_cast<int>(value["scoreB"].as_integer(0));
        match.startedAt = value["startedAt"].as_integer(0);
        match.finishedAt = value["finishedAt"].as_integer(0);
        match.note = value["note"].as_string();
        cup.matches.push_back(std::move(match));
    }
    cup.weekMap = root["weekMap"].as_string();
    cup.rounds = static_cast<int>(root["rounds"].as_integer(0));
    cup.prizeCents = root["prizeCents"].as_integer(0);
    const json::Value& split = root["split"];
    for (int i = 0; i < 3; ++i) {
        cup.split[i] = static_cast<int>(split[static_cast<std::size_t>(i)].as_integer(cup.split[i]));
    }
    cup.paid = root["paid"].as_bool(false);
    for (int i = 0; i < 3; ++i) {
        const std::size_t at = static_cast<std::size_t>(i);
        cup.casesExpensive[i] = static_cast<int>(root["casesExpensive"][at].as_integer(cup.casesExpensive[i]));
        cup.casesMedium[i] = static_cast<int>(root["casesMedium"][at].as_integer(cup.casesMedium[i]));
    }
    if (root["caseRolls"].is_object()) {
        for (const auto& roll : root["caseRolls"].members()) cup.caseRolls[roll.first] = strings_from(roll.second);
    }
    for (const std::string& key : strings_from(root["casesGiven"])) cup.casesGiven.insert(key);
    cup.casesDone = root["casesDone"].as_bool(false);
    cup.caseAttempts = static_cast<int>(root["caseAttempts"].as_integer(0));
    for (int i = 0; i < 3; ++i) {
        cup.stars[i] = std::max(0LL, root["stars"][static_cast<std::size_t>(i)].as_integer(0));
    }
    for (const std::string& key : strings_from(root["starsGiven"])) cup.starsGiven.insert(key);
    cup.starsDone = root["starsDone"].as_bool(false);
    cup.starAttempts = static_cast<int>(root["starAttempts"].as_integer(0));
    // Extras (24 Dec 2026). A cup saved before them has none: multipliers 1,
    // no member days, nothing owed (extrasDone stays false but owes nothing).
    for (int i = 0; i < 3; ++i) {
        const std::size_t at = static_cast<std::size_t>(i);
        cup.bonus[i] = static_cast<int>(std::max(1LL, std::min(5LL, root["bonus"][at].as_integer(1))));
        cup.memberDays[i] = static_cast<int>(std::max(0LL, std::min(31LL, root["memberDays"][at].as_integer(0))));
        cup.memberKind[i] = root["memberKind"][at].as_string();
    }
    cup.paidAt = root["paidAt"].as_integer(0);
    if (root["paidLevel"].is_object()) {
        for (const auto& level : root["paidLevel"].members()) cup.paidLevel[level.first] = level.second.as_string();
    }
    cup.paidNextAt = root["paidNextAt"].as_integer(0);
    for (const std::string& key : strings_from(root["extraGiven"])) cup.extraGiven.insert(key);
    if (root["gifts"].is_object()) {
        for (const auto& gift : root["gifts"].members()) cup.gifts[gift.first] = gift.second.as_string();
    }
    cup.giftNextAt = root["giftNextAt"].as_integer(0);
    cup.extrasDone = root["extrasDone"].as_bool(false);
    cup.extraFails = static_cast<int>(root["extraFails"].as_integer(0));
    cup.note = root["note"].as_string();
    cup.entryCounter = static_cast<int>(root["entryCounter"].as_integer(0));
    cup.notified = strings_from(root["notified"]);
    return cup;
}

// ---------------------------------------------------------------------------
// Repository
// ---------------------------------------------------------------------------

// Makes the tables the cups need.
bool CupRepository::ensure_cup_schema(std::string& errorOut)
{
    errorOut.clear();
    if (cupSchemaReady_) {
        return true;
    }
    if (!ensure_auction_schema(errorOut)) {
        return false;
    }
    for (const char* statement : kCupSchema) {
        if (!database().execute(statement)) {
            errorOut = "cup schema: " + database().last_error();
            return false;
        }
    }
    if (twoVTwo_) {
        for (const char* statement : kCup2v2Schema) {
            if (!database().execute(statement)) {
                errorOut = "2v2 cup schema: " + database().last_error();
                return false;
            }
        }
    }
    cupSchemaReady_ = true;
    return true;
}

bool CupRepository::load_cup_settings(std::string& jsonOut, bool& foundOut)
{
    return load_cup_settings_row(settings_row(), jsonOut, foundOut);
}

// Any cup's settings row (1 = 5v5, 2 = 2v2), to compare the two cups' start
// times.
bool CupRepository::load_cup_settings_row(int row, std::string& jsonOut, bool& foundOut)
{
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database().query("SELECT settings_json FROM cup_settings WHERE settings_id = ?", {static_cast<long long>(row)},
                          rows)) {
        return false;
    }
    if (!rows.empty() && !rows.front().columns.empty()) {
        jsonOut = cell(rows.front().columns[0]);
        foundOut = true;
    }
    return true;
}

bool CupRepository::save_cup_settings(const std::string& json, unsigned long long by, long long now)
{
    return database().execute(
        "INSERT INTO cup_settings (settings_id, settings_json, updated_by, updated_at) VALUES (?,?,?,?)"
        " ON DUPLICATE KEY UPDATE settings_json=VALUES(settings_json), updated_by=VALUES(updated_by),"
        " updated_at=VALUES(updated_at)",
        {static_cast<long long>(settings_row()), json, by, now});
}

// The cup that starts at `startsAt`, if one was made.
bool CupRepository::get_cup_at(long long startsAt, unsigned long long& cupIdOut, std::string& jsonOut, bool& foundOut)
{
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database().query("SELECT cup_id, state_json FROM " + events_table() + " WHERE starts_at = ?", {startsAt}, rows)) {
        return false;
    }
    if (!rows.empty() && rows.front().columns.size() >= 2) {
        cupIdOut = static_cast<unsigned long long>(cell_ll(rows.front().columns[0]));
        jsonOut = cell(rows.front().columns[1]);
        foundOut = true;
    }
    return true;
}

bool CupRepository::get_cup(unsigned long long cupId, std::string& jsonOut, bool& foundOut)
{
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database().query("SELECT state_json FROM " + events_table() + " WHERE cup_id = ?", {cupId}, rows)) {
        return false;
    }
    if (!rows.empty() && !rows.front().columns.empty()) {
        jsonOut = cell(rows.front().columns[0]);
        foundOut = true;
    }
    return true;
}

bool CupRepository::insert_cup(long long startsAt, const std::string& status, const std::string& json, long long now,
                               unsigned long long& cupIdOut)
{
    if (!database().execute(
            "INSERT INTO " + events_table() + " (starts_at, status, state_json, created_at, updated_at) VALUES (?,?,?,?,?)",
            {startsAt, status, json, now, now})) {
        return false;
    }
    cupIdOut = database().last_insert_id();
    return true;
}

bool CupRepository::update_cup(unsigned long long cupId, const std::string& status, const std::string& json,
                               long long now)
{
    return database().execute("UPDATE " + events_table() + " SET status=?, state_json=?, updated_at=? WHERE cup_id=?",
                              {status, json, now, cupId});
}

// The newest cups (id, starts at, status), newest first.
bool CupRepository::recent_cups(int limit, std::vector<std::tuple<unsigned long long, long long, std::string>>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database().query("SELECT cup_id, starts_at, status FROM " + events_table() + " ORDER BY starts_at DESC LIMIT ?",
                          {static_cast<long long>(std::max(1, std::min(limit, 50)))}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() >= 3) {
            rowsOut.emplace_back(static_cast<unsigned long long>(cell_ll(row.columns[0])), cell_ll(row.columns[1]),
                                 cell(row.columns[2]));
        }
    }
    return true;
}

// The newest cup that has not finished or been cancelled.
bool CupRepository::open_cup(unsigned long long& cupIdOut, std::string& jsonOut, bool& foundOut)
{
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database().query("SELECT cup_id, state_json FROM " + events_table() +
                              " WHERE status IN ('signup','checkin','running') ORDER BY starts_at LIMIT 1",
                          {}, rows)) {
        return false;
    }
    if (!rows.empty() && rows.front().columns.size() >= 2) {
        cupIdOut = static_cast<unsigned long long>(cell_ll(rows.front().columns[0]));
        jsonOut = cell(rows.front().columns[1]);
        foundOut = true;
    }
    return true;
}

int CupRepository::rating_of(unsigned long long steamId, int fallback)
{
    std::vector<DbRow> rows;
    // The 2v2 cup (24 Dec 2026): the Wingman rating, once the player has
    // played their 10 Wingman placement matches; before that the 5v5 one.
    if (twoVTwo_ && database().query("SELECT skill_rating FROM player_elo_wingman WHERE steam_id = ?"
                                     " AND placement_matches_played >= 10",
                                     {steamId}, rows) &&
        !rows.empty() && !rows.front().columns.empty() && rows.front().columns[0]) {
        return static_cast<int>(cell_ll(rows.front().columns[0]));
    }
    rows.clear();
    if (!database().query("SELECT skill_rating FROM player_elo WHERE steam_id = ?", {steamId}, rows) || rows.empty() ||
        rows.front().columns.empty() || !rows.front().columns[0]) {
        return fallback;
    }
    return static_cast<int>(cell_ll(rows.front().columns[0]));
}

// ---------------------------------------------------------------------------
// Service plumbing
// ---------------------------------------------------------------------------

CupService::~CupService()
{
    stop();
}

void CupService::configure(const std::filesystem::path& configDirectory)
{
    std::lock_guard<std::mutex> lock(mutex_);
    DatabaseSettings settings = load_database_settings(configDirectory / "csgo_project_db.cfg");
    apiToken_ = settings.apiToken;
    repository_.configure(std::move(settings));
}

void CupService::set_logger(Logger logger)
{
    std::lock_guard<std::mutex> lock(mutex_);
    logger_ = std::move(logger);
}

void CupService::set_broadcaster(Broadcaster broadcaster)
{
    std::lock_guard<std::mutex> lock(mutex_);
    broadcaster_ = std::move(broadcaster);
}

void CupService::set_reward_granter(std::shared_ptr<TeamRewardGranter> granter)
{
    std::lock_guard<std::mutex> lock(providerMutex_);
    granter_ = std::move(granter);
}

void CupService::set_matchmaking(MatchmakingService* matchmaking)
{
    std::lock_guard<std::mutex> lock(providerMutex_);
    matchmaking_ = matchmaking;
}

void CupService::log(const std::string& line) const
{
    if (logger_) {
        logger_("[cup] " + line);
    }
}

void CupService::start()
{
    if (running_.exchange(true)) {
        return;
    }
    thread_ = std::thread([this] { tick_loop(); });
}

void CupService::stop()
{
    if (!running_.exchange(false)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
    }
    wake_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void CupService::broadcast_locked()
{
    broadcastOwed_ = true;
}

// The cups' own thread: moves a cup on when it is time.
void CupService::tick_loop()
{
    std::unique_lock<std::mutex> lock(mutex_);
    while (running_.load()) {
        try {
            std::string error;
            if (repository_.ensure_connected(error) && repository_.ensure_cup_schema(error)) {
                tick_locked(static_cast<long long>(std::time(nullptr)));
                // 24 Dec 2026: extras of finished cups (lets go of the lock for the website).
                run_extras(lock, static_cast<long long>(std::time(nullptr)));
            }
        } catch (const std::exception& exception) {
            log(std::string("tick failed: ") + exception.what());
        } catch (...) {
            log("tick failed.");
        }
        if (broadcastOwed_) {
            broadcastOwed_ = false;
            const Broadcaster broadcaster = broadcaster_;
            if (broadcaster) {
                lock.unlock();
                try {
                    broadcaster(twoVTwo_ ? "cup2.update" : "cup.update", "{}");
                } catch (...) {
                }
                lock.lock();
            }
        }
        wake_.wait_for(lock, std::chrono::seconds(kTickSeconds), [this] { return !running_.load(); });
    }
}

TeamHttpReply CupService::ok(json::Value result) const
{
    result.set("ok", true);
    TeamHttpReply reply;
    reply.status = 200;
    reply.body = result.serialize();
    return reply;
}

TeamHttpReply CupService::fail(int status, const std::string& message) const
{
    json::Value result = json::Value::object();
    result.set("ok", false);
    result.set("error", message);
    TeamHttpReply reply;
    reply.status = status;
    reply.body = result.serialize();
    return reply;
}

// Checks who is asking and what they may do.
bool CupService::authorise(const json::Value& root, bool needAdmin, Caller& callerOut, TeamHttpReply& replyOut)
{
    callerOut = Caller{};
    callerOut.now = static_cast<long long>(std::time(nullptr));
    if (apiToken_.empty()) {
        replyOut = fail(503, "The " + cupTitle_ + " is not set up on this host (no api_token).");
        return false;
    }
    if (!secret_matches(root["token"].as_string(), apiToken_)) {
        replyOut = fail(401, "Invalid access token.");
        return false;
    }
    std::string error;
    if (!repository_.ensure_connected(error) || !repository_.ensure_cup_schema(error)) {
        replyOut = fail(503, error);
        return false;
    }
    callerOut.steamId = id_of(root["steam"]);
    if (callerOut.steamId == 0) {
        replyOut = fail(401, "No player identity on the request.");
        return false;
    }
    std::string token;
    if (!repository_.get_player_auth_token(callerOut.steamId, token)) {
        replyOut = fail(503, "Identity lookup failed: " + repository_.last_error());
        return false;
    }
    const std::string presented = root["ptoken"].as_string();
    if (token.empty() || presented.empty() || presented != token) {
        replyOut = fail(401, "Identity token mismatch - load the inventory first to register this launcher.");
        return false;
    }
    if (!repository_.get_admin_flags(callerOut.steamId, callerOut.admin)) {
        replyOut = fail(503, "Admin lookup failed: " + repository_.last_error());
        return false;
    }
    if (!repository_.is_player_banned(callerOut.steamId, callerOut.now, callerOut.banned)) {
        replyOut = fail(503, "Ban lookup failed: " + repository_.last_error());
        return false;
    }
    callerOut.params = root["p"].is_object() ? root["p"] : json::Value::object();
    if (needAdmin && (!callerOut.admin.isAdmin || !callerOut.admin.spawnItems)) {
        replyOut = fail(403, "Admin access denied.");
        return false;
    }
    return true;
}

// Every cup request comes in here and goes to the right function below.
TeamHttpReply CupService::handle(const std::string& action, const std::string& body)
{
    std::string parseError;
    const json::Value root = json::parse(body, parseError);
    if (!parseError.empty() || !root.is_object()) {
        return fail(400, "Malformed request.");
    }
    TeamHttpReply reply;
    bool owed = false;
    Broadcaster broadcaster;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool admin = action.rfind("admin_", 0) == 0;
        Caller caller;
        if (!authorise(root, admin, caller, reply)) {
            return reply;
        }
        if (action == "state") reply = act_state(caller);
        else if (action == "signup") reply = act_signup(caller);
        else if (action == "leave") reply = act_leave(caller);
        else if (action == "checkin") reply = act_checkin(caller);
        else if (action == "admin_settings") reply = act_admin_settings(caller);
        else if (action == "admin_action") reply = act_admin_action(caller);
        else return fail(404, "Unknown cup action.");
        owed = broadcastOwed_;
        broadcastOwed_ = false;
        broadcaster = broadcaster_;
    }
    if (owed && broadcaster) {
        try {
            broadcaster(twoVTwo_ ? "cup2.update" : "cup.update", "{}");
        } catch (...) {
        }
    }
    return reply;
}

// ---------------------------------------------------------------------------
// Settings and the current cup
// ---------------------------------------------------------------------------

// All of these expect mutex_ held.
bool CupService::load_settings_locked(Settings& out)
{
    out = twoVTwo_ ? Settings::two_v_two() : Settings{};
    std::string text;
    bool found = false;
    if (!repository_.load_cup_settings(text, found)) {
        return false;
    }
    if (!found) {
        return true;
    }
    std::string error;
    json::Value value = json::parse(text, error);
    if (!error.empty() || !value.is_object()) {
        return true;
    }
    // 4 Nov 2026: one-off, every cup reward times ten. Settings an admin
    // saved before today still hold the old numbers (the defaults above only
    // cover a host that never saved any), so they are multiplied here once
    // and written back with "rewardsX10" set, so it never happens twice.
    if (!twoVTwo_ && !value["rewardsX10"].as_bool(false)) {  // the 2v2 cup came after it
        const long long prize = value["prizeCents"].as_integer(625000);
        value.set("prizeCents", std::min(100000000LL, prize * 10));
        json::Value expensive = json::Value::array();
        json::Value medium = json::Value::array();
        const long long oldExpensive[3] = {6, 3, 1};
        const long long oldMedium[3] = {0, 0, 2};
        for (int i = 0; i < 3; ++i) {
            const std::size_t at = static_cast<std::size_t>(i);
            expensive.push_back(std::min(kMaxCupCases, value["casesExpensive"][at].as_integer(oldExpensive[i]) * 10));
            medium.push_back(std::min(kMaxCupCases, value["casesMedium"][at].as_integer(oldMedium[i]) * 10));
        }
        value.set("casesExpensive", std::move(expensive));
        value.set("casesMedium", std::move(medium));
        value.set("rewardsX10", true);
        if (repository_.save_cup_settings(value.serialize(), 0, static_cast<long long>(std::time(nullptr)))) {
            log("cup rewards are now ten times what they were");
        }
    }
    out.enabled = value["enabled"].as_bool(out.enabled);
    out.weekday = static_cast<int>(std::max(0LL, std::min(6LL, value["weekday"].as_integer(out.weekday))));
    out.hour = static_cast<int>(std::max(0LL, std::min(23LL, value["hour"].as_integer(out.hour))));
    out.minute = static_cast<int>(std::max(0LL, std::min(59LL, value["minute"].as_integer(out.minute))));
    out.checkinOpensMinutes =
        static_cast<int>(std::max(10LL, std::min(240LL, value["checkinOpensMinutes"].as_integer(out.checkinOpensMinutes))));
    out.checkinClosesMinutes = static_cast<int>(
        std::max(1LL, std::min<long long>(out.checkinOpensMinutes - 5, value["checkinClosesMinutes"].as_integer(out.checkinClosesMinutes))));
    out.maxTeams = static_cast<int>(std::max(2LL, std::min(16LL, value["maxTeams"].as_integer(out.maxTeams))));
    out.minTeams = static_cast<int>(std::max(2LL, std::min<long long>(out.maxTeams, value["minTeams"].as_integer(out.minTeams))));
    out.maxServers = static_cast<int>(std::max(0LL, std::min(16LL, value["maxServers"].as_integer(out.maxServers))));
    out.doubleOn = value["doubleOn"].as_bool(out.doubleOn);
    out.doubleMoney = static_cast<int>(std::max(1LL, std::min(5LL, value["doubleMoney"].as_integer(out.doubleMoney))));
    out.doubleCases = static_cast<int>(std::max(1LL, std::min(5LL, value["doubleCases"].as_integer(out.doubleCases))));
    out.doubleStars = static_cast<int>(std::max(1LL, std::min(5LL, value["doubleStars"].as_integer(out.doubleStars))));
    out.membersOn = value["membersOn"].as_bool(out.membersOn);
    for (int i = 0; i < 3; ++i) {
        const std::size_t at = static_cast<std::size_t>(i);
        out.memberDays[i] = static_cast<int>(std::max(0LL, std::min(31LL, value["memberDays"][at].as_integer(out.memberDays[i]))));
        const std::string kind = value["memberKind"][at].as_string_or(out.memberKind[i]);
        out.memberKind[i] = kind == "supporter" || kind == "donator" ? kind : "";
    }
    out.prizeCents = std::max(0LL, std::min(100000000LL, value["prizeCents"].as_integer(out.prizeCents)));
    for (int i = 0; i < 3; ++i) {
        out.split[i] = static_cast<int>(
            std::max(0LL, std::min(100LL, value["split"][static_cast<std::size_t>(i)].as_integer(out.split[i]))));
    }
    out.readySeconds = static_cast<int>(std::max(30LL, std::min(300LL, value["readySeconds"].as_integer(out.readySeconds))));
    for (int i = 0; i < 3; ++i) {
        const std::size_t at = static_cast<std::size_t>(i);
        out.casesExpensive[i] = static_cast<int>(
            std::max(0LL, std::min(kMaxCupCases, value["casesExpensive"][at].as_integer(out.casesExpensive[i]))));
        out.casesMedium[i] =
            static_cast<int>(std::max(0LL, std::min(kMaxCupCases, value["casesMedium"][at].as_integer(out.casesMedium[i]))));
        out.stars[i] = std::max(0LL, std::min(kMaxCupStars, value["stars"][at].as_integer(out.stars[i])));
    }
    return true;
}

// Finds today's cup, or makes it.
bool CupService::current_cup_locked(long long now, Cup& cupOut, std::string& errorOut)
{
    unsigned long long cupId = 0;
    std::string text;
    bool found = false;
    if (!repository_.open_cup(cupId, text, found)) {
        errorOut = repository_.last_error();
        return false;
    }
    Settings settings;
    load_settings_locked(settings);
    if (!found) {
        // A cup that finished (or was called off) is still the one shown for
        // the rest of that night, so its results and bracket stay up; the next
        // week's sign-ups open the morning after.
        std::vector<std::tuple<unsigned long long, long long, std::string>> recent;
        if (repository_.recent_cups(1, recent) && !recent.empty()) {
            const auto& latest = recent.front();
            const bool over = std::get<2>(latest) == "finished" || std::get<2>(latest) == "cancelled";
            if (over && now - std::get<1>(latest) < kShowFinishedSeconds &&
                repository_.get_cup(std::get<0>(latest), text, found) && found) {
                cupId = std::get<0>(latest);
            } else {
                found = false;
            }
        }
    }
    if (!found) {
        const long long start = cup::next_start(now, settings.weekday, settings.hour, settings.minute);
        if (!repository_.get_cup_at(start, cupId, text, found)) {
            errorOut = repository_.last_error();
            return false;
        }
        if (!found) {
            Cup fresh;
            fresh.startsAt = start;
            fresh.prizeCents = settings.prizeCents;
            fresh.weekMap = pick_week_map_locked(0);
            for (int i = 0; i < 3; ++i) {
                fresh.split[i] = settings.split[i];
                fresh.casesExpensive[i] = settings.casesExpensive[i];
                fresh.casesMedium[i] = settings.casesMedium[i];
                fresh.stars[i] = settings.stars[i];
            }
            if (!repository_.insert_cup(start, fresh.status, cup_to_json(fresh).serialize(), now, cupId)) {
                errorOut = repository_.last_error();
                return false;
            }
            fresh.cupId = cupId;
            repository_.update_cup(cupId, fresh.status, cup_to_json(fresh).serialize(), now);
            log("cup " + std::to_string(cupId) + " made for " + uk_text(start) + " on " + fresh.weekMap);
            cupOut = fresh;
            return true;
        }
    }
    std::string error;
    const json::Value value = json::parse(text, error);
    cupOut = cup_from_json(value);
    cupOut.cupId = cupId;
    if (cupOut.weekMap.empty() && (cupOut.status == "signup" || cupOut.status == "checkin")) {
        // A cup made before the one-map-a-week change.
        cupOut.weekMap = pick_week_map_locked(cupId);
        repository_.update_cup(cupId, cupOut.status, cup_to_json(cupOut).serialize(), now);
    }
    if (!value["rewardsX10"].as_bool(false) && (cupOut.status == "signup" || cupOut.status == "checkin")) {
        // 4 Nov 2026: a cup made before the ten-times rewards, still taking
        // sign-ups, takes the new prize and cases (once: the save marks it).
        cupOut.prizeCents = settings.prizeCents;
        for (int i = 0; i < 3; ++i) {
            cupOut.casesExpensive[i] = settings.casesExpensive[i];
            cupOut.casesMedium[i] = settings.casesMedium[i];
        }
        repository_.update_cup(cupId, cupOut.status, cup_to_json(cupOut).serialize(), now);
    }
    return true;
}

bool CupService::save_cup_locked(const Cup& cup)
{
    const bool saved = repository_.update_cup(cup.cupId, cup.status, cup_to_json(cup).serialize(),
                                              static_cast<long long>(std::time(nullptr)));
    if (!saved) {
        log("cup " + std::to_string(cup.cupId) + " could not be saved: " + repository_.last_error());
    }
    note_players_locked(cup);
    broadcast_locked();
    return saved;
}

// The extras of an older, finished cup (28 Dec 2026): the record only. The busy
// list belongs to the cup that is on now, and the cup page hasn't changed.
bool CupService::save_extras_locked(const Cup& cup)
{
    const bool saved = repository_.update_cup(cup.cupId, cup.status, cup_to_json(cup).serialize(),
                                              static_cast<long long>(std::time(nullptr)));
    if (!saved) {
        log("cup " + std::to_string(cup.cupId) + " could not be saved: " + repository_.last_error());
    }
    return saved;
}

// Who is tied up in it, for player_is_busy, and who has it coming up, for
// match_due. Kept ready so neither has to read the database.
void CupService::note_players_locked(const Cup& cup)
{
    std::set<std::string> busy;
    if (cup.status == "running") {
        for (const Team& team : cup.teams) {
            if (team.out) continue;
            for (const Player& player : team.players) busy.insert(player.id);
        }
        for (const Player& player : cup.subs) busy.insert(player.id);
    }
    match_due::Cup due;
    due.status = cup.status;
    due.startsAt = cup.startsAt;
    due.inIt = busy;
    for (const Entry& entry : cup.entries) {
        for (const Player& player : entry.players) due.entered.insert(player.id);
        due.checkedIn.insert(entry.checkedIn.begin(), entry.checkedIn.end());
    }
    std::lock_guard<std::mutex> lock(providerMutex_);
    busyPlayers_ = std::move(busy);
    due_ = std::move(due);
}

std::string CupService::match_due(const std::string& steamId, long long now, long long withinSeconds)
{
    std::lock_guard<std::mutex> lock(providerMutex_);
    return match_due::cup_reason(due_, steamId, now, withinSeconds, clock_text(due_.startsAt));
}

bool CupService::in_honour_duel(const std::string& steamId)
{
    MatchmakingService* matchmaking = nullptr;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        matchmaking = matchmaking_;
    }
    return matchmaking != nullptr && matchmaking->is_in_duel(steamId);
}

bool CupService::player_is_busy(const std::string& steamId, std::string& reasonOut)
{
    std::lock_guard<std::mutex> lock(providerMutex_);
    if (busyPlayers_.count(steamId) == 0) {
        return false;
    }
    reasonOut = "You are playing in tonight's " + cupTitle_ + ", so matchmaking is off until your team is out or the cup "
                "ends. Your cup matches come up in the launcher by themselves.";
    return true;
}

std::vector<std::string> CupService::map_pool_locked()
{
    MatchmakingService* matchmaking = nullptr;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        matchmaking = matchmaking_;
    }
    std::vector<std::string> pool;
    if (matchmaking != nullptr) {
        for (const auto& entry : twoVTwo_ ? matchmaking->wingman_map_pool() : matchmaking->map_pool()) {
            pool.push_back(entry.first);
        }
    }
    if (pool.empty()) {
        pool = twoVTwo_ ? std::vector<std::string>{"Shortdust", "Lake", "Inferno", "Overpass", "Vertigo", "Cobblestone", "Shortnuke"}
                        : std::vector<std::string>{"Mirage", "Inferno", "Nuke", "Ancient", "Anubis", "Overpass", "Dust 2"};
    }
    return pool;
}

// A map from the pool at random, not the one the newest other cup used while
// there are others.
std::string CupService::pick_week_map_locked(unsigned long long skipCupId)
{
    std::vector<std::string> lastWeek;
    std::vector<std::tuple<unsigned long long, long long, std::string>> recent;
    if (repository_.recent_cups(3, recent)) {
        for (const auto& row : recent) {
            if (std::get<0>(row) == skipCupId) continue;
            std::string text;
            bool found = false;
            if (!repository_.get_cup(std::get<0>(row), text, found) || !found) continue;
            std::string parseError;
            const std::string map = json::parse(text, parseError)["weekMap"].as_string();
            if (!map.empty()) {
                lastWeek.push_back(map);
                break;
            }
        }
    }
    std::random_device device;
    const std::vector<std::string> picked = cup::pick_maps(map_pool_locked(), lastWeek, 1, device());
    return picked.empty() ? std::string("Mirage") : picked.front();
}

void CupService::notify_players_locked(const std::vector<std::string>& ids, const std::string& title,
                                       const std::string& detail, long long now)
{
    for (const std::string& id : ids) {
        const unsigned long long steamId = std::strtoull(id.c_str(), nullptr, 10);
        if (steamId != 0) {
            repository_.add_notification(steamId, "cup", title, detail, "{}", now);
        }
    }
}

// ---------------------------------------------------------------------------
// The weekly clock
// ---------------------------------------------------------------------------

// Moves the cup on: sign-up, check-in, teams, rounds, the end and the prizes.
void CupService::tick_locked(long long now)
{
    Settings settings;
    if (!load_settings_locked(settings) || !settings.enabled) {
        return;
    }
    Cup cup;
    std::string error;
    if (!current_cup_locked(now, cup, error)) {
        return;
    }
    bool changed = false;
    if (cup.status == "signup" && now >= cup.startsAt - settings.checkinOpensMinutes * 60LL) {
        cup.status = "checkin";
        std::vector<std::string> ids;
        for (const Entry& entry : cup.entries) {
            for (const Player& player : entry.players) ids.push_back(player.id);
        }
        notify_players_locked(ids, "Check in for the " + cupTitle_ + "",
                              "Check-in is open until " + clock_text(cup.startsAt - settings.checkinClosesMinutes * 60LL) +
                                  " UK time. Open Play, Weekly Cup" + std::string(twoVTwo_ ? ", choose 2v2," : "") +
                                  " and press Check in, or you will not be in it.",
                              now);
        log("cup " + std::to_string(cup.cupId) + ": check-in open");
        changed = true;
    }
    if (cup.status == "checkin" && now >= cup.startsAt - settings.checkinClosesMinutes * 60LL) {
        make_teams_locked(cup, now);
        changed = true;
    }
    if (cup.status == "finished" && !cup.casesDone && cup.caseAttempts < 100) {
        // Prize cases still owed (the case pool or the inventory said no last time).
        const std::string before = cup_to_json(cup).serialize();
        grant_cases_locked(cup, now);
        changed = changed || cup_to_json(cup).serialize() != before;
    }
    if (cup.status == "finished" && !cup.starsDone && cup.starAttempts < 100) {
        // Prize Stars still owed (24 Nov 2026), tried every tick like the cases.
        const std::string before = cup_to_json(cup).serialize();
        grant_stars_locked(cup, now);
        changed = changed || cup_to_json(cup).serialize() != before;
    }
    if (cup.status == "running") {
        const std::string before = cup_to_json(cup).serialize();
        watch_matches_locked(cup, now);
        if (now >= cup.startsAt) {
            start_matches_locked(cup, now);
        }
        finish_locked(cup, now);
        changed = changed || cup_to_json(cup).serialize() != before;
    }
    if (changed) {
        save_cup_locked(cup);
    } else {
        // Keep the busy list right after a restart.
        note_players_locked(cup);
    }
}

// Makes the teams. Friends who signed up together stay together.
void CupService::make_teams_locked(Cup& cup, long long now)
{
    Settings settings;
    load_settings_locked(settings);
    {
        // The week's map is fixed from here on; if it has left the map pool
        // since it was drawn, draw again.
        const std::vector<std::string> pool = map_pool_locked();
        if (cup.weekMap.empty() || std::find(pool.begin(), pool.end(), cup.weekMap) == pool.end()) {
            const std::string was = cup.weekMap;
            cup.weekMap = pick_week_map_locked(cup.cupId);
            log("cup " + std::to_string(cup.cupId) + " map " + (was.empty() ? std::string("none") : was) +
                " is not in the pool; tonight is " + cup.weekMap);
        }
    }
    std::vector<cup::Group> groups;
    std::vector<std::string> everyone;
    for (const Entry& entry : cup.entries) {
        cup::Group group;
        group.entryId = entry.entryId;
        group.signedUpAt = entry.signedUpAt;
        for (const Player& player : entry.players) {
            if (entry.checkedIn.count(player.id) == 0) continue;
            const int rating = repository_.rating_of(std::strtoull(player.id.c_str(), nullptr, 10), 1000);
            group.players.push_back(cup::Player{player.id, player.name, rating});
            everyone.push_back(player.id);
        }
        if (!group.players.empty()) groups.push_back(std::move(group));
    }
    const int teamSize = twoVTwo_ ? cup::kTeamSize2v2 : cup::kTeamSize;
    const cup::TeamsResult made = cup::build_teams(groups, settings.maxTeams, teamSize, twoVTwo_);
    const int fewestTeams = std::max(2, settings.minTeams);
    if (made.teams.size() < static_cast<std::size_t>(fewestTeams)) {
        cup.status = "cancelled";
        cup.note = "Not enough players checked in (" + std::to_string(everyone.size()) + "). The cup needs at least " +
                   std::to_string(fewestTeams * teamSize) + ". See you next week.";
        notify_players_locked(everyone, "Tonight's " + cupTitle_ + " is off", cup.note, now);
        log("cup " + std::to_string(cup.cupId) + " cancelled: " + cup.note);
        return;
    }

    // 24 Dec 2026: the extras this cup pays are fixed now, when check-in
    // closes, and saved with it (cup_extras.hpp). Never in the Major.
    cup.paidAt = now;
    for (int i = 0; i < 3; ++i) {
        cup.bonus[i] = 1;
        cup.memberDays[i] = settings.membersOn && !settings.memberKind[i].empty() ? settings.memberDays[i] : 0;
        cup.memberKind[i] = settings.membersOn ? settings.memberKind[i] : "";
    }
    if (settings.doubleOn) {
        cup.bonus[0] = settings.doubleMoney;
        cup.bonus[1] = settings.doubleCases;
        cup.bonus[2] = settings.doubleStars;
    }

    cup.teams.clear();
    for (std::size_t index = 0; index < made.teams.size(); ++index) {
        const cup::Team& source = made.teams[index];
        Team team;
        team.teamNo = static_cast<int>(index) + 1;
        team.average = source.average();
        const cup::Player* top = &source.players.front();
        for (const cup::Player& player : source.players) {
            team.players.push_back(Player{player.id, player.name, player.rating});
            if (player.rating > top->rating) top = &player;
        }
        // A five-stack plays under its leader's name; a mixed team under its best player's.
        std::string name = top->name;
        if (source.entryIds.size() == 1) {
            for (const Entry& entry : cup.entries) {
                if (entry.entryId != source.entryIds.front()) continue;
                for (const Player& player : entry.players) {
                    if (player.id == entry.leaderId) name = player.name;
                }
            }
        }
        team.name = "Team " + (name.empty() ? std::to_string(team.teamNo) : name);
        cup.teams.push_back(std::move(team));
    }
    cup.subs.clear();
    for (const cup::Player& player : made.subs) cup.subs.push_back(Player{player.id, player.name, player.rating});

    // The bracket: standard seeding, byes for the top seeds.
    const int teamCount = static_cast<int>(cup.teams.size());
    const int size = cup::bracket_size(teamCount);
    cup.rounds = cup::round_count(size);
    const std::vector<int> order = cup::seed_order(size);
    cup.matches.clear();
    int matchNo = 0;
    for (int round = 1; round <= cup.rounds; ++round) {
        const int count = size >> round;
        for (int slot = 0; slot < count; ++slot) {
            Match match;
            match.matchNo = ++matchNo;
            match.round = round;
            match.slot = slot;
            if (round == 1) {
                const int seedA = order[static_cast<std::size_t>(slot * 2)];
                const int seedB = order[static_cast<std::size_t>(slot * 2 + 1)];
                match.teamA = seedA <= teamCount ? seedA : 0;
                match.teamB = seedB <= teamCount ? seedB : 0;
                match.bye = match.teamA == 0 || match.teamB == 0;
            }
            cup.matches.push_back(match);
        }
    }
    if (cup.rounds >= 2) {
        Match third;
        third.matchNo = ++matchNo;
        third.round = cup.rounds;
        third.slot = 1;
        third.third = true;
        cup.matches.push_back(third);
    }
    cup.status = "running";
    cup.note.clear();
    log("cup " + std::to_string(cup.cupId) + ": " + std::to_string(teamCount) + " teams, " +
        std::to_string(cup.subs.size()) + " subs, " + std::to_string(cup.rounds) + " rounds");

    // Byes go through at once.
    for (Match& match : cup.matches) {
        if (match.round == 1 && match.bye) {
            const int through = match.teamA != 0 ? match.teamA : match.teamB;
            advance_locked(cup, match, through, 0, 0, "A bye into the next round.", now);
        }
    }

    // Everybody is told where they are.
    for (const Team& team : cup.teams) {
        std::string opponent;
        for (const Match& match : cup.matches) {
            if (match.round != 1 || match.bye) continue;
            if (match.teamA == team.teamNo || match.teamB == team.teamNo) {
                const Team* other = team_by_no(cup, match.teamA == team.teamNo ? match.teamB : match.teamA);
                opponent = other != nullptr ? other->name : std::string();
            }
        }
        std::string detail = "You are on " + team.name + " (seed " + std::to_string(team.teamNo) + "). ";
        detail += opponent.empty() ? std::string("You have a bye into the next round.")
                                   : "First match against " + opponent + " from " + clock_text(cup.startsAt) +
                                         " UK time. Keep the launcher open: the match comes up there to accept.";
        detail += " Every match tonight is on " + cup.weekMap + ".";
        notify_players_locked(team_ids(&team), "Your " + cupTitle_ + " team", detail, now);
    }
    std::vector<std::string> subIds;
    for (const Player& player : cup.subs) subIds.push_back(player.id);
    notify_players_locked(subIds, "You are a sub in the " + cupTitle_ + "",
                          "Every team was full, so you are a sub tonight. Keep the launcher open: if a player does "
                          "not accept a match, you are put in their place.",
                          now);
}

// ---------------------------------------------------------------------------
// The bracket moving on
// ---------------------------------------------------------------------------

// A match is over: the winner goes to the next round.
void CupService::advance_locked(Cup& cup, Match& match, int winnerTeam, int scoreA, int scoreB,
                                const std::string& note, long long now)
{
    match.status = "done";
    match.winner = winnerTeam;
    match.scoreA = scoreA;
    match.scoreB = scoreB;
    match.finishedAt = now;
    if (!note.empty()) match.note = note;
    const int loserTeam = match.bye ? 0 : (match.teamA == winnerTeam ? match.teamB : match.teamA);

    if (match.third) {
        if (Team* winner = team_by_no(cup, winnerTeam)) winner->place = 3;
        if (Team* loser = team_by_no(cup, loserTeam)) loser->out = true;
        if (Team* winner = team_by_no(cup, winnerTeam)) winner->out = true;
        return;
    }
    if (match.round == cup.rounds) {
        if (Team* winner = team_by_no(cup, winnerTeam)) {
            winner->place = 1;
            winner->out = true;
        }
        if (Team* loser = team_by_no(cup, loserTeam)) {
            loser->place = 2;
            loser->out = true;
        }
        return;
    }
    // On to the next round.
    for (Match& next : cup.matches) {
        if (next.third || next.round != match.round + 1 || next.slot != match.slot / 2) continue;
        (match.slot % 2 == 0 ? next.teamA : next.teamB) = winnerTeam;
    }
    if (loserTeam == 0) return;
    if (match.round == cup.rounds - 1) {
        // A semi-final's loser plays for third place.
        for (Match& third : cup.matches) {
            if (!third.third) continue;
            (match.slot % 2 == 0 ? third.teamA : third.teamB) = loserTeam;
        }
    } else if (Team* loser = team_by_no(cup, loserTeam)) {
        loser->out = true;
    }
}

// Starts every match that can start.
void CupService::start_matches_locked(Cup& cup, long long now)
{
    MatchmakingService* matchmaking = nullptr;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        matchmaking = matchmaking_;
    }
    if (matchmaking == nullptr) {
        return;
    }
    Settings settings;
    load_settings_locked(settings);
    std::vector<Match*> due;
    for (Match& match : cup.matches) {
        if (match.status == "waiting" && match.teamA != 0 && match.teamB != 0 && !match.bye) due.push_back(&match);
    }
    std::stable_sort(due.begin(), due.end(), [](const Match* a, const Match* b) {
        return a->round != b->round ? a->round < b->round : a->matchNo < b->matchNo;
    });
    // 24 Dec 2026: the cup's own cap of servers at once (the 2v2 cup: 4).
    // A cup only ever starts on a free server, never one a match is on.
    int onServers = 0;
    for (const Match& match : cup.matches) {
        if (match.status == "starting" || match.status == "live") ++onServers;
    }
    for (Match* match : due) {
        if (matchmaking->free_server_seats() <= 0) {
            break;
        }
        if (settings.maxServers > 0 && onServers >= settings.maxServers) {
            break;
        }
        // The round's map, picked when the round's first match starts; the
        // final gets three, and the third place match its own.
        if (match->maps.empty()) {
            // One map for the whole night: the final's three games are all on it.
            if (cup.weekMap.empty()) cup.weekMap = pick_week_map_locked(cup.cupId);
            const bool final = !match->third && match->round == cup.rounds;
            match->maps.assign(final ? 3 : 1, cup.weekMap);
        }
        const Team* a = team_by_no(cup, match->teamA);
        const Team* b = team_by_no(cup, match->teamB);
        if (a == nullptr || b == nullptr || match->maps.empty()) continue;
        // 10 Nov 2026: a break after either team's last match, with a heads-up.
        {
            long long lastEnded = 0;
            for (const Match& before : cup.matches) {
                // A team's matches come one after another, so the newest finished
                // match either team was in is the one just played.
                if (&before == match || before.bye || before.status != "done") continue;
                const bool shares = before.teamA == match->teamA || before.teamB == match->teamA ||
                                    before.teamA == match->teamB || before.teamB == match->teamB;
                if (shares) lastEnded = std::max(lastEnded, before.finishedAt);
            }
            if (lastEnded > 0 && now < lastEnded + kBreakSeconds) {
                const std::string startsNote =
                    "Starts at " + clock_text(lastEnded + kBreakSeconds) + " UK time, after a short break.";
                if (match->note != startsNote) {
                    match->note = startsNote;
                    std::vector<std::string> ids = team_ids(a);
                    const std::vector<std::string> idsB = team_ids(b);
                    ids.insert(ids.end(), idsB.begin(), idsB.end());
                    notify_players_locked(ids, "" + cupTitle_ + ": " + round_name(cup, *match) + " at " +
                                                   clock_text(lastEnded + kBreakSeconds),
                                          a->name + " vs " + b->name + ". Leave your last game and keep the launcher "
                                          "open on screen: the match comes up there and has to be accepted within " +
                                              std::to_string(settings.readySeconds) + " seconds.",
                                          now);
                    log("cup match " + std::to_string(match->matchNo) + ": break until " +
                        clock_text(lastEnded + kBreakSeconds));
                }
                continue;
            }
        }
        MatchmakingService::CupMatchSpec spec;
        spec.lobbyId = "cup-" + std::to_string(cup.cupId) + "-" + std::to_string(match->matchNo) + "-" +
                       std::to_string(match->attempts + 1);
        spec.teamNames = {a->name, b->name};
        for (const Player& player : a->players) spec.players[0].emplace_back(player.id, player.name);
        for (const Player& player : b->players) spec.players[1].emplace_back(player.id, player.name);
        spec.maps = match->maps;
        spec.readySeconds = settings.readySeconds;
        spec.mode = twoVTwo_ ? "wingman" : "competitive";
        std::string error;
        if (!matchmaking->start_cup_match(spec, error)) {
            if (match->note != error) {
                match->note = error;
                log("cup match " + std::to_string(match->matchNo) + " waits: " + error);
            }
            continue;
        }
        match->status = "starting";
        ++onServers;
        match->lobbyId = spec.lobbyId;
        match->attempts += 1;
        match->startedAt = now;
        match->note.clear();
        std::vector<std::string> ids = team_ids(a);
        const std::vector<std::string> idsB = team_ids(b);
        ids.insert(ids.end(), idsB.begin(), idsB.end());
        std::string maps;
        for (const std::string& map : match->maps) maps += (maps.empty() ? "" : ", ") + map;
        notify_players_locked(ids, "" + cupTitle_ + ": " + round_name(cup, *match) + " now",
                              a->name + " vs " + b->name + " on " + maps + ". Accept it in the launcher.", now);
        log("cup match " + std::to_string(match->matchNo) + " started: " + a->name + " vs " + b->name + " on " + maps);
    }
}

// Watches the matches that are on, and swaps players who did not turn up.
void CupService::watch_matches_locked(Cup& cup, long long now)
{
    MatchmakingService* matchmaking = nullptr;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        matchmaking = matchmaking_;
    }
    if (matchmaking == nullptr) {
        return;
    }
    for (Match& match : cup.matches) {
        if (match.status != "starting" && match.status != "live") continue;
        const MatchmakingService::CupLobbyStatus status = matchmaking->cup_lobby_status(match.lobbyId);
        if (status.exists && (status.phase == "changing_map" || status.phase == "complete")) {
            match.status = "live";
            continue;
        }
        if (!status.ended) {
            continue;
        }
        Team* a = team_by_no(cup, match.teamA);
        Team* b = team_by_no(cup, match.teamB);
        if (status.endState == "cancelled" && match.status == "starting") {
            // The ready check fell through. Who did not accept is swapped for
            // a sub who is online; with nobody left to swap in, the side
            // missing more players loses the match.
            int missingA = 0;
            int missingB = 0;
            for (const std::string& id : status.notAccepted) {
                for (Team* team : {a, b}) {
                    if (team == nullptr) continue;
                    for (Player& player : team->players) {
                        if (player.id != id) continue;
                        bool swapped = false;
                        for (auto sub = cup.subs.begin(); sub != cup.subs.end(); ++sub) {
                            const long long seen = matchmaking->launcher_last_seen(sub->id);
                            if (seen == 0 || now - seen > kSubOnlineSeconds) continue;
                            log("cup: " + sub->name + " comes in for " + player.name + " on " + team->name);
                            notify_players_locked({sub->id}, "You are in: " + team->name,
                                                  "You are taking " + player.name + "'s place in the " + cupTitle_ + ". "
                                                  "Accept the match when it comes up.",
                                                  now);
                            notify_players_locked({player.id}, "You lost your " + cupTitle_ + " place",
                                                  "You did not accept your cup match, so a sub took your place.", now);
                            player = *sub;
                            cup.subs.erase(sub);
                            swapped = true;
                            break;
                        }
                        if (!swapped) (team == a ? missingA : missingB) += 1;
                    }
                }
            }
            // 10 Nov 2026: a missed ready check no longer decides a match on
            // the spot. Everyone missing was replaced (or nobody was named):
            // try again, and that is not the teams' fault. Players missing:
            // try again up to cup::kMaxMissedChecks real missed checks. After
            // that the side missing more players loses; when both sides are
            // missing the same number, nobody is handed the match on seed: it
            // waits for an admin. Round 2 (same day): missed checks are counted
            // on their own, so starts that failed for want of a server never
            // use up a team's tries.
            cup::StartCounts counts{match.missedChecks, match.startFailures};
            const cup::AfterFailedStart next = cup::after_failed_start(counts, missingA, missingB);
            match.missedChecks = counts.missedChecks;
            match.startFailures = counts.startFailures;
            if (missingA == 0 && missingB == 0) {
                if (next == cup::AfterFailedStart::TryAgain) {
                    match.status = "waiting";
                    match.note = "Starting again: not everybody accepted.";
                } else {
                    match.status = "stuck";
                    match.note = "The match would not get going after " + std::to_string(match.startFailures) +
                                 " tries. An admin needs to set the winner or start it again.";
                }
                continue;
            }
            if (next == cup::AfterFailedStart::TryAgain) {
                match.status = "waiting";
                match.note = "Starting again: " + std::to_string(missingA + missingB) +
                             " players did not accept. Try " + std::to_string(match.missedChecks + 1) + " of " +
                             std::to_string(cup::kMaxMissedChecks) + ".";
                log("cup match " + std::to_string(match.matchNo) + ": ready check missed (" +
                    std::to_string(missingA) + " and " + std::to_string(missingB) + " missing), trying again");
                continue;
            }
            if (next == cup::AfterFailedStart::Stuck) {
                match.status = "stuck";
                match.note = std::string("Neither team had ") + (twoVTwo_ ? "both" : "five") + " players ready after " + std::to_string(match.missedChecks) +
                             " tries. An admin needs to set the winner or start it again.";
                log("cup match " + std::to_string(match.matchNo) + " is stuck: both teams missed the ready check");
                continue;
            }
            const int winner = next == cup::AfterFailedStart::TeamALoses ? match.teamB : match.teamA;
            const Team* loser = team_by_no(cup, winner == match.teamA ? match.teamB : match.teamA);
            advance_locked(cup, match, winner, 0, 0,
                           (loser != nullptr ? loser->name : std::string("A team")) +
                               std::string(twoVTwo_ ? " did not have both players ready after " : " did not have five players ready after ") + std::to_string(match.missedChecks) +
                               " tries, so the match went the other way.",
                           now);
            continue;
        }
        if (status.endState == "failed" || (status.endState == "cancelled" && match.status == "live")) {
            // No server, or the server fell over: never counted against a team.
            cup::StartCounts counts{match.missedChecks, match.startFailures};
            const cup::AfterFailedStart next = cup::after_failed_start(counts, 0, 0);
            match.startFailures = counts.startFailures;
            if (next == cup::AfterFailedStart::TryAgain) {
                match.status = "waiting";
                match.note = "Starting again: " + status.reason;
            } else {
                match.status = "stuck";
                match.note = "It would not start (" + status.reason +
                             "). An admin needs to set the winner or start it again.";
            }
            continue;
        }
        // It ended but no series result came: give the result a little time.
        if (now - status.endedAt > kResultGraceSeconds) {
            match.status = "stuck";
            match.note = "The match ended without a result reaching the host. An admin needs to set the winner.";
            log("cup match " + std::to_string(match.matchNo) + " is stuck: no result");
        }
    }
}

bool CupService::on_series_result(const EloSeriesResult& result)
{
    // "cup-<cupId>-<matchNo>-<attempt>"
    unsigned long long cupId = 0;
    int matchNo = 0;
    if (std::sscanf(result.matchId.c_str(), "cup-%llu-%d-", &cupId, &matchNo) != 2) {
        return true;
    }
    Broadcaster broadcaster;
    bool saved = true;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::string error;
        if (!repository_.ensure_connected(error) || !repository_.ensure_cup_schema(error)) {
            log("series result for " + result.matchId + " could not be stored yet: " + error);
            return false;
        }
        std::string text;
        bool found = false;
        if (!repository_.get_cup(cupId, text, found)) {
            log("series result for " + result.matchId + " could not be stored yet: " + repository_.last_error());
            return false;
        }
        if (!found) {
            return true;
        }
        std::string parseError;
        Cup cup = cup_from_json(json::parse(text, parseError));
        cup.cupId = cupId;
        const long long now = static_cast<long long>(std::time(nullptr));
        for (Match& match : cup.matches) {
            if (match.matchNo != matchNo || match.lobbyId != result.matchId || match.status == "done") continue;
            if (result.winner < 0) {
                match.status = "stuck";
                match.note = "The match ended with no winner. An admin needs to set the winner.";
            } else {
                const int winner = result.winner == 0 ? match.teamA : match.teamB;
                advance_locked(cup, match, winner, result.seriesScore[0], result.seriesScore[1],
                               result.forfeit ? std::string("Won by forfeit.") : std::string(), now);
                const Team* a = team_by_no(cup, match.teamA);
                const Team* b = team_by_no(cup, match.teamB);
                const Team* w = team_by_no(cup, winner);
                std::vector<std::string> ids = team_ids(a);
                const std::vector<std::string> idsB = team_ids(b);
                ids.insert(ids.end(), idsB.begin(), idsB.end());
                if (w != nullptr && a != nullptr && b != nullptr) {
                    notify_players_locked(ids, "" + cupTitle_ + ": " + w->name + " win",
                                          a->name + " " + std::to_string(result.seriesScore[0]) + " - " +
                                              std::to_string(result.seriesScore[1]) + " " + b->name + " (" +
                                              round_name(cup, match) + ").",
                                          now);
                }
                log("cup match " + std::to_string(matchNo) + " won by team " + std::to_string(winner));
            }
            finish_locked(cup, now);
            saved = save_cup_locked(cup);
            break;
        }
        if (broadcastOwed_) {
            broadcastOwed_ = false;
            broadcaster = broadcaster_;
        }
    }
    if (broadcaster) {
        try {
            broadcaster(twoVTwo_ ? "cup2.update" : "cup.update", "{}");
        } catch (...) {
        }
    }
    return saved;
}

void CupService::finish_locked(Cup& cup, long long now)
{
    if (cup.status != "running") return;
    // A third place match missing a side: one semi-final was a team with a
    // bye in it, so there is no loser to come. The team that is there takes
    // third without playing (with three teams, for example).
    for (Match& third : cup.matches) {
        if (!third.third || third.status == "done") continue;
        bool semisDone = true;
        for (const Match& semi : cup.matches) {
            if (!semi.third && semi.round == cup.rounds - 1 && semi.status != "done") semisDone = false;
        }
        if (!semisDone || (third.teamA != 0 && third.teamB != 0)) continue;
        third.bye = true;
        const int present = third.teamA != 0 ? third.teamA : third.teamB;
        if (present != 0) {
            advance_locked(cup, third, present, 0, 0, "No opponent: third place without playing.", now);
        } else {
            third.status = "done";
            third.finishedAt = now;
        }
    }
    for (const Match& match : cup.matches) {
        const bool counts = match.third || match.round == cup.rounds;
        if (counts && match.status != "done") return;
    }
    cup.status = "finished";
    if (!cup.paid) {
        // Each placed team's share, split evenly between its players.
        for (Team& team : cup.teams) {
            if (team.place < 1 || team.place > 3 || team.players.empty()) continue;
            // 29 Nov 2026: a player swapped out who keeps a prize shares the
            // team's money with the rest, so the team's total stays the same.
            const std::vector<const Player*> paid = prize_players(team);
            const long long each = cup::prize_per_player(cup.prizeCents, cup.split[team.place - 1],
                                                         static_cast<int>(paid.size()));
            for (const Player* receiver : paid) {
                const Player& player = *receiver;
                const unsigned long long steamId = std::strtoull(player.id.c_str(), nullptr, 10);
                if (steamId == 0 || each <= 0) continue;
                bool already = false;
                std::string error;
                const std::string ref = "cup:" + std::to_string(cup.cupId) + ":" + std::to_string(team.place) + ":" + player.id;
                if (repository_.wallet_credit(steamId, each, "cup_prize", ref, 0,
                                              "" + cupTitle_ + " " + place_word(team.place) + " place", now, already, error)) {
                    repository_.bump_inventory_version(steamId);
                } else {
                    log("prize for " + player.id + " not paid: " + error);
                }
            }
            const int place = team.place - 1;
            std::string cases;
            if (cup.casesExpensive[place] > 0) cases = std::to_string(cup.casesExpensive[place]) + " expensive";
            if (cup.casesMedium[place] > 0) {
                cases += (cases.empty() ? "" : " and ") + std::to_string(cup.casesMedium[place]) + " medium";
            }
            std::string detail = team.name + " finished " + place_word(team.place) + ". Your prize is in your wallet" +
                                 (cases.empty() ? std::string(".") : ", and your " + cases + " cases are in your inventory.");
            if (cup.stars[place] > 0) {
                detail += " You also get " + stars_words(cup.stars[place]) + " for the Season Pass.";
            }
            std::vector<std::string> told;
            for (const Player* receiver : paid) told.push_back(receiver->id);
            notify_players_locked(told, "" + cupTitle_ + ": " + place_word(team.place) + " place", detail, now);
        }
        cup.paid = true;
    }
    grant_cases_locked(cup, now);
    grant_stars_locked(cup, now);
    log("cup " + std::to_string(cup.cupId) + " finished");
}

// Gives the prize Stars still owed (24 Nov 2026). True when everyone has theirs.
bool CupService::grant_stars_locked(Cup& cup, long long now)
{
    if (cup.starsDone) return true;
    if (cup.status != "finished") return false;
    if (cup.stars[0] <= 0 && cup.stars[1] <= 0 && cup.stars[2] <= 0) {
        cup.starsDone = true;  // this cup pays no Stars
        return true;
    }
    std::shared_ptr<TeamRewardGranter> granter;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        granter = granter_;
    }
    if (!granter) return false;
    // Tried every tick until it works, like the cases; after 100 tries it
    // stops and says so in the log.
    if (cup.starAttempts >= 100) return false;
    cup.starAttempts += 1;
    bool all = true;
    for (const Team& team : cup.teams) {
        if (team.place < 1 || team.place > 3) continue;
        const long long stars = cup.stars[team.place - 1];
        for (const Player* receiver : prize_players(team)) {
            const Player& player = *receiver;
            const std::string key = std::to_string(team.place) + ":" + player.id;
            if (cup.starsGiven.count(key) != 0) continue;
            const unsigned long long steamId = std::strtoull(player.id.c_str(), nullptr, 10);
            if (steamId == 0 || stars <= 0) {
                cup.starsGiven.insert(key);
                continue;
            }
            // The ledger key makes a second try a no-op, even if this cup's
            // own record of it was lost.
            const std::string ref = "cupstars:" + std::to_string(cup.cupId) + ":" + key;
            std::string error;
            if (!granter->credit_stars(steamId, stars, ref, "" + cupTitle_ + " " + place_word(team.place) + " place", error)) {
                log("cup " + std::to_string(cup.cupId) + ": Stars for " + player.id + " not given: " + error);
                all = false;
                continue;
            }
            cup.starsGiven.insert(key);
            repository_.bump_inventory_version(steamId);
        }
    }
    if (all) {
        cup.starsDone = true;
        log("cup " + std::to_string(cup.cupId) + ": every prize Star given");
    } else if (cup.starAttempts >= 100) {
        log("cup " + std::to_string(cup.cupId) + ": some prize Stars could not be given after 100 tries");
    }
    (void)now;
    return all;
}

// Gives the prize cases still owed. True when everyone has theirs.
bool CupService::grant_cases_locked(Cup& cup, long long now)
{
    if (cup.casesDone) return true;
    if (cup.status != "finished") return false;
    std::shared_ptr<TeamRewardGranter> granter;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        granter = granter_;
    }
    if (!granter) return false;
    // Tried every tick until it works; after 100 tries (about 8 minutes) it
    // stops and says so in the log, for an admin to look at.
    if (cup.caseAttempts >= 100) return false;
    cup.caseAttempts += 1;
    bool all = true;
    for (const Team& team : cup.teams) {
        if (team.place < 1 || team.place > 3) continue;
        const int expensive = cup.casesExpensive[team.place - 1];
        const int medium = cup.casesMedium[team.place - 1];
        for (const Player* receiver : prize_players(team)) {
            const Player& player = *receiver;
            const std::string key = std::to_string(team.place) + ":" + player.id;
            if (cup.casesGiven.count(key) != 0) continue;
            const unsigned long long steamId = std::strtoull(player.id.c_str(), nullptr, 10);
            if (steamId == 0 || expensive + medium <= 0) {
                cup.casesGiven.insert(key);
                continue;
            }
            std::vector<std::string>& roll = cup.caseRolls[key];
            std::string error;
            if (roll.empty()) {
                if (!granter->roll_cases(0, medium, expensive, roll, error)) {
                    log("cup " + std::to_string(cup.cupId) + ": cases for " + player.id + " not rolled: " + error);
                    roll.clear();
                    all = false;
                    continue;
                }
                // Written down before they are given. Not written down, not
                // given (23 Dec 2026): the next try would roll and give others.
                if (!save_cup_locked(cup)) {
                    roll.clear();
                    all = false;
                    continue;
                }
            }
            // Given once even if the host stops before the cup is saved (25 Dec
            // 2026, review round 2): fixed uids, looked for first, and what does
            // not fit is paid first under a fixed key (inventory_manager_cases_once.cpp).
            bool already = false;
            if (!granter->grant_cases_once(steamId, roll, cup_extras::case_uid_stem(cup.cupId, key, false), already, error)) {
                log("cup " + std::to_string(cup.cupId) + ": cases for " + player.id + " not given: " + error);
                all = false;
                continue;
            }
            cup.casesGiven.insert(key);
            repository_.bump_inventory_version(steamId);
            if (!save_cup_locked(cup)) return false;
        }
    }
    if (all) {
        cup.casesDone = true;
        log("cup " + std::to_string(cup.cupId) + ": every prize case given");
    } else if (cup.caseAttempts >= 100) {
        log("cup " + std::to_string(cup.cupId) + ": some prize cases could not be given after 100 tries");
    }
    (void)now;
    return all;
}

// ---------------------------------------------------------------------------
// What the launcher sees
// ---------------------------------------------------------------------------

// The cup as the page gets it.
json::Value CupService::cup_json_locked(const Cup& cup, const std::string& viewerId, long long now) const
{
    json::Value out = json::Value::object();
    out.set("cupId", std::to_string(cup.cupId));
    out.set("status", cup.status);
    out.set("startsAt", cup.startsAt);
    out.set("startsText", uk_text(cup.startsAt));
    out.set("note", cup.note);
    out.set("now", now);
    out.set("rounds", static_cast<long long>(cup.rounds));
    out.set("weekMap", cup.weekMap);
    out.set("prizeCents", cup.prizeCents);
    json::Value casesExpensive = json::Value::array();
    json::Value casesMedium = json::Value::array();
    for (int i = 0; i < 3; ++i) {
        casesExpensive.push_back(static_cast<long long>(cup.casesExpensive[i]));
        casesMedium.push_back(static_cast<long long>(cup.casesMedium[i]));
    }
    out.set("casesExpensive", std::move(casesExpensive));
    out.set("casesMedium", std::move(casesMedium));
    json::Value starsOut = json::Value::array();
    for (long long count : cup.stars) starsOut.push_back(count);
    out.set("stars", std::move(starsOut));
    json::Value split = json::Value::array();
    for (int percent : cup.split) split.push_back(static_cast<long long>(percent));
    out.set("split", std::move(split));

    int signedUp = 0;
    int checkedIn = 0;
    json::Value mine = json::Value();
    for (const Entry& entry : cup.entries) {
        signedUp += static_cast<int>(entry.players.size());
        checkedIn += static_cast<int>(entry.checkedIn.size());
        bool viewerHere = false;
        for (const Player& player : entry.players) viewerHere = viewerHere || player.id == viewerId;
        if (!viewerHere) continue;
        mine = json::Value::object();
        mine.set("entryId", entry.entryId);
        mine.set("leader", entry.leaderId == viewerId);
        json::Value members = json::Value::array();
        for (const Player& player : entry.players) {
            json::Value member = json::Value::object();
            member.set("id", player.id);
            member.set("name", player.name);
            member.set("checkedIn", entry.checkedIn.count(player.id) != 0);
            member.set("you", player.id == viewerId);
            members.push_back(std::move(member));
        }
        mine.set("members", std::move(members));
        mine.set("checkedIn", entry.checkedIn.count(viewerId) != 0);
    }
    out.set("signedUp", static_cast<long long>(signedUp));
    out.set("checkedInCount", static_cast<long long>(checkedIn));
    out.set("entry", std::move(mine));

    int myTeam = 0;
    json::Value teams = json::Value::array();
    for (const Team& team : cup.teams) {
        json::Value value = json::Value::object();
        value.set("teamNo", static_cast<long long>(team.teamNo));
        value.set("name", team.name);
        value.set("average", static_cast<long long>(team.average));
        value.set("place", static_cast<long long>(team.place));
        value.set("out", team.out);
        json::Value players = json::Value::array();
        for (const Player& player : team.players) {
            json::Value p = json::Value::object();
            p.set("id", player.id);
            p.set("name", player.name);
            players.push_back(std::move(p));
            if (player.id == viewerId) myTeam = team.teamNo;
        }
        value.set("players", std::move(players));
        // Swapped out by an admin but still get a prize (29 Nov 2026).
        json::Value kept = json::Value::array();
        for (const Player& player : team.kept) {
            json::Value p = json::Value::object();
            p.set("id", player.id);
            p.set("name", player.name);
            kept.push_back(std::move(p));
        }
        value.set("kept", std::move(kept));
        teams.push_back(std::move(value));
    }
    out.set("teams", std::move(teams));
    out.set("myTeam", static_cast<long long>(myTeam));
    bool sub = false;
    json::Value subs = json::Value::array();
    for (const Player& player : cup.subs) {
        json::Value p = json::Value::object();
        p.set("id", player.id);
        p.set("name", player.name);
        subs.push_back(std::move(p));
        sub = sub || player.id == viewerId;
    }
    out.set("subs", std::move(subs));
    out.set("youAreSub", sub);

    json::Value matches = json::Value::array();
    for (const Match& match : cup.matches) {
        json::Value value = json::Value::object();
        value.set("matchNo", static_cast<long long>(match.matchNo));
        value.set("round", static_cast<long long>(match.round));
        value.set("slot", static_cast<long long>(match.slot));
        value.set("third", match.third);
        value.set("roundName", round_name(cup, match));
        value.set("teamA", static_cast<long long>(match.teamA));
        value.set("teamB", static_cast<long long>(match.teamB));
        value.set("bye", match.bye);
        value.set("maps", strings_json(match.maps));
        value.set("bestOf", static_cast<long long>(!match.third && match.round == cup.rounds ? 3 : 1));
        value.set("status", match.status);
        value.set("winner", static_cast<long long>(match.winner));
        value.set("scoreA", static_cast<long long>(match.scoreA));
        value.set("scoreB", static_cast<long long>(match.scoreB));
        value.set("note", match.note);
        matches.push_back(std::move(value));
    }
    out.set("matches", std::move(matches));
    return out;
}

// Request: how is the cup, and am I in it.
TeamHttpReply CupService::act_state(const Caller& caller)
{
    Cup cup;
    std::string error;
    if (!current_cup_locked(caller.now, cup, error)) {
        return fail(503, "The cup could not be read: " + error);
    }
    Settings settings;
    load_settings_locked(settings);
    json::Value result = cup_json_locked(cup, std::to_string(caller.steamId), caller.now);
    result.set("enabled", settings.enabled);
    result.set("checkinOpensAt", cup.startsAt - settings.checkinOpensMinutes * 60LL);
    result.set("checkinClosesAt", cup.startsAt - settings.checkinClosesMinutes * 60LL);
    result.set("maxTeams", static_cast<long long>(settings.maxTeams));
    if (json::Value extras = cup_extras::view(settings, twoVTwo_); !extras.is_null()) result.set("extras", std::move(extras));
    result.set("isAdmin", caller.admin.isAdmin && caller.admin.spawnItems);
    if (caller.admin.isAdmin && caller.admin.spawnItems) result.set("mapPool", strings_json(map_pool_locked()));
    result.set("you", std::to_string(caller.steamId));
    // Who would sign up with this player right now: their party, leader first.
    MatchmakingService* matchmaking = nullptr;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        matchmaking = matchmaking_;
    }
    json::Value party = json::Value::array();
    if (matchmaking != nullptr) {
        std::vector<unsigned long long> ids;
        for (const std::string& id : matchmaking->party_member_ids(std::to_string(caller.steamId))) {
            ids.push_back(std::strtoull(id.c_str(), nullptr, 10));
        }
        std::map<unsigned long long, std::string> names;
        repository_.get_shown_names(ids, names);
        for (unsigned long long id : ids) {
            json::Value member = json::Value::object();
            member.set("id", std::to_string(id));
            member.set("name", names.count(id) ? names[id] : std::to_string(id));
            party.push_back(std::move(member));
        }
    }
    result.set("party", std::move(party));
    // The last few cups, for the "last week" line.
    std::vector<std::tuple<unsigned long long, long long, std::string>> recent;
    repository_.recent_cups(6, recent);
    json::Value history = json::Value::array();
    for (const auto& row : recent) {
        if (std::get<2>(row) != "finished" || std::get<0>(row) == cup.cupId) continue;
        std::string text;
        bool found = false;
        if (!repository_.get_cup(std::get<0>(row), text, found) || !found) continue;
        std::string parseError;
        const Cup old = cup_from_json(json::parse(text, parseError));
        json::Value item = json::Value::object();
        item.set("startsAt", std::get<1>(row));
        item.set("map", old.weekMap);
        for (const Team& team : old.teams) {
            if (team.place == 1) item.set("winner", team.name);
            if (team.place == 2) item.set("second", team.name);
            if (team.place == 3) item.set("third", team.name);
        }
        history.push_back(std::move(item));
        if (history.size() >= 3) break;
    }
    result.set("history", std::move(history));
    return ok(std::move(result));
}

// Request: sign up, alone or with your party.
TeamHttpReply CupService::act_signup(const Caller& caller)
{
    if (caller.banned) {
        return fail(403, "This account is banned.");
    }
    Settings settings;
    load_settings_locked(settings);
    if (!settings.enabled) {
        return fail(409, "The " + cupTitle_ + " is switched off.");
    }
    Cup cup;
    std::string error;
    if (!current_cup_locked(caller.now, cup, error)) {
        return fail(503, "The cup could not be read: " + error);
    }
    // Signing up during check-in checks them in as well.
    if (cup.status == "checkin" && in_honour_duel(std::to_string(caller.steamId))) {
        return fail(409, kDuelFirst);
    }
    if (cup.status != "signup" && cup.status != "checkin") {
        return fail(409, cup.status == "running" ? "Tonight's cup has already started. Sign up for next week's once it "
                                                   "is finished."
                                                 : "Sign-ups are closed.");
    }
    MatchmakingService* matchmaking = nullptr;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        matchmaking = matchmaking_;
    }
    const std::string me = std::to_string(caller.steamId);
    std::vector<std::string> ids = matchmaking != nullptr ? matchmaking->party_member_ids(me) : std::vector<std::string>{};
    if (ids.empty()) ids.push_back(me);
    if (ids.front() != me) {
        return fail(409, "Only your party leader can sign your party up.");
    }
    if (ids.size() > static_cast<std::size_t>(twoVTwo_ ? cup::kTeamSize2v2 : cup::kTeamSize)) {
        return fail(409, twoVTwo_ ? "A party can have up to two players in the 2v2 cup."
                                  : "A party can have up to five players in the cup.");
    }
    // 15 Dec 2026: signing up again while already in the cup
    // updates the party's sign-up instead of refusing. New party members are
    // added (out of any sign-up of their own), the leader's own sign-up time
    // is kept so the party keeps its place in line, and everyone keeps their
    // check-in. Before this, a leader had to press Leave and sign up again,
    // which sent the party to the back and wiped every check-in.
    std::vector<unsigned long long> numeric;
    for (const std::string& id : ids) numeric.push_back(std::strtoull(id.c_str(), nullptr, 10));
    for (unsigned long long id : numeric) {
        bool banned = false;
        repository_.is_player_banned(id, caller.now, banned);
        if (banned) {
            return fail(403, "A player in your party is banned, so the party cannot sign up.");
        }
    }
    // 24 Dec 2026: nobody signs up for one cup while playing in the other.
    {
        OtherCupBusy otherBusy;
        {
            std::lock_guard<std::mutex> lock(providerMutex_);
            otherBusy = otherCupBusy_;
        }
        for (const std::string& id : ids) {
            std::string why;
            if (otherBusy && otherBusy(id, why)) {
                return fail(409, id == me ? why : "A player in your party is playing in the other cup right now.");
            }
        }
    }
    const auto in_party = [&ids](const std::string& id) { return std::find(ids.begin(), ids.end(), id) != ids.end(); };
    long long earliest = caller.now;
    std::string keptEntryId;
    std::vector<std::string> before;  // the leader's sign-up as it was
    std::set<std::string> wasCheckedIn;
    std::vector<Entry> others;
    for (const Entry& entry : cup.entries) {
        bool touches = false;
        for (const Player& player : entry.players) touches = touches || in_party(player.id);
        if (!touches) {
            others.push_back(entry);
            continue;
        }
        const bool mine = entry.leaderId == me;
        // 17 Dec 2026: only the leader's own earlier sign-up keeps its place
        // in line. Taking the earliest time of every sign-up the party touched
        // let a leader jump the queue by inviting one player who signed up
        // early on their own.
        if (mine) {
            keptEntryId = entry.entryId;
            earliest = std::min(earliest, entry.signedUpAt);
        }
        Entry rest = entry;
        rest.players.clear();
        rest.checkedIn.clear();
        for (const Player& player : entry.players) {
            if (mine) before.push_back(player.id);
            if (in_party(player.id)) {
                if (entry.checkedIn.count(player.id) != 0) wasCheckedIn.insert(player.id);
                continue;
            }
            if (mine) {
                // Someone who has left the party stays in the cup on their own,
                // with the same place in line and their check-in.
                Entry solo;
                solo.entryId = "e" + std::to_string(++cup.entryCounter);
                solo.signedUpAt = entry.signedUpAt;
                solo.leaderId = player.id;
                solo.players.push_back(player);
                if (entry.checkedIn.count(player.id) != 0) solo.checkedIn.insert(player.id);
                others.push_back(std::move(solo));
                continue;
            }
            rest.players.push_back(player);
            if (entry.checkedIn.count(player.id) != 0) rest.checkedIn.insert(player.id);
        }
        if (!mine && !rest.players.empty()) {
            const bool hasLeader = std::any_of(rest.players.begin(), rest.players.end(),
                                               [&rest](const Player& player) { return player.id == rest.leaderId; });
            if (!hasLeader) rest.leaderId = rest.players.front().id;
            others.push_back(std::move(rest));
        }
    }
    if (!keptEntryId.empty() && std::set<std::string>(before.begin(), before.end()) ==
                                    std::set<std::string>(ids.begin(), ids.end())) {
        return fail(409, ids.size() > 1 ? "Your party is already signed up." : "You are already signed up.");
    }
    std::map<unsigned long long, std::string> names;
    repository_.get_shown_names(numeric, names);
    Entry entry;
    entry.entryId = keptEntryId.empty() ? "e" + std::to_string(++cup.entryCounter) : keptEntryId;
    entry.signedUpAt = earliest;
    entry.leaderId = me;
    for (unsigned long long id : numeric) {
        const std::string key = std::to_string(id);
        entry.players.push_back(Player{key, names.count(id) ? names[id] : key, 1000});
        if (wasCheckedIn.count(key) != 0) entry.checkedIn.insert(key);
    }
    // Signing up during check-in checks the player in.
    if (cup.status == "checkin") entry.checkedIn.insert(me);
    others.push_back(entry);
    cup.entries = std::move(others);
    if (!save_cup_locked(cup)) {
        return fail(503, "The sign-up could not be saved.");
    }
    std::vector<std::string> added;
    for (const Player& player : entry.players) {
        if (player.id != me && std::find(before.begin(), before.end(), player.id) == before.end()) {
            added.push_back(player.id);
        }
    }
    if (!added.empty()) {
        const std::string when =
            cup.status == "checkin"
                ? "Check in now, before " + clock_text(cup.startsAt - settings.checkinClosesMinutes * 60LL) + " UK time."
                : "Check in between " + clock_text(cup.startsAt - settings.checkinOpensMinutes * 60LL) + " and " +
                      clock_text(cup.startsAt - settings.checkinClosesMinutes * 60LL) + " UK time.";
        notify_players_locked(added, "Your party is in the " + cupTitle_ + "",
                              "Your party leader signed you up for " + uk_text(cup.startsAt) + ". " + when,
                              caller.now);
    }
    json::Value result = json::Value::object();
    if (!keptEntryId.empty()) {
        std::string addedNames;
        for (const std::string& id : added) {
            const unsigned long long key = std::strtoull(id.c_str(), nullptr, 10);
            if (!addedNames.empty()) addedNames += ", ";
            addedNames += names.count(key) ? names[key] : id;
        }
        result.set("message", "Your party's sign-up is updated" +
                                  (addedNames.empty() ? std::string(".") : ": " + addedNames + " added.") +
                                  " You keep your place in line and everyone's check-ins." +
                                  (cup.status == "checkin" && !added.empty()
                                       ? " Anyone new still has to press Check in."
                                       : std::string()));
        return ok(std::move(result));
    }
    result.set("message", std::string(entry.players.size() > 1 ? "Your party is" : "You are") + " signed up for " +
                              uk_text(cup.startsAt) + ". Check in between " +
                              clock_text(cup.startsAt - settings.checkinOpensMinutes * 60LL) + " and " +
                              clock_text(cup.startsAt - settings.checkinClosesMinutes * 60LL) + " UK time.");
    return ok(std::move(result));
}

// Request: leave.
TeamHttpReply CupService::act_leave(const Caller& caller)
{
    Cup cup;
    std::string error;
    if (!current_cup_locked(caller.now, cup, error)) {
        return fail(503, "The cup could not be read: " + error);
    }
    if (cup.status != "signup" && cup.status != "checkin") {
        return fail(409, "The teams are already made, so you cannot leave now.");
    }
    const std::string me = std::to_string(caller.steamId);
    for (auto entry = cup.entries.begin(); entry != cup.entries.end(); ++entry) {
        const auto found = std::find_if(entry->players.begin(), entry->players.end(),
                                        [&me](const Player& player) { return player.id == me; });
        if (found == entry->players.end()) continue;
        if (entry->leaderId == me) {
            cup.entries.erase(entry);  // the leader takes the whole party out
        } else {
            entry->players.erase(found);
            entry->checkedIn.erase(me);
        }
        save_cup_locked(cup);
        json::Value result = json::Value::object();
        result.set("message", "You are out of the cup.");
        return ok(std::move(result));
    }
    return fail(409, "You are not signed up.");
}

// Request: check in.
TeamHttpReply CupService::act_checkin(const Caller& caller)
{
    Cup cup;
    std::string error;
    if (!current_cup_locked(caller.now, cup, error)) {
        return fail(503, "The cup could not be read: " + error);
    }
    if (cup.status != "checkin") {
        return fail(409, cup.status == "signup" ? "Check-in has not opened yet." : "Check-in is closed.");
    }
    const std::string me = std::to_string(caller.steamId);
    if (in_honour_duel(me)) {
        return fail(409, kDuelFirst);
    }
    for (Entry& entry : cup.entries) {
        for (const Player& player : entry.players) {
            if (player.id != me) continue;
            entry.checkedIn.insert(me);
            save_cup_locked(cup);
            json::Value result = json::Value::object();
            result.set("message", "Checked in. Keep the launcher open: your matches come up there.");
            return ok(std::move(result));
        }
    }
    return fail(409, "You are not signed up for tonight's cup.");
}

// Staff request: change the settings.
TeamHttpReply CupService::act_admin_settings(const Caller& caller)
{
    Settings settings;
    load_settings_locked(settings);
    if (caller.params.has("enabled")) {
        const json::Value& p = caller.params;
        json::Value value = json::Value::object();
        value.set("enabled", p["enabled"].as_bool(settings.enabled));
        value.set("weekday", p["weekday"].as_integer(settings.weekday));
        value.set("hour", p["hour"].as_integer(settings.hour));
        value.set("minute", p["minute"].as_integer(settings.minute));
        value.set("checkinOpensMinutes", p["checkinOpensMinutes"].as_integer(settings.checkinOpensMinutes));
        value.set("checkinClosesMinutes", p["checkinClosesMinutes"].as_integer(settings.checkinClosesMinutes));
        value.set("maxTeams", p["maxTeams"].as_integer(settings.maxTeams));
        value.set("minTeams", p["minTeams"].as_integer(settings.minTeams));
        value.set("maxServers", p["maxServers"].as_integer(settings.maxServers));
        value.set("doubleOn", p["doubleOn"].as_bool(settings.doubleOn));
        value.set("doubleMoney", p["doubleMoney"].as_integer(settings.doubleMoney));
        value.set("doubleCases", p["doubleCases"].as_integer(settings.doubleCases));
        value.set("doubleStars", p["doubleStars"].as_integer(settings.doubleStars));
        value.set("membersOn", p["membersOn"].as_bool(settings.membersOn));
        {
            json::Value days = json::Value::array();
            json::Value kinds = json::Value::array();
            for (int i = 0; i < 3; ++i) {
                const std::size_t at = static_cast<std::size_t>(i);
                days.push_back(p["memberDays"][at].as_integer(settings.memberDays[i]));
                kinds.push_back(p["memberKind"][at].as_string_or(settings.memberKind[i]));
            }
            value.set("memberDays", std::move(days));
            value.set("memberKind", std::move(kinds));
        }
        value.set("prizeCents", p["prizeCents"].as_integer(settings.prizeCents));
        json::Value split = json::Value::array();
        for (int i = 0; i < 3; ++i) {
            split.push_back(p["split"][static_cast<std::size_t>(i)].as_integer(settings.split[i]));
        }
        value.set("split", std::move(split));
        value.set("readySeconds", p["readySeconds"].as_integer(settings.readySeconds));
        json::Value expensive = json::Value::array();
        json::Value medium = json::Value::array();
        for (int i = 0; i < 3; ++i) {
            const std::size_t at = static_cast<std::size_t>(i);
            expensive.push_back(p["casesExpensive"][at].as_integer(settings.casesExpensive[i]));
            medium.push_back(p["casesMedium"][at].as_integer(settings.casesMedium[i]));
        }
        value.set("casesExpensive", std::move(expensive));
        value.set("casesMedium", std::move(medium));
        json::Value stars = json::Value::array();
        for (int i = 0; i < 3; ++i) {
            stars.push_back(p["stars"][static_cast<std::size_t>(i)].as_integer(settings.stars[i]));
        }
        value.set("stars", std::move(stars));
        value.set("rewardsX10", true);  // already the new numbers: never multiply these again
        // 24 Dec 2026: the two cups never start at the same time (one lobby
        // flow and one busy list each; a player can only be in one).
        {
            std::string otherText;
            bool otherFound = false;
            Settings other = twoVTwo_ ? Settings{} : Settings::two_v_two();
            if (!repository_.load_cup_settings_row(twoVTwo_ ? 1 : 2, otherText, otherFound)) {
                return fail(503, "The other cup's settings could not be read: " + repository_.last_error());
            }
            if (otherFound) {
                std::string parseError;
                const json::Value o = json::parse(otherText, parseError);
                if (parseError.empty() && o.is_object()) {
                    other.weekday = static_cast<int>(o["weekday"].as_integer(other.weekday));
                    other.hour = static_cast<int>(o["hour"].as_integer(other.hour));
                    other.minute = static_cast<int>(o["minute"].as_integer(other.minute));
                }
            }
            if (value["weekday"].as_integer(0) == other.weekday && value["hour"].as_integer(0) == other.hour &&
                value["minute"].as_integer(0) == other.minute) {
                return fail(409, std::string("The ") + (twoVTwo_ ? "Weekly Cup (5v5)" : "Wednesday 2v2 Cup") +
                                     " already starts on that day at that time. Pick another time.");
            }
        }
        if (!repository_.save_cup_settings(value.serialize(), caller.steamId, caller.now)) {
            return fail(503, "The settings could not be saved: " + repository_.last_error());
        }
        load_settings_locked(settings);
        // The coming cup (not one that is running) takes the new prize at once.
        Cup cup;
        std::string error;
        if (current_cup_locked(caller.now, cup, error) && (cup.status == "signup" || cup.status == "checkin")) {
            cup.prizeCents = settings.prizeCents;
            for (int i = 0; i < 3; ++i) {
                cup.split[i] = settings.split[i];
                cup.casesExpensive[i] = settings.casesExpensive[i];
                cup.casesMedium[i] = settings.casesMedium[i];
                cup.stars[i] = settings.stars[i];
            }
            save_cup_locked(cup);
        }
        repository_.audit_admin_action(caller.steamId, "cup_settings", 0, value.serialize());
    }
    json::Value result = json::Value::object();
    result.set("enabled", settings.enabled);
    result.set("weekday", static_cast<long long>(settings.weekday));
    result.set("hour", static_cast<long long>(settings.hour));
    result.set("minute", static_cast<long long>(settings.minute));
    result.set("checkinOpensMinutes", static_cast<long long>(settings.checkinOpensMinutes));
    result.set("checkinClosesMinutes", static_cast<long long>(settings.checkinClosesMinutes));
    result.set("maxTeams", static_cast<long long>(settings.maxTeams));
    result.set("minTeams", static_cast<long long>(settings.minTeams));
    result.set("maxServers", static_cast<long long>(settings.maxServers));
    result.set("twoVTwo", twoVTwo_);
    result.set("doubleOn", settings.doubleOn);
    result.set("doubleMoney", static_cast<long long>(settings.doubleMoney));
    result.set("doubleCases", static_cast<long long>(settings.doubleCases));
    result.set("doubleStars", static_cast<long long>(settings.doubleStars));
    result.set("membersOn", settings.membersOn);
    {
        json::Value days = json::Value::array();
        json::Value kinds = json::Value::array();
        for (int i = 0; i < 3; ++i) {
            days.push_back(static_cast<long long>(settings.memberDays[i]));
            kinds.push_back(settings.memberKind[i]);
        }
        result.set("memberDays", std::move(days));
        result.set("memberKind", std::move(kinds));
    }
    {
        // Whether the host can ask the website at all (host_api_token set).
        ExtrasLink link;
        {
            std::lock_guard<std::mutex> lock(providerMutex_);
            link = extrasLink_;
        }
        bool linked = false;
        try {
            linked = link.paid && link.gift && link.ready && link.ready();
        } catch (...) {
            linked = false;
        }
        result.set("websiteLinked", linked);
    }
    {
        // Free weeks the website refused for good, so staff see who and why (30 Dec 2026).
        json::Value refused = json::Value::array();
        std::vector<std::tuple<unsigned long long, long long, std::string>> recent;
        repository_.recent_cups(6, recent);
        for (const auto& row : recent) {
            std::string text;
            bool found = false;
            if (std::get<2>(row) != "finished" || !repository_.get_cup(std::get<0>(row), text, found) || !found) continue;
            std::string parseError;
            const Cup past = cup_from_json(json::parse(text, parseError));
            if (parseError.empty()) cup_extras::add_refused_weeks(past, refused);
        }
        result.set("refusedWeeks", std::move(refused));
    }
    result.set("prizeCents", settings.prizeCents);
    json::Value split = json::Value::array();
    for (int percent : settings.split) split.push_back(static_cast<long long>(percent));
    result.set("split", std::move(split));
    result.set("readySeconds", static_cast<long long>(settings.readySeconds));
    json::Value casesExpensive = json::Value::array();
    json::Value casesMedium = json::Value::array();
    for (int i = 0; i < 3; ++i) {
        casesExpensive.push_back(static_cast<long long>(settings.casesExpensive[i]));
        casesMedium.push_back(static_cast<long long>(settings.casesMedium[i]));
    }
    result.set("casesExpensive", std::move(casesExpensive));
    result.set("casesMedium", std::move(casesMedium));
    json::Value stars = json::Value::array();
    for (long long count : settings.stars) stars.push_back(count);
    result.set("stars", std::move(stars));
    if (caller.params.has("enabled")) result.set("message", "Saved.");
    return ok(std::move(result));
}

// Staff request: start, stop or change a cup.
TeamHttpReply CupService::act_admin_action(const Caller& caller)
{
    const std::string what = caller.params["action"].as_string();
    Cup cup;
    std::string error;
    if (!current_cup_locked(caller.now, cup, error)) {
        return fail(503, "The cup could not be read: " + error);
    }
    std::string message;
    if (what == "cancel") {
        if (cup.status == "finished" || cup.status == "cancelled") return fail(409, "That cup is already over.");
        cup.status = "cancelled";
        cup.note = caller.params["reason"].as_string_or("An admin called the cup off.");
        std::vector<std::string> ids;
        for (const Entry& entry : cup.entries) {
            for (const Player& player : entry.players) ids.push_back(player.id);
        }
        notify_players_locked(ids, "Tonight's " + cupTitle_ + " is off", cup.note, caller.now);
        message = "The cup is cancelled.";
    } else if (what == "set_winner" || what == "retry_match") {
        const int matchNo = static_cast<int>(caller.params["matchNo"].as_integer(0));
        Match* match = nullptr;
        for (Match& candidate : cup.matches) {
            if (candidate.matchNo == matchNo) match = &candidate;
        }
        if (match == nullptr || cup.status != "running") return fail(409, "There is no such match in a running cup.");
        if (match->status == "done") return fail(409, "That match is already decided.");
        if (what == "retry_match") {
            match->status = "waiting";
            // Round 2 (10 Nov 2026): Start again gives the match a full set of
            // fresh tries. `attempts` keeps counting so every lobby gets a new name.
            match->missedChecks = 0;
            match->startFailures = 0;
            match->note = "An admin started it again.";
            message = "Match " + std::to_string(matchNo) + " will start again.";
        } else {
            const int team = static_cast<int>(caller.params["team"].as_integer(0));
            if (team != match->teamA && team != match->teamB) return fail(400, "That team is not in this match.");
            advance_locked(cup, *match, team, 0, 0, "Decided by an admin.", caller.now);
            finish_locked(cup, caller.now);
            message = "Done.";
        }
    } else if (what == "set_map") {
        // Change this week's map, until the first match has been handed to a server.
        if (cup.status == "finished" || cup.status == "cancelled") return fail(409, "That cup is already over.");
        for (const Match& match : cup.matches) {
            if (match.attempts > 0 || (match.status == "done" && !match.bye)) {
                return fail(409, "The first match has started, so tonight's map stays " + cup.weekMap + ".");
            }
        }
        const std::string map = caller.params["map"].as_string();
        const std::vector<std::string> pool = map_pool_locked();
        if (std::find(pool.begin(), pool.end(), map) == pool.end()) return fail(400, "That map is not in the map pool.");
        cup.weekMap = map;
        for (Match& match : cup.matches) match.maps.clear();
        message = "This week's cup is on " + map + ".";
    } else if (what == "swap_player") {
        // 29 Nov 2026: a player left during the cup and somebody else takes
        // their place. The team's list is changed, so the sub plays the
        // team's next matches and gets the prize if the team places. With
        // keepPrize, the player who left gets a prize too (the team's money is
        // then shared between one more person; cases and Stars are each).
        // The game server's list for a match already being played is not
        // changed here: on the server, csgop_addplayer lets the sub in.
        if (cup.status != "running") return fail(409, "Players can only be swapped while the cup is being played.");
        if (cup.paid) return fail(409, "The prizes have already been paid.");
        const int teamNo = static_cast<int>(caller.params["teamNo"].as_integer(0));
        const std::string outId = caller.params["outId"].as_string();
        std::string inId = caller.params["inId"].as_string();
        inId.erase(std::remove_if(inId.begin(), inId.end(), [](unsigned char c) { return std::isspace(c) != 0; }),
                   inId.end());
        const bool keepPrize = caller.params["keepPrize"].as_bool(false);
        Team* team = team_by_no(cup, teamNo);
        if (team == nullptr) return fail(400, "There is no such team.");
        Player* leaving = nullptr;
        for (Player& player : team->players) {
            if (player.id == outId) leaving = &player;
        }
        if (leaving == nullptr) return fail(400, "That player is not on " + team->name + ".");
        const unsigned long long inSteam = std::strtoull(inId.c_str(), nullptr, 10);
        if (inId.size() != 17 || inId.find_first_not_of("0123456789") != std::string::npos ||
            inId.rfind("7656", 0) != 0 || inSteam == 0) {
            return fail(400, "Give the sub's 17 digit Steam ID (it starts with 7656).");
        }
        if (inId == outId) return fail(400, "That is the same player.");
        for (const Team& other : cup.teams) {
            for (const Player& player : other.players) {
                if (player.id == inId) return fail(409, player.name + " is already playing for " + other.name + ".");
            }
        }
        Player coming{inId, inId, leaving->rating};
        bool wasSub = false;
        for (auto sub = cup.subs.begin(); sub != cup.subs.end(); ++sub) {
            if (sub->id != inId) continue;
            coming = *sub;
            cup.subs.erase(sub);
            wasSub = true;
            break;
        }
        if (!wasSub) {
            std::map<unsigned long long, std::string> names;
            repository_.get_shown_names({inSteam}, names);
            if (names.count(inSteam) != 0 && !names[inSteam].empty()) coming.name = names[inSteam];
        }
        const Player left = *leaving;
        // Taken off the kept list if they had been swapped out before and are
        // now coming back, so nobody is paid twice.
        team->kept.erase(std::remove_if(team->kept.begin(), team->kept.end(),
                                        [&](const Player& player) { return player.id == inId; }),
                         team->kept.end());
        if (keepPrize) {
            bool already = false;
            for (const Player& player : team->kept) already = already || player.id == left.id;
            if (!already) team->kept.push_back(left);
        }
        *leaving = coming;
        log("cup: an admin put " + coming.name + " in for " + left.name + " on " + team->name +
            (keepPrize ? " (" + left.name + " keeps a prize)" : ""));
        notify_players_locked({coming.id}, "You are in: " + team->name,
                              "An admin has put you in " + team->name + " in place of " + left.name +
                                  ". You play the team's next matches, and get the prize if the team places.",
                              caller.now);
        notify_players_locked({left.id}, keepPrize ? "You were swapped out, and keep your prize"
                                                   : "You were swapped out of the " + cupTitle_ + "",
                              keepPrize ? "An admin put " + coming.name + " in your place on " + team->name +
                                              ". If the team places you still get a prize."
                                        : "An admin put " + coming.name + " in your place on " + team->name + ".",
                              caller.now);
        message = coming.name + " is in for " + left.name + " on " + team->name + "." +
                  (keepPrize ? " " + left.name + " still gets a prize if the team places." : "");
    } else if (what == "move_start") {
        // For trying it out: move the coming cup to N minutes from now.
        if (cup.status != "signup" && cup.status != "checkin") return fail(409, "Only a cup that has not started can be moved.");
        Settings settings;
        load_settings_locked(settings);
        const long long minutes = caller.params["minutes"].as_integer(0);
        if (minutes <= settings.checkinClosesMinutes || minutes > 7 * 24 * 60) {
            return fail(400, "Pick a number of minutes more than the check-in close (" +
                                 std::to_string(settings.checkinClosesMinutes) + ").");
        }
        const long long start = caller.now + minutes * 60;
        if (!repository_.database().execute("UPDATE " + repository_.events_table() + " SET starts_at=? WHERE cup_id=?",
                                            {start, cup.cupId})) {
            return fail(503, "Could not move it: " + repository_.last_error());
        }
        cup.startsAt = start;
        cup.status = caller.now >= start - settings.checkinOpensMinutes * 60LL ? "checkin" : "signup";
        message = "The cup now starts " + uk_text(start) + ".";
    } else {
        return fail(400, "Unknown cup admin action.");
    }
    // 28 Dec 2026: a failed save is not "Done". Money and Stars may be out by
    // now, under fixed keys, so the same choice again pays nobody twice.
    const bool saved = save_cup_locked(cup);
    repository_.audit_admin_action(caller.steamId, "cup_" + what, 0, caller.params.serialize());
    if (!saved) {
        return fail(503, what == "set_winner"
                             ? "This could not be saved. Set the same winner again now. Prizes may already be on their "
                               "way, so do not pick the other team."
                             : "This could not be saved. Look at the cup again, then try once more.");
    }
    json::Value result = json::Value::object();
    result.set("message", message);
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// Extras (24 Dec 2026): the doubled prizes for paying Supporters and the
// memberships won. Rules in cup_extras.hpp. The normal prizes are paid in
// finish_locked as before and never wait for any of this.
// ---------------------------------------------------------------------------

namespace {

bool owes_extras(const CupService::Cup& cup)
{
    for (int i = 0; i < 3; ++i) {
        if (cup.bonus[i] > 1 || cup.memberDays[i] > 0) return true;
    }
    return false;
}

// The next UK midnight after `now`, when the website's daily gift limit starts again.
long long next_uk_midnight(long long now)
{
    const long long offset = mission_uk_offset(now);
    return ((now + offset) / 86400 + 1) * 86400 - offset + 60;
}

}  // namespace

// Gives the doubled extras still owed to players whose paid level is known. True
// when nothing is left.
bool CupService::grant_extras_locked(Cup& cup, long long now)
{
    std::shared_ptr<TeamRewardGranter> granter;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        granter = granter_;
    }
    // Review fix (25 Dec 2026): each give is saved straight after it, and a
    // failed save stops the round, so nothing is given twice. After 100 failed
    // rounds (one every 30 seconds, so about 50 minutes; a round counts once
    // however many gives in it failed) it stops, like the normal cases.
    if (cup.extraFails >= 100) return false;
    bool failedThisRound = false;
    const auto failed = [&failedThisRound]() { failedThisRound = true; };
    bool all = true;
    for (const Team& team : cup.teams) {
        if (team.place < 1 || team.place > 3) continue;
        const int place = team.place - 1;
        const std::vector<const Player*> receivers = prize_players(team);
        // The same share as the normal prize: the team's part is split first,
        // then only a paying player's own part is multiplied. Outside the pool.
        const long long each =
            cup::prize_per_player(cup.prizeCents, cup.split[place], static_cast<int>(receivers.size()));
        for (const Player* receiver : receivers) {
            const Player& player = *receiver;
            const auto known = cup.paidLevel.find(player.id);
            if (known == cup.paidLevel.end()) {
                all = false;  // not known yet: never guessed
                continue;
            }
            if (!cup_extras::pays(known->second)) continue;
            const unsigned long long steamId = std::strtoull(player.id.c_str(), nullptr, 10);
            if (steamId == 0) continue;
            const std::string key = std::to_string(team.place) + ":" + player.id;
            const std::string what = cupTitle_ + " " + place_word(team.place) + " place, Supporter extra";
            // Money.
            const long long money = cup_extras::extra_of(each, cup.bonus[0]);
            if (money > 0 && cup.extraGiven.count("m:" + key) == 0) {
                bool already = false;
                std::string error;
                const std::string ref = "cupx:" + std::to_string(cup.cupId) + ":" + key;
                if (repository_.wallet_credit(steamId, money, "cup_prize", ref, 0, what, now, already, error)) {
                    cup.extraGiven.insert("m:" + key);
                    repository_.bump_inventory_version(steamId);
                    if (!save_extras_locked(cup)) return false;
                } else {
                    log("cup " + std::to_string(cup.cupId) + ": Supporter extra money for " + player.id + " not paid: " + error);
                    failed();
                    all = false;
                }
            }
            if (!granter) {
                all = false;
                continue;
            }
            // Stars.
            const long long stars = cup_extras::extra_of(cup.stars[place], cup.bonus[2]);
            if (stars > 0 && cup.extraGiven.count("s:" + key) == 0) {
                std::string error;
                const std::string ref = "cupstarsx:" + std::to_string(cup.cupId) + ":" + key;
                if (granter->credit_stars(steamId, stars, ref, what, error)) {
                    cup.extraGiven.insert("s:" + key);
                    repository_.bump_inventory_version(steamId);
                    if (!save_extras_locked(cup)) return false;
                } else {
                    log("cup " + std::to_string(cup.cupId) + ": Supporter extra Stars for " + player.id + " not given: " + error);
                    failed();
                    all = false;
                }
            }
            // Cases: rolled and written down before they are given, like the normal ones.
            const int expensive = static_cast<int>(cup_extras::extra_of(cup.casesExpensive[place], cup.bonus[1]));
            const int medium = static_cast<int>(cup_extras::extra_of(cup.casesMedium[place], cup.bonus[1]));
            if (expensive + medium > 0 && cup.extraGiven.count("c:" + key) == 0) {
                std::vector<std::string>& roll = cup.caseRolls["x" + key];
                std::string error;
                if (roll.empty()) {
                    if (!granter->roll_cases(0, medium, expensive, roll, error) || !save_extras_locked(cup)) {
                        log("cup " + std::to_string(cup.cupId) + ": Supporter extra cases for " + player.id +
                            " not rolled: " + error);
                        cup.caseRolls.erase("x" + key);
                        failed();
                        all = false;
                        continue;
                    }
                }
                // Given once even if the host stops before the cup is saved:
                // fixed uids, looked for before giving (inventory_manager_cases_once.cpp).
                bool already = false;
                if (granter->grant_cases_once(steamId, cup.caseRolls["x" + key], cup_extras::case_uid_stem(cup.cupId, key),
                                              already, error)) {
                    cup.extraGiven.insert("c:" + key);
                    repository_.bump_inventory_version(steamId);
                    if (!save_extras_locked(cup)) return false;
                } else {
                    log("cup " + std::to_string(cup.cupId) + ": Supporter extra cases for " + player.id + " not given: " + error);
                    failed();
                    all = false;
                }
            }
            if (cup.extraGiven.count("told:" + key) == 0 &&
                (money <= 0 || cup.extraGiven.count("m:" + key)) && (stars <= 0 || cup.extraGiven.count("s:" + key)) &&
                (expensive + medium <= 0 || cup.extraGiven.count("c:" + key)) && money + stars + expensive + medium > 0) {
                const int most = std::max(cup.bonus[0], std::max(cup.bonus[1], cup.bonus[2]));
                const std::string times = most == 2 ? std::string("doubled") : most == 3 ? std::string("tripled")
                                                                         : "multiplied by " + std::to_string(most);
                notify_players_locked({player.id}, cupTitle_ + ": your Supporter extra",
                                      "Thank you for supporting CS:GO Project: as a paying Supporter your cup prize is " +
                                          times + ". The extra is in your wallet and inventory.",
                                      now);
                cup.extraGiven.insert("told:" + key);
            }
        }
    }
    if (failedThisRound) cup.extraFails += 1;
    return all;
}

// The extras of finished cups (24 Dec 2026). Takes mutex_ held in `lock`; lets
// go of it for the website.
void CupService::run_extras(std::unique_lock<std::mutex>& lock, long long now)
{
    if (now < extrasNextAt_) return;
    extrasNextAt_ = now + 30;
    // 1. Under the lock: which finished cups still owe something, and what to ask.
    std::vector<std::tuple<unsigned long long, long long, std::string>> recent;
    if (!repository_.recent_cups(6, recent)) return;
    ExtrasLink link;
    {
        std::lock_guard<std::mutex> providers(providerMutex_);
        link = extrasLink_;
    }
    for (const auto& row : recent) {
        if (std::get<2>(row) != "finished") continue;
        const unsigned long long cupId = std::get<0>(row);
        std::string text;
        bool found = false;
        if (!repository_.get_cup(cupId, text, found) || !found) continue;
        std::string parseError;
        Cup cup = cup_from_json(json::parse(text, parseError));
        if (!parseError.empty() || cup.extrasDone || cup.cupId != cupId) continue;
        if (!owes_extras(cup)) {
            cup.extrasDone = true;
            save_extras_locked(cup);
            continue;
        }
        if (cup.paidAt > 0 && now > cup.paidAt + 13 * 86400) {
            // The website answers about the last 14 days only. What is still
            // not known is not guessed: it stops, and the log says so for an admin.
            cup.extrasDone = true;
            save_extras_locked(cup);
            log("cup " + std::to_string(cupId) + ": stopped trying the Supporter extras and won memberships after 13 days;"
                " some may not have been given (see the lines above)");
            continue;
        }
        if (!link.paid || !link.gift) continue;  // no host_api_token: nothing is guessed, nothing paid
        std::vector<std::string> ask;
        for (const Team& team : cup.teams) {
            if (team.place < 1 || team.place > 3) continue;
            for (const Player* receiver : prize_players(team)) {
                if (cup.paidLevel.count(receiver->id) == 0 && ask.size() < 50) ask.push_back(receiver->id);
            }
        }
        // Asked at least half an hour after check-in closed, with that moment
        // as `at`, so a late word from Patreon costs nobody (plan, part 1).
        const bool askNow = !ask.empty() && now >= cup.paidAt + 1800 && now >= cup.paidNextAt && cup.paidAt > 0;
        // The gifts that can be decided.
        struct Send {
            std::string key, id, role;
            int days = 0;
        };
        std::vector<Send> sends;
        std::vector<std::string> skipped;  // already pay for the same or more: marked after the second read
        if (now >= cup.giftNextAt) {
            for (const Team& team : cup.teams) {
                if (team.place < 1 || team.place > 3) continue;
                const int place = team.place - 1;
                for (const Player* receiver : prize_players(team)) {
                    const std::string key = std::to_string(team.place) + ":" + receiver->id;
                    if (cup.gifts.count(key) != 0) continue;
                    const auto level = cup.paidLevel.find(receiver->id);
                    const cup_extras::Gift decision = cup_extras::gift_for(
                        cup.memberKind[place], cup.memberDays[place], level == cup.paidLevel.end() ? "" : level->second);
                    if (decision == cup_extras::Gift::Skip) {
                        skipped.push_back(key);
                    } else if (decision == cup_extras::Gift::Send) {
                        sends.push_back({key, receiver->id, cup.memberKind[place], cup.memberDays[place]});
                    }
                }
            }
        }
        // 2. Without the lock: the website.
        std::map<std::string, std::string> levels;
        bool answered = false;
        struct Sent {
            std::string key, id, role, note;
            int days = 0;
            int result = 0;
        };
        std::vector<Sent> results;
        lock.unlock();
        try {
            if (askNow) answered = link.paid(cup.paidAt, ask, levels);
            const std::string ref = cup_extras::gift_ref(twoVTwo_, cupId);
            for (const Send& send : sends) {
                Sent sent{send.key, send.id, send.role, std::string(), send.days, 0};
                sent.result = link.gift(ref, send.id, send.role, send.days, sent.note);
                results.push_back(sent);
                if (sent.result == 2 || sent.result == 0) break;  // the website is full or away: later
            }
        } catch (...) {
            answered = false;
        }
        lock.lock();
        // 3. Under the lock again: the cup as it is now, with the answers.
        found = false;
        if (!repository_.get_cup(cupId, text, found) || !found) continue;
        cup = cup_from_json(json::parse(text, parseError));
        if (!parseError.empty()) continue;
        const std::string before = cup_to_json(cup).serialize();
        for (const std::string& key : skipped) cup.gifts.emplace(key, "skipped");
        if (askNow) {
            if (answered) {
                for (const std::string& id : ask) {
                    const auto level = levels.find(id);
                    if (level != levels.end() && cup_extras::level_rank(level->second) >= 0) {
                        cup.paidLevel[id] = level->second;
                    }
                }
            }
            bool allKnown = true;
            for (const std::string& id : ask) allKnown = allKnown && cup.paidLevel.count(id) != 0;
            if (!allKnown) cup.paidNextAt = now + 600;  // not known: ask again in ten minutes
        }
        for (const Sent& sent : results) {
            if (sent.result == 1) {
                cup.gifts[sent.key] = "sent";
                const std::string name = sent.role == "supporter" ? "Supporter+" : "Supporter";
                notify_players_locked({sent.id}, cupTitle_ + ": you won " + name,
                                      "Your team's place in the " + cupTitle_ + " won you " + std::to_string(sent.days) +
                                          " days of " + name + (sent.note.empty() ? std::string(".") : ", " + sent.note + "."),
                                      now);
            } else if (sent.result == -1) {
                cup.gifts[sent.key] = cup_extras::refused_mark(sent.note);  // staff read why on the cup page
                log("cup " + std::to_string(cupId) + ": the website refused the " + sent.role + " prize for " + sent.id +
                    " (" + sent.note + ")");
            } else if (sent.result == 2) {
                cup.giftNextAt = next_uk_midnight(now);
            } else {
                cup.giftNextAt = now + 600;
            }
        }
        // After 100 failed gives what is left of the Supporter extras is not
        // tried again; the won memberships below still are.
        const bool givesStopped = cup.extraFails >= 100;
        bool done = grant_extras_locked(cup, now) || givesStopped;
        for (const Team& team : cup.teams) {
            if (team.place < 1 || team.place > 3) continue;
            const int place = team.place - 1;
            for (const Player* receiver : prize_players(team)) {
                if (cup.memberDays[place] > 0 && cup.gifts.count(std::to_string(team.place) + ":" + receiver->id) == 0) {
                    done = false;
                }
            }
        }
        if (done) {
            cup.extrasDone = true;
            log(givesStopped ? "cup " + std::to_string(cupId) + ": stopped giving the Supporter extras after 100 failed tries;"
                                   " some may not have been given (see the lines above)"
                             : "cup " + std::to_string(cupId) + ": every extra given");
        }
        if (cup_to_json(cup).serialize() != before) save_extras_locked(cup);
    }
}

}  // namespace cs
