// The Sunday coaching session on the host (22 Dec 2026). See
// coach_sunday_service.hpp and coach_session.hpp, and design sections 6 to 8.

#include "csgo_project/coach_sunday_service.hpp"

#include "csgo_project/coach_session.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/match_analysis.hpp"
#include "csgo_project/match_coach.hpp"

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <fstream>

namespace cs {

namespace {

constexpr int kMode5v5 = 1;              // match_analysis.cpp: 5v5 only at first (design 6.1)
constexpr long long kStartAfter = 300;    // the worker starts at 17:05 UK
constexpr long long kMakingStale = 600;   // a row left at "making" this long is made again
constexpr long long kRetrySeconds = 600;  // membership could not be read: ask again after 10 minutes
constexpr int kPaceSeconds = 3;           // one session every 3 seconds
constexpr int kIdleSeconds = 30;
constexpr int kSessionsShown = 26;        // about half a year on the page
constexpr int kMaxTries = 3;              // a session that fails this often is given up for the week
constexpr long long kFailedRetry = 120;   // and between tries it waits at the back of the line
// A first session needs 3 full matches (design 6.2). A player with 1 or 2 a
// week keeps their unused notes this long for it, so it comes in the end
// (review, 23 Dec 2026). Later sessions keep the 14 days.
constexpr int kFirstNoteDays = 28;  // was 35: week notes are cleared after 28 days (owner, 23 Dec 2026)

const char* const kSessionTable =
    "CREATE TABLE IF NOT EXISTS coach_session ("
    " session_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " week_start BIGINT NOT NULL,"
    " state VARCHAR(12) NOT NULL COMMENT 'making, ready, told, none (nothing this week), skipped (not a member then), failed (gave up)',"
    " body MEDIUMTEXT NULL,"
    " focus VARCHAR(64) NOT NULL DEFAULT '',"
    " focus_value DOUBLE NULL,"
    " made_at BIGINT NOT NULL DEFAULT 0,"
    " opened_at BIGINT NULL,"
    " told_at BIGINT NULL,"
    " useful TINYINT NULL COMMENT 'the player''s answer to Was this useful: 1 yes, 0 no',"
    " PRIMARY KEY (session_id),"
    " UNIQUE KEY uq_coach_session (steam_id, week_start),"
    " KEY ix_coach_session_state (week_start, state)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci";

std::string col(const DbRow& row, std::size_t i)
{
    return i < row.columns.size() && row.columns[i] ? *row.columns[i] : std::string();
}

long long col_ll(const DbRow& row, std::size_t i)
{
    return std::strtoll(col(row, i).c_str(), nullptr, 10);
}

unsigned long long col_ull(const DbRow& row, std::size_t i)
{
    return std::strtoull(col(row, i).c_str(), nullptr, 10);
}

std::string trim(const std::string& text)
{
    const std::size_t a = text.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return std::string();
    const std::size_t b = text.find_last_not_of(" \t\r\n");
    return text.substr(a, b - a + 1);
}

// The week whose sessions are being made now: the one that ended at the last
// Sunday 17:00 UK.
long long last_week(long long now)
{
    return coach_session::week_start(coach_session::week_start(now) - 1);
}

}  // namespace

CoachSundayService::~CoachSundayService()
{
    stop();
}

// Reads the settings of the weekly coaching.
void CoachSundayService::configure(const std::filesystem::path& configDirectory)
{
    const std::filesystem::path file = configDirectory / "csgo_project_sunday.cfg";
    std::error_code ignored;
    if (!std::filesystem::exists(file, ignored)) {
        std::ofstream out(file, std::ios::binary);
        if (out) {
            out << "# The Sunday coaching session (Supporter and above).\n"
                   "#\n"
                   "# enabled=1 makes a session for each Supporter every Sunday at 18:00 UK,\n"
                   "# for the week from Sunday 17:00 to Sunday 17:00. enabled=0 switches it\n"
                   "# off: the after-match coach still works, and week notes are still saved.\n"
                   "#\n"
                   "# hold=1 makes the sessions but shows them to nobody and sends no phone\n"
                   "# message: the week is written to \"Sunday coaching - held batch.jsonl\"\n"
                   "# beside the host to be read first. hold=0 lets players have them.\n"
                   "# A missing hold line counts as hold=1. Read again every minute.\n"
                   "enabled=0\n"
                   "hold=1\n";
        }
    }
    const DatabaseSettings database = load_database_settings(configDirectory / "csgo_project_db.cfg");
    {
        std::lock_guard<std::mutex> lock(mutex_);
        configDirectory_ = configDirectory;
        databaseSettings_ = database;
        schemaReady_ = false;
    }
    read_settings(true);
}

// Reads csgo_project_sunday.cfg again (every minute from the worker), so
// switching on, the hold and the release need no restart.
void CoachSundayService::read_settings(bool first)
{
    std::filesystem::path folder;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        folder = configDirectory_;
    }
    if (folder.empty()) return;  // the tests set it themselves
    std::ifstream in(folder / "csgo_project_sunday.cfg", std::ios::binary);
    if (!in) return;  // kept as it was
    bool enabled = false;
    bool hold = true;
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim(line.substr(0, eq));
        if (key == "enabled") enabled = trim(line.substr(eq + 1)) == "1";
        if (key == "hold") hold = trim(line.substr(eq + 1)) != "0";
    }
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        changed = enabled != enabled_ || hold != hold_;
        enabled_ = enabled;
        hold_ = hold;
    }
    if (changed && !first) {
        log(std::string("Sunday coaching: settings changed: ") + (enabled ? "on" : "off") +
            (enabled ? (hold ? ", held (made, not shown)" : ", shown to players") : ""));
    }
}

