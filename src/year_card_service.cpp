// "Your 2026" on the host (23 Dec 2026). See year_card_service.hpp and the
// game-designer's "Design 3b - Build list, Your 2026", parts 3 and 4.

#include "csgo_project/year_card_service.hpp"

#include "csgo_project/coach_session.hpp"  // the UK clock
#include "csgo_project/json.hpp"
#include "csgo_project/match_analysis.hpp"
#include "csgo_project/year_card.hpp"
#include "csgo_project/year_card_matches.hpp"  // which match is on which card
#include "csgo_project/year_card_trial.hpp"    // the trial cards from 26 December

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <set>

namespace cs {

namespace {

constexpr int kPaceSeconds = 1;         // one map or one player a second
constexpr int kRestEvery = 50;          // then a longer rest
constexpr int kRestSeconds = 30;
constexpr int kIdleSeconds = 30;        // job stopped, finished or in the quiet hours
constexpr long long kConfigEvery = 30;  // the switch file is read again this often
constexpr int kQuietFromHour = 16;      // never from 16:00 to midnight UK

const char* const kCardTable =
    "CREATE TABLE IF NOT EXISTS year_card ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " year INT NOT NULL,"
    " kind VARCHAR(8) NOT NULL DEFAULT '' COMMENT '5v5 or wingman, the kind the card shows',"
    " card VARCHAR(8) NOT NULL COMMENT 'full, small, here, none or held',"
    " why VARCHAR(40) NOT NULL DEFAULT '' COMMENT 'for none and held: no matches, banned, records disagree, does not add up',"
    " rows_all INT NOT NULL DEFAULT 0 COMMENT 'every elo_history row of the year, both kinds (check 5)',"
    " figures MEDIUMTEXT NOT NULL,"
    " made_at BIGINT NOT NULL DEFAULT 0,"
    " checked TINYINT NOT NULL DEFAULT 0 COMMENT 'check 6: 0 not yet, 1 made again the same, 2 came out different, 3 no match left',"
    " PRIMARY KEY (steam_id, year),"
    " KEY ix_year_card_checked (year, checked)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci";

const char* const kEventTable =
    "CREATE TABLE IF NOT EXISTS year_card_event ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " year INT NOT NULL,"
    " event VARCHAR(12) NOT NULL COMMENT 'opened, saved, copied, text, report',"
    " day CHAR(10) NOT NULL COMMENT 'UK date: each counted once a player and day',"
    " at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id, year, event, day),"
    " KEY ix_year_card_event (year, event)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci";

const char* const kJobTable =
    "CREATE TABLE IF NOT EXISTS year_card_job ("
    " year INT NOT NULL,"
    " step VARCHAR(12) NOT NULL COMMENT 'fill, make, verify, count, done, stopped',"
    " note VARCHAR(255) NOT NULL DEFAULT '',"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (year)"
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

// The last four digits only, as everywhere staff read about players.
std::string ending(unsigned long long steamId)
{
    const std::string id = std::to_string(steamId);
    return id.size() > 4 ? id.substr(id.size() - 4) : id;
}

// The whole switch file, as the host writes it (and the .bat writes the same).
std::string config_text(const std::string& show, const std::string& job, const std::string& yesFor, const std::string& numbersFor,
                        const std::string& updates = std::string(),
                        const std::string& october = std::string(), const std::string& december = std::string())
{
    return "# The year cards (23 Dec 2026; every year from 29 Dec 2026).\n"
           "#\n"
           "# show=off        nobody sees a card (the default)\n"
           "# show=staff      only staff see theirs, to check them by hand\n"
           "# show=everybody  every player sees theirs\n"
           "#\n"
           "# job=run makes the cards, gently, never from 16:00 to midnight UK,\n"
           "# and only from 30 December 01:00 to the end of 29 January UK (the first time\n"
           "# from 31 December 2026 00:00). job=stop pauses it; job=run again\n"
           "# carries on where it stopped. From 26 December 01:00, every year after\n"
           "# 2026, it makes trial cards that only staff see (also with show=everybody),\n"
           "# and throws them away on 30 December.\n"
           "# A line again=carryon-... carries on after a failed check; again=fresh-...\n"
           "# empties the cards and starts again. The host does it once and takes the\n"
           "# line out. Everything is read again every 30 seconds: no restart needed.\n"
           "#\n"
           "# Cards show from 30 December to the end of 29 January UK and are off at any\n"
           "# other time, whatever show says. Players see them only when yes_for names\n"
           "# that card year, for example yes_for=2027. Until then only staff do.\n"
           "#\n"
           "# \"What we did with the year\" (24 Dec 2026): ops types these after\n"
           "# the counts. Empty or missing: that line is not shown. Players a day shows\n"
           "# only when December is higher than October. numbers_for is the year they\n"
           "# are for: in any other year they are not shown.\n"
           "show=" + show + "\n"
           "job=" + job + "\n"
           "yes_for=" + yesFor + "\n"
           "numbers_for=" + numbersFor + "\n"
           "updates=" + updates + "\n"
           "players_october=" + october + "\n"
           "players_december=" + december + "\n";
}

const char* show_word(int show)
{
    return show == 2 ? "everybody" : show == 1 ? "staff" : "off";
}

// Any ban in force at this moment (lifted_at 0, and no end or an end still to come).
bool banned_now(DatabaseManager& database, unsigned long long steamId, long long now)
{
    std::vector<DbRow> rows;
    return database.query("SELECT 1 FROM player_bans WHERE steam_id = ? AND lifted_at = 0"
                          " AND (expires_at = 0 OR expires_at > ?) LIMIT 1",
                          {steamId, now}, rows) &&
           !rows.empty();
}

constexpr std::size_t kBatch = 200;  // work read in batches, not once a step
constexpr int kFillRows = 2000;      // rows of the list the fill step looks at in one go
// The job's own connection may wait longer than a player's request (4 seconds):
// adding a whole year up is one question. Nobody waits for it.
constexpr int kJobReadSeconds = 30;

// Year recap (24 Dec 2026, design part 3): "What we did with 2026", the same
// for everyone, worked out once by the count step and kept in year_card_job
// under a year of its own (no new table): 20261 for 2026.
long long ours_row(long long year)
{
    return year * 10 + 1;
}

// A line from the switch file that ops types after the counts: a whole
// number above 0, or nothing (the line is then not shown).
long long positive_number(const std::string& text)
{
    if (text.empty() || text.size() > 9 || text.find_first_not_of("0123456789") != std::string::npos) return 0;
    return std::strtoll(text.c_str(), nullptr, 10);
}

}  // namespace

YearCardService::~YearCardService()
{
    stop();
}

// Reads the settings.
void YearCardService::configure(const std::filesystem::path& configDirectory)
{
    const std::filesystem::path file = configDirectory / "csgo_project_yearcard.cfg";
    std::error_code ignored;
    if (!std::filesystem::exists(file, ignored)) {
        std::ofstream out(file, std::ios::binary);
        if (out) out << config_text("off", "stop", "2026", "2026");
    }
    const DatabaseSettings database = load_database_settings(configDirectory / "csgo_project_db.cfg");
    {
        std::lock_guard<std::mutex> lock(mutex_);
        databaseSettings_ = database;
        databaseSettings_.readTimeoutSeconds = std::max(database.readTimeoutSeconds, kJobReadSeconds);
        list_.set_folder(configDirectory);
        schemaReady_ = false;
    }
    {
        std::lock_guard<std::mutex> lock(answerMutex_);
        answerSettings_ = database;
        answerSchemaReady_ = false;
    }
    {
        std::lock_guard<std::mutex> lock(configMutex_);
        configFile_ = file;
        configReadAt_ = 0;
    }
    reread_config(static_cast<long long>(std::time(nullptr)));
}

void YearCardService::configure_for_tests(Show show, bool run, const DatabaseSettings& database)
{
    {
        std::lock_guard<std::mutex> lock(configMutex_);
        configFile_.clear();
    }
    show_ = static_cast<int>(show);
    run_ = run;
    std::lock_guard<std::mutex> lock(mutex_);
    databaseSettings_ = database;
    schemaReady_ = false;
    std::lock_guard<std::mutex> answerLock(answerMutex_);
    answerSettings_ = database;
    answerSchemaReady_ = false;
}

// The switch file (configMutex_): show, job and a one-off "again" line.
void YearCardService::reread_config(long long now)
{
    std::lock_guard<std::mutex> lock(configMutex_);
    if (configFile_.empty() || now - configReadAt_ < kConfigEvery) return;
    configReadAt_ = now;
    int show = 0;
    bool run = false;
    std::string again, updates, october, december, yesFor = "2026", numbersFor = "2026";
    std::ifstream in(configFile_, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim(line.substr(0, eq));
        const std::string value = trim(line.substr(eq + 1));
        if (key == "show") show = value == "everybody" ? 2 : value == "staff" ? 1 : 0;
        if (key == "job") run = value == "run";
        if (key == "again") again = value;
        if (key == "updates") updates = value;
        if (key == "yes_for") yesFor = value;
        if (key == "numbers_for") numbersFor = value;
        if (key == "players_october") october = value;
        if (key == "players_december") december = value;
    }
    if (run != run_) log(run ? "Year cards: the job is on (job=run)." : "Year cards: the job is stopped (job=stop).");
    show_ = show;
    run_ = run;
    updates_ = updates;
    yesFor_ = yesFor;
    numbersFor_ = numbersFor;
    playersOctober_ = october;
    playersDecember_ = december;
    if (!again.empty() && again != againDone_) again_ = again;
}

void YearCardService::set_logger(Logger logger)
{
    std::lock_guard<std::mutex> lock(providerMutex_);
    logger_ = std::move(logger);
}

void YearCardService::log(const std::string& line) const
{
    Logger logger;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        logger = logger_;
    }
    if (logger) logger(line);
}

