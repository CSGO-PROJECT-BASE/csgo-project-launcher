// Records the numbers of the project on the host: searches, matches, crashes.
// Its bigger parts are in src/stats_service. What other files may use from
// here is listed in stats_service.hpp.

#include "stats_service/stats_service_internal.hpp"

namespace cs {

namespace {

constexpr long long kMinuteRowsKeepSeconds = 14LL * 24 * 3600;
constexpr long long kSearchRowsKeepSeconds = 90LL * 24 * 3600;

// Days since 1970-01-01 for a civil date (Howard Hinnant's algorithm).
long long days_from_civil(long long y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<long long>(doe) - 719468;
}

long long year_of(long long utcSeconds)
{
    long long z = (utcSeconds >= 0 ? utcSeconds / kDay : (utcSeconds - kDay + 1) / kDay) + 719468;
    const long long era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned m = mp < 10 ? mp + 3 : mp - 9;
    return static_cast<long long>(yoe) + era * 400 + (m <= 2 ? 1 : 0);
}

// 00:00 UTC on the last Sunday of a month.
long long last_sunday_utc(long long year, unsigned month)
{
    const unsigned lastDay = month == 3 || month == 10 ? 31 : 30;
    const long long day = days_from_civil(year, month, lastDay);
    const long long weekday = ((day % 7) + 11) % 7;  // 0 = Sunday (1970-01-01 was a Thursday)
    return (day - weekday) * kDay;
}

std::string random_hex(std::size_t bytes)
{
    std::random_device device;
    std::string out;
    static const char* digits = "0123456789abcdef";
    for (std::size_t i = 0; i < bytes; ++i) {
        const unsigned value = device() & 0xFFu;
        out.push_back(digits[value >> 4]);
        out.push_back(digits[value & 0xF]);
    }
    return out;
}

// One value from "a=1&b=2" (the part after '?'), decoded. Empty when absent.
std::string query_value(const std::string& query, const std::string& key)
{
    std::size_t cursor = 0;
    while (cursor <= query.size()) {
        const std::size_t amp = query.find('&', cursor);
        const std::string pair = query.substr(cursor, amp == std::string::npos ? std::string::npos : amp - cursor);
        const std::size_t eq = pair.find('=');
        if (eq != std::string::npos && pair.substr(0, eq) == key) {
            return pair.substr(eq + 1);
        }
        if (amp == std::string::npos) {
            break;
        }
        cursor = amp + 1;
    }
    return std::string();
}

bool constant_time_equal(const std::string& a, const std::string& b)
{
    if (a.size() != b.size()) {
        return false;
    }
    unsigned char diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    }
    return diff == 0;
}

// ---------------------------------------------------------------------------
// Launcher time, play sessions and new players (added 27 Sep 2026)
// ---------------------------------------------------------------------------

constexpr long long kSessionRowsKeepSeconds = 180LL * 24 * 3600;
static_assert(kActivityStateCount == 9, "StatsService::OpenSession::minutes has one slot per state");

const char* const kSchema[] = {
    "CREATE TABLE IF NOT EXISTS stats_minute ("
    " minute_at BIGINT NOT NULL, online INT NOT NULL DEFAULT 0, idle INT NOT NULL DEFAULT 0,"
    " searching INT NOT NULL DEFAULT 0, loading INT NOT NULL DEFAULT 0, in_match INT NOT NULL DEFAULT 0,"
    " servers_busy INT NOT NULL DEFAULT 0, servers_total INT NOT NULL DEFAULT 0,"
    " servers_full TINYINT NOT NULL DEFAULT 0, teams_searching INT NOT NULL DEFAULT 0,"
    " longest_wait INT NOT NULL DEFAULT 0, PRIMARY KEY (minute_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS stats_minute_country ("
    " minute_at BIGINT NOT NULL, country CHAR(2) NOT NULL, online INT NOT NULL DEFAULT 0,"
    " searching INT NOT NULL DEFAULT 0, in_match INT NOT NULL DEFAULT 0, PRIMARY KEY (minute_at, country)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS stats_minute_mode ("
    " minute_at BIGINT NOT NULL, mode VARCHAR(16) NOT NULL, searching INT NOT NULL DEFAULT 0,"
    " in_match INT NOT NULL DEFAULT 0, PRIMARY KEY (minute_at, mode)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS stats_hourly ("
    " hour_at BIGINT NOT NULL, samples INT NOT NULL DEFAULT 0, peak_online INT NOT NULL DEFAULT 0,"
    " avg_online DOUBLE NOT NULL DEFAULT 0, idle_minutes INT NOT NULL DEFAULT 0,"
    " searching_minutes INT NOT NULL DEFAULT 0, loading_minutes INT NOT NULL DEFAULT 0,"
    " in_match_minutes INT NOT NULL DEFAULT 0, full_minutes INT NOT NULL DEFAULT 0,"
    " peak_servers_busy INT NOT NULL DEFAULT 0, PRIMARY KEY (hour_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS stats_hourly_country ("
    " hour_at BIGINT NOT NULL, country CHAR(2) NOT NULL, peak_online INT NOT NULL DEFAULT 0,"
    " online_minutes INT NOT NULL DEFAULT 0, searching_minutes INT NOT NULL DEFAULT 0,"
    " in_match_minutes INT NOT NULL DEFAULT 0, PRIMARY KEY (hour_at, country)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS stats_hourly_mode ("
    " hour_at BIGINT NOT NULL, mode VARCHAR(16) NOT NULL, searching_minutes INT NOT NULL DEFAULT 0,"
    " in_match_minutes INT NOT NULL DEFAULT 0, PRIMARY KEY (hour_at, mode)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS stats_search ("
    " id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT, steam_id BIGINT UNSIGNED NOT NULL,"
    " mode VARCHAR(16) NOT NULL DEFAULT '', country CHAR(2) NOT NULL DEFAULT '',"
    " started_at BIGINT NOT NULL, ended_at BIGINT NOT NULL, wait_seconds INT NOT NULL,"
    " outcome VARCHAR(24) NOT NULL, PRIMARY KEY (id), KEY ix_stats_search_ended (ended_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS stats_install ("
    " id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT, at BIGINT NOT NULL, install_id CHAR(32) NOT NULL,"
    " event VARCHAR(16) NOT NULL, kind VARCHAR(16) NOT NULL DEFAULT '',"
    " installer_version VARCHAR(16) NOT NULL DEFAULT '', windows_version VARCHAR(64) NOT NULL DEFAULT '',"
    " country CHAR(2) NOT NULL DEFAULT '', fail_step VARCHAR(96) NOT NULL DEFAULT '',"
    " PRIMARY KEY (id), KEY ix_stats_install_at (at), KEY ix_stats_install_id (install_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // One row for each account on each UK day it was online at all. day_at is
    // the UK day number times 86400 (the same "day" the dashboard draws).
    "CREATE TABLE IF NOT EXISTS stats_player_day ("
    " day_at BIGINT NOT NULL, steam_id BIGINT UNSIGNED NOT NULL, first_seen_at BIGINT NOT NULL,"
    " PRIMARY KEY (day_at, steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS stats_session_day ("
    " day_at BIGINT NOT NULL, version VARCHAR(16) NOT NULL, sessions INT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (day_at, version)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS stats_crash ("
    " id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT, at BIGINT NOT NULL, crashed_at BIGINT NOT NULL DEFAULT 0,"
    " version VARCHAR(16) NOT NULL DEFAULT '', kind VARCHAR(48) NOT NULL DEFAULT '',"
    " module VARCHAR(64) NOT NULL DEFAULT '', code_offset BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " code BIGINT UNSIGNED NOT NULL DEFAULT 0, PRIMARY KEY (id), KEY ix_stats_crash_at (at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS stats_minute_activity ("
    " minute_at BIGINT NOT NULL, state VARCHAR(16) NOT NULL, screen VARCHAR(32) NOT NULL DEFAULT '',"
    " players INT NOT NULL DEFAULT 0, PRIMARY KEY (minute_at, state, screen)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS stats_hourly_activity ("
    " hour_at BIGINT NOT NULL, state VARCHAR(16) NOT NULL, screen VARCHAR(32) NOT NULL DEFAULT '',"
    " minutes INT NOT NULL DEFAULT 0, PRIMARY KEY (hour_at, state, screen)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // One row per play session. The nine _min columns are the minutes spent
    // in each state (see kActivityStates); cut_short is 1 when the session was
    // already going when the host started, or still going when it stopped.
    "CREATE TABLE IF NOT EXISTS stats_play_session ("
    " id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT, steam_id BIGINT UNSIGNED NOT NULL,"
    " started_at BIGINT NOT NULL, ended_at BIGINT NOT NULL, minutes INT NOT NULL DEFAULT 0,"
    " in_match_min INT NOT NULL DEFAULT 0, loading_min INT NOT NULL DEFAULT 0, searching_min INT NOT NULL DEFAULT 0,"
    " game_min INT NOT NULL DEFAULT 0, active_min INT NOT NULL DEFAULT 0, background_min INT NOT NULL DEFAULT 0,"
    " minimised_min INT NOT NULL DEFAULT 0, away_min INT NOT NULL DEFAULT 0, unknown_min INT NOT NULL DEFAULT 0,"
    " last_state VARCHAR(16) NOT NULL DEFAULT '', last_screen VARCHAR(32) NOT NULL DEFAULT '',"
    " install_id VARCHAR(32) NOT NULL DEFAULT '', cut_short TINYINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (id), KEY ix_stats_play_session_ended (ended_at), KEY ix_stats_play_session_player (steam_id, ended_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // How far each install got, by the installer's random id: launcher_opened,
    // update_check, sign_in_shown, discord_link_shown, main_screen.
    "CREATE TABLE IF NOT EXISTS stats_install_step ("
    " install_id CHAR(32) NOT NULL, step VARCHAR(24) NOT NULL, first_at BIGINT NOT NULL,"
    " PRIMARY KEY (install_id, step), KEY ix_stats_install_step_at (first_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Which account signed in on which install.
    "CREATE TABLE IF NOT EXISTS stats_install_player ("
    " install_id CHAR(32) NOT NULL, steam_id BIGINT UNSIGNED NOT NULL, first_at BIGINT NOT NULL,"
    " PRIMARY KEY (install_id, steam_id), KEY ix_stats_install_player_steam (steam_id), KEY ix_stats_install_player_at (first_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Clips uploaded from the launcher: the site and who, never the clip itself.
    "CREATE TABLE IF NOT EXISTS stats_clip_upload ("
    " id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT, at BIGINT NOT NULL, steam_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " site VARCHAR(16) NOT NULL DEFAULT '', PRIMARY KEY (id), KEY ix_stats_clip_upload_at (at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "ALTER TABLE players ADD COLUMN IF NOT EXISTS country CHAR(2) NOT NULL DEFAULT ''"
    " COMMENT 'Two-letter country the player''s Windows is set to. Never an address.'",

    // Added 27 Sep 2026 evening. The ALTERs come after every CREATE above.
    "ALTER TABLE stats_search ADD COLUMN IF NOT EXISTS party_size INT NOT NULL DEFAULT 1",
    "ALTER TABLE stats_play_session ADD COLUMN IF NOT EXISTS ping_ms INT NOT NULL DEFAULT -1",
    "ALTER TABLE stats_play_session ADD COLUMN IF NOT EXISTS loss_pct INT NOT NULL DEFAULT -1",
    "ALTER TABLE stats_play_session ADD COLUMN IF NOT EXISTS country CHAR(2) NOT NULL DEFAULT ''",

    // One row per seat of a match that reached the server handoff: did that
    // player ever reach the game server? known = 0 when the host could not
    // see who was on the servers.
    "CREATE TABLE IF NOT EXISTS stats_match_arrival ("
    " id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT, at BIGINT NOT NULL, lobby_id VARCHAR(64) NOT NULL DEFAULT '',"
    " steam_id BIGINT UNSIGNED NOT NULL, mode VARCHAR(16) NOT NULL DEFAULT '', outcome VARCHAR(16) NOT NULL DEFAULT '',"
    " handed_over_at BIGINT NOT NULL DEFAULT 0, arrived TINYINT NOT NULL DEFAULT 0, arrived_after INT NOT NULL DEFAULT -1,"
    " known TINYINT NOT NULL DEFAULT 1, party_size INT NOT NULL DEFAULT 1,"
    " PRIMARY KEY (id), KEY ix_stats_match_arrival_at (at), KEY ix_stats_match_arrival_player (steam_id, at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
    // 23 Dec 2026: every seat is recorded. moved_on = they had left the lobby
    // when it ended; there_at_end = on the server then (-1 not known). Before
    // that day `arrived` only meant "reached the server", loading or not.
    "ALTER TABLE stats_match_arrival ADD COLUMN IF NOT EXISTS moved_on TINYINT NOT NULL DEFAULT 0",
    "ALTER TABLE stats_match_arrival ADD COLUMN IF NOT EXISTS there_at_end TINYINT NOT NULL DEFAULT -1",
    // One row per lobby that ended, and why (StatsLobbyEnd). The numbers the
    // game server counted are -1 when it did not say.
    "CREATE TABLE IF NOT EXISTS stats_lobby_end ("
    " id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT, at BIGINT NOT NULL, lobby_id VARCHAR(64) NOT NULL DEFAULT '',"
    " mode VARCHAR(16) NOT NULL DEFAULT '', phase VARCHAR(16) NOT NULL DEFAULT '', outcome VARCHAR(16) NOT NULL DEFAULT '',"
    " reason VARCHAR(24) NOT NULL DEFAULT '', players INT NOT NULL DEFAULT 0, accepted INT NOT NULL DEFAULT 0,"
    " expected INT NOT NULL DEFAULT -1, here INT NOT NULL DEFAULT -1, loading INT NOT NULL DEFAULT -1,"
    " crashed INT NOT NULL DEFAULT -1, left_early INT NOT NULL DEFAULT -1, kicked INT NOT NULL DEFAULT -1,"
    " never_came INT NOT NULL DEFAULT -1, waited INT NOT NULL DEFAULT -1,"
    " PRIMARY KEY (id), KEY ix_stats_lobby_end_at (at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS stats_game_event ("
    " id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT, at BIGINT NOT NULL, install_id VARCHAR(32) NOT NULL DEFAULT '',"
    " steam_id BIGINT UNSIGNED NOT NULL DEFAULT 0, version VARCHAR(16) NOT NULL DEFAULT '',"
    " kind VARCHAR(16) NOT NULL DEFAULT '', exit_code BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " ran_seconds INT NOT NULL DEFAULT 0, in_match TINYINT NOT NULL DEFAULT 0,"
    " phase VARCHAR(16) NOT NULL DEFAULT '', reason VARCHAR(96) NOT NULL DEFAULT '',"
    " PRIMARY KEY (id), KEY ix_stats_game_event_at (at), KEY ix_stats_game_event_install (install_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Added 20 Dec 2026: who held the game's memory just before it ended, when
    // the game's GC wrote it (the launcher's "memory" field; '' for most rows).
    "ALTER TABLE stats_game_event ADD COLUMN IF NOT EXISTS memory VARCHAR(700) NOT NULL DEFAULT ''",

    // Added 22 Dec 2026: the crash record, text only (the launcher's "detail":
    // call chain, thread, fault, build stamps, time since the match result,
    // map, the GC's last memory line). '' for older launchers.
    "ALTER TABLE stats_crash ADD COLUMN IF NOT EXISTS detail VARCHAR(1500) NOT NULL DEFAULT ''",

    // The PC basics each install last reported. No names, no serial numbers.
    "CREATE TABLE IF NOT EXISTS stats_install_pc ("
    " install_id CHAR(32) NOT NULL, updated_at BIGINT NOT NULL, windows VARCHAR(48) NOT NULL DEFAULT '',"
    " memory_gb INT NOT NULL DEFAULT 0, graphics VARCHAR(160) NOT NULL DEFAULT '', processor VARCHAR(96) NOT NULL DEFAULT '',"
    " threads INT NOT NULL DEFAULT 0, screen VARCHAR(16) NOT NULL DEFAULT '', PRIMARY KEY (install_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // What players who stopped told the Discord bot (cogs/comeback.py).
    "CREATE TABLE IF NOT EXISTS stats_exit_reason ("
    " id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT, at BIGINT NOT NULL, steam_id BIGINT UNSIGNED NOT NULL,"
    " answer VARCHAR(24) NOT NULL DEFAULT '', reason VARCHAR(500) NOT NULL DEFAULT '', asked VARCHAR(16) NOT NULL DEFAULT '',"
    " PRIMARY KEY (id), UNIQUE KEY uq_stats_exit_reason (steam_id, at, answer), KEY ix_stats_exit_reason_at (at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Players leaving a live match, from the game server plugin (2.11 and
    // later) through the Elo route. The same statement is in elo_service.cpp.
    "CREATE TABLE IF NOT EXISTS match_leaves ("
    " id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT, at BIGINT NOT NULL,"
    " match_key VARCHAR(190) NOT NULL DEFAULT '', steam_id BIGINT UNSIGNED NOT NULL,"
    " kind VARCHAR(16) NOT NULL DEFAULT '', reason VARCHAR(128) NOT NULL DEFAULT '',"
    " round INT NOT NULL DEFAULT 0, PRIMARY KEY (id),"
    " KEY ix_match_leaves_player (steam_id, at), KEY ix_match_leaves_at (at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
};
}  // namespace

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

StatsService::~StatsService()
{
    stop();
}

long long StatsService::uk_offset_seconds(long long utcSeconds)
{
    // British Summer Time: from 01:00 UTC on the last Sunday of March to
    // 01:00 UTC on the last Sunday of October.
    const long long year = year_of(utcSeconds);
    const long long start = last_sunday_utc(year, 3) + 3600;
    const long long end = last_sunday_utc(year, 10) + 3600;
    return (utcSeconds >= start && utcSeconds < end) ? 3600 : 0;
}

// Reads the settings and opens the numbers.
void StatsService::configure(const std::filesystem::path& configDirectory)
{
    std::lock_guard<std::mutex> lock(mutex_);
    settings_ = load_database_settings(configDirectory / "csgo_project_db.cfg");

    // The dashboard's password. Made once and kept in its own file, so it is
    // not the api_token every player's launcher carries.
    const std::filesystem::path tokenPath = configDirectory / "csgo_project_stats.cfg";
    std::ifstream in(tokenPath);
    std::string line;
    while (in && std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
            line.pop_back();
        }
        if (line.rfind("token=", 0) == 0) {
            token_ = line.substr(6);
        }
    }
    if (token_.size() < 16) {
        token_ = random_hex(24);
        std::ofstream out(tokenPath, std::ios::trunc);
        out << "# CS:GO Project numbers dashboard.\n"
               "# Open http://<this host>:3100/v1/stats/dashboard?token=<token below> in a browser.\n"
               "# The Discord bot needs the same token as STATS_TOKEN for its 9am post.\n"
               "# Keep it private: it shows how many people play and when.\n"
            << "token=" << token_ << "\n";
    }
}

void StatsService::set_logger(Logger logger)
{
    std::lock_guard<std::mutex> lock(mutex_);
    logger_ = std::move(logger);
}

void StatsService::log(const std::string& line) const
{
    if (logger_) {
        logger_("[stats] " + line);
    }
}

void StatsService::start()
{
    if (running_.exchange(true)) {
        return;
    }
    worker_ = std::thread([this] { worker_loop(); });
}

void StatsService::stop()
{
    if (!running_.exchange(false)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
    }
    wake_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

void StatsService::record(const StatsMinute& minute, const std::vector<StatsSearchEnd>& searches)
{
    std::lock_guard<std::mutex> lock(bufferMutex_);
    // A host that cannot reach its database keeps a day at most, then drops
    // the oldest rather than growing without end.
    if (pendingMinutes_.size() < 1440) {
        pendingMinutes_.push_back(minute);
    }
    for (const StatsSearchEnd& search : searches) {
        if (pendingSearches_.size() < 50000) {
            pendingSearches_.push_back(search);
        }
    }
    latest_ = minute;
}

void StatsService::worker_loop()
{
    std::unique_lock<std::mutex> lock(mutex_);
    while (running_.load()) {
        // A bare std::thread: anything thrown out of this loop would be
        // std::terminate for the whole host. One failed pass is logged and
        // the next one tries again.
        try {
            std::string error;
            if (ensure_ready_locked(error)) {
                const long long now = now_seconds();
                flush_locked();
                roll_up_locked(now);
                prune_locked(now);
                update_busy_window_locked(now);
                count_coach_maps(lock);
            }
        } catch (const std::exception& exception) {
            log(std::string("A recording pass failed and was skipped: ") + exception.what());
        } catch (...) {
            log("A recording pass failed and was skipped.");
        }
        wake_.wait_for(lock, std::chrono::seconds(20), [this] { return !running_.load(); });
    }
    // One last flush so a clean shutdown loses nothing. Sessions still going
    // are written as they stand, marked as cut short.
    try {
        std::string error;
        if (ensure_ready_locked(error)) {
            flush_locked();
            close_sessions_locked((std::numeric_limits<long long>::max)(), true);
        }
    } catch (...) {
        log("The last flush before stopping failed.");
    }
}

// Old maps' coach counts (review, 23 Dec 2026): a few maps a batch. The
// analyses are read with the lock held, counted with it let go (the slow
// part: reading each recording's figures), and each map's rows are saved in
// one statement once the lock is back. Find Match and the coach routes only
// ever wait for one short read or one save, never the whole lot.
void StatsService::count_coach_maps(std::unique_lock<std::mutex>& lock)
{
    // Once per host start: the search for maps still to count reads every
    // player row, so it runs on a link of its own with the lock let go
    // (review round 2, 23 Dec 2026). Not done (no database): next pass.
    if (!match_analysis::coach_count_sweep_done() && running_.load()) {
        const DatabaseSettings settings = settings_;
        lock.unlock();
        std::size_t found = 0;
        bool searched = false;
        try {
            DatabaseManager own;
            if (own.connect(settings)) {
                found = match_analysis::coach_count_sweep(own);
                searched = match_analysis::coach_count_sweep_done();
            }
        } catch (...) {
        }
        lock.lock();
        if (searched && found > 0) log("Coach: " + std::to_string(found) + " older maps to count, a few at a time.");
        std::string error;
        if (!ensure_ready_locked(error)) return;
    }
    for (int batch = 0; batch < kCoachCountBatches && running_.load(); ++batch) {
        std::vector<match_analysis::CoachCountJob> jobs = match_analysis::coach_count_take(database_, kCoachCountMaps);
        if (jobs.empty()) return;
        lock.unlock();
        std::vector<match_analysis::CoachCountRows> rows;
        try {
            rows = match_analysis::coach_count_work(jobs);
        } catch (...) {
            lock.lock();
            throw;
        }
        lock.lock();
        std::string error;
        if (!ensure_ready_locked(error)) return;
        match_analysis::coach_count_save(database_, rows);
    }
}

// Makes the tables the numbers are kept in.
bool StatsService::ensure_ready_locked(std::string& errorOut)
{
    if (!settings_.enabled) {
        errorOut = "The numbers recorder has no database configured.";
        return false;
    }
    if (!database_.is_connected()) {
        schemaReady_ = false;
        if (!database_.connect(settings_)) {
            errorOut = "Stats database connection failed: " + database_.last_error();
            return false;
        }
    }
    if (!schemaReady_) {
        for (const char* statement : kSchema) {
            if (!database_.execute(statement)) {
                errorOut = "Stats table setup failed: " + database_.last_error();
                log(errorOut);
                return false;
            }
        }
        // 4 Oct 2026: the match analysis tables (match_analysis.cpp).
        for (const char* statement : match_analysis::schema()) {
            if (!database_.execute(statement)) {
                errorOut = "Match analysis table setup failed: " + database_.last_error();
                log(errorOut);
                return false;
            }
        }
        // 14 Nov 2026: old analysed maps marked as 5v5 or Wingman. A failure
        // here only leaves some old maps out of both; it never stops the host.
        {
            std::string modeNote;
            match_analysis::fill_in_modes(database_, modeNote);
            if (!modeNote.empty()) {
                log(modeNote);
            }
        }
        std::vector<DbRow> rows;
        if (database_.query("SELECT COALESCE(MAX(hour_at), 0) FROM stats_hourly", {}, rows) && !rows.empty() &&
            !rows[0].columns.empty()) {
            lastRolledHour_ = to_ll(rows[0].columns[0]);
        }
        schemaReady_ = true;
        log("Recording the numbers dashboard's figures.");
    }
    return true;
}

// Saves the numbers of the last minute.
void StatsService::flush_locked()
{
    std::vector<StatsMinute> minutes;
    std::vector<StatsSearchEnd> searches;
    {
        std::lock_guard<std::mutex> lock(bufferMutex_);
        minutes.swap(pendingMinutes_);
        searches.swap(pendingSearches_);
    }
    for (const StatsMinute& m : minutes) {
        // 7 Oct 2026: one minute's rows are written as one piece of work.
        // Each row used to be saved (and waited for) on its own, a few dozen
        // to a few hundred times a minute, with this service's lock held the
        // whole time. If the piece of work cannot be opened the rows are
        // simply written one by one as before.
        const bool minuteTransaction = database_.begin_transaction();
        database_.execute(
            "INSERT IGNORE INTO stats_minute (minute_at, online, idle, searching, loading, in_match, servers_busy,"
            " servers_total, servers_full, teams_searching, longest_wait) VALUES (?,?,?,?,?,?,?,?,?,?,?)",
            {m.minuteAt, static_cast<long long>(m.online), static_cast<long long>(m.idle),
             static_cast<long long>(m.searching), static_cast<long long>(m.loading),
             static_cast<long long>(m.inMatch), static_cast<long long>(m.serversBusy),
             static_cast<long long>(m.serversTotal), static_cast<long long>(m.serversFull ? 1 : 0),
             static_cast<long long>(m.teamsSearching), static_cast<long long>(m.longestWaitSeconds)});
        for (const auto& [country, c] : m.byCountry) {
            database_.execute(
                "INSERT IGNORE INTO stats_minute_country (minute_at, country, online, searching, in_match)"
                " VALUES (?,?,?,?,?)",
                {m.minuteAt, country, static_cast<long long>(c.online), static_cast<long long>(c.searching),
                 static_cast<long long>(c.inMatch)});
        }
        for (const auto& [mode, c] : m.byMode) {
            database_.execute(
                "INSERT IGNORE INTO stats_minute_mode (minute_at, mode, searching, in_match) VALUES (?,?,?,?)",
                {m.minuteAt, mode, static_cast<long long>(c.searching), static_cast<long long>(c.inMatch)});
        }
        // Different players each day: the first minute an account is seen on a
        // UK day adds its row. Later minutes that day cost nothing.
        const long long ukDay = (m.minuteAt + uk_offset_seconds(m.minuteAt)) / kDay;
        if (ukDay != seenDay_) {
            seenDay_ = ukDay;
            seenToday_.clear();
        }
        for (const std::string& id : m.onlineIds) {
            const unsigned long long steamId = std::strtoull(id.c_str(), nullptr, 10);
            if (steamId == 0 || !seenToday_.insert(id).second) {
                continue;
            }
            if (!database_.execute(
                    "INSERT IGNORE INTO stats_player_day (day_at, steam_id, first_seen_at) VALUES (?,?,?)",
                    {ukDay * kDay, steamId, m.minuteAt})) {
                seenToday_.erase(id);  // try again next minute
            }
        }
        // What people were doing: one row per state and screen each minute.
        std::map<std::pair<std::string, std::string>, long long> byActivity;
        for (const StatsPlayerMinute& p : m.players) {
            ++byActivity[{p.state, screen_for_state(p.state, p.screen)}];
        }
        for (const auto& [key, players] : byActivity) {
            database_.execute(
                "INSERT IGNORE INTO stats_minute_activity (minute_at, state, screen, players) VALUES (?,?,?,?)",
                {m.minuteAt, key.first, key.second, players});
        }
        track_sessions_locked(m);
        // Match seats whose record ended: did the player reach the server?
        for (const StatsMatchArrival& a : m.arrivals) {
            const unsigned long long steamId = std::strtoull(a.steamId.c_str(), nullptr, 10);
            if (steamId == 0) {
                continue;
            }
            database_.execute(
                "INSERT INTO stats_match_arrival (at, lobby_id, steam_id, mode, outcome, handed_over_at, arrived,"
                " arrived_after, known, party_size, moved_on, there_at_end) VALUES (?,?,?,?,?,?,?,?,?,?,?,?)",
                {m.minuteAt, a.lobbyId.substr(0, 64), steamId, a.mode.substr(0, 16), a.outcome.substr(0, 16),
                 a.handedOverAt, static_cast<long long>(a.arrived ? 1 : 0), a.arrivedAfterSeconds,
                 static_cast<long long>(a.known ? 1 : 0), static_cast<long long>(std::max(1, a.partySize)),
                 static_cast<long long>(a.movedOn ? 1 : 0), static_cast<long long>(a.thereAtEnd)});
        }
        for (const StatsLobbyEnd& e : m.lobbyEnds) {
            const auto number = [](int value) { return static_cast<long long>(value); };
            database_.execute(
                "INSERT INTO stats_lobby_end (at, lobby_id, mode, phase, outcome, reason, players, accepted, expected,"
                " here, loading, crashed, left_early, kicked, never_came, waited) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                {m.minuteAt, e.lobbyId.substr(0, 64), e.mode.substr(0, 16), e.phase.substr(0, 16),
                 e.outcome.substr(0, 16), e.reason.substr(0, 24), number(e.players), number(e.accepted),
                 number(e.server.expected), number(e.server.here), number(e.server.loading), number(e.server.crashed),
                 number(e.server.left), number(e.server.kicked), number(e.server.never), number(e.server.waited)});
        }
        if (minuteTransaction && !database_.commit()) {
            log("A minute of figures could not be saved: " + database_.last_error());
        }
    }
    // The ended searches, as one piece of work too.
    const bool searchTransaction = !searches.empty() && database_.begin_transaction();
    for (const StatsSearchEnd& s : searches) {
        const unsigned long long steamId = std::strtoull(s.steamId.c_str(), nullptr, 10);
        if (steamId == 0) {
            continue;
        }
        const long long wait = std::max(0LL, s.endedAt - s.startedAt);
        database_.execute(
            "INSERT INTO stats_search (steam_id, mode, country, started_at, ended_at, wait_seconds, outcome, party_size)"
            " VALUES (?,?,?,?,?,?,?,?)",
            {steamId, s.mode, s.country, s.startedAt, s.endedAt, wait, s.outcome,
             static_cast<long long>(std::max(1, s.partySize))});
        if (s.country.size() == 2) {
            database_.execute("UPDATE players SET country = ? WHERE steam_id = ? AND country <> ?",
                              {s.country, steamId, s.country});
        }
    }
    if (searchTransaction && !database_.commit()) {
        log("The ended searches could not be saved: " + database_.last_error());
    }
}

void StatsService::roll_up_locked(long long now)
{
    // Every whole hour that has ended and is not rolled up yet, oldest first,
    // at most two days' worth per pass. Each statement replaces its row, so
    // doing an hour twice is harmless.
    const long long currentHour = now - (now % 3600);
    long long hour = lastRolledHour_ == 0 ? currentHour - 48 * 3600 : lastRolledHour_ + 3600;
    hour = std::max(hour, currentHour - 48 * 3600);
    for (; hour < currentHour; hour += 3600) {
        const long long end = hour + 3600;
        database_.execute(
            "REPLACE INTO stats_hourly (hour_at, samples, peak_online, avg_online, idle_minutes, searching_minutes,"
            " loading_minutes, in_match_minutes, full_minutes, peak_servers_busy)"
            " SELECT ?, COUNT(*), COALESCE(MAX(online),0), COALESCE(AVG(online),0), COALESCE(SUM(idle),0),"
            " COALESCE(SUM(searching),0), COALESCE(SUM(loading),0), COALESCE(SUM(in_match),0),"
            " COALESCE(SUM(servers_full),0), COALESCE(MAX(servers_busy),0)"
            " FROM stats_minute WHERE minute_at >= ? AND minute_at < ?",
            {hour, hour, end});
        database_.execute(
            "REPLACE INTO stats_hourly_country (hour_at, country, peak_online, online_minutes, searching_minutes,"
            " in_match_minutes) SELECT ?, country, MAX(online), SUM(online), SUM(searching), SUM(in_match)"
            " FROM stats_minute_country WHERE minute_at >= ? AND minute_at < ? GROUP BY country",
            {hour, hour, end});
        database_.execute(
            "REPLACE INTO stats_hourly_mode (hour_at, mode, searching_minutes, in_match_minutes)"
            " SELECT ?, mode, SUM(searching), SUM(in_match) FROM stats_minute_mode"
            " WHERE minute_at >= ? AND minute_at < ? GROUP BY mode",
            {hour, hour, end});
        database_.execute(
            "REPLACE INTO stats_hourly_activity (hour_at, state, screen, minutes)"
            " SELECT ?, state, screen, SUM(players) FROM stats_minute_activity"
            " WHERE minute_at >= ? AND minute_at < ? GROUP BY state, screen",
            {hour, hour, end});
        lastRolledHour_ = hour;
    }
}

void StatsService::set_team_search_provider(TeamSearchProvider provider)
{
    std::lock_guard<std::mutex> lock(bufferMutex_);
    teamSearchProvider_ = std::move(provider);
}

void StatsService::set_top_drops_provider(TopDropsProvider provider)
{
    std::lock_guard<std::mutex> lock(bufferMutex_);
    topDropsProvider_ = std::move(provider);
}

void StatsService::set_busy_window_sink(BusyWindowSink sink)
{
    std::lock_guard<std::mutex> lock(mutex_);
    busyWindowSink_ = std::move(sink);
    lastBusyWindowHour_ = 0;  // work it out on the next pass
}

// The sum used above, on its own so it can be tested without a database. hourly:
// (hour_at in UTC seconds, average players online that hour).
std::pair<int, int> StatsService::busy_window_from_hourly(const std::vector<std::pair<long long, double>>& hourly)
{
    constexpr int kWindowHours = 4;
    constexpr int kMinimumDays = 7;
    // A window has to average at least this many players online to be worth
    // telling anybody about.
    constexpr double kMinimumAverage = 2.0;

    std::array<double, 24> sum{};
    std::array<int, 24> samples{};
    std::set<long long> days;
    for (const auto& [at, online] : hourly) {
        const long long local = at + uk_offset_seconds(at);
        const long long day = local / kDay;
        const int hour = static_cast<int>((local % kDay) / 3600);
        sum[static_cast<std::size_t>(hour)] += online;
        ++samples[static_cast<std::size_t>(hour)];
        days.insert(day);
    }
    if (static_cast<int>(days.size()) < kMinimumDays) {
        return {-1, -1};
    }
    std::array<double, 24> average{};
    for (std::size_t h = 0; h < 24; ++h) {
        average[h] = samples[h] > 0 ? sum[h] / samples[h] : 0.0;
    }
    int bestStart = -1;
    double bestTotal = 0.0;
    for (int start = 0; start < 24; ++start) {
        double total = 0.0;
        for (int k = 0; k < kWindowHours; ++k) {
            total += average[static_cast<std::size_t>((start + k) % 24)];
        }
        // Strictly greater: on a tie the earlier start wins, so the answer
        // does not flicker between two equal windows hour to hour.
        if (total > bestTotal) {
            bestTotal = total;
            bestStart = start;
        }
    }
    if (bestStart < 0 || bestTotal / kWindowHours < kMinimumAverage) {
        return {-1, -1};
    }
    return {bestStart, (bestStart + kWindowHours) % 24};
}

// Works out at which hours it is busy.
void StatsService::update_busy_window_locked(long long now)
{
    const long long hour = now - (now % 3600);
    if (!busyWindowSink_ || hour == lastBusyWindowHour_) {
        return;
    }
    lastBusyWindowHour_ = hour;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT hour_at, avg_online FROM stats_hourly WHERE hour_at >= ?", {now - 28 * kDay},
                         rows)) {
        return;
    }
    std::vector<std::pair<long long, double>> hourly;
    hourly.reserve(rows.size());
    for (const DbRow& row : rows) {
        if (row.columns.size() >= 2) {
            hourly.emplace_back(to_ll(row.columns[0]), to_double(row.columns[1]));
        }
    }
    const std::pair<int, int> window = busy_window_from_hourly(hourly);
    busyWindowSink_(window.first, window.second);
}