// Only for tests: nothing in the program itself calls this.
void CoachSundayService::set_hold_for_tests(bool hold, const std::filesystem::path& folder)
{
    std::lock_guard<std::mutex> lock(mutex_);
    hold_ = hold;
    heldFolderForTests_ = folder;
}

// While held: the week's sessions as JSON lines, no Steam IDs, for the first
// read (tools/read_sunday_batch.js turns them into words).
void CoachSundayService::write_held_batch(long long week)
{
    std::filesystem::path folder;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        folder = configDirectory_.empty() ? heldFolderForTests_ : configDirectory_;
    }
    if (folder.empty()) return;
    std::lock_guard<std::mutex> lock(workerMutex_);
    std::vector<DbRow> rows;
    if (!workerDb_.query("SELECT body FROM coach_session WHERE week_start = ? AND state IN ('ready','told')"
                         " ORDER BY session_id LIMIT 20000",
                         {week}, rows)) {
        return;
    }
    if (heldWeek_ == week && heldCount_ == static_cast<long long>(rows.size())) return;  // nothing new
    std::string text;
    long long n = 0;
    for (const DbRow& row : rows) {
        std::string parseError;
        const json::Value body = json::parse(col(row, 0), parseError);
        json::Value one = json::Value::object();
        one.set("player", ++n);  // a number only: no Steam ID leaves the database
        one.set("week", week);
        one.set("matches", body["yourWeek"]["matches"].as_integer(0));
        one.set("body", body);
        text += one.serialize() + "\n";
    }
    const std::filesystem::path file = folder / "Sunday coaching - held batch.jsonl";
    const std::filesystem::path fresh = folder / "Sunday coaching - held batch.jsonl.new";
    {
        std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
        if (!out) return;
        out << text;
        if (!out) return;
    }
    std::error_code ec;
    std::filesystem::rename(fresh, file, ec);
    if (ec) return;
    log("Sunday coaching: held. " + std::to_string(rows.size()) +
        " sessions so far are in \"Sunday coaching - held batch.jsonl\" beside the host; nobody sees them until hold=0.");
    heldWeek_ = week;
    heldCount_ = static_cast<long long>(rows.size());
}

void CoachSundayService::configure_for_tests(bool enabled, const DatabaseSettings& database)
{
    std::lock_guard<std::mutex> lock(mutex_);
    enabled_ = enabled;
    hold_ = false;  // the tests mean shown; set_hold_for_tests holds
    databaseSettings_ = database;
    schemaReady_ = false;
}

