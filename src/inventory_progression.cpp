// ---------------------------------------------------------------------------
// XP, PRESTIGE AND CASE WATCH ON THE HOST (2 Nov 2026).
//
// The rules live in progression.hpp (XP, XP Overload, prestige medals) and
// case_watch.hpp (who reviews, how a case is decided). This file is the
// database half and the requests the game makes through its GC:
//
//   xp              the signed-in player's level, XP, prestige, rating, commends
//                   and the newest XP grant and rating change (for the end of
//                   match screens), and whether they can review cases
//   profile_of      the same public parts for another player (the player card)
//   ratings         ratings of up to 20 players, for the scoreboard
//   ingame_report   a report from the scoreboard, filed with the match so its
//                   recording can become a Case Watch case
//   ingame_commend  a commend from the scoreboard, for the match just played
//   watch_get       the reviewer's Case Watch case (given out if needed)
//   watch_verdict   their verdict, or "postpone" to hand the case back
//
// Each runs as the player who sent it: the host checks the player's identity
// token first, exactly as it does for missions and commends.
//
// TABLES (made here when first needed, CREATE TABLE IF NOT EXISTS):
//   player_progress  one row per player: level, XP, prestige, the week's XP
//   xp_grants        every grant, UNIQUE (steam_id, source, ref), so a match
//                    result the game server sends twice gives XP once
//   watch_cases      one per (reported player, match with a recording)
//   watch_verdicts   one per (case, reviewer): given out, answered, rewarded
//
// ---------------------------------------------------------------------------

#include "csgo_project/inventory_manager.hpp"

#include "csgo_project/case_watch.hpp"
#include "csgo_project/inventory_grants.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/launcher_log.hpp"
#include "csgo_project/missions.hpp"
#include "csgo_project/progression.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <random>
#include <set>
#include <sstream>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace cs {

namespace {

// Item origins for "where did this come from?" (beside 26 season reward and
// 27 friend-code reward in inventory_repository.cpp).
constexpr int kWatchRewardOrigin = 28;
constexpr int kPrestigeMedalOrigin = 29;

long long now_s()
{
    return static_cast<long long>(std::time(nullptr));
}

long long cell_ll(const DbRow& row, std::size_t index)
{
    return index < row.columns.size() && row.columns[index] ? std::strtoll(row.columns[index]->c_str(), nullptr, 10)
                                                            : 0;
}

unsigned long long cell_ull(const DbRow& row, std::size_t index)
{
    return index < row.columns.size() && row.columns[index]
               ? std::strtoull(row.columns[index]->c_str(), nullptr, 10)
               : 0;
}

std::string cell_str(const DbRow& row, std::size_t index)
{
    return index < row.columns.size() && row.columns[index] ? *row.columns[index] : std::string();
}

// The same line protocol as the rest of the service: key=value, one a line.
std::string value_of(const std::vector<std::string>& lines, const std::string& key)
{
    const std::string prefix = key + "=";
    for (const std::string& line : lines) {
        if (line.rfind(prefix, 0) == 0) {
            return line.substr(prefix.size());
        }
    }
    return std::string();
}

std::string flat(std::string value)
{
    for (char& c : value) {
        if (c == '\t' || c == '\n' || c == '\r') {
            c = ' ';
        }
    }
    return value.empty() ? std::string("<empty>") : value;
}

std::string unflat(const std::string& value)
{
    return value == "<empty>" ? std::string() : value;
}

std::string refuse(const std::string& message)
{
    return "ok=0\nerror=" + flat(message) + "\n";
}

bool flag(const std::vector<std::string>& lines, const std::string& key)
{
    return value_of(lines, key) == "1";
}

std::vector<std::string> split_body(const std::string& body)
{
    std::vector<std::string> lines;
    std::istringstream in(body);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(line);
    }
    return lines;
}

long long uk_week_key(long long now)
{
    return mission_period_key(MissionPeriod::Weekly, now);
}

long long uk_day_start(long long now)
{
    return mission_period_start(MissionPeriod::Daily, now);
}