void YearCardService::start()
{
    if (running_.exchange(true)) return;
    thread_ = std::thread([this]() { loop(); });
}

void YearCardService::stop()
{
    if (!running_.exchange(false)) return;
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

// The thread that makes the year cards, slowly.
void YearCardService::loop()
{
    while (running_) {
        int wait = kIdleSeconds;
        try {
            if (work_once(static_cast<long long>(std::time(nullptr)))) {
                wait = kPaceSeconds;
                if (++stepsSinceRest_ >= kRestEvery) {
                    stepsSinceRest_ = 0;
                    wait = kRestSeconds;
                }
            }
        } catch (const std::exception& error) {
            log(std::string("Year cards: a step failed: ") + error.what());
        } catch (...) {
            log("Year cards: a step failed.");
        }
        std::unique_lock<std::mutex> lock(wakeMutex_);
        wake_.wait_for(lock, std::chrono::seconds(wait), [this]() { return !running_; });
    }
}

// Makes the tables this needs.
bool YearCardService::ensure_ready_locked(std::string& errorOut)
{
    errorOut.clear();
    if (!databaseSettings_.enabled) {
        errorOut = "no database is configured";
        return false;
    }
    if (!database_.is_connected() && !database_.connect(databaseSettings_)) {
        errorOut = database_.last_error();
        return false;
    }
    if (!schemaReady_) {
        if (!database_.execute(kCardTable) || !database_.execute(kEventTable) || !database_.execute(kJobTable) ||
            !database_.execute(year_card_matches::kMatchTable)) {
            errorOut = database_.last_error();
            return false;
        }
        schemaReady_ = true;
    }
    return true;
}

// Once an hour at most.
void YearCardService::log_fault_locked(const std::string& what, long long now)
{
    if (now - lastLoggedFault_ < 3600) return;
    lastLoggedFault_ = now;
    log("Year cards: " + what + ". " + database_.last_error());
}

void YearCardService::set_job_locked(const std::string& step, const std::string& note, long long now)
{
    database_.execute("INSERT INTO year_card_job (year, step, note, updated_at) VALUES (?,?,?,?)"
                      " ON DUPLICATE KEY UPDATE step = VALUES(step), note = VALUES(note), updated_at = VALUES(updated_at)",
                      {season_.key, step, note.substr(0, 255), now});
    fillQueue_.clear();
    makeQueue_.clear();
    fillAfter_ = {0, std::string()};
    makeAfter_ = 0;
    log(std::string(season_.trial ? "Trial year cards: " : "Year cards: ") + step + (note.empty() ? std::string() : ": " + note));
}

// The one-off "again" line from the .bat (review r2): carry on after a stop,
// or empty the cards and start again. Done once, then the line is taken out.
void YearCardService::apply_again_locked(long long now)
{
    std::string again, file;
    {
        std::lock_guard<std::mutex> lock(configMutex_);
        if (again_.empty()) return;
        again = again_;
        file = configFile_.string();
    }
    // The last word done is also kept in the database, in a row of its own
    // (year 0), so a host restart after a failed rewrite of the switch file
    // never does it a second time (review r2, small point).
    std::vector<DbRow> kept;
    if (!database_.query("SELECT note FROM year_card_job WHERE year = 0", {}, kept)) return;
    const bool doneBefore = !kept.empty() && col(kept.front(), 0) == again;
    bool done = false;
    if (doneBefore) {
        done = true;
    } else if (again.rfind("carryon", 0) == 0) {
        // Cards that came out different are made again; the steps only do
        // what is still missing, so nothing finished is done twice.
        done = database_.execute("UPDATE year_card SET checked = 0 WHERE year = ? AND checked IN (2, 3)", {season_.key});
        if (done) set_job_locked("fill", "carried on after a stop", now);
    } else if (again.rfind("fresh", 0) == 0) {
        done = database_.execute("DELETE FROM year_card WHERE year = ?", {season_.key}) &&
               year_card_matches::take_away(database_, season_) &&
               database_.execute("DELETE FROM year_card_job WHERE year = ?", {season_.key});
        if (done) {
            fillQueue_.clear();
            makeQueue_.clear();
            fillAfter_ = {0, std::string()};
            makeAfter_ = 0;
            list_.forget();
            log("Year cards: every card was taken away to start again.");
        }
    } else {
        done = true;  // not a word we know: ignore it
    }
    if (!done) return;  // a database fault: tried again next step
    if (!doneBefore &&
        !database_.execute("INSERT INTO year_card_job (year, step, note, updated_at) VALUES (0,'again',?,?)"
                           " ON DUPLICATE KEY UPDATE note = VALUES(note), updated_at = VALUES(updated_at)",
                           {again.substr(0, 255), now})) {
        log("Year cards: the again line was done but could not be noted; it is not done twice while the host runs.");
    }
    std::lock_guard<std::mutex> lock(configMutex_);
    againDone_ = again;
    again_.clear();
    if (!configFile_.empty()) {
        const std::string tmp = file + ".new";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (out) out << config_text(show_word(show_), run_ ? "run" : "stop", yesFor_, numbersFor_, updates_, playersOctober_, playersDecember_);
        }
        std::error_code renameError;
        std::filesystem::rename(tmp, file, renameError);
        if (renameError) {
            log("Year cards: the again line could not be taken out of the switch file (" + renameError.message() +
                "). It is not done twice: the last one done is kept in year_card_job.");
        }
    }
}