void CoachSundayService::set_access_check(AccessCheck check)
{
    std::lock_guard<std::mutex> lock(providerMutex_);
    accessCheck_ = std::move(check);
}

void CoachSundayService::set_logger(Logger logger)
{
    std::lock_guard<std::mutex> lock(providerMutex_);
    logger_ = std::move(logger);
}

bool CoachSundayService::enabled() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return enabled_;
}

bool CoachSundayService::showing() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return enabled_ && !hold_;
}

void CoachSundayService::log(const std::string& line) const
{
    Logger logger;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        logger = logger_;
    }
    if (logger) logger(line);
}

void CoachSundayService::start()
{
    if (running_.exchange(true)) return;
    if (showing()) {
        log("Sunday coaching: on. Sessions are made from Sunday 17:05 UK, one every 3 seconds.");
    } else if (enabled()) {
        log("Sunday coaching: on but HELD. Sessions are made and written beside the host to be read;"
            " players see nothing until hold=0 in csgo_project_sunday.cfg.");
    } else {
        log("Sunday coaching: off (csgo_project_sunday.cfg). Week notes are still saved.");
    }
    thread_ = std::thread([this]() { loop(); });
}

void CoachSundayService::stop()
{
    if (!running_.exchange(false)) return;
    {
        // Taken so the loop is either before its check or already waiting:
        // a wake-up sent in between was missed and closing the host waited
        // the full 30 seconds (review, 23 Dec 2026).
        std::lock_guard<std::mutex> lock(wakeMutex_);
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void CoachSundayService::loop()
{
    while (running_) {
        int wait = kIdleSeconds;
        // Like every worker here: an error carries on to the next pass rather
        // than leaving the thread, which would close the whole host.
        try {
            const long long now = static_cast<long long>(std::time(nullptr));
            if (now - settingsReadAt_ >= 60) {
                settingsReadAt_ = now;
                read_settings(false);
            }
            if (work_once(now)) wait = kPaceSeconds;
        } catch (const std::exception& error) {
            log(std::string("Sunday coaching: a pass failed: ") + error.what());
        } catch (...) {
            log("Sunday coaching: a pass failed.");
        }
        std::unique_lock<std::mutex> lock(wakeMutex_);
        wake_.wait_for(lock, std::chrono::seconds(wait), [this]() { return !running_; });
    }
}

bool CoachSundayService::ensure_ready_locked(std::string& errorOut)
{
    return ready(database_, schemaReady_, databaseSettings_, errorOut);
}

// True when a Steam identity and a working backend session exist — i.e. the
// LOCAL player's inventory syncs with the backend.
bool CoachSundayService::ready(DatabaseManager& database, bool& schemaReady, const DatabaseSettings& settings,
                               std::string& errorOut)
{
    errorOut.clear();
    if (!settings.enabled) {
        errorOut = "no database is configured";
        return false;
    }
    if (!database.is_connected()) {
        schemaReady = false;
        if (!database.connect(settings)) {
            errorOut = database.last_error();
            return false;
        }
    }
    if (!schemaReady) {
        if (!database.execute(kSessionTable)) {
            errorOut = database.last_error();
            return false;
        }
        schemaReady = true;
    }
    return true;
}

bool CoachSundayService::work_once(long long now)
{
    // Review, 23 Dec 2026: the worker has its own database link and lock, so
    // the Coaching tab never waits behind it, and it asks the website about
    // membership with no lock held at all.
    bool on = false;
    bool held = false;
    DatabaseSettings settings;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        on = enabled_;
        held = hold_;
        settings = databaseSettings_;
    }
    if (!on) return false;
    const long long week = last_week(now);
    const long long from = coach_session::week_end(week) + kStartAfter;
    // From Sunday 17:05 until the catch-up ends on Tuesday 18:00 UK.
    if (now < from || now > coach_session::week_catch_up(week)) return false;
    unsigned long long steamId = 0;
    {
        std::lock_guard<std::mutex> lock(workerMutex_);
        if (workerWeek_ != week) {
            workerWeek_ = week;
            retryAt_.clear();
            tries_.clear();
        }
        std::string error;
        if (!ready(workerDb_, workerSchemaReady_, settings, error)) {
            if (now - lastLoggedFault_ >= 3600) {
                lastLoggedFault_ = now;
                log("Sunday coaching: the database could not be reached: " + error);
            }
            return false;
        }
        const auto waiting = [&](unsigned long long id) {
            const auto retry = retryAt_.find(id);
            return retry != retryAt_.end() && retry->second > now;
        };
        // A row left at "making" by a restart is made again first, oldest
        // first, and one that is waiting goes to the back (review, 23 Dec
        // 2026: one stuck row used to be tried every 3 seconds, ahead of
        // everybody else).
        std::vector<DbRow> rows;
        if (workerDb_.query("SELECT steam_id FROM coach_session WHERE week_start = ? AND state = 'making' AND made_at < ?"
                            " ORDER BY made_at LIMIT 50",
                            {week, now - kMakingStale}, rows)) {
            for (const DbRow& row : rows) {
                if (!waiting(col_ull(row, 0))) {
                    steamId = col_ull(row, 0);
                    break;
                }
            }
        }
        // The next player with notes for the week and no settled row.
        if (steamId == 0) {
            rows.clear();
            const long long end = coach_session::week_end(week);
            if (!workerDb_.query("SELECT DISTINCT n.steam_id FROM coach_week_note n"
                                 " LEFT JOIN coach_session s ON s.steam_id = n.steam_id AND s.week_start = ?"
                                 " WHERE n.mode = ? AND n.noted_at < ? AND n.noted_at >= ? AND n.session_week IS NULL"
                                 " AND s.session_id IS NULL ORDER BY n.steam_id LIMIT 200",
                                 {week, static_cast<long long>(kMode5v5), end, end - kFirstNoteDays * 86400LL}, rows)) {
                return false;
            }
            for (const DbRow& row : rows) {
                if (!waiting(col_ull(row, 0))) {
                    steamId = col_ull(row, 0);
                    break;
                }
            }
        }
    }
    if (steamId == 0) {
        // Everybody done for now: while held, the batch is written to be read.
        if (held) write_held_batch(week);
        return false;
    }
    AccessCheck check;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        check = accessCheck_;
    }
    // Membership at 17:05 on Sunday, with the same rule as the coach, asked
    // with no lock held. Not known: ask again in 10 minutes, at the back.
    const coach_access::Access access = check ? check(steamId) : coach_access::Access::Unknown;
    std::lock_guard<std::mutex> lock(workerMutex_);
    if (access == coach_access::Access::Unknown) {
        retryAt_[steamId] = now + kRetrySeconds;
        return true;
    }
    bool settled = false;
    try {
        settled = make(workerDb_, workerSpread_, workerSpreadAt_, steamId, week, now, access);
    } catch (...) {
        settled = false;
    }
    if (settled) {
        retryAt_.erase(steamId);
        tries_.erase(steamId);
        return true;
    }
    // Failed: to the back of the line, and given up after a few tries so one
    // player can never hold up everybody else's session.
    const int tries = ++tries_[steamId];
    retryAt_[steamId] = now + kFailedRetry;
    if (tries >= kMaxTries) {
        workerDb_.execute("INSERT INTO coach_session (steam_id, week_start, state, made_at) VALUES (?,?,'failed',?)"
                          " ON DUPLICATE KEY UPDATE made_at = IF(state IN ('making','skipped'), VALUES(made_at), made_at),"
                          " state = IF(state IN ('making','skipped'), 'failed', state)",
                          {steamId, week, now});
        log("Sunday coaching: gave up on one session for this week after " + std::to_string(tries) + " tries.");
    }
    return true;
}