std::string read_text_file(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

std::filesystem::path host_folder()
{
#if defined(_WIN32)
    wchar_t buffer[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (length > 0 && length < MAX_PATH) {
        return std::filesystem::path(buffer).parent_path();
    }
#endif
    return std::filesystem::current_path();
}

// Reads a settings file beside the host, writing the defaults first if it is
// not there yet, the same way the other host settings files appear.
std::string settings_file(const char* name, const std::string& defaults)
{
    std::error_code error;
    const std::filesystem::path path = host_folder() / name;
    if (!std::filesystem::exists(path, error)) {
        std::ofstream out(path, std::ios::binary);
        out << defaults;
        return defaults;
    }
    return read_text_file(path);
}

const char* const kProgressionSchema[] = {
    "CREATE TABLE IF NOT EXISTS player_progress ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " prestige INT NOT NULL DEFAULT 0,"
    " level INT NOT NULL DEFAULT 1,"
    " level_xp INT NOT NULL DEFAULT 0,"
    " week_key BIGINT NOT NULL DEFAULT 0 COMMENT 'UK day number of the Monday the week counters belong to',"
    " week_xp BIGINT NOT NULL DEFAULT 0 COMMENT 'XP from matches this week, earned + bonus (the XP Overload count)',"
    " week_bonus_used BIGINT NOT NULL DEFAULT 0,"
    " overload_streak INT NOT NULL DEFAULT 0,"
    " last_capped_week BIGINT NOT NULL DEFAULT 0,"
    " total_xp BIGINT NOT NULL DEFAULT 0,"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS xp_grants ("
    " grant_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " source VARCHAR(16) NOT NULL COMMENT 'match | watch',"
    " ref VARCHAR(190) NOT NULL COMMENT 'elo_history.match_id, or the watch case id',"
    " xp INT NOT NULL DEFAULT 0,"
    " detail VARCHAR(255) NOT NULL DEFAULT '' COMMENT 'category:xp,category:xp (the end of match XP lines)',"
    " level_before INT NOT NULL DEFAULT 1,"
    " level_xp_before INT NOT NULL DEFAULT 0,"
    " prestige_before INT NOT NULL DEFAULT 0,"
    " medal_def INT NOT NULL DEFAULT 0 COMMENT 'Prestige medal given by this grant, 0 for none',"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (grant_id),"
    " UNIQUE KEY ux_xp_grants_ref (steam_id, source, ref),"
    " KEY ix_xp_grants_player (steam_id, grant_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS progression_meta ("
    " k VARCHAR(64) NOT NULL,"
    " v VARCHAR(255) NOT NULL DEFAULT '',"
    " PRIMARY KEY (k)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS watch_cases ("
    " case_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " subject_steam_id BIGINT UNSIGNED NOT NULL,"
    " match_key VARCHAR(190) NOT NULL,"
    " demo_file VARCHAR(190) NOT NULL,"
    " map_name VARCHAR(64) NOT NULL DEFAULT '',"
    " rounds INT NOT NULL DEFAULT 0,"
    " report_count INT NOT NULL DEFAULT 1,"
    " status VARCHAR(12) NOT NULL DEFAULT 'open' COMMENT 'open | cheating | griefing | clear | split | expired',"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " decided_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (case_id),"
    " UNIQUE KEY ux_watch_cases_match (subject_steam_id, match_key),"
    " KEY ix_watch_cases_status (status, created_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS watch_verdicts ("
    " case_id BIGINT UNSIGNED NOT NULL,"
    " reviewer_steam_id BIGINT UNSIGNED NOT NULL,"
    " assigned_at BIGINT NOT NULL DEFAULT 0,"
    " answered_at BIGINT NOT NULL DEFAULT 0 COMMENT '0 = given out, not answered yet',"
    " aimbot TINYINT(1) NOT NULL DEFAULT 0,"
    " wallhack TINYINT(1) NOT NULL DEFAULT 0,"
    " other_help TINYINT(1) NOT NULL DEFAULT 0,"
    " griefing TINYINT(1) NOT NULL DEFAULT 0,"
    " agreed TINYINT NOT NULL DEFAULT -1 COMMENT '-1 not decided or split, 0 wrong, 1 right',"
    " reward VARCHAR(190) NOT NULL DEFAULT '' COMMENT 'The case given with the XP, if any',"
    " rewarded_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (case_id, reviewer_steam_id),"
    " KEY ix_watch_verdicts_reviewer (reviewer_steam_id, assigned_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // 7 Dec 2026: players a moderator gave Case Watch to by hand. They
    // skip the matches, rating and Discord rules. Staff never need a row.
    "CREATE TABLE IF NOT EXISTS watch_access ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " granted_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " granted_at BIGINT NOT NULL DEFAULT 0,"
    " reason VARCHAR(200) NOT NULL DEFAULT '',"
    " PRIMARY KEY (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // 8 Dec 2026: cases whose anonymous copy the game server box may hold
    // (a link was given out), and when the host asked the box to delete it.
    "CREATE TABLE IF NOT EXISTS watch_case_copies ("
    " case_id BIGINT UNSIGNED NOT NULL,"
    " linked_at BIGINT NOT NULL DEFAULT 0,"
    " deleted_at BIGINT NOT NULL DEFAULT 0 COMMENT '0 = still on the box',"
    " PRIMARY KEY (case_id),"
    " KEY ix_watch_case_copies_deleted (deleted_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
};

}  // namespace

bool InventoryManager::is_progression_action(const std::string& action)
{
    return action == "xp" || action == "profile_of" || action == "ratings" || action == "ingame_report" ||
           action == "ingame_commend" || action == "watch_get" || action == "watch_verdict" ||
           action == "watch_history" || action == "bonus_status";
}

// ---------------------------------------------------------------------------
// Setup
// ---------------------------------------------------------------------------

// True when levels can be used, and reads their settings again now and then.
bool InventoryManager::progression_ready_locked()
{
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        return false;
    }
    const long long now = now_s();
    if (progressionSettingsAt_ == 0 || now - progressionSettingsAt_ > 300) {
        // Re-read every five minutes, so a changed number takes effect without
        // a host restart.
        progressionSettingsAt_ = now;
        xpSettings_ = progression::parse_settings(
            settings_file("csgo_project_xp.cfg", progression::default_settings_text()));
        watchSettings_ =
            watch::parse_settings(settings_file("csgo_project_watch.cfg", watch::default_settings_text()));
    }
    if (progressionSchemaReady_) {
        return true;
    }
    for (const char* statement : kProgressionSchema) {
        if (!database_.execute(statement)) {
            log_error("progress", "Could not make the XP and Case Watch tables: " + database_.last_error());
            return false;
        }
    }
    // The service medals are Prestige medals now (collectible_catalog.hpp).
    // Any already owned keep working: rename their item definitions to match.
    // IGNORE: a name that already exists is left alone instead of failing.
    for (int year = 2015; year <= 2023; ++year) {
        const progression::Medal* medal = progression::medal_for_prestige(year - 2014);
        if (medal != nullptr) {
            database_.execute("UPDATE IGNORE item_definitions SET display_name = ? WHERE display_name = ?",
                              {medal->name, std::to_string(year) + " Service Medal"});
        }
    }
    progressionSchemaReady_ = true;

    // 24 Dec 2026 (Q259): cup maps earn normal XP from the first start with
    // this rule. The moment is written once and never moved, so cup maps the
    // host has already handled stay at the 0 they got, also in a later
    // catch-up. If the database is busy just now, a cup map tries again.
    ensure_cup_xp_from_locked();
    // The one-time catch-up (2 Nov 2026): XP for every match played before XP
    // existed. Started once per host run until it has finished for good.
    {
        std::vector<DbRow> rows;
        catchUpDone_ = database_.query("SELECT v FROM progression_meta WHERE k = 'xp_catch_up_done'", {}, rows) &&
                       !rows.empty();
    }
    if (!catchUpDone_ && !catchUpStarted_) {
        catchUpStarted_ = true;
        catchUpThread_ = std::thread([this] { run_xp_catch_up(); });
    }
    return true;
}

// ---------------------------------------------------------------------------
// The one-time catch-up
// ---------------------------------------------------------------------------
//
// Every finished map in elo_history, oldest first, given its XP exactly as if
// the new system had been there: 30 or 15 XP a round won, the weekly bonus and
// XP Overload counted in the week the match was played, prestige medals given
// as players pass level 40. A player who left a map early gets nothing for it,
// the same as now. The ledger (xp_grants, one row per player per map) makes
// this safe to stop and start: a host restart carries on from where it got to
// (progression_meta, xp_catch_up_cursor) and a map already given is skipped.
//
// It works in small pieces and lets go of the lock between them, so the host
// keeps answering while it runs. New matches wait for it (grant_match_xp).
void InventoryManager::run_xp_catch_up()
{
    long long cursorTime = 0;
    std::string cursorMatch;
    unsigned long long cursorSteam = 0;
    long long given = 0;
    long long looked = 0;
    {
        std::lock_guard<std::mutex> lock(backendMutex_);
        std::vector<DbRow> rows;
        if (database_.query("SELECT v FROM progression_meta WHERE k = 'xp_catch_up_cursor'", {}, rows) &&
            !rows.empty()) {
            // "<timestamp>\t<steam id>\t<match id>"
            const std::string text = cell_str(rows.front(), 0);
            const std::size_t a = text.find('\t');
            const std::size_t b = a == std::string::npos ? std::string::npos : text.find('\t', a + 1);
            if (b != std::string::npos) {
                cursorTime = std::strtoll(text.substr(0, a).c_str(), nullptr, 10);
                cursorSteam = std::strtoull(text.substr(a + 1, b - a - 1).c_str(), nullptr, 10);
                cursorMatch = text.substr(b + 1);
            }
        }
        log_info("progress", cursorTime == 0 ? "XP catch-up started: giving XP for every past match."
                                             : "XP catch-up carrying on from where it stopped.");
    }
    while (!catchUpStop_.load()) {
        {
            std::lock_guard<std::mutex> lock(backendMutex_);
            if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
                return;
            }
            std::vector<DbRow> rows;
            if (!database_.query(
                    "SELECT match_id, steam_id, rounds_won, mode, disconnected, timestamp FROM elo_history"
                    " WHERE timestamp > ? OR (timestamp = ? AND (match_id > ? OR (match_id = ? AND steam_id > ?)))"
                    " ORDER BY timestamp, match_id, steam_id LIMIT 200",
                    {cursorTime, cursorTime, cursorMatch, cursorMatch, cursorSteam}, rows)) {
                log_error("progress", "XP catch-up paused: " + database_.last_error() + " (it carries on next start).");
                return;
            }
            if (rows.empty()) {
                // Finished. Set under the lock, so a match result arriving now
                // is either already in what was read above or is given live.
                database_.execute("INSERT INTO progression_meta (k, v) VALUES ('xp_catch_up_done', ?)"
                                  " ON DUPLICATE KEY UPDATE v = VALUES(v)",
                                  {std::to_string(now_s())});
                catchUpDone_ = true;
                log_info("progress", "XP catch-up finished: " + std::to_string(given) + " grants from " +
                                         std::to_string(looked) + " player maps.");
                return;
            }
            for (const DbRow& row : rows) {
                const std::string matchId = cell_str(row, 0);
                const unsigned long long steamId = cell_ull(row, 1);
                const long long when = cell_ll(row, 5);
                ++looked;
                // Only maps of our own matchmaking or cup lobbies earn XP (4 Nov
                // 2026), the same rule as grant_match_xp below.
                if (cell_ll(row, 4) == 0 && steamId != 0 && progression::map_can_earn_xp(matchId)) {
                    // A cup map is judged against the start moment: without it,
                    // stop here (as for a failed read) rather than write a 0.
                    // The cursor is saved only after a whole batch, so this
                    // batch is read again next start; INSERT IGNORE skips the
                    // rows already given.
                    if (progression::is_cup_mode(cell_str(row, 3)) && !ensure_cup_xp_from_locked()) {
                        log_error("progress", "XP catch-up paused: the cup XP start moment is not known (it carries on next start).");
                        return;
                    }
                    // Cup maps: only from cup_xp_from on (Q259), by the map's own time.
                    const int earned = progression::earned_for_map_at(
                        xpSettings_, cell_str(row, 3), static_cast<int>(cell_ll(row, 2)), when, cupXpFrom_);
                    if (apply_xp_grant_locked(steamId, "match", matchId, earned, false, nullptr,
                                              when > 0 ? when : 1)) {
                        ++given;
                    }
                }
                cursorTime = when;
                cursorMatch = matchId;
                cursorSteam = steamId;
            }
            database_.execute("INSERT INTO progression_meta (k, v) VALUES ('xp_catch_up_cursor', ?)"
                              " ON DUPLICATE KEY UPDATE v = VALUES(v)",
                              {std::to_string(cursorTime) + "\t" + std::to_string(cursorSteam) + "\t" + cursorMatch});
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
}

// ---------------------------------------------------------------------------
// XP state
// ---------------------------------------------------------------------------

namespace {

// Reads a player's level, XP and prestige.
bool load_progress(DatabaseManager& db, unsigned long long steamId, progression::State& state)
{
    std::vector<DbRow> rows;
    if (!db.query("SELECT prestige, level, level_xp, week_key, week_xp, week_bonus_used, overload_streak,"
                  " last_capped_week, total_xp FROM player_progress WHERE steam_id = ?",
                  {steamId}, rows)) {
        return false;
    }
    state = progression::State{};
    if (!rows.empty()) {
        const DbRow& r = rows.front();
        state.prestige = static_cast<int>(cell_ll(r, 0));
        state.level = static_cast<int>(cell_ll(r, 1));
        state.levelXp = static_cast<int>(cell_ll(r, 2));
        state.weekKey = cell_ll(r, 3);
        state.weekXp = cell_ll(r, 4);
        state.weekBonusUsed = cell_ll(r, 5);
        state.overloadStreak = static_cast<int>(cell_ll(r, 6));
        state.lastCappedWeek = cell_ll(r, 7);
        state.totalXp = cell_ll(r, 8);
    }
    return true;
}

bool save_progress(DatabaseManager& db, unsigned long long steamId, const progression::State& s)
{
    return db.execute(
        "INSERT INTO player_progress (steam_id, prestige, level, level_xp, week_key, week_xp, week_bonus_used,"
        " overload_streak, last_capped_week, total_xp, updated_at) VALUES (?,?,?,?,?,?,?,?,?,?,?)"
        " ON DUPLICATE KEY UPDATE prestige=VALUES(prestige), level=VALUES(level), level_xp=VALUES(level_xp),"
        " week_key=VALUES(week_key), week_xp=VALUES(week_xp), week_bonus_used=VALUES(week_bonus_used),"
        " overload_streak=VALUES(overload_streak), last_capped_week=VALUES(last_capped_week),"
        " total_xp=VALUES(total_xp), updated_at=VALUES(updated_at)",
        {steamId, static_cast<long long>(s.prestige), static_cast<long long>(s.level),
         static_cast<long long>(s.levelXp), s.weekKey, s.weekXp, s.weekBonusUsed,
         static_cast<long long>(s.overloadStreak), s.lastCappedWeek, s.totalXp, now_s()});
}

std::string grant_detail(const progression::Grant& grant)
{
    std::string detail;
    for (const progression::Line& line : grant.lines) {
        if (!detail.empty()) {
            detail += ',';
        }
        detail += std::to_string(line.category) + ":" + std::to_string(line.xp);
    }
    return detail;
}

}  // namespace

// 24 Dec 2026 (Q259): writes cup_xp_from once and reads it into cupXpFrom_. True
// when it is known. Called at schema setup and again by a cup map that finds it
// still 0, so a busy database at start costs nobody XP.
bool InventoryManager::ensure_cup_xp_from_locked()
{
    if (cupXpFrom_ > 0) {
        return true;
    }
    std::vector<DbRow> rows;
    database_.execute("INSERT IGNORE INTO progression_meta (k, v) VALUES ('cup_xp_from', ?)",
                      {std::to_string(hostStartedAt_)});
    if (database_.query("SELECT v FROM progression_meta WHERE k = 'cup_xp_from'", {}, rows) && !rows.empty()) {
        cupXpFrom_ = (std::max)(0LL, std::strtoll(cell_str(rows.front(), 0).c_str(), nullptr, 10));
    }
    if (cupXpFrom_ <= 0) {
        log_error("progress", "The cup XP start moment could not be read: " + database_.last_error() +
                                  " (cup maps wait and try again).");
        return false;
    }
    return true;
}

// One grant, once: the ledger row is claimed first (INSERT IGNORE on its
// UNIQUE key), so a second call for the same match or case does nothing. The
// state is then moved on and saved in the same transaction, and any prestige
// medal is given after it commits.
bool InventoryManager::apply_xp_grant_locked(unsigned long long steamId, const std::string& source,
                                             const std::string& ref, int earned, bool watchGrant,
                                             progression::Grant* grantOut, long long at,
                                             bool* failedOut, const LeagueNightXp* leagueNight)
{
    if (steamId == 0 || ref.empty() || ref.size() > 190) {
        return false;
    }
    if (!database_.begin_transaction()) {
        if (failedOut != nullptr) *failedOut = true;
        return false;
    }
    const auto fail = [this, failedOut]() {
        if (failedOut != nullptr) *failedOut = true;
        database_.rollback();
        return false;
    };
    progression::State state;
    if (!load_progress(database_, steamId, state)) {
        return fail();
    }
    // `at` is when the XP was earned: now, or the match's own time during
    // the catch-up, so the weekly bonus and XP Overload follow the week the
    // match was really played in.
    const long long now = at > 0 ? at : now_s();
    progression::Grant grant = watchGrant ? progression::grant_watch(state, xpSettings_, earned, uk_week_key(now))
                                          : progression::grant_match(state, xpSettings_, earned, uk_week_key(now));
    if (leagueNight != nullptr && leagueNight->rounds > 0 &&
        !add_league_night_xp_locked(steamId, ref, *leagueNight, state, grant, uk_week_key(now))) {
        return fail();
    }
    int medalDef = 0;
    if (!grant.prestigesReached.empty()) {
        const progression::Medal* medal = progression::medal_for_prestige(grant.prestigesReached.back());
        medalDef = medal != nullptr ? medal->defIndex : 0;
    }
    if (!database_.execute("INSERT IGNORE INTO xp_grants (steam_id, source, ref, xp, detail, level_before,"
                           " level_xp_before, prestige_before, medal_def, created_at) VALUES (?,?,?,?,?,?,?,?,?,?)",
                           {steamId, source, ref, static_cast<long long>(grant.total), grant_detail(grant),
                            static_cast<long long>(grant.levelBefore), static_cast<long long>(grant.levelXpBefore),
                            static_cast<long long>(grant.prestigeBefore), static_cast<long long>(medalDef), now})) {
        return fail();
    }
    if (database_.affected_rows() == 0) {
        database_.rollback();  // already given
        return false;
    }
    if (!save_progress(database_, steamId, state) || !database_.commit()) {
        return fail();
    }

    // Prestige medals. Given after the XP is safe; one that fails to be
    // created is logged with the player and medal so staff can give it by
    // hand (the ledger row records which medal it was).
    for (const int reached : grant.prestigesReached) {
        const progression::Medal* medal = progression::medal_for_prestige(reached);
        if (medal == nullptr) {
            continue;  // past the last medal: the count goes up, no new medal
        }
        GrantSpec spec;
        spec.catalogName = medal->name;
        spec.quantity = 1;
        std::vector<InventoryItem> items;
        std::string error;
        int version = 0;
        bool ok = build_grant_items(spec, items, error) && !items.empty();
        if (ok) {
            for (InventoryItem& item : items) {
                item.origin = kPrestigeMedalOrigin;
            }
            ok = repository_->upsert_player(steamId, std::string(), version) &&
                 repository_->spawn_items(steamId, items, version);
            if (!ok) {
                error = repository_->last_error();
            }
        }
        if (ok) {
            log_info("progress", std::to_string(steamId) + " reached " + medal->name + " and was given the medal.");
            if (eventBroadcaster_) {
                eventBroadcaster_("inv.update", "{\"steamId\":\"" + std::to_string(steamId) + "\"}");
            }
        } else {
            log_error("progress", "The " + medal->name + " medal for " + std::to_string(steamId) +
                                      " could not be created (give it by hand): " + error);
        }
    }
    if (grantOut != nullptr) {
        *grantOut = grant;
    }
    return true;
}

// playedAt (24 Dec 2026, Q259): the map's own time from the game server, used
// only to judge a cup map against the cup XP start moment; 0 = now.
bool InventoryManager::grant_match_xp(const std::string& matchKey, const std::string& mode,
                                      const std::vector<MatchXpLine>& players, long long playedAt)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (matchKey.empty()) {
        return true;
    }
    if (!progression_ready_locked()) {
        return false;
    }
    bool failed = false;
    // XP only for maps of a lobby our own matchmaking (or the Weekly Cup)
    // made (4 Nov 2026). Results already come only from our game servers;
    // this shuts out matches played on them outside matchmaking (match id
    // "manual"), so nobody can farm XP in a hand-loaded or pickup match.
    if (!progression::map_can_earn_xp(matchKey)) {
        log_info("progress", "No XP for " + matchKey + ": not a matchmaking or cup match.");
        return true;
    }
    if (!catchUpDone_) {
        // The one-time catch-up is still giving XP for past matches in the
        // order they were played. This map is already in elo_history, so the
        // catch-up gives its XP when it gets to it; giving it here first
        // would put this week ahead of the weeks still being worked through.
        return true;
    }
    // A cup map without the start moment: nothing is written, and false makes
    // the result come again, so a busy database never fixes a 0 for good.
    if (progression::is_cup_mode(mode) && !ensure_cup_xp_from_locked()) {
        return false;
    }
    for (const MatchXpLine& player : players) {
        // A player who left before the end earns nothing for that map, the
        // same as CS2 (and it stops leaving early from being free XP).
        if (player.steamId == 0 || player.disconnected) {
            continue;
        }
        // Cup maps earn like a normal map of their mode, from cup_xp_from on
        // (Q259), judged by the map's own time like the catch-up, so a cup
        // map played before the update pays nothing even if its result comes
        // late. The XP week stays on now (apply_xp_grant_locked).
        const int earned = progression::earned_for_map_at(xpSettings_, mode, player.teamRoundsWon,
                                                          playedAt > 0 ? playedAt : now_s(), cupXpFrom_);
        progression::Grant grant;
        if (apply_xp_grant_locked(player.steamId, "match", matchKey, earned, false, &grant, 0, &failed, &player.leagueNight) && grant.overloadStarted) {
            log_info("progress", std::to_string(player.steamId) + " reached XP Overload for this week.");
        }
    }
    if (failed) {
        log_error("progress", "XP for " + matchKey + " could not be saved for everyone yet: " + database_.last_error());
    }
    return !failed;
}

// ---------------------------------------------------------------------------
// The launcher side: run here on the host, ask the host everywhere else.
// ---------------------------------------------------------------------------

// The game's requests through its GC, as the signed-in player: "xp",
// "profile_of", "ratings", "ingame_report", "ingame_commend", "watch_get",
// "watch_verdict".
bool InventoryManager::progression_request(const std::string& action, const std::string& body,
                                           std::vector<std::string>& linesOut, std::string& errorOut)
{
    linesOut.clear();
    errorOut.clear();
    if (!is_progression_action(action)) {
        errorOut = "Not a progression action.";
        return false;
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        const std::string reply = progression_action_locked(action, status_.steamId64, split_body(body));
        linesOut = split_body(reply);
        if (value_of(linesOut, "ok") != "1") {
            errorOut = unflat(value_of(linesOut, "error"));
            return false;
        }
        return true;
    }
    return remote_call(action, own_request_header() + body, linesOut, errorOut);
}

// ---------------------------------------------------------------------------
// The host side
// ---------------------------------------------------------------------------

namespace {

struct RatingRow {
    int rating = 0;
    int placements = 0;
    bool shown = false;
};

RatingRow read_rating(DatabaseManager& db, unsigned long long steamId, bool wingman)
{
    RatingRow row;
    std::vector<DbRow> rows;
    const std::string sql = std::string("SELECT skill_rating, placement_matches_played FROM ") +
                            (wingman ? "player_elo_wingman" : "player_elo") + " WHERE steam_id = ?";
    if (db.query(sql, {steamId}, rows) && !rows.empty()) {
        row.rating = static_cast<int>(cell_ll(rows.front(), 0));
        row.placements = static_cast<int>(cell_ll(rows.front(), 1));
        row.shown = row.placements >= 10;
    }
    return row;
}

long long count_of(DatabaseManager& db, const std::string& sql, const std::vector<DbValue>& params)
{
    std::vector<DbRow> rows;
    if (db.query(sql, params, rows) && !rows.empty()) {
        return cell_ll(rows.front(), 0);
    }
    return 0;
}

// Writes what other players may see of somebody's level.
void append_public_profile(std::ostringstream& out, DatabaseManager& db, unsigned long long steamId,
                           long long weekKey)
{
    progression::State state;
    load_progress(db, steamId, state);
    progression::roll_week(state, weekKey);  // shown as of this week; not saved
    const progression::Medal* medal = progression::medal_held(state.prestige);
    const RatingRow comp = read_rating(db, steamId, false);
    const RatingRow wing = read_rating(db, steamId, true);
    out << "level=" << state.level << '\n'
        << "levelXp=" << state.levelXp << '\n'
        << "prestige=" << state.prestige << '\n'
        << "medalDef=" << (medal != nullptr ? medal->defIndex : 0) << '\n'
        << "medalName=" << flat(medal != nullptr ? medal->name : std::string()) << '\n'
        << "streak=" << progression::overload_streak_now(state, weekKey) << '\n'
        << "rating=" << comp.rating << '\n'
        << "ratingShown=" << (comp.shown ? 1 : 0) << '\n'
        << "placements=" << comp.placements << '\n'
        << "ratingWingman=" << wing.rating << '\n'
        << "ratingWingmanShown=" << (wing.shown ? 1 : 0) << '\n'
        << "placementsWingman=" << wing.placements << '\n'
        << "matches=" << count_of(db, "SELECT COUNT(*) FROM elo_history WHERE steam_id = ? AND mode NOT IN ('wingman', 'cup_wingman')",
                                  {steamId})
        << '\n'
        << "matchesWingman="
        << count_of(db, "SELECT COUNT(*) FROM elo_history WHERE steam_id = ? AND mode IN ('wingman', 'cup_wingman')", {steamId}) << '\n'
        << "commends=" << count_of(db, "SELECT COUNT(*) FROM player_commends WHERE to_steam_id = ?", {steamId})
        << '\n';
}

}  // namespace

// XP, prestige and Case Watch (src/inventory_progression.cpp). All guarded by
// backendMutex_.
std::string InventoryManager::progression_action_locked(const std::string& action, unsigned long long steamId64,
                                                        const std::vector<std::string>& lines)
{
    if (!progression_ready_locked()) {
        return refuse("XP is not available on this host right now.");
    }
    const long long now = now_s();
    const long long weekKey = uk_week_key(now);

    // 4 Nov 2026: the Play page's bonus bar (src/inventory_bonuses.cpp).
    if (action == "bonus_status") {
        return bonus_status_locked(steamId64);
    }

    if (action == "xp") {
        std::ostringstream out;
        out << "ok=1\n";
        append_public_profile(out, database_, steamId64, weekKey);
        progression::State state;
        load_progress(database_, steamId64, state);
        progression::roll_week(state, weekKey);
        out << "weekXp=" << state.weekXp << '\n'
            << "weekCap=" << xpSettings_.weeklyCap << '\n'
            << "overload=" << (progression::in_overload(state, weekKey) ? 1 : 0) << '\n'
            << "bonusLeft=" << std::max<long long>(xpSettings_.weeklyBonusPool - state.weekBonusUsed, 0) << '\n'
            << "xpPerLevel=" << progression::kXpPerLevel << '\n'
            << "catchUp=" << (catchUpDone_ ? 0 : 1) << '\n';
        // The newest grant, for the end of match XP screen.
        std::vector<DbRow> rows;
        if (database_.query("SELECT grant_id, source, ref, xp, detail, level_before, level_xp_before,"
                            " prestige_before, medal_def, created_at FROM xp_grants WHERE steam_id = ?"
                            " ORDER BY grant_id DESC LIMIT 1",
                            {steamId64}, rows) &&
            !rows.empty()) {
            const DbRow& r = rows.front();
            out << "grantId=" << cell_ull(r, 0) << '\n'
                << "grantSource=" << flat(cell_str(r, 1)) << '\n'
                << "grantRef=" << flat(cell_str(r, 2)) << '\n'
                << "grantXp=" << cell_ll(r, 3) << '\n'
                << "grantLines=" << flat(cell_str(r, 4)) << '\n'
                << "grantLevelBefore=" << cell_ll(r, 5) << '\n'
                << "grantLevelXpBefore=" << cell_ll(r, 6) << '\n'
                << "grantPrestigeBefore=" << cell_ll(r, 7) << '\n'
                << "grantMedalDef=" << cell_ll(r, 8) << '\n'
                << "grantAt=" << cell_ll(r, 9) << '\n';
        }
        // The newest rating change, for the end of match rating screen.
        rows.clear();
        if (database_.query("SELECT match_id, elo_before, elo_after, mode, was_placement_match, timestamp"
                            " FROM elo_history WHERE steam_id = ? ORDER BY timestamp DESC LIMIT 1",
                            {steamId64}, rows) &&
            !rows.empty()) {
            const DbRow& r = rows.front();
            out << "rankMatch=" << flat(cell_str(r, 0)) << '\n'
                << "rankBefore=" << cell_ll(r, 1) << '\n'
                << "rankAfter=" << cell_ll(r, 2) << '\n'
                << "rankMode=" << flat(cell_str(r, 3)) << '\n'
                << "rankPlacement=" << cell_ll(r, 4) << '\n'
                << "rankAt=" << cell_ll(r, 5) << '\n';
        }
        const std::string why = watch_why_not_locked(steamId64, now);
        out << "watchEligible=" << (why.empty() ? 1 : 0) << '\n' << "watchWhy=" << flat(why) << '\n';
        return out.str();
    }

    if (action == "profile_of") {
        const unsigned long long target = std::strtoull(value_of(lines, "target").c_str(), nullptr, 10);
        if (target == 0) {
            return refuse("No player was given.");
        }
        std::ostringstream out;
        out << "ok=1\ntarget=" << target << '\n';
        append_public_profile(out, database_, target, weekKey);
        return out.str();
    }

    if (action == "ratings") {
        const bool wingman = value_of(lines, "mode") == "wingman";
        std::ostringstream out;
        out << "ok=1\n";
        std::istringstream ids(value_of(lines, "ids"));
        std::string id;
        int count = 0;
        while (std::getline(ids, id, ',') && count < 20) {
            const unsigned long long steamId = std::strtoull(id.c_str(), nullptr, 10);
            if (steamId < 76561197960265728ULL) {
                continue;
            }
            ++count;
            const RatingRow row = read_rating(database_, steamId, wingman);
            out << "R\t" << steamId << '\t' << (row.shown ? row.rating : 0) << '\t' << row.placements << '\n';
        }
        return out.str();
    }

    if (action == "ingame_report") {
        return ingame_report_locked(steamId64, lines, now);
    }

    if (action == "ingame_commend") {
        const unsigned long long target = std::strtoull(value_of(lines, "target").c_str(), nullptr, 10);
        // The match just played together: the newest map both are in, from
        // the last six hours (a commend is for the game you just finished).
        std::vector<DbRow> rows;
        if (!database_.query("SELECT a.match_id FROM elo_history a JOIN elo_history b ON b.match_id = a.match_id"
                             " WHERE a.steam_id = ? AND b.steam_id = ? AND a.timestamp >= ?"
                             " ORDER BY a.timestamp DESC LIMIT 1",
                             {steamId64, target, now - 6 * 3600}, rows)) {
            return refuse(database_.last_error());
        }
        if (rows.empty()) {
            return refuse("You can only commend someone after a match you finished together.");
        }
        std::string error;
        if (!repository_->commend_player(steamId64, target, cell_str(rows.front(), 0), error)) {
            return refuse(error.empty() ? std::string("That commend could not be saved.") : error);
        }
        return "ok=1\n";
    }

    if (action == "watch_get") {
        return watch_get_locked(steamId64, now);
    }
    if (action == "watch_history") {
        // The profile page's Case Watch part: the player's own cases
        // only. Who the suspect was is never sent, only the map and dates.
        std::ostringstream out;
        out << "ok=1\n";
        const std::string why = watch_why_not_locked(steamId64, now);
        out << "eligible=" << (why.empty() ? 1 : 0) << '\n'
            << "why=" << flat(why) << '\n'
            << "decided="
            << count_of(database_,
                        "SELECT COUNT(*) FROM watch_verdicts WHERE reviewer_steam_id = ? AND agreed IN (0, 1)",
                        {steamId64})
            << '\n'
            << "agreed="
            << count_of(database_, "SELECT COUNT(*) FROM watch_verdicts WHERE reviewer_steam_id = ? AND agreed = 1",
                        {steamId64})
            << '\n'
            << "answered="
            << count_of(database_,
                        "SELECT COUNT(*) FROM watch_verdicts WHERE reviewer_steam_id = ? AND answered_at > 0",
                        {steamId64})
            << '\n'
            << "today="
            << count_of(database_,
                        "SELECT COUNT(*) FROM watch_verdicts WHERE reviewer_steam_id = ? AND assigned_at >= ?"
                        " AND answered_at <> -2",
                        {steamId64, uk_day_start(now)})
            << '\n'
            << "perDay=" << watchSettings_.maxCasesPerDay << '\n'
            << "watchXp=" << xpSettings_.watchXp << '\n';
        std::vector<DbRow> rows;
        if (database_.query("SELECT v.case_id, v.assigned_at, v.answered_at, c.map_name, v.aimbot, v.wallhack,"
                            " v.other_help, v.griefing, c.status, v.agreed, v.reward FROM watch_verdicts v"
                            " JOIN watch_cases c ON c.case_id = v.case_id WHERE v.reviewer_steam_id = ?"
                            " ORDER BY v.assigned_at DESC LIMIT 30",
                            {steamId64}, rows)) {
            for (const DbRow& r : rows) {
                std::string verdict;
                const long long answered = cell_ll(r, 2);
                if (answered < 0) {
                    verdict = "postponed";
                } else if (answered == 0) {
                    verdict = "waiting";
                } else if (cell_ll(r, 4) || cell_ll(r, 5) || cell_ll(r, 6)) {
                    verdict = "cheating";
                } else if (cell_ll(r, 7)) {
                    verdict = "griefing";
                } else {
                    verdict = "clear";
                }
                out << "C\t" << cell_ull(r, 0) << '\t' << cell_ll(r, 1) << '\t' << (answered > 0 ? answered : 0) << '\t'
                    << flat(cell_str(r, 3)) << '\t' << verdict << '\t' << flat(cell_str(r, 8)) << '\t'
                    << cell_ll(r, 9) << '\t' << flat(cell_str(r, 10)) << '\n';
            }
        }
        return out.str();
    }
    if (action == "watch_verdict") {
        return watch_verdict_locked(steamId64, lines, now);
    }
    return refuse("Unknown action.");
}

// ---------------------------------------------------------------------------
// Reports from the scoreboard
// ---------------------------------------------------------------------------

// A report made inside the game: finds out which match it was and saves it.
std::string InventoryManager::ingame_report_locked(unsigned long long steamId64, const std::vector<std::string>& lines,
                                                   long long now)
{
    const unsigned long long target = std::strtoull(value_of(lines, "target").c_str(), nullptr, 10);
    if (target < 76561197960265728ULL || target == steamId64) {
        return refuse("That player cannot be reported.");
    }
    std::vector<std::string> kinds;
    if (flag(lines, "aim")) kinds.push_back("aim assistance");
    if (flag(lines, "wall")) kinds.push_back("seeing through walls");
    if (flag(lines, "other")) kinds.push_back("other cheating");
    if (flag(lines, "grief")) kinds.push_back("griefing");
    if (flag(lines, "text")) kinds.push_back("abusive chat");
    if (flag(lines, "voice")) kinds.push_back("abusive voice");
    if (kinds.empty()) {
        return refuse("Pick at least one reason.");
    }
    std::string reason = "In-game report: ";
    for (std::size_t i = 0; i < kinds.size(); ++i) {
        reason += (i == 0 ? "" : ", ") + kinds[i];
    }

    // Which map of which match. During a live match the launcher sends the
    // lobby it is in; the key is "<lobby>#m<maps already scored>", the same
    // rule the game server's !report uses (EloService). After the match, the
    // newest map both players are in, from the last three hours.
    std::string matchKey;
    const std::string lobby = unflat(value_of(lines, "lobby"));
    if (!lobby.empty() && lobby.size() < 180) {
        std::string pattern;
        for (const char c : lobby) {
            if (c == '\\' || c == '%' || c == '_') {
                pattern.push_back('\\');
            }
            pattern.push_back(c);
        }
        pattern += "#m%";
        const long long scored =
            count_of(database_, "SELECT COUNT(DISTINCT match_id) FROM elo_history WHERE match_id LIKE ?", {pattern});
        matchKey = lobby + "#m" + std::to_string(scored);
    }
    if (matchKey.empty()) {
        std::vector<DbRow> rows;
        if (database_.query("SELECT a.match_id FROM elo_history a JOIN elo_history b ON b.match_id = a.match_id"
                            " WHERE a.steam_id = ? AND b.steam_id = ? AND a.timestamp >= ?"
                            " ORDER BY a.timestamp DESC LIMIT 1",
                            {steamId64, target, now - 3 * 3600}, rows) &&
            !rows.empty()) {
            matchKey = cell_str(rows.front(), 0);
        }
    }
    // One open report per reporter per player, like the launcher's.
    if (count_of(database_,
                 "SELECT COUNT(*) FROM player_reports WHERE reporter_steam_id = ? AND subject_steam_id = ?"
                 " AND resolved_at = 0 AND match_id = ?",
                 {steamId64, target, matchKey}) > 0) {
        return "ok=1\nalready=1\n";
    }
    std::string error;
    if (!repository_->create_report(steamId64, target, reason, error, matchKey)) {
        return refuse(error.empty() ? std::string("The report could not be saved.") : error);
    }
    log_info("watch", "In-game report by " + std::to_string(steamId64) + " on " + std::to_string(target) +
                          (matchKey.empty() ? std::string() : " for " + matchKey) + ": " + reason);
    return "ok=1\n";
}

// ---------------------------------------------------------------------------
// Case Watch
// ---------------------------------------------------------------------------

// Why a player can't review Case Watch cases, or nothing when they can.
std::string InventoryManager::watch_why_not_locked(unsigned long long steamId64, long long now)
{
    watch::ReviewerFacts facts;
    facts.matchesPlayed =
        static_cast<int>(count_of(database_, "SELECT COUNT(*) FROM elo_history WHERE steam_id = ?", {steamId64}));
    const RatingRow rating = read_rating(database_, steamId64, false);
    facts.rating = rating.rating;
    facts.ratingShown = rating.shown;
    bool banned = false;
    BanRow ban;
    repository_->get_active_ban(steamId64, banned, ban);
    facts.banned = banned;
    // 11 Nov 2026: the host now fills player_discord (discord_link_host.cpp)
    // and keeps a row after an unlink, so only a row still marked linked counts.
    facts.discordLinked =
        count_of(database_, "SELECT COUNT(*) FROM player_discord WHERE steam_id = ? AND unlinked_at = 0",
                 {steamId64}) > 0;
    // 7 Dec 2026: staff, and players a moderator gave access to.
    {
        AdminPermissions perms;
        bool isAdmin = false;
        facts.staff = repository_->get_admin_permissions(steamId64, perms, isAdmin) && isAdmin;
    }
    facts.granted = count_of(database_, "SELECT COUNT(*) FROM watch_access WHERE steam_id = ?", {steamId64}) > 0;
    facts.casesToday = static_cast<int>(count_of(
        database_, "SELECT COUNT(*) FROM watch_verdicts WHERE reviewer_steam_id = ? AND assigned_at >= ?"
        " AND answered_at <> -2",
        {steamId64, uk_day_start(now)}));
    facts.decidedCases = static_cast<int>(count_of(
        database_, "SELECT COUNT(*) FROM watch_verdicts WHERE reviewer_steam_id = ? AND agreed IN (0, 1)",
        {steamId64}));
    facts.agreedCases = static_cast<int>(count_of(
        database_, "SELECT COUNT(*) FROM watch_verdicts WHERE reviewer_steam_id = ? AND agreed = 1", {steamId64}));
    return watch::why_not_eligible(facts, watchSettings_);
}

// Case Watch access given by hand (7 Dec 2026). A moderator looks a
// player up by name in the admin launcher (Players, Case Watch) and adds
// them; that player then skips the matches, rating and Discord rules. Staff
// (everyone on the admin list) have it without being added. Bans, the
// accuracy rule and the daily limit still apply to everyone.
// "list" answers who has it; "add" and "remove" change it and answer the new
// list. The caller has already checked the actor's permission.
// backendMutex_ must be held.
bool InventoryManager::watch_access_action_locked(unsigned long long actorSteamId, const std::string& what,
                                                  unsigned long long targetSteamId, const std::string& reason,
                                                  std::string& jsonOut, std::string& errorOut)
{
    jsonOut.clear();
    errorOut.clear();
    if (!repository_) {
        errorOut = "No database on this host.";
        return false;
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    auto shown_name = [this](unsigned long long steamId) {
        std::vector<DbRow> rows;
        if (database_.query("SELECT COALESCE(NULLIF(display_name, ''), persona_name, '') FROM players"
                            " WHERE steam_id = ?",
                            {steamId}, rows) &&
            !rows.empty()) {
            const std::string name = cell_str(rows.front(), 0);
            if (!name.empty()) return name;
        }
        return std::to_string(steamId);
    };
    std::string message;
    if (what == "add" || what == "remove") {
        if (targetSteamId < 76561197960265728ULL) {
            errorOut = "That player could not be identified.";
            return false;
        }
    }
    if (what == "add") {
        if (count_of(database_, "SELECT COUNT(*) FROM players WHERE steam_id = ?", {targetSteamId}) == 0) {
            errorOut = "That player has never signed in to CS:GO Project.";
            return false;
        }
        AdminPermissions perms;
        bool isAdmin = false;
        if (repository_->get_admin_permissions(targetSteamId, perms, isAdmin) && isAdmin) {
            errorOut = shown_name(targetSteamId) + " is staff, so they already have Case Watch.";
            return false;
        }
        if (count_of(database_, "SELECT COUNT(*) FROM watch_access WHERE steam_id = ?", {targetSteamId}) > 0) {
            errorOut = shown_name(targetSteamId) + " already has Case Watch.";
            return false;
        }
        const std::string why = reason.substr(0, 200);
        if (!database_.execute("INSERT INTO watch_access (steam_id, granted_by, granted_at, reason) VALUES (?, ?, ?, ?)",
                               {targetSteamId, actorSteamId, now, why})) {
            errorOut = database_.last_error();
            return false;
        }
        repository_->audit_admin_action(actorSteamId, "watch_access_add", targetSteamId,
                                        why.empty() ? std::string("no reason given") : "reason: " + why);
        log_info("watch", "moderator " + std::to_string(actorSteamId) + " gave Case Watch to " +
                              std::to_string(targetSteamId));
        message = shown_name(targetSteamId) + " can now get Case Watch cases.";
    } else if (what == "remove") {
        if (count_of(database_, "SELECT COUNT(*) FROM watch_access WHERE steam_id = ?", {targetSteamId}) == 0) {
            errorOut = shown_name(targetSteamId) + " was not given Case Watch by hand.";
            return false;
        }
        if (!database_.execute("DELETE FROM watch_access WHERE steam_id = ?", {targetSteamId})) {
            errorOut = database_.last_error();
            return false;
        }
        repository_->audit_admin_action(actorSteamId, "watch_access_remove", targetSteamId, "");
        log_info("watch", "moderator " + std::to_string(actorSteamId) + " took Case Watch from " +
                              std::to_string(targetSteamId));
        message = shown_name(targetSteamId) + " no longer has Case Watch given by hand. They keep it only if"
                  " they meet the normal rules.";
    } else if (what != "list") {
        errorOut = "Unknown Case Watch action.";
        return false;
    }

    json::Value result = json::Value::object();
    json::Value added = json::Value::array();
    std::vector<DbRow> rows;
    if (database_.query("SELECT a.steam_id, COALESCE(NULLIF(p.display_name, ''), p.persona_name, ''), a.granted_by,"
                        " COALESCE(NULLIF(g.display_name, ''), g.persona_name, ''), a.granted_at, a.reason"
                        " FROM watch_access a LEFT JOIN players p ON p.steam_id = a.steam_id"
                        " LEFT JOIN players g ON g.steam_id = a.granted_by ORDER BY a.granted_at DESC LIMIT 500",
                        {}, rows)) {
        for (const DbRow& r : rows) {
            const unsigned long long id = cell_ull(r, 0);
            json::Value entry = json::Value::object();
            entry.set("steamId", std::to_string(id));
            entry.set("name", cell_str(r, 1));
            entry.set("grantedBy", std::to_string(cell_ull(r, 2)));
            entry.set("grantedByName", cell_str(r, 3));
            entry.set("grantedAt", cell_ll(r, 4));
            entry.set("reason", cell_str(r, 5));
            entry.set("why", watch_why_not_locked(id, now));
            added.push_back(std::move(entry));
        }
    }
    json::Value staff = json::Value::array();
    rows.clear();
    if (database_.query("SELECT w.steam_id, COALESCE(NULLIF(p.display_name, ''), p.persona_name, '')"
                        " FROM admin_whitelist w LEFT JOIN players p ON p.steam_id = w.steam_id LIMIT 200",
                        {}, rows)) {
        for (const DbRow& r : rows) {
            const unsigned long long id = cell_ull(r, 0);
            json::Value entry = json::Value::object();
            entry.set("steamId", std::to_string(id));
            entry.set("name", cell_str(r, 1));
            entry.set("why", watch_why_not_locked(id, now));
            staff.push_back(std::move(entry));
        }
    }
    result.set("added", std::move(added));
    result.set("staff", std::move(staff));
    result.set("message", message);
    jsonOut = result.serialize();
    return true;
}

// Makes cases from reports that have a recording, closes old ones and frees
// cases given out but never answered. At most once a minute.
void InventoryManager::watch_sweep_locked(long long now)
{
    if (now - watchSweepAt_ < 60) {
        return;
    }
    watchSweepAt_ = now;
    // Reports with a recording, grouped by player and match. Chat-only
    // reports are left out: there is nothing in a recording to judge them by.
    std::vector<DbRow> rows;
    if (database_.query(
            "SELECT r.subject_steam_id, r.match_id, MIN(d.filename), COUNT(*) FROM player_reports r"
            " JOIN match_demos d ON d.match_key = r.match_id"
            " WHERE r.match_id <> '' AND r.resolved_at = 0 AND r.created_at >= ?"
            " AND r.reason NOT IN ('In-game report: abusive chat', 'In-game report: abusive voice',"
            " 'In-game report: abusive chat, abusive voice')"
            " GROUP BY r.subject_steam_id, r.match_id",
            {now - static_cast<long long>(watchSettings_.reportMaxAgeDays) * 86400}, rows)) {
        for (const DbRow& r : rows) {
            const unsigned long long subject = cell_ull(r, 0);
            const std::string key = cell_str(r, 1);
            std::vector<DbRow> info;
            std::string map;
            long long rounds = 0;
            if (database_.query("SELECT map_name, rounds_won + rounds_lost FROM elo_history"
                                " WHERE match_id = ? AND steam_id = ? LIMIT 1",
                                {key, subject}, info) &&
                !info.empty()) {
                map = cell_str(info.front(), 0);
                rounds = cell_ll(info.front(), 1);
            }
            database_.execute(
                "INSERT INTO watch_cases (subject_steam_id, match_key, demo_file, map_name, rounds, report_count,"
                " created_at) VALUES (?,?,?,?,?,?,?) ON DUPLICATE KEY UPDATE report_count = VALUES(report_count)",
                {subject, key, cell_str(r, 2), map, rounds, cell_ll(r, 3), now});
        }
    }
    database_.execute("UPDATE watch_cases SET status = 'expired', decided_at = ? WHERE status = 'open'"
                      " AND created_at < ?",
                      {now, now - static_cast<long long>(watchSettings_.caseExpiryDays) * 86400});
    database_.execute("DELETE FROM watch_verdicts WHERE answered_at = 0 AND assigned_at < ?",
                      {now - static_cast<long long>(watchSettings_.assignmentHours) * 3600});
    watch_delete_done_copies_locked(now);
}

// 8 Dec 2026: the anonymous copies on the game server box are deleted once a
// case is done. Done means: decided as clear, or expired (also when its
// recording was gone), or decided as cheating, griefing or split AND acted on
// by staff on the Auto bans tab (banned or marked wrong), which is when the
// verdict is confirmed. Marked here first and sent from the deleter's own
// thread; the box deletes anything older than three weeks anyway.
void InventoryManager::watch_delete_done_copies_locked(long long now)
{
    WatchCopyDeleter deleter;
    {
        std::lock_guard<std::mutex> lock(demoUrlMutex_);
        deleter = watchCopyDeleter_;
    }
    if (!deleter) {
        return;
    }
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT k.case_id FROM watch_case_copies k JOIN watch_cases c ON c.case_id = k.case_id"
            " WHERE k.deleted_at = 0 AND (c.status IN ('clear','expired')"
            " OR (c.status IN ('cheating','griefing','split') AND EXISTS (SELECT 1 FROM watch_staff_list a"
            "   WHERE a.proof_key = CONCAT('watch:', c.case_id) AND a.status <> 'open')))"
            " LIMIT 50",
            {}, rows) ||
        rows.empty()) {
        return;
    }
    std::vector<std::string> urls;
    for (const DbRow& row : rows) {
        const unsigned long long caseId = cell_ull(row, 0);
        std::string url;
        std::string error;
        database_.execute("UPDATE watch_case_copies SET deleted_at = ? WHERE case_id = ?", {now, caseId});
        if (watch_box_delete_link(caseId, url, error)) {
            urls.push_back(url);
        }
    }
    if (!urls.empty()) {
        log_info("watch", "Asking the game server box to delete " + std::to_string(urls.size()) +
                              " finished Case Watch cop" + (urls.size() == 1 ? "y." : "ies."));
        deleter(urls);
    }
}