// Builds the card for one player from the database: false on a database fault. A
// ban is never built into it: that is checked when the player asks.
bool YearCardService::build_locked(unsigned long long steamId, std::string& figuresOut, std::string& cardOut,
                                   std::string& whyOut, std::string& kindOut, long long& rowsAllOut)
{
    year_card::Input input;
    input.from = 0;  // the list decides (year_card_matches.hpp): a late match of last year is on it too
    input.to = season_.to;
    const std::string onTheList = year_card_matches::on_the_list(season_);
    std::vector<DbRow> rows;
    if (!database_.query("SELECT e.match_id, e.kills, e.deaths, e.headshots, e.damage, e.rounds_won, e.rounds_lost, e.disconnected,"
                         " e.timestamp, e.map_name, e.mode, e.mvps FROM elo_history e" + onTheList + " WHERE e.steam_id = ?",
                         {steamId}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        year_card::Match m;
        m.id = col(row, 0);
        m.kills = col_ll(row, 1);
        m.deaths = col_ll(row, 2);
        m.headshots = col_ll(row, 3);
        m.damage = col_ll(row, 4);
        m.roundsWon = col_ll(row, 5);
        m.roundsLost = col_ll(row, 6);
        m.disconnected = col_ll(row, 7) != 0;
        m.timestamp = col_ll(row, 8);
        m.map = col(row, 9);
        m.mode = col(row, 10);
        m.mvps = col_ll(row, 11);
        input.matches.push_back(std::move(m));
    }
    rowsAllOut = static_cast<long long>(input.matches.size());
    rows.clear();
    if (!database_.query("SELECT p.match_key, p.kills, p.deaths, p.map FROM match_analysis_player p"
                         " JOIN elo_history e ON e.match_id = p.match_key AND e.steam_id = p.steam_id" + onTheList +
                             " WHERE p.steam_id = ?",
                         {steamId}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) input.read[col(row, 0)] = {col_ll(row, 1), col_ll(row, 2), col(row, 3)};
    rows.clear();
    // Version 2 or higher only: older rows have no guns or clutches.
    if (!database_.query("SELECT s.match_key, s.figures FROM match_analysis_style s"
                         " JOIN elo_history e ON e.match_id = s.match_key AND e.steam_id = s.steam_id" + onTheList +
                             " WHERE s.steam_id = ? AND s.version >= 2",
                         {steamId}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        std::string parseError;
        const json::Value figures = json::parse(col(row, 1), parseError);
        auto& into = input.style[col(row, 0)];
        for (const auto& [key, value] : figures.members()) into[key] = value.as_number();
    }
    // input.banned stays false (review r2): a ban, short, chat-only or lifted
    // later, never takes a card away for good. answer() checks it when asked.
    const json::Value card = year_card::make_card(input);
    figuresOut = card.serialize();
    cardOut = card["card"].as_string();
    whyOut = card["why"].as_string();
    kindOut = card["kind"].as_string();
    return true;
}

bool YearCardService::fill_one_locked(long long now)
{
    // Maps of the year with a saved analysis but no play-style row for the
    // player, or one older than version 2. Along the season's list, 2,000 rows
    // at a time, each time on from the last one.
    if (fillQueue_.empty()) {
        std::vector<DbRow> rows;
        std::vector<DbValue> values = {static_cast<long long>(season_.trial ? 1 : 0), season_.key};
        std::string after;
        if (fillAfter_.first != 0) {
            after = " AND l.steam_id >= ? AND (l.steam_id > ? OR l.match_id > ?)";
            values.insert(values.end(), {fillAfter_.first, fillAfter_.first, fillAfter_.second});
        }
        if (!database_.query("SELECT l.match_id, l.steam_id,"
                             " CASE WHEN p.match_key IS NOT NULL AND a.match_key IS NOT NULL"
                             " AND (s.match_key IS NULL OR (s.version > 0 AND s.version < 2)) THEN 1 ELSE 0 END"
                             " FROM year_card_match l"
                             " LEFT JOIN match_analysis_player p ON p.match_key = l.match_id AND p.steam_id = l.steam_id"
                             " LEFT JOIN match_analysis a ON a.match_key = l.match_id"
                             " LEFT JOIN match_analysis_style s ON s.match_key = l.match_id AND s.steam_id = l.steam_id"
                             " WHERE l.trial = ? AND l.year = ?" + after +
                                 " ORDER BY l.steam_id, l.match_id LIMIT " + std::to_string(kFillRows),
                             values, rows)) {
            return false;
        }
        if (rows.empty()) {
            set_job_locked("make", "", now);
            return true;
        }
        fillAfter_ = {col_ull(rows.back(), 1), col(rows.back(), 0)};
        for (auto it = rows.rbegin(); it != rows.rend(); ++it) {
            if (col_ll(*it, 2) == 1) fillQueue_.emplace_back(col(*it, 0), col_ull(*it, 1));
        }
        if (fillQueue_.empty()) return true;
    }
    const auto [matchKey, steamId] = fillQueue_.back();
    fillQueue_.pop_back();
    match_analysis::fill_style_for(database_, matchKey, steamId);
    // Still missing means it could not be filled: leave it out rather than go
    // round for ever (it then counts as not read).
    std::vector<DbRow> again;
    if (database_.query("SELECT version FROM match_analysis_style WHERE match_key = ? AND steam_id = ?",
                        {matchKey, steamId}, again) &&
        (again.empty() || (col_ll(again.front(), 0) > 0 && col_ll(again.front(), 0) < 2))) {
        // A trial leaves no mark behind: the cards of 30 December try it again.
        if (season_.trial) return true;
        database_.execute("UPDATE match_analysis_style SET version = 0 WHERE match_key = ? AND steam_id = ?"
                          " AND version > 0 AND version < 2",
                          {matchKey, steamId});
        database_.execute("INSERT IGNORE INTO match_analysis_style (match_key, steam_id, created_at, version, figures)"
                          " VALUES (?,?,?,?,?)",
                          {matchKey, steamId, now, 0LL, std::string("{}")});
        log("Year cards: map " + matchKey + " could not be counted for the player ending " + ending(steamId) + ".");
    }
    return true;
}

bool YearCardService::make_one_locked(long long now)
{
    // Players on the list without a card, 200 at a time, on from the last one.
    if (makeQueue_.empty()) {
        std::vector<DbRow> rows;
        if (!database_.query("SELECT DISTINCT l.steam_id FROM year_card_match l"
                             " LEFT JOIN year_card y ON y.steam_id = l.steam_id AND y.year = l.year"
                             " WHERE l.trial = ? AND l.year = ? AND l.steam_id > ? AND y.steam_id IS NULL ORDER BY l.steam_id LIMIT " +
                                 std::to_string(kBatch),
                             {static_cast<long long>(season_.trial ? 1 : 0), season_.key, makeAfter_}, rows)) {
            return false;
        }
        if (rows.empty()) {
            set_job_locked("verify", "", now);
            return true;
        }
        for (auto it = rows.rbegin(); it != rows.rend(); ++it) makeQueue_.push_back(col_ull(*it, 0));
    }
    // Taken off only once their card is there: after a fault the same player is next.
    const unsigned long long steamId = makeQueue_.back();
    const auto made = [this, steamId]() {
        makeAfter_ = steamId;
        makeQueue_.pop_back();
        return true;
    };
    std::string figures, card, why, kind;
    long long rowsAll = 0;
    if (!build_locked(steamId, figures, card, why, kind, rowsAll)) return false;
    if (rowsAll == 0) return made();  // no match left: a deleted account (the count step looks how many)
    // Check 2b: the card says what the Stats page's own question to the host
    // says for the same matches (elo_service handle_matches_locked, the same
    // mode rule). A difference is a fault in our code: stop.
    if (card == "full" || card == "small" || card == "here") {
        std::vector<DbRow> page;
        const std::string modeClause =
            kind == "wingman" ? " AND mode IN ('wingman', 'cup_wingman')" : " AND COALESCE(mode, '') NOT IN ('wingman', 'cup_wingman')";
        if (!database_.query("SELECT COUNT(*), SUM(CASE WHEN rounds_won > rounds_lost THEN 1 ELSE 0 END),"
                             " COALESCE(SUM(headshots), 0), COALESCE(MAX(kills), 0),"
                             " COALESCE(SUM(mvps), 0), COALESCE(SUM(rounds_won + rounds_lost), 0) FROM elo_history e" +
                                 year_card_matches::on_the_list(season_) + " WHERE e.steam_id = ?" + modeClause,
                             {steamId}, page) ||
            page.empty()) {
            return false;
        }
        std::string parseError;
        const json::Value made = json::parse(figures, parseError);
        std::string differs;
        if (made["matches"].as_integer(-1) != col_ll(page.front(), 0)) differs = "matches";
        if (made.has("won") && made["won"].as_integer(-1) != col_ll(page.front(), 1)) differs = "won";
        if (made.has("headshots") && made["headshots"].as_integer(-1) != col_ll(page.front(), 2)) differs = "headshots";
        if (made["best"].is_object() && made["best"]["kills"].as_integer(-1) != col_ll(page.front(), 3)) differs = "best match";
        // Year recap facts (24 Dec 2026): MVPs, rounds and headshots add up the same.
        for (const json::Value& fact : made["facts"].items()) {
            const std::string name = fact["fact"].as_string();
            const long long want = name == "mvps" ? col_ll(page.front(), 4)
                                   : name == "rounds" ? col_ll(page.front(), 5)
                                   : name == "headshots" ? col_ll(page.front(), 2)
                                   : -2;
            if (want != -2 && fact["n"].as_integer(-1) != want) differs = name;
        }
        if (!differs.empty()) {
            set_job_locked("stopped", "check 2b: " + differs + " for the player ending " + ending(steamId) +
                                          " is not what the Stats page says",
                           now);
            return true;
        }
    }
    // INSERT IGNORE: a card is never changed once made.
    return database_.execute("INSERT IGNORE INTO year_card (steam_id, year, kind, card, why, rows_all, figures, made_at)"
                             " VALUES (?,?,?,?,?,?,?,?)",
                             {steamId, season_.key, kind, card, why.substr(0, 40), rowsAll, figures, now}) &&
           made();
}

bool YearCardService::verify_one_locked(long long now)
{
    // Check 6: every card made again comes out the same.
    std::vector<DbRow> rows;
    if (!database_.query("SELECT steam_id, figures FROM year_card WHERE year = ? AND checked = 0 ORDER BY steam_id LIMIT 1",
                         {season_.key}, rows)) {
        return false;
    }
    if (rows.empty()) {
        set_job_locked("count", "", now);
        return true;
    }
    const unsigned long long steamId = col_ull(rows.front(), 0);
    std::string figures, card, why, kind;
    long long rowsAll = 0;
    if (!build_locked(steamId, figures, card, why, kind, rowsAll)) return false;
    if (rowsAll == 0) {
        // No match left: an account deleted since its card was made. Its card
        // stays where it is, is not shown, and does not stop everybody else's.
        // The count step stops the job if there are many.
        return database_.execute("UPDATE year_card SET checked = 3 WHERE steam_id = ? AND year = ?", {steamId, season_.key});
    }
    const bool same = figures == col(rows.front(), 1);
    database_.execute("UPDATE year_card SET checked = ? WHERE steam_id = ? AND year = ?",
                      {static_cast<long long>(same ? 1 : 2), steamId, season_.key});
    if (!same) {
        set_job_locked("stopped", "check 6: the card of the player ending " + ending(steamId) +
                                      " came out different the second time", now);
    }
    return true;
}

bool YearCardService::count_locked(long long now)
{
    // Many players with no match left: that is the match table, not the players.
    long long without = 0;
    if (!year_card_matches::players_without_matches(database_, season_, without)) return false;
    // The cards hidden by the check before count as well (second look, 29 Dec 2026).
    std::vector<DbRow> hidden;
    if (!database_.query("SELECT COUNT(*) FROM year_card WHERE year = ? AND checked = 3", {season_.key}, hidden) || hidden.empty()) return false;
    without = std::max(without, col_ll(hidden.front(), 0));
    if (without > year_card_matches::kFewPlayers) {
        set_job_locked("stopped", std::to_string(without) + " players on the list have no match of this card year left: is the match table whole?"
                                  " Nothing was deleted. When it is, carry on.", now);
        return true;
    }
    if (without > 0) {
        log("Year cards: " + std::to_string(without) + " players have no match left (deleted accounts). Their cards are kept and not shown.");
        if (!database_.execute("UPDATE year_card SET checked = 3 WHERE year = ? AND NOT EXISTS"
                               " (SELECT 1 FROM elo_history e WHERE e.steam_id = year_card.steam_id)", {season_.key})) {
            return false;
        }
    }
    const std::string onTheList = year_card_matches::on_the_list(season_);
    // Check 5: the matches on every card (both kinds) add up to every row of the year.
    std::vector<DbRow> cards, all;
    if (!database_.query("SELECT COALESCE(SUM(rows_all), 0), COUNT(*), SUM(card IN ('full','small','here')),"
                         " SUM(card = 'held'), SUM(card = 'none') FROM year_card WHERE year = ? AND checked <> 3",
                         {season_.key}, cards) ||
        cards.empty() ||
        !database_.query("SELECT COUNT(*) FROM elo_history e" + onTheList, {}, all) ||
        all.empty()) {
        return false;
    }
    const long long onCards = col_ll(cards.front(), 0);
    const long long rows = col_ll(all.front(), 0);
    if (onCards != rows) {
        set_job_locked("stopped", "check 5: the cards hold " + std::to_string(onCards) + " matches, the year has " +
                                      std::to_string(rows), now);
        return true;
    }
    // Year recap (design part 3): matches played by everyone (different
    // match ids, the same as ops count 1) and the busiest UK day (count 2:
    // most matches, level goes to the later day). Players banned later count.
    std::vector<DbRow> matches;
    if (!database_.query("SELECT e.match_id, MAX(e.timestamp) FROM elo_history e" + onTheList + " GROUP BY e.match_id", {}, matches)) {
        return false;
    }
    std::map<std::string, long long> perDay;
    for (const DbRow& row : matches) perDay[year_card::uk_date(col_ll(row, 1))] += 1;
    std::string busiest;
    long long busiestCount = 0;
    for (const auto& [day, count] : perDay) {
        if (count >= busiestCount) {
            busiest = day;
            busiestCount = count;
        }
    }
    json::Value ours = json::Value::object();
    ours.set("matches", static_cast<long long>(matches.size()));
    if (busiestCount > 0) {
        ours.set("busiestDay", busiest);
        ours.set("busiestMatches", busiestCount);
    }
    if (!database_.execute("INSERT INTO year_card_job (year, step, note, updated_at) VALUES (?,'ours',?,?)"
                           " ON DUPLICATE KEY UPDATE note = VALUES(note), updated_at = VALUES(updated_at)",
                           {ours_row(season_.key), ours.serialize(), now})) {
        return false;
    }
    set_job_locked("done", std::to_string(col_ll(cards.front(), 1)) + " cards: " + std::to_string(col_ll(cards.front(), 2)) +
                               " to show, " + std::to_string(col_ll(cards.front(), 3)) + " held, " +
                               std::to_string(col_ll(cards.front(), 4)) + " none. " + std::to_string(rows) +
                               " matches add up.",
                   now);
    return true;
}

// Does one small piece of the work.
bool YearCardService::work_once(long long now)
{
    reread_config(now);
    std::lock_guard<std::mutex> lock(mutex_);
    if (!run_) return false;
    // Which cards, and may they be worked on: year_card_season.hpp, and
    // year_card_trial.hpp for the four days before. The recap's days must be
    // over (review r2): a card is never changed once made.
    const year_card_season::Season season = year_card_trial::season_now(now);
    if (season.key != season_.key) {  // other cards: nothing left over from the last ones
        fillQueue_.clear();
        makeQueue_.clear();
        fillAfter_ = {0, std::string()};
        makeAfter_ = 0;
        list_.forget();
        trialsThrownAway_ = false;
    }
    season_ = season;
    const bool mayWork = year_card_season::job_may_work(season, now);
    if (!mayWork && loggedWaitingAfter_ != season.key) {
        loggedWaitingAfter_ = season.key;
        log("Year cards: the job is on, and waits for 26 December 01:00 (UK) for the trial cards and 30 December 01:00 for the real ones, the first time 31 December 2026 00:00, before it makes any card.");
    }
    if (coach_session::uk_time(now).hour >= kQuietFromHour) return false;
    if (!mayWork && trialsThrownAway_) return false;
    std::string error;
    if (!ensure_ready_locked(error)) {
        log_fault_locked("the database could not be reached (" + error + ")", now);
        return false;
    }
    // An old trial goes before anything else, also when the host was off on the 30th.
    if (!trialsThrownAway_ && !year_card_trial::throw_away(database_, season_)) {
        log_fault_locked("the old trial cards could not be thrown away", now);
        return false;
    }
    trialsThrownAway_ = true;
    if (!mayWork) return false;
    apply_again_locked(now);
    std::vector<DbRow> rows;
    if (!database_.query("SELECT step FROM year_card_job WHERE year = ?", {season_.key}, rows)) return false;
    const std::string step = rows.empty() ? std::string("fill") : col(rows.front(), 0);
    if (step == "stopped") return false;
    // First which matches these cards count, each on one card only.
    const auto listed = list_.step(database_, season_, step == "done", now);
    if (listed == year_card_matches::List::Step::Fault) log_fault_locked(list_.why(), now);
    if (listed != year_card_matches::List::Step::Ready) return listed == year_card_matches::List::Step::Worked;
    if (step == "done") return false;
    const bool worked = step == "fill"     ? fill_one_locked(now)
                        : step == "make"   ? make_one_locked(now)
                        : step == "verify" ? verify_one_locked(now)
                        : step == "count" && count_locked(now);
    // Stopped at the database's time limit, or any other fault: the step was
    // undone by the database and is tried again 30 seconds later.
    if (!worked) log_fault_locked("the step " + step + " could not be done and is tried again", now);
    return worked;
}

std::string YearCardService::answer(unsigned long long steamId, bool staff, const std::string& event, bool knowsYears)
{
    return answer_at(steamId, staff, event, knowsYears, static_cast<long long>(std::time(nullptr)));
}

std::string YearCardService::answer_at(unsigned long long steamId, bool staff, const std::string& event, bool knowsYears,
                                       long long now)
{
    // The switch first, without waiting for anything (review r2).
    reread_config(now);
    const int show = show_;
    const char* const kNothing = "{\"ok\":true,\"show\":false}";
    if (show == 0 || (show == 1 && !staff)) return kNothing;
    // The month and the yearly yes (29 Dec 2026, year_card_season.hpp), and
    // the trial in the four days before, for staff only (year_card_trial.hpp).
    const year_card_season::Season season = year_card_trial::season_now(now);
    const long long year = season.year;
    if (!year_card_season::in_the_month(season, now)) return kNothing;
    if (season.trial && !staff) return kNothing;
    if (!knowsYears && season.year != year_card_season::kFirstYear) return kNothing;
    if (!staff) {
        std::lock_guard<std::mutex> configLock(configMutex_);
        if (!year_card_season::players_may_see(season, static_cast<int>(positive_number(yesFor_)))) return kNothing;
    }
    // Its own database line: the answer never waits for a step of the job.
    std::lock_guard<std::mutex> lock(answerMutex_);
    if (!answerSettings_.enabled) return "{\"ok\":false}";
    if (!answerDatabase_.is_connected() && !answerDatabase_.connect(answerSettings_)) return "{\"ok\":false}";
    if (!answerSchemaReady_) {
        if (!answerDatabase_.execute(kCardTable) || !answerDatabase_.execute(kEventTable) ||
            !answerDatabase_.execute(kJobTable)) {
            return "{\"ok\":false}";
        }
        answerSchemaReady_ = true;
    }
    DatabaseManager& db = answerDatabase_;
    // A ban at the moment of asking: nothing at all.
    if (banned_now(db, steamId, now)) return kNothing;

    std::vector<DbRow> rows, job;
    if (!db.query("SELECT card, figures, why FROM year_card WHERE steam_id = ? AND year = ? AND checked <> 3", {steamId, season.key}, rows) ||
        !db.query("SELECT step, note FROM year_card_job WHERE year = ?", {season.key}, job)) {
        return "{\"ok\":false}";
    }
    const bool jobDone = !job.empty() && col(job.front(), 0) == "done";
    json::Value card;
    if (rows.empty()) {
        // No row once every card is made: no matches up to 30 December, or
        // the first one on the 31st. The launcher says "Good to have you here"
        // (true for both), never "no matches this year" (review, 24 Dec 2026).
        if (jobDone) {
            card = json::Value::object();
            card.set("card", "none");
            card.set("why", "no matches");
        }
    } else {
        const std::string kind = col(rows.front(), 0);
        std::string parseError;
        const json::Value figures = json::parse(col(rows.front(), 1), parseError);
        // A card is only shown once the job has checked them all (checks 5
        // and 6). Year recap (design part 6): a held card (or an old card made
        // banned) shows only "What we did with 2026" and the oopsies, with no
        // word about why: "ours".
        if (jobDone) {
            if (kind == "held" || (kind == "none" && figures["why"].as_string() == "banned") || !figures.is_object()) {
                card = json::Value::object();
                card.set("card", "ours");
            } else {
                card = figures;
            }
        }
    }

    json::Value out = json::Value::object();
    out.set("ok", true);
    out.set("show", card.is_object());
    if (card.is_object()) {
        out.set("card", card);
        out.set("year", year);
        if (season.trial) out.set("trial", true);
        out.set("first", season.firstDate);
        out.set("last", season.lastDate);
        // "What we did with 2026": the count step's figures and ops' lines.
        json::Value ours = json::Value::object();
        std::vector<DbRow> oursRow;
        if (db.query("SELECT note FROM year_card_job WHERE year = ?", {ours_row(season.key)}, oursRow) && !oursRow.empty()) {
            std::string parseError;
            const json::Value counted = json::parse(col(oursRow.front(), 0), parseError);
            if (counted["matches"].as_integer(0) > 0) ours.set("matches", counted["matches"].as_integer(0));
            if (!counted["busiestDay"].as_string().empty()) ours.set("busiestDay", counted["busiestDay"].as_string());
        }
        long long updates = 0, october = 0, december = 0;
        {
            std::lock_guard<std::mutex> configLock(configMutex_);
            if (positive_number(numbersFor_) == year) {  // last year's figures are never shown as this year's
                updates = positive_number(updates_);
                october = positive_number(playersOctober_);
                december = positive_number(playersDecember_);
            }
        }
        if (updates > 0) ours.set("updates", updates);
        // Growth only when it is true (design part 3).
        if (october > 0 && december > october) {
            json::Value players = json::Value::array();
            players.push_back(october);
            players.push_back(december);
            ours.set("playersADay", std::move(players));
        }
        out.set("ours", std::move(ours));
        static const std::set<std::string> kEvents = {"opened", "saved", "copied", "text", "report"};
        if (kEvents.count(event)) {
            db.execute("INSERT IGNORE INTO year_card_event (steam_id, year, event, day, at) VALUES (?,?,?,?,?)",
                       {steamId, season.key, event, year_card::uk_date(now), now});
        }
    }
    if (staff) {
        // How many, and why (build list part 4: staff see the held ones).
        json::Value s = json::Value::object();
        s.set("step", job.empty() ? std::string("not started") : col(job.front(), 0));
        s.set("note", job.empty() ? std::string() : col(job.front(), 1));
        // Year recap: staff can see that their own card is held, and why.
        // Players never get this line.
        s.set("thisCard", rows.empty() ? std::string("no card")
                                       : col(rows.front(), 0) +
                                             (col(rows.front(), 2).empty() ? std::string() : ": " + col(rows.front(), 2)));
        std::vector<DbRow> counts;
        json::Value cards = json::Value::object();
        if (db.query("SELECT card, why, COUNT(*) FROM year_card WHERE year = ? GROUP BY card, why", {season.key}, counts)) {
            for (const DbRow& row : counts) {
                const std::string why = col(row, 1);
                cards.set(col(row, 0) + (why.empty() ? std::string() : ": " + why), col_ll(row, 2));
            }
        }
        s.set("cards", std::move(cards));
        counts.clear();
        json::Value events = json::Value::object();
        if (db.query("SELECT event, COUNT(*) FROM year_card_event WHERE year = ? GROUP BY event", {season.key}, counts)) {
            for (const DbRow& row : counts) events.set(col(row, 0), col_ll(row, 1));
        }
        s.set("events", std::move(events));
        out.set("staff", std::move(s));
    }
    return out.serialize();
}

}  // namespace cs