// Removes old numbers.
void StatsService::prune_locked(long long now)
{
    const long long day = now / kDay;
    if (day == lastPrunedDay_) {
        return;
    }
    lastPrunedDay_ = day;
    const long long minuteCutoff = now - kMinuteRowsKeepSeconds;
    database_.execute("DELETE FROM stats_minute WHERE minute_at < ?", {minuteCutoff});
    database_.execute("DELETE FROM stats_minute_country WHERE minute_at < ?", {minuteCutoff});
    database_.execute("DELETE FROM stats_minute_mode WHERE minute_at < ?", {minuteCutoff});
    database_.execute("DELETE FROM stats_search WHERE ended_at < ?", {now - kSearchRowsKeepSeconds});
    database_.execute("DELETE FROM stats_player_day WHERE day_at < ?", {now - 400 * kDay});
    database_.execute("DELETE FROM stats_minute_activity WHERE minute_at < ?", {minuteCutoff});
    database_.execute("DELETE FROM stats_play_session WHERE ended_at < ?", {now - kSessionRowsKeepSeconds});
    database_.execute("DELETE FROM stats_install_step WHERE first_at < ?", {now - 400 * kDay});
    database_.execute("DELETE FROM stats_install_player WHERE first_at < ?", {now - 400 * kDay});
    database_.execute("DELETE FROM stats_match_arrival WHERE at < ?", {now - kSessionRowsKeepSeconds});
    database_.execute("DELETE FROM stats_lobby_end WHERE at < ?", {now - kSessionRowsKeepSeconds});
    database_.execute("DELETE FROM stats_game_event WHERE at < ?", {now - kSessionRowsKeepSeconds});
    database_.execute("DELETE FROM stats_install_pc WHERE updated_at < ?", {now - 400 * kDay});
    database_.execute("DELETE FROM stats_exit_reason WHERE at < ?", {now - 400 * kDay});
    database_.execute("DELETE FROM match_leaves WHERE at < ?", {now - 400 * kDay});
    database_.execute("DELETE FROM stats_clip_upload WHERE at < ?", {now - 400 * kDay});
    prune_fps_locked(now);  // FPS sharing: 90 days, then weekly totals (23 Dec 2026)
}