// What a reviewer gets to see of a case. Only the copy without names.
std::string InventoryManager::watch_case_lines_locked(unsigned long long caseId)
{
    std::vector<DbRow> rows;
    if (!database_.query("SELECT subject_steam_id, demo_file, map_name, rounds FROM watch_cases WHERE case_id = ?",
                         {caseId}, rows) ||
        rows.empty()) {
        return refuse("That case is gone.");
    }
    const DbRow& r = rows.front();
    const std::string demoFile = cell_str(r, 1);
    // 8 Dec 2026: reviewers only ever get the anonymous copy the game server
    // box makes (no names, Steam ids, avatars or clan tags; the reported
    // player is "The Suspect"). The real recording, and the recordings
    // bucket, are never used for Case Watch any more, so a case cannot
    // be sent at all when box downloads are not turned on.
    std::string demoUrl;
    std::string boxError;
    if (!watch_box_case_link(caseId, demoFile, cell_ull(r, 0), demoUrl, boxError)) {
        log_warn("watch", "Case " + std::to_string(caseId) + " could not be sent: " + boxError + ".");
        return refuse("The case's recording cannot be reached: " + boxError + ".");
    }
    database_.execute("INSERT IGNORE INTO watch_case_copies (case_id, linked_at) VALUES (?, ?)",
                      {caseId, now_s()});
    std::ostringstream out;
    out << "ok=1\ncase=" << caseId << '\n'
        << "suspect=" << cell_ull(r, 0) << '\n'
        << "demo=" << flat(demoUrl) << '\n'
        << "map=" << flat(cell_str(r, 2)) << '\n'
        << "rounds=" << cell_ll(r, 3) << '\n';
    return out.str();
}