// Makes one player's session for the week; access is already known (asked
// by the caller with no lock held). True when the row is settled: made,
// skipped, nothing this week, or already made by someone else.
bool CoachSundayService::make(DatabaseManager& database_, match_coach::HabitSpread& spread_, long long& spreadAt_,
                              unsigned long long steamId, long long week, long long now, coach_access::Access access)
{
    if (access == coach_access::Access::Unknown) return false;
    // The worker and the Coaching tab never make the same player at once.
    {
        std::lock_guard<std::mutex> lock(makingMutex_);
        if (!makingNow_.insert(steamId).second) return true;
    }
    struct Done {
        CoachSundayService* self;
        unsigned long long id;
        ~Done()
        {
            std::lock_guard<std::mutex> lock(self->makingMutex_);
            self->makingNow_.erase(id);
        }
    } done{this, steamId};
    // Not a member: a "skipped" row, so a player who joins later this week
    // still gets this session once (answer()). A row a restart left at
    // "making" becomes "skipped" too (review, 23 Dec 2026: it used to stay
    // at "making" and be tried for ever).
    if (access == coach_access::Access::Locked) {
        return database_.execute("INSERT INTO coach_session (steam_id, week_start, state, made_at) VALUES (?,?,'skipped',?)"
                                 " ON DUPLICATE KEY UPDATE made_at = IF(state = 'making', VALUES(made_at), made_at),"
                                 " state = IF(state = 'making', 'skipped', state)",
                                 {steamId, week, now});
    }
    // Claim the row ("making"), or take over one left at "making" or "skipped".
    if (!database_.execute("INSERT INTO coach_session (steam_id, week_start, state, made_at) VALUES (?,?,'making',?)"
                           " ON DUPLICATE KEY UPDATE made_at = IF(state IN ('making','skipped'), VALUES(made_at), made_at),"
                           " state = IF(state IN ('making','skipped'), 'making', state)",
                           {steamId, week, now})) {
        return false;
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT state FROM coach_session WHERE steam_id = ? AND week_start = ?", {steamId, week}, rows) ||
        rows.empty() || col(rows.front(), 0) != "making") {
        return true;  // already made
    }

    coach_session::Input input;
    input.weekStart = week;
    const long long end = coach_session::week_end(week);
    // A player with no session yet keeps unused notes longer (kFirstNoteDays),
    // but only when the usual 14 days hold fewer than 3 full matches (review
    // round 2, 23 Dec 2026): a regular player's first week is still one week.
    rows.clear();
    long long noteDays = coach_session::kOldNoteDays;
    if (database_.query("SELECT 1 FROM coach_session WHERE steam_id = ? AND state IN ('ready','told') LIMIT 1", {steamId},
                        rows) &&
        rows.empty()) {
        rows.clear();
        int full = 0;
        if (database_.query("SELECT note FROM coach_week_note WHERE steam_id = ? AND mode = ? AND noted_at < ?"
                            " AND noted_at >= ? AND (session_week IS NULL OR session_week = ?)",
                            {steamId, static_cast<long long>(kMode5v5), end, end - noteDays * 86400LL, week}, rows)) {
            for (const DbRow& row : rows) {
                if (row.columns.empty() || !row.columns[0]) continue;
                std::string error;
                if (json::parse(*row.columns[0], error)["rounds"].as_integer(0) >= coach_session::kFullRounds) ++full;
            }
            if (full < coach_session::kFullMatches) noteDays = kFirstNoteDays;
        }
    }
    // This week's matches: notes not used by an earlier session, read before
    // Sunday 17:00, at most 14 days old (28 for a first session).
    rows.clear();
    if (!database_.query("SELECT n.match_key, n.created_at, n.note, f.figures FROM coach_week_note n"
                         " LEFT JOIN match_coach_facts f ON f.match_key = n.match_key AND f.steam_id = n.steam_id"
                         " WHERE n.steam_id = ? AND n.mode = ? AND n.noted_at < ? AND n.noted_at >= ?"
                         " AND (n.session_week IS NULL OR n.session_week = ?) ORDER BY n.created_at",
                         {steamId, static_cast<long long>(kMode5v5), end, end - noteDays * 86400LL, week},
                         rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        coach_session::WeekMatch match;
        match.matchKey = col(row, 0);
        match.createdAt = col_ll(row, 1);
        std::string parseError;
        match.note = json::parse(col(row, 2), parseError);
        match.facts = match_coach::facts_from_json(json::parse(col(row, 3), parseError));
        if (match.note.is_object()) input.matches.push_back(std::move(match));
    }
    // The last 15 maps' counts, for the habits.
    rows.clear();
    if (database_.query("SELECT figures FROM match_coach_facts WHERE steam_id = ? AND mode = ? AND created_at < ?"
                        " ORDER BY created_at DESC LIMIT 15",
                        {steamId, static_cast<long long>(kMode5v5), end}, rows)) {
        for (const DbRow& row : rows) {
            std::string parseError;
            input.window.push_back(match_coach::facts_from_json(json::parse(col(row, 0), parseError)));
        }
    }
    // Their usual: the last 15 ratings before the week.
    rows.clear();
    if (database_.query("SELECT rating FROM match_analysis_player WHERE steam_id = ? AND mode = ? AND created_at < ?"
                        " ORDER BY created_at DESC LIMIT 15",
                        {steamId, static_cast<long long>(kMode5v5), week}, rows)) {
        for (const DbRow& row : rows) input.lastRatings.push_back(std::strtod(col(row, 0).c_str(), nullptr));
    }
    // Earlier sessions: the focus is kept 60 days, then it starts fresh.
    rows.clear();
    if (database_.query("SELECT week_start, body FROM coach_session WHERE steam_id = ? AND week_start < ? AND week_start >= ?"
                        " AND state IN ('ready','told') ORDER BY week_start DESC LIMIT 10",
                        {steamId, week, week - coach_session::kFocusKeptDays * 86400LL}, rows)) {
        for (const DbRow& row : rows) {
            std::string parseError;
            input.earlier.push_back({col_ll(row, 0), json::parse(col(row, 1), parseError)});
        }
    }
    // The role on each side (the player's own pick wins).
    {
        std::string parseError;
        const json::Value role = json::parse(match_analysis::coach_role_for(database_, steamId, now, kMode5v5), parseError);
        // Their own pick, else what the coach saw over their last 15 maps
        // (game-designer fault 2: without this, everyone who never picked a
        // role was treated as all-round).
        const auto side_role = [&role](const char* picked, const char* seen) {
            const std::string own = role[picked].as_string();
            return own.empty() ? role[seen]["role"].as_string() : own;
        };
        input.roleT = side_role("t", "seenT");
        input.roleCT = side_role("ct", "seenCT");
        input.igl = role["igl"].as_bool();
    }
    // The group's worst 3 in 10 over 15-map figures, and their rank letter
    // (second read: fixed bars called normal play a habit).
    if (spreadAt_ == 0 || now - spreadAt_ >= 600) {
        spread_ = match_analysis::coach_window_spread(database_, now, kMode5v5);
        spreadAt_ = now;
    }
    input.spread = &spread_;
    input.tier = match_analysis::coach_tier_for(database_, steamId, kMode5v5);

    const json::Value body = coach_session::build(input);
    if (body.is_null()) {
        // Nothing this week (design 6.2): no session and no message. The
        // notes stay unused, so they still count next Sunday (review, 23 Dec
        // 2026: a player with 1 or 2 matches a week never got a first session).
        return database_.execute("UPDATE coach_session SET state = 'none', made_at = ? WHERE steam_id = ? AND week_start = ?",
                                 {now, steamId, week});
    } else {
        const json::Value& focus = body["focus"];
        const std::string focusId = focus.is_object() ? focus["id"].as_string() + "|" + focus["side"].as_string() : std::string();
        if (!database_.execute("UPDATE coach_session SET state = 'ready', body = ?, focus = ?, focus_value = ?, made_at = ?"
                               " WHERE steam_id = ? AND week_start = ? AND state = 'making'",
                               {body.serialize(), focusId.substr(0, 64),
                                focus.is_object() ? focus["value"].as_number() : 0.0, now, steamId, week})) {
            return false;
        }
    }
    // The notes now belong to this week's session: a match is never counted twice.
    database_.execute("UPDATE coach_week_note SET session_week = ? WHERE steam_id = ? AND mode = ? AND noted_at < ?"
                      " AND noted_at >= ? AND session_week IS NULL",
                      {week, steamId, static_cast<long long>(kMode5v5), end, end - noteDays * 86400LL});
    return true;
}

bool CoachSundayService::set_useful(unsigned long long steamId, long long weekStart, bool useful)
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::string error;
    if (!enabled_ || !ensure_ready_locked(error)) return false;
    return database_.execute("UPDATE coach_session SET useful = ? WHERE steam_id = ? AND week_start = ?"
                             " AND state IN ('ready','told')",
                             {static_cast<long long>(useful ? 1 : 0), steamId, weekStart}) &&
           database_.affected_rows() <= 1;
}

