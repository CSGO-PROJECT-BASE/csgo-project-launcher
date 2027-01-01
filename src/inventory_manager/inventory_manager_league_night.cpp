// ---------------------------------------------------------------------------
// League night, the giving (29 Dec 2026). The rules are in league_night.hpp.
//
// When a match result arrives, before its XP is given:
//
//   1. STORED. Everybody who gets the extras is written to league_night_grants
//      in one step: all of them or none. The match and the player are its key.
//      A result that comes again finds these rows and decides nothing new.
//   2. XP. The extra XP goes in with the match's own XP, in the same step and
//      the same row of xp_grants, which exists once per player and map.
//   3. CASES. Chosen once and written in the row, then put in the inventory;
//      the row is marked given in the same step as the items. What fails is
//      tried again every two minutes (league_night_upkeep), also after a
//      restart, also when League night has been switched off since.
//
// Whatever can't be read now is asked again: the game server is told to send
// the result once more. "Could not read" never means "no five".
//
// Like the party bonus, these cases do not count towards the drop limit a day.
//
// To count what was given: the lines with GIVEN in the host's log, or
//   SELECT FROM_UNIXTIME(night_day * 86400, '%Y-%m-%d'), COUNT(*), SUM(cases)
//   FROM league_night_grants WHERE state = 1 GROUP BY night_day;
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

#include "csgo_project/elo_service.hpp"
#include "csgo_project/league_night.hpp"
#include "csgo_project/league_record.hpp"