std::string InventoryManager::watch_get_locked(unsigned long long steamId64, long long now)
{
    watch_sweep_locked(now);

    // A case already given out and not answered: the same one again.
    std::vector<DbRow> rows;
    if (database_.query("SELECT v.case_id FROM watch_verdicts v JOIN watch_cases c ON c.case_id = v.case_id"
                        " WHERE v.reviewer_steam_id = ? AND v.answered_at = 0 AND c.status IN ('open','cheating',"
                        "'griefing','clear','split') ORDER BY v.assigned_at DESC LIMIT 1",
                        {steamId64}, rows) &&
        !rows.empty()) {
        return watch_case_lines_locked(cell_ull(rows.front(), 0));
    }

    const std::string why = watch_why_not_locked(steamId64, now);
    if (!why.empty()) {
        return "ok=1\ncase=0\nwhy=" + flat(why) + "\n";
    }

    // The oldest open case with the most reports that this reviewer may see:
    // not about themselves, not a match they played in, not one they already
    // had, not a banned player's, and not already full of verdicts.
    rows.clear();
    if (!database_.query(
            "SELECT c.case_id FROM watch_cases c"
            " WHERE c.status = 'open' AND c.subject_steam_id <> ?"
            " AND NOT EXISTS (SELECT 1 FROM elo_history h WHERE h.match_id = c.match_key AND h.steam_id = ?)"
            " AND NOT EXISTS (SELECT 1 FROM watch_verdicts v WHERE v.case_id = c.case_id"
            "   AND v.reviewer_steam_id = ?)"
            " AND NOT EXISTS (SELECT 1 FROM player_bans b WHERE b.steam_id = c.subject_steam_id"
            "   AND b.lifted_at = 0 AND (b.expires_at = 0 OR b.expires_at > ?))"
            " AND (SELECT COUNT(*) FROM watch_verdicts v2 WHERE v2.case_id = c.case_id) < ?"
            " ORDER BY c.report_count DESC, c.created_at ASC LIMIT 1",
            {steamId64, steamId64, steamId64, now, static_cast<long long>(watchSettings_.maxVerdicts)}, rows)) {
        return refuse(database_.last_error());
    }
    if (rows.empty()) {
        return "ok=1\ncase=0\nwhy=" + flat("No cases need reviewing right now. Thank you for checking.") + "\n";
    }
    const unsigned long long caseId = cell_ull(rows.front(), 0);
    if (!database_.execute("INSERT IGNORE INTO watch_verdicts (case_id, reviewer_steam_id, assigned_at)"
                           " VALUES (?,?,?)",
                           {caseId, steamId64, now})) {
        return refuse(database_.last_error());
    }
    log_info("watch", "Case " + std::to_string(caseId) + " given to " + std::to_string(steamId64) + ".");
    return watch_case_lines_locked(caseId);
}