std::string CoachSundayService::answer(unsigned long long steamId, coach_access::Access access, bool peek, bool opened)
{
    const long long now = static_cast<long long>(std::time(nullptr));
    std::lock_guard<std::mutex> lock(mutex_);
    // Held (the first week is read by a person first): to players it is still off.
    if (!enabled_ || hold_) return "{\"ok\":true,\"enabled\":false}";
    if (access == coach_access::Access::Unknown && !peek) {
        // Not "you have not paid": the host could not check, so try again.
        return "{\"ok\":true,\"enabled\":true,\"access\":\"unknown\"}";
    }
    std::string error;
    if (!ensure_ready_locked(error)) {
        return peek ? "{\"ok\":true,\"enabled\":true,\"unread\":false}"
                    : "{\"ok\":true,\"enabled\":true,\"access\":\"unknown\"}";
    }
    const long long week = last_week(now);
    // Joined after Sunday's sessions: they get the week just gone straight
    // away, once (design 6.7). The row claim makes it once.
    if (!peek && access == coach_access::Access::Open && now >= coach_session::week_end(week) + kStartAfter &&
        now <= coach_session::week_end(week) + 7 * 86400LL) {
        std::vector<DbRow> rows;
        if (database_.query("SELECT state FROM coach_session WHERE steam_id = ? AND week_start = ?", {steamId, week}, rows) &&
            (rows.empty() || col(rows.front(), 0) == "skipped")) {
            // Access was checked by the caller: no second website call here.
            make(database_, spread_, spreadAt_, steamId, week, now, access);
        }
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT week_start, state, body, opened_at, useful FROM coach_session WHERE steam_id = ?"
                         " AND state IN ('ready','told') ORDER BY week_start DESC LIMIT " + std::to_string(kSessionsShown),
                         {steamId}, rows)) {
        return peek ? "{\"ok\":true,\"enabled\":true,\"unread\":false}"
                    : "{\"ok\":true,\"enabled\":true,\"access\":\"unknown\"}";
    }
    bool unread = false;
    json::Value sessions = json::Value::array();
    for (const DbRow& row : rows) {
        const long long start = col_ll(row, 0);
        // Made from 17:05, shown from 18:00 UK.
        if (now < coach_session::week_ready(start)) continue;
        const bool wasOpened = !col(row, 3).empty();
        if (!wasOpened) unread = true;
        if (peek) continue;
        std::string parseError;
        json::Value one = json::Value::object();
        one.set("week", start);
        one.set("opened", wasOpened);
        if (!col(row, 4).empty()) one.set("useful", col(row, 4) == "1");
        one.set("body", json::parse(col(row, 2), parseError));
        sessions.push_back(std::move(one));
    }
    json::Value out = json::Value::object();
    out.set("ok", true);
    out.set("enabled", true);
    out.set("unread", unread);
    if (peek) return out.serialize();
    // Locked: old sessions stay readable, nothing new is made (design 6.7).
    out.set("access", std::string(coach_access::name(access)));
    out.set("sessions", std::move(sessions));
    out.set("lastWeek", week);
    out.set("readyAt", coach_session::week_ready(coach_session::week_start(now)));
    if (opened) {
        database_.execute("UPDATE coach_session SET opened_at = ? WHERE steam_id = ? AND opened_at IS NULL"
                          " AND state IN ('ready','told') AND week_start <= ?",
                          {now, steamId, last_week(now)});
    }
    return out.serialize();
}

}  // namespace cs