// ---------------------------------------------------------------------------
// HTTP
// ---------------------------------------------------------------------------

// 22 Dec 2026, the host's signed-in coach route: the answer for ONE player,
// whose token the caller has already checked, with the access the caller decided
// from the host's own staff list and membership answer.
std::string StatsService::coach_answer(unsigned long long steamId, coach_access::Access access,
                                       const std::string& matchId, bool wantRole, int mode)
{
    if (access != coach_access::Access::Open || steamId == 0) {
        return coach_access::answer(access, std::string(), std::string());  // nothing is read
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::string error;
    if (!ensure_ready_locked(error)) {
        // Not "you have not paid": the member is told to try again.
        return coach_access::answer(coach_access::Access::Unknown, std::string(), std::string());
    }
    const long long now = now_seconds();
    std::string map;
    const std::string coach = wantRole ? std::string() : match_analysis::coach_for_player(database_, steamId, matchId, now, map);
    const std::string role = wantRole ? match_analysis::coach_role_for(database_, steamId, now, mode) : std::string();
    return coach_access::answer(access, coach, role, map);
}

// The one free coach line on the screen after a new player's first 5 matches
// (the owner, 22 Dec 2026: "yes one coach line").
std::string StatsService::first_coach_line(unsigned long long steamId, const std::string& matchId)
{
    const std::string none = "{\"ok\":true,\"access\":\"first\"}";
    const std::string matchKey = match_analysis::url_decode(matchId);
    if (steamId == 0 || matchKey.empty() || matchKey.size() > 190) return none;
    std::lock_guard<std::mutex> lock(mutex_);
    std::string error;
    if (!ensure_ready_locked(error)) return none;
    // One of their own first 5 scored matches ever (all seasons, all modes).
    std::vector<DbRow> rows;
    if (!database_.query("SELECT match_id FROM elo_history WHERE steam_id = ? ORDER BY timestamp ASC, match_id ASC LIMIT 5",
                         {steamId}, rows)) {
        return none;
    }
    bool early = false;
    for (const DbRow& row : rows) {
        if (!row.columns.empty() && row.columns[0] && *row.columns[0] == matchKey) early = true;
    }
    if (!early) return none;
    std::string map;
    const std::string coach = match_analysis::coach_for_player(database_, steamId, matchKey, now_seconds(), map);
    std::string parseError;
    const json::Value body = coach.empty() ? json::Value() : json::parse(coach, parseError);
    // Good points (23 Dec 2026): the first good point, sent whole so the
    // screen says it in the player's language. Nothing about faults.
    for (const json::Value& point : body["points"].items()) {
        if (point["kind"].as_string() != "praise" || point["group"].as_string() != "good") continue;
        json::Value line = json::Value::object();
        line.set("what", "good");
        line.set("point", point);
        json::Value out = json::Value::object();
        out.set("ok", true);
        out.set("access", "first");
        out.set("line", std::move(line));
        return out.serialize();
    }
    // Otherwise, as before: only the good-round praise of an older coach.
    for (const json::Value& point : body["points"].items()) {
        if (point["id"].as_string() != "goodRound" || point["kind"].as_string() != "praise") continue;
        const std::string what = point["what"].as_string();
        const json::Value& vals = point["vals"];
        const long long n = what == "praise.clutch" ? vals["against"].as_integer(0) : vals["kills"].as_integer(0);
        const long long round = point["moment"]["round"].as_integer(0);
        if ((what != "praise.clutch" && what != "praise.multi") || n <= 0 || round <= 0) break;
        json::Value line = json::Value::object();
        line.set("what", what == "praise.clutch" ? "clutch" : "multi");
        line.set("round", round);
        line.set("n", n);
        json::Value out = json::Value::object();
        out.set("ok", true);
        out.set("access", "first");
        out.set("line", std::move(line));
        return out.serialize();
    }
    return none;
}

std::string StatsService::player_role(const std::string& steamId)
{
    const long long now = now_seconds();
    std::lock_guard<std::mutex> lock(mutex_);
    const auto cached = roleCache_.find(steamId);
    if (cached != roleCache_.end() && now - cached->second.first < 3600) {
        return cached->second.second;
    }
    std::string error;
    if (!ensure_ready_locked(error)) {
        return std::string();
    }
    if (roleCache_.size() > 20000) {
        roleCache_.clear();
    }
    std::string role = match_analysis::player_role(database_, steamId, now);
    roleCache_[steamId] = {now, role};
    return role;
}

// Every request about numbers comes in here: reports from launchers and
// questions from the bot.
std::pair<std::string, std::string> StatsService::handle(const std::string& method, const std::string& action,
                                                         const std::string& query, const std::string& body,
                                                         const std::string& peerAddress)
{
    const std::string jsonType = "application/json";
    if (action == "install" && method == "POST") {
        return {jsonType, handle_install(body, peerAddress)};
    }
    if ((action == "session" || action == "crash") && method == "POST") {
        return {jsonType, handle_launcher_report(action, body, peerAddress)};
    }
    if (action == "step" && method == "POST") {
        return {jsonType, handle_step(body, peerAddress)};
    }
    if (action == "game_event" && method == "POST") {
        return {jsonType, handle_game_event(body, peerAddress)};
    }
    if (action == "pc" && method == "POST") {
        return {jsonType, handle_pc(body, peerAddress)};
    }
    if (action == "fps" && method == "POST") {  // FPS sharing (23 Dec 2026)
        return {jsonType, handle_fps(body, peerAddress)};
    }
    if (action == "exit_reason" && method == "POST") {
        // From the Discord bot, with the dashboard token in the address.
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string presented = query_value(query, "token");
        if (token_.empty() || !constant_time_equal(presented, token_)) {
            return {jsonType, std::string()};
        }
        std::string error;
        if (!ensure_ready_locked(error)) {
            return {jsonType, "{\"ok\":false,\"error\":\"not recording\"}"};
        }
        return {jsonType, handle_exit_reason_locked(body)};
    }
    if (action == "public" && method == "GET") {
        return {jsonType, build_public()};
    }
    // 4 Oct 2026: match analysis. The game server box reads each finished
    // recording and POSTs the figures (host_runtime.cpp has already checked
    // the sender is a game server); launchers GET one map's analysis, or a
    // player's recent average beside the community's. See match_analysis.hpp.
    if (action == "analysis" || action == "analysis_player" || action == "analysis_replay" ||
        action == "analysis_baselines" || action == "game_stats") {
        std::lock_guard<std::mutex> lock(mutex_);
        std::string error;
        if (!ensure_ready_locked(error)) {
            return {jsonType, "{\"ok\":false,\"retry\":true,\"error\":\"The host's database is not ready.\"}"};
        }
        if (action == "analysis" && method == "POST") {
            return {jsonType,
                    match_analysis::store(database_, body, [this](const std::string& line) { log(line); })};
        }
        // 11 Oct 2026: the starting values from the server's own recording.
        if (action == "analysis_baselines" && method == "POST") {
            return {jsonType,
                    match_analysis::store_baselines(database_, body, [this](const std::string& line) { log(line); })};
        }
        if (action == "analysis_baselines") {
            if (method != "GET") {
                return {jsonType, std::string()};
            }
            return {jsonType, match_analysis::read_baselines(database_, query_value(query, "steamId"),
                                                             query_value(query, "map"),
                                                             std::strtoll(query_value(query, "endedAt").c_str(), nullptr, 10))};
        }
        if (action == "analysis_replay" && method == "POST") {
            return {jsonType,
                    match_analysis::store_replay(database_, body, [this](const std::string& line) { log(line); })};
        }
        if (method != "GET") {
            return {jsonType, std::string()};
        }
        if (action == "game_stats") {
            // A player's maps for the game's own stats screen: lines of
            // text, not JSON, because the game coordinator reads them.
            return {"text/plain; charset=utf-8",
                    match_analysis::read_game_stats(database_, query_value(query, "steamId"), now_seconds())};
        }
        if (action == "analysis_replay") {
            return {jsonType, match_analysis::read_replay(database_, query_value(query, "matchId"))};
        }
        if (action == "analysis") {
            return {jsonType, match_analysis::read_match(database_, query_value(query, "matchId"), now_seconds())};
        }
        const std::string fromText = query_value(query, "from");
        const std::string toText = query_value(query, "to");
        // 14 Nov 2026: mode=5v5 or mode=wingman keeps the two apart; no mode
        // is both together, as older launchers expect.
        const std::string modeText = query_value(query, "mode");
        const int mode = modeText == "wingman" ? 2 : modeText == "5v5" ? 1 : 0;
        return {jsonType, match_analysis::read_player(database_, query_value(query, "steamId"), now_seconds(),
                                                      std::strtoll(fromText.c_str(), nullptr, 10),
                                                      std::strtoll(toText.c_str(), nullptr, 10), 10, mode)};
    }
    if (method != "GET" ||
        (action != "summary" && action != "last_played" && action != "bot_feed" && action != "staff")) {
        return {jsonType, std::string()};
    }

    // Asked before this service's own lock is taken: matchmaking has its own
    // lock, and the two are never held together from this side.
    std::vector<std::pair<std::string, std::string>> teamsSearchingNow;
    json::Value topDropsYesterday = json::Value::array();
    if (action == "bot_feed") {
        TeamSearchProvider provider;
        TopDropsProvider dropsProvider;
        {
            std::lock_guard<std::mutex> bufferLock(bufferMutex_);
            provider = teamSearchProvider_;
            dropsProvider = topDropsProvider_;
        }
        if (provider) {
            teamsSearchingNow = provider();
        }
        // 4 Nov 2026: yesterday's best end of match drops, for the daily
        // post (the inventory keeps its answer for ten minutes).
        if (dropsProvider) {
            const long long at = now_seconds();
            const long long offset = uk_offset_seconds(at);
            const long long todayStart = ((at + offset) / kDay) * kDay - offset;
            topDropsYesterday = dropsProvider(todayStart - kDay, todayStart);
        }
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const std::string presented = query_value(query, "token");
    if (token_.empty() || !constant_time_equal(presented, token_)) {
        // The same answer as a route that does not exist.
        return {jsonType, std::string()};
    }
    std::string error;
    if (!ensure_ready_locked(error)) {
        json::Value refusal = json::Value::object();
        refusal.set("ok", false);
        refusal.set("error", error);
        return {jsonType, refusal.serialize()};
    }
    if (action == "last_played") {
        return {jsonType, build_last_played_locked(query_value(query, "ids"))};
    }
    if (action == "staff") {
        // Plain text, one Steam id a line: read by a .bat file on the owner's
        // PC (plugin\Build-And-Deploy-To-Servers.bat), not by a program.
        return {"text/plain; charset=utf-8", build_staff_list_locked()};
    }
    flush_locked();  // so "right now" and today include the last few seconds
    const long long now = now_seconds();
    if (action == "bot_feed") {
        return {jsonType, build_bot_feed_locked(now, teamsSearchingNow, topDropsYesterday)};
    }
    return {jsonType, build_summary_locked(now)};
}

bool StatsService::rate_ok_locked(const std::string& key, int perHour)
{
    const long long now = now_seconds();
    // 7 Oct 2026: the list is emptied BEFORE this caller's entry is looked
    // up. It used to be emptied after, which left `rate` pointing at an entry
    // that had just been thrown away, and the count below was then written
    // into freed memory (it happened once the list passed 5000 addresses).
    if (installRate_.size() > 5000) {
        installRate_.clear();
    }
    auto& rate = installRate_[key];
    if (now - rate.first > 3600) {
        rate = {now, 0};
    }
    return ++rate.second <= perHour;
}

}  // namespace cs