namespace cs {

namespace {

const char* const kTable =
    "CREATE TABLE IF NOT EXISTS league_night_grants ("
    " grant_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " match_key VARCHAR(96) CHARACTER SET ascii COLLATE ascii_bin NOT NULL,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " night_day BIGINT NOT NULL COMMENT 'UK day number the match was found on',"
    " opponents VARCHAR(120) NOT NULL DEFAULT '' COMMENT 'the other five, when they queued as five too',"
    " rounds_xp INT NOT NULL DEFAULT 0 COMMENT 'to add: the XP for the rounds won, once more',"
    " bonus_too TINYINT NOT NULL DEFAULT 0 COMMENT 'to add: the weekly bonus of the match once more',"
    " xp INT NOT NULL DEFAULT 0 COMMENT 'what was really added, written with the XP of the match',"
    " cases INT NOT NULL DEFAULT 0,"
    " case_band VARCHAR(32) NOT NULL DEFAULT '',"
    " items TEXT NOT NULL COMMENT 'the cases chosen, one a line',"
    " state TINYINT NOT NULL DEFAULT 0 COMMENT '0 = waiting, 1 = given',"
    " tries INT NOT NULL DEFAULT 0,"
    " next_try_at BIGINT NOT NULL DEFAULT 0,"
    " created_at BIGINT NOT NULL,"
    " given_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (grant_id),"
    " UNIQUE KEY uq_league_night_grants (match_key, steam_id),"
    " KEY ix_league_night_grants_day (steam_id, night_day),"
    " KEY ix_league_night_grants_state (state, next_try_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci";

long long number(const DbRow& row, std::size_t index)
{
    return index < row.columns.size() && row.columns[index] ? std::strtoll(row.columns[index]->c_str(), nullptr, 10) : 0;
}

std::string text(const DbRow& row, std::size_t index)
{
    return index < row.columns.size() && row.columns[index] ? *row.columns[index] : std::string();
}

// The same 32 letters every time for the same match, player and place.
std::string item_uid(const std::string& matchKey, unsigned long long steamId, std::size_t index)
{
    const std::string whole = "leaguenight|" + matchKey + "|" + std::to_string(steamId) + "|" + std::to_string(index);
    unsigned long long h1 = 1469598103934665603ULL;
    unsigned long long h2 = 0x9E3779B97F4A7C15ULL;
    for (const unsigned char c : whole) {
        h1 = (h1 ^ c) * 1099511628211ULL;
        h2 = (h2 ^ c) * 0x100000001B3ULL;
        h2 ^= h2 >> 29;
    }
    char buffer[33];
    std::snprintf(buffer, sizeof(buffer), "%016llx%016llx", h1, h2);
    return std::string(buffer, 32);
}

league_night::Settings read_settings()
{
#ifndef CS_ADMIN_BUILD
    return league_night::Settings{};  // only the host reads the settings file
#else
    // Read again for every result, so a change needs no restart of the host.
    const std::string file = read_whole_file(host_folder() / league_night::kSettingsFile);
    if (file.empty()) {
        return league_night::Settings{};  // no file: off
    }
    std::string problem;
    const league_night::Settings settings = league_night::parse_settings(file, problem);
    if (!problem.empty()) {
        log_error("leaguenight", std::string("League night is OFF: in ") + league_night::kSettingsFile + ", " + problem + ".");
    }
    return settings;
#endif
}

}  // namespace

// Notes a league match, so the extra league rewards of that evening can be
// given.
InventoryManager::LeagueNightStep InventoryManager::store_league_night(LeagueRecord& record, const EloMatchReport& report,
                                                                       std::map<unsigned long long, LeagueNightXp>& xpOut)
{
    xpOut.clear();
    const league_night::Settings settings = read_settings();
    if (!settings.enabled || report.mode != "competitive" || report.matchId.rfind("mm-", 0) != 0) {
        return LeagueNightStep::Nothing;
    }
    const std::string matchKey = report.matchId + "#m" + std::to_string(report.mapNumber);
    const auto again = [&](const std::string& why) {
        log_error("leaguenight", matchKey + " waits, the result is asked for again: " + why);
        return LeagueNightStep::TryAgain;
    };

    // Who queued together, from before the match. Its own lock and connection.
    LeagueLobbyRecord lobby;
    switch (record.find(report.matchId, report.mapNumber, lobby)) {
        case LeagueRead::Saved:
            break;
        case LeagueRead::NeverSaved:
            log_info("leaguenight", matchKey + ": nothing, the host has no note of who queued together.");
            return LeagueNightStep::Nothing;
        case LeagueRead::CouldNotRead:
            return again("who queued together could not be read yet");
    }
    if (!league_night::counts_at(settings, lobby.formedAt)) {
        return LeagueNightStep::Nothing;
    }

    std::lock_guard<std::mutex> lock(backendMutex_);
    if (!host_mode() || !repository_ || !progression_ready_locked() || !database_.execute(kTable)) {
        return again(database_.last_error());
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT steam_id, rounds_xp, bonus_too FROM league_night_grants WHERE match_key = ?", {matchKey}, rows)) {
        return again(database_.last_error());
    }
    if (rows.empty()) {
        std::string whyNot;
        const std::vector<league_night::Earner> earners =
            league_night::earners(settings, report, lobby, xpSettings_.xpPerRoundFiveVFive, whyNot);
        if (earners.empty()) {
            log_info("leaguenight", matchKey + ": nothing, " + whyNot + ".");
            return LeagueNightStep::Nothing;
        }
        const long long day = league_night::uk_day(lobby.formedAt);
        const bool bonusToo = settings.doubleXp == league_night::DoubleXp::Match;
        const long long now = static_cast<long long>(std::time(nullptr));
        if (!database_.begin_transaction()) {
            return again(database_.last_error());
        }
        const auto failed = [&] {
            const std::string why = database_.last_error();
            database_.rollback();
            xpOut.clear();
            return again(why);
        };
        for (const league_night::Earner& earner : earners) {
            // The player's paid matches of that day, each with the five they were against.
            if (!database_.query("SELECT opponents FROM league_night_grants WHERE steam_id = ? AND night_day = ?",
                                 {earner.steamId, day}, rows)) {
                return failed();
            }
            const auto against = std::count_if(rows.begin(), rows.end(), [&](const DbRow& row) {
                return league_night::same_five(text(row, 0), earner.opponents);
            });
            const bool dayFull = settings.matchesADay > 0 && rows.size() >= static_cast<std::size_t>(settings.matchesADay);
            const bool sameFive = settings.sameFiveADay > 0 && against >= settings.sameFiveADay;
            if (dayFull || sameFive) {
                log_info("leaguenight", matchKey + ": nothing for " + std::to_string(earner.steamId) + ", " +
                                            (dayFull ? "the most matches for one day are reached."
                                                     : "already paid today against the same five."));
                continue;
            }
            if (!database_.execute("INSERT INTO league_night_grants (match_key, steam_id, night_day, opponents, rounds_xp,"
                                   " bonus_too, cases, case_band, items, created_at) VALUES (?,?,?,?,?,?,?,?,'',?)",
                                   {matchKey, earner.steamId, day, earner.opponents, static_cast<long long>(earner.roundsXp),
                                    static_cast<long long>(bonusToo ? 1 : 0),
                                    static_cast<long long>(settings.cases), settings.caseBand, now})) {
                return failed();
            }
            xpOut[earner.steamId] = LeagueNightXp{earner.roundsXp, bonusToo};
        }
        if (!database_.commit()) {
            return failed();
        }
        return xpOut.empty() ? LeagueNightStep::Nothing : LeagueNightStep::Stored;
    }
    for (const DbRow& row : rows) {
        xpOut[std::strtoull(text(row, 0).c_str(), nullptr, 10)] =
            LeagueNightXp{static_cast<int>(number(row, 1)), number(row, 2) != 0};
    }
    return LeagueNightStep::Stored;
}

// Inside the transaction of the match's own XP: false undoes all of it.
bool InventoryManager::add_league_night_xp_locked(unsigned long long steamId, const std::string& matchKey,
                                                  const LeagueNightXp& extra, progression::State& state,
                                                  progression::Grant& grant, long long weekKey)
{
    const int added = league_night::add_xp(state, grant, extra.rounds, extra.bonusToo, weekKey);
    return database_.execute("UPDATE league_night_grants SET xp = ? WHERE match_key = ? AND steam_id = ?",
                             {static_cast<long long>(added), matchKey, steamId});
}

std::vector<std::string> InventoryManager::choose_league_night_cases_locked(const std::string& band, int count)
{
    // The match bonuses' own list of cases by price band, kept for an hour.
    const long long now = static_cast<long long>(std::time(nullptr));
    if (bonusCasesAt_ == 0 || now - bonusCasesAt_ > 3600) {
        std::vector<SeasonRewardBand> bands;
        if (!sheetPriceLookup_ || !repository_->get_season_reward_bands(bands) || bands.empty()) {
            return {};
        }
        bonusCases_ = build_reward_pool(bands).byBand;
        bonusCasesAt_ = now;
    }
    const auto found = bonusCases_.find(band);
    if (found == bonusCases_.end() || found->second.empty()) {
        return {};
    }
    std::mt19937 rng(std::random_device{}());
    std::uniform_int_distribution<std::size_t> pick(0, found->second.size() - 1);
    std::vector<std::string> names;
    for (int i = 0; i < count; ++i) {
        names.push_back(found->second[pick(rng)]);
    }
    return names;
}

// Gives those rewards. What they are is written down first, so another try gives
// the same.
bool InventoryManager::give_league_night_locked(unsigned long long grantId)
{
    std::vector<DbRow> rows;
    if (!database_.query("SELECT match_key, steam_id, cases, case_band, items, state, tries, xp, night_day"
                         " FROM league_night_grants WHERE grant_id = ?",
                         {grantId}, rows) ||
        rows.empty()) {
        return false;
    }
    const DbRow row = rows[0];
    if (number(row, 5) != 0) {
        return true;
    }
    const std::string matchKey = text(row, 0);
    const unsigned long long steamId = std::strtoull(text(row, 1).c_str(), nullptr, 10);
    const int cases = static_cast<int>(number(row, 2));
    const long long tries = number(row, 6);
    const long long now = static_cast<long long>(std::time(nullptr));
    std::string problem;

    // Chosen once and written down first, so another try gives the same cases.
    std::string names = text(row, 4);
    if (names.empty() && cases > 0) {
        for (const std::string& name : choose_league_night_cases_locked(text(row, 3), cases)) {
            names += name + "\n";
        }
        if (names.empty()) {
            problem = "there is no case in the \"" + text(row, 3) + "\" price band right now";
        } else if (!database_.execute("UPDATE league_night_grants SET items = ? WHERE grant_id = ? AND state = 0",
                                      {names, grantId})) {
            problem = database_.last_error();
        }
    }
    std::vector<InventoryItem> items;
    std::istringstream list(names);
    std::string name;
    while (problem.empty() && std::getline(list, name)) {
        GrantSpec spec;
        spec.catalogName = name;
        spec.quantity = 1;
        std::vector<InventoryItem> built;
        std::string error;
        if (!build_grant_items(spec, built, error) || built.size() != 1) {
            problem = "\"" + name + "\" could not be made: " + error;
            break;
        }
        built.front().origin = 1;  // a drop, like the match bonuses
        built.front().clientUid = item_uid(matchKey, steamId, items.size());
        items.push_back(std::move(built.front()));
    }

    bool marked = false;
    const auto mark_given = [&] {
        return marked = database_.execute(
                   "UPDATE league_night_grants SET state = 1, given_at = ? WHERE grant_id = ? AND state = 0", {now, grantId});
    };
    int version = 0;
    long long paidCents = 0;
    // The second mark is for when nothing was put in: every case was paid for,
    // because the inventory is full (that payment has its own once-only key).
    const bool given = problem.empty() &&
                       (items.empty() ? mark_given()
                                      : repository_->upsert_player(steamId, std::string(), version) &&
                                            spawn_or_pay_once_locked(steamId, items, version, &paidCents, mark_given) &&
                                            (marked || mark_given()));
    if (!given) {
        if (problem.empty()) {
            problem = database_.last_error();
        }
        const long long wait = std::min(3600LL, 120LL << std::min(tries, 5LL));
        database_.execute("UPDATE league_night_grants SET tries = tries + 1, next_try_at = ? WHERE grant_id = ? AND state = 0",
                          {now + wait, grantId});
        if (tries < 3 || tries % 12 == 0) {
            log_error("leaguenight", "The cases of " + std::to_string(steamId) + " for " + matchKey +
                                         " are stored but could not be given yet (try " + std::to_string(tries + 1) +
                                         "): " + problem);
        }
        return false;
    }
    if (!items.empty() && eventBroadcaster_) {
        eventBroadcaster_("inv.update", "{\"steamId\":\"" + std::to_string(steamId) + "\"}");
    }
    rows.clear();
    database_.query("SELECT COUNT(*), COALESCE(SUM(cases), 0) FROM league_night_grants WHERE night_day = ? AND state = 1",
                    {number(row, 8)}, rows);
    log_info("leaguenight", "GIVEN match=" + matchKey + " player=" + std::to_string(steamId) +
                                " cases=" + std::to_string(items.size()) + " xp=" + std::to_string(number(row, 7)) +
                                (paidCents > 0 ? " (inventory full, paid " + std::to_string(paidCents) + " cents for what did not fit)"
                                               : std::string()) +
                                (rows.empty() ? std::string()
                                              : ". This night so far: " + std::to_string(number(rows[0], 0)) + " rewards, " +
                                                    std::to_string(number(rows[0], 1)) + " cases."));
    return true;
}

// Gives the stored cases of one map; what fails waits for league_night_upkeep.
void InventoryManager::give_league_night(const std::string& matchKey)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    std::vector<DbRow> rows;
    if (!host_mode() || !repository_ ||
        !database_.query("SELECT grant_id FROM league_night_grants WHERE match_key = ? AND state = 0 AND next_try_at <= ?",
                         {matchKey, static_cast<long long>(std::time(nullptr))}, rows)) {
        return;  // league_night_upkeep gives them
    }
    for (const DbRow& row : rows) {
        give_league_night_locked(static_cast<unsigned long long>(number(row, 0)));
    }
}

void InventoryManager::league_night_upkeep()
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    std::vector<DbRow> rows;
    // The table is only made on the first League night.
    if (!host_mode() || !repository_ ||
        !database_.query("SELECT 1 FROM information_schema.tables WHERE table_schema = DATABASE()"
                         " AND table_name = 'league_night_grants'",
                         {}, rows) ||
        rows.empty() ||
        !database_.query("SELECT grant_id FROM league_night_grants WHERE state = 0 AND next_try_at <= ?"
                         " ORDER BY grant_id LIMIT 50",
                         {static_cast<long long>(std::time(nullptr))}, rows)) {
        return;
    }
    for (const DbRow& row : rows) {
        give_league_night_locked(static_cast<unsigned long long>(number(row, 0)));
    }
}

}  // namespace cs