// Saves a reviewer's verdict.
std::string InventoryManager::watch_verdict_locked(unsigned long long steamId64, const std::vector<std::string>& lines,
                                                   long long now)
{
    const unsigned long long caseId = std::strtoull(value_of(lines, "case").c_str(), nullptr, 10);
    std::vector<DbRow> rows;
    if (!database_.query("SELECT answered_at FROM watch_verdicts WHERE case_id = ? AND reviewer_steam_id = ?",
                         {caseId, steamId64}, rows) ||
        rows.empty()) {
        return refuse("That case is not yours to answer.");
    }
    if (cell_ll(rows.front(), 0) != 0) {
        return "ok=1\nalready=1\n";
    }
    if (flag(lines, "gone")) {
        // 7 Dec 2026: the reviewer's launcher found the recording is not on
        // the game servers any more. Handed back like a postpone (marked -2,
        // and not counted in today's cases). Once two reviewers have found it
        // gone the case closes, so nobody is given a case that cannot be
        // watched. One alone cannot close a case.
        database_.execute("UPDATE watch_verdicts SET answered_at = -2 WHERE case_id = ? AND reviewer_steam_id = ?"
                          " AND answered_at = 0",
                          {caseId, steamId64});
        const long long goneCount = count_of(
            database_, "SELECT COUNT(*) FROM watch_verdicts WHERE case_id = ? AND answered_at = -2", {caseId});
        if (goneCount >= 2) {
            database_.execute("UPDATE watch_cases SET status = 'expired', decided_at = ? WHERE case_id = ?"
                              " AND status = 'open'",
                              {now, caseId});
            log_info("watch", "Case " + std::to_string(caseId) +
                                  " closed: its recording is not on the game servers any more.");
        }
        return "ok=1\ngone=1\n";
    }
    if (flag(lines, "postpone")) {
        // Handed back without a verdict: someone else can have it. It still
        // counts towards today's cases, so postponing cannot be used to look
        // through cases for an easy one.
        database_.execute("UPDATE watch_verdicts SET answered_at = -1 WHERE case_id = ? AND reviewer_steam_id = ?",
                          {caseId, steamId64});
        return "ok=1\npostponed=1\n";
    }
    watch::Verdict verdict;
    verdict.aimbot = flag(lines, "aim");
    verdict.wallhack = flag(lines, "wall");
    verdict.other = flag(lines, "other");
    verdict.griefing = flag(lines, "grief");
    if (!database_.execute("UPDATE watch_verdicts SET answered_at = ?, aimbot = ?, wallhack = ?, other_help = ?,"
                           " griefing = ? WHERE case_id = ? AND reviewer_steam_id = ? AND answered_at = 0",
                           {now, static_cast<long long>(verdict.aimbot), static_cast<long long>(verdict.wallhack),
                            static_cast<long long>(verdict.other), static_cast<long long>(verdict.griefing), caseId,
                            steamId64})) {
        return refuse(database_.last_error());
    }
    watch_decide_locked(caseId, now);
    return "ok=1\n";
}

// Looks at every answer the case has. Once decided, records who was right and
// pays them; a case decided as cheating, griefing or split goes on the staff
// list. A late answer to a case already decided is paid against that decision.
void InventoryManager::watch_decide_locked(unsigned long long caseId, long long now)
{
    std::vector<DbRow> caseRows;
    if (!database_.query("SELECT status, subject_steam_id, demo_file, match_key FROM watch_cases WHERE case_id = ?",
                         {caseId}, caseRows) ||
        caseRows.empty()) {
        return;
    }
    std::string status = cell_str(caseRows.front(), 0);
    const unsigned long long subject = cell_ull(caseRows.front(), 1);
    const std::string demoFile = cell_str(caseRows.front(), 2);

    std::vector<DbRow> answers;
    if (!database_.query("SELECT reviewer_steam_id, aimbot, wallhack, other_help, griefing, agreed FROM watch_verdicts"
                         " WHERE case_id = ? AND answered_at > 0",
                         {caseId}, answers)) {
        return;
    }
    std::vector<watch::Verdict> verdicts;
    for (const DbRow& a : answers) {
        watch::Verdict v;
        v.aimbot = cell_ll(a, 1) != 0;
        v.wallhack = cell_ll(a, 2) != 0;
        v.other = cell_ll(a, 3) != 0;
        v.griefing = cell_ll(a, 4) != 0;
        verdicts.push_back(v);
    }

    watch::Outcome outcome = watch::outcome_from_name(status);
    if (status == "open") {
        outcome = watch::decide(verdicts, watchSettings_);
        if (outcome == watch::Outcome::Open) {
            return;
        }
        status = watch::outcome_name(outcome);
        database_.execute("UPDATE watch_cases SET status = ?, decided_at = ? WHERE case_id = ? AND status = 'open'",
                          {status, now, caseId});
        if (database_.affected_rows() == 0) {
            return;  // another request decided it a moment ago; that one pays
        }
        int cheating = 0;
        int griefing = 0;
        for (const watch::Verdict& v : verdicts) {
            cheating += v.cheating() ? 1 : 0;
            griefing += (!v.cheating() && v.griefing) ? 1 : 0;
        }
        log_info("watch", "Case " + std::to_string(caseId) + " decided as " + status + " (" +
                              std::to_string(cheating) + " cheating, " + std::to_string(griefing) + " griefing, " +
                              std::to_string(verdicts.size()) + " answers).");
        if (outcome != watch::Outcome::Clear) {
            // On the staff list, never banned from here.
            DemoUrlProvider provider;
            {
                std::lock_guard<std::mutex> lock(demoUrlMutex_);
                provider = demoUrlProvider_;
            }
            const std::string base = provider ? provider() : std::string();
            // 7 Dec 2026: the recording's name, so the Auto bans tab's
            // Download button gets it off the game servers. Only the
            // characters recording names use, so it is safe inside the JSON.
            std::string plainDemo;
            for (const char c : demoFile) {
                const unsigned char u = static_cast<unsigned char>(c);
                if (std::isalnum(u) || c == '.' || c == '-' || c == '_' || c == '/') {
                    plainDemo += c;
                }
            }
            std::string reason;
            if (outcome == watch::Outcome::Cheating) {
                reason = "Case Watch: " + std::to_string(cheating) + " of " + std::to_string(verdicts.size()) +
                         " reviewers saw cheating (case " + std::to_string(caseId) + ")";
            } else if (outcome == watch::Outcome::Griefing) {
                reason = "Case Watch: " + std::to_string(griefing) + " of " + std::to_string(verdicts.size()) +
                         " reviewers saw griefing (case " + std::to_string(caseId) + ")";
            } else {
                reason = "Case Watch: reviewers were split, " + std::to_string(cheating) + " of " +
                         std::to_string(verdicts.size()) + " saw cheating (case " + std::to_string(caseId) + ")";
            }
            const std::string proof = std::string("{\"source\":\"case-watch\",\"case\":") +
                                      std::to_string(caseId) + ",\"outcome\":\"" + status + "\",\"cheating\":" +
                                      std::to_string(cheating) + ",\"griefing\":" + std::to_string(griefing) +
                                      ",\"answers\":" + std::to_string(verdicts.size()) + ",\"demo\":\"" +
                                      plainDemo + "\",\"demoUrl\":\"" +
                                      (base.empty() ? std::string() : base + "/" + plainDemo + ".gz") + "\"}";
            database_.execute(
                "INSERT IGNORE INTO watch_staff_list (steam_id, username, status, rule, proof_key, reason, proof,"
                " created_at) VALUES (?, COALESCE((SELECT COALESCE(NULLIF(p.display_name, ''), p.persona_name)"
                " FROM players p WHERE p.steam_id = ?), ''), 'open', ?, ?, ?, ?, ?)",
                {subject, subject,
                 std::string(outcome == watch::Outcome::Griefing ? "griefing" : "cheating"),
                 "watch:" + std::to_string(caseId), reason.substr(0, 255), proof, now});
        }
    }
    if (outcome == watch::Outcome::Open || outcome == watch::Outcome::Split ||
        status == "expired") {
        // Split: nobody's accuracy moves and nobody is paid for it.
        return;
    }

    // Who was right, and their reward (once each: rewarded_at).
    for (std::size_t i = 0; i < answers.size(); ++i) {
        const unsigned long long reviewer = cell_ull(answers[i], 0);
        if (cell_ll(answers[i], 5) != -1) {
            continue;  // already settled
        }
        const bool right = watch::agrees(verdicts[i], outcome);
        database_.execute("UPDATE watch_verdicts SET agreed = ? WHERE case_id = ? AND reviewer_steam_id = ?",
                          {static_cast<long long>(right ? 1 : 0), caseId, reviewer});
        if (!right) {
            continue;
        }
        apply_xp_grant_locked(reviewer, "watch", std::to_string(caseId), xpSettings_.watchXp, true, nullptr, 0);
        const long long casesToday = count_of(
            database_,
            "SELECT COUNT(*) FROM watch_verdicts WHERE reviewer_steam_id = ? AND reward <> '' AND rewarded_at >= ?",
            {reviewer, uk_day_start(now)});
        std::string given;
        if (casesToday < watchSettings_.caseRewardsPerDay) {
            given = give_watch_case_locked(reviewer, now);
        }
        database_.execute("UPDATE watch_verdicts SET reward = ?, rewarded_at = ? WHERE case_id = ?"
                          " AND reviewer_steam_id = ?",
                          {given, now, caseId, reviewer});
    }
}

// A case from the reward band (medium by default), picked at random from the
// season rewards' pool, the same way the friend-code reward is picked.
std::string InventoryManager::give_watch_case_locked(unsigned long long reviewer, long long now)
{
    if (watchRewardCasesAt_ == 0 || now - watchRewardCasesAt_ > 3600) {
        if (!sheetPriceLookup_) {
            return std::string();  // early start-up; XP was still given
        }
        std::vector<SeasonRewardBand> bands;
        if (!repository_->get_season_reward_bands(bands) || bands.empty()) {
            log_error("watch", "Case Watch cases are waiting: no season reward price bands are set.");
            return std::string();
        }
        const SeasonRewardPool pool = build_reward_pool(bands);
        const auto found = pool.byBand.find(watchSettings_.rewardBand);
        watchRewardCases_ = found != pool.byBand.end() ? found->second : std::vector<std::string>{};
        watchRewardCasesAt_ = now;
    }
    if (watchRewardCases_.empty()) {
        log_error("watch", "Case Watch case reward skipped: the " + watchSettings_.rewardBand +
                               " case band is empty.");
        return std::string();
    }
    std::mt19937 rng(std::random_device{}());
    std::uniform_int_distribution<std::size_t> pick(0, watchRewardCases_.size() - 1);
    const std::string caseName = watchRewardCases_[pick(rng)];
    GrantSpec spec;
    spec.catalogName = caseName;
    spec.quantity = 1;
    std::vector<InventoryItem> items;
    std::string error;
    int version = 0;
    bool ok = build_grant_items(spec, items, error) && !items.empty();
    if (ok) {
        for (InventoryItem& item : items) {
            item.origin = kWatchRewardOrigin;
        }
        ok = repository_->upsert_player(reviewer, std::string(), version) &&
             spawn_or_pay_locked(reviewer, items, version);
        if (!ok) {
            error = repository_->last_error();
        }
    }
    if (!ok) {
        log_error("watch", "The Case Watch case \"" + caseName + "\" for " + std::to_string(reviewer) +
                               " could not be created: " + error);
        return std::string();
    }
    log_info("watch", "Gave " + std::to_string(reviewer) + " \"" + caseName + "\" for a Case Watch verdict.");
    if (eventBroadcaster_) {
        eventBroadcaster_("inv.update", "{\"steamId\":\"" + std::to_string(reviewer) + "\"}");
    }
    return caseName;
}

}  // namespace cs
