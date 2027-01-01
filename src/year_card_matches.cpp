// The working code of year_card_matches.hpp.

#include "csgo_project/year_card_matches.hpp"

#include "csgo_project/database_manager.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <utility>

namespace cs::year_card_matches {

namespace {

using year_card_season::Season;

constexpr int kRowsAStep = 2000;    // rows of the match table looked at in one step
constexpr std::size_t kAddAtOnce = 500;
constexpr int kPlayersAStep = 20;

std::string col(const DbRow& row, std::size_t i)
{
    return i < row.columns.size() && row.columns[i] ? *row.columns[i] : std::string();
}

unsigned long long col_ull(const DbRow& row, std::size_t i)
{
    return std::strtoull(col(row, i).c_str(), nullptr, 10);
}

// "The list is closed" is a row of its own in year_card_job: 20273 for 2027.
long long closed_row(const Season& season)
{
    return season.key * 10 + 3;
}

bool job_step(DatabaseManager& database, long long row, std::string& stepOut)
{
    std::vector<DbRow> rows;
    stepOut.clear();
    if (!database.query("SELECT step FROM year_card_job WHERE year = ?", {row}, rows)) return false;
    if (!rows.empty()) stepOut = col(rows.front(), 0);
    return true;
}

bool one_number(DatabaseManager& database, const std::string& sql, const std::vector<DbValue>& values, long long& out)
{
    std::vector<DbRow> rows;
    if (!database.query(sql, values, rows) || rows.empty()) return false;
    out = std::strtoll(col(rows.front(), 0).c_str(), nullptr, 10);
    return true;
}

bool close(DatabaseManager& database, const Season& season, const std::string& note, long long now)
{
    return database.execute("INSERT IGNORE INTO year_card_job (year, step, note, updated_at) VALUES (?,'listed',?,?)",
                            {closed_row(season), note, now});
}

bool add_some(DatabaseManager& database, const Season& season,
              const std::vector<std::pair<std::string, unsigned long long>>& matches)
{
    std::string places;
    std::vector<DbValue> values;
    for (const auto& [matchId, steamId] : matches) {
        places += places.empty() ? "(?,?,?,?)" : ",(?,?,?,?)";
        values.emplace_back(matchId);
        values.emplace_back(steamId);
        values.emplace_back(static_cast<long long>(season.trial ? 1 : 0));
        values.emplace_back(season.key);
    }
    return database.execute("INSERT IGNORE INTO year_card_match (match_id, steam_id, trial, year) VALUES " + places, values);
}

// INSERT IGNORE: a match already on a card stays where it is.
bool add(DatabaseManager& database, const Season& season,
         const std::vector<std::pair<std::string, unsigned long long>>& matches)
{
    for (std::size_t from = 0; from < matches.size(); from += kAddAtOnce) {
        const std::size_t to = std::min(matches.size(), from + kAddAtOnce);
        if (!add_some(database, season, {matches.begin() + static_cast<std::ptrdiff_t>(from), matches.begin() + static_cast<std::ptrdiff_t>(to)})) {
            return false;
        }
    }
    return true;
}

// A list row by row could be too much for one statement: 50 players at a time.
bool delete_lists(DatabaseManager& database, bool trial, const std::string& which, long long key)
{
    const std::string where = std::string(" WHERE trial = ") + (trial ? "1" : "0") + " AND " + which;
    for (;;) {
        std::vector<DbRow> players;
        if (!database.query("SELECT DISTINCT steam_id FROM year_card_match" + where + " LIMIT 50", {key}, players)) return false;
        if (players.empty()) return true;
        for (const DbRow& player : players) {
            if (!database.execute("DELETE FROM year_card_match" + where + " AND steam_id = ?", {key, col_ull(player, 0)})) return false;
        }
    }
}

}  // namespace

const char* const kMatchTable =
    "CREATE TABLE IF NOT EXISTS year_card_match ("
    " match_id VARCHAR(190) NOT NULL,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " trial TINYINT NOT NULL DEFAULT 0 COMMENT '1 for the trial cards of late December',"
    " year INT NOT NULL COMMENT 'the card year whose card the match is on, as in year_card',"
    " PRIMARY KEY (match_id, steam_id, trial),"
    " KEY ix_year_card_match_year (trial, year, steam_id, match_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci";

std::string on_the_list(const Season& season)
{
    return std::string(" JOIN year_card_match l ON l.match_id = e.match_id AND l.steam_id = e.steam_id AND l.trial = ") +
           (season.trial ? "1" : "0") + " AND l.year = " + std::to_string(season.key);
}

void List::forget()
{
    readyKey_ = 0;
    afterMatch_.clear();
    afterMatchPlayer_ = 0;
    afterPlayer_ = 0;
    guessed_ = 0;
    savedLooked_ = fromSaved_ = false;
    saved_.clear();
}

// Does a bit of the work: which matches belong to which season.
List::Step List::step(DatabaseManager& database, const Season& season, bool jobDone, long long now)
{
    if (readyKey_ == season.key) return Step::Ready;
    why_ = "the list of matches could not be made";
    std::string word;
    if (!job_step(database, closed_row(season), word)) return Step::Fault;
    if (!word.empty()) {
        readyKey_ = season.key;
        return Step::Ready;
    }
    // Last year's list first: only with it is a late match known from one that
    // was counted. Finished cards without one are an older version's.
    long long from = season.from;
    if (season.year > year_card_season::kFirstYear) {
        const Season last = year_card_season::season_of(static_cast<int>(season.year) - 1);
        if (!job_step(database, closed_row(last), word)) return Step::Fault;
        if (word.empty()) {
            if (!job_step(database, last.key, word)) return Step::Fault;
            if (word == "done") return from_finished_cards(database, last, now);
        } else {
            from = last.from;
        }
    }
    if (jobDone && !season.trial) return from_finished_cards(database, season, now);
    return collect(database, season, from, now);
}

List::Step List::collect(DatabaseManager& database, const Season& season, long long from, long long now)
{
    // Along the table's own key (match_id, steam_id), so a step reads its
    // 2,000 rows and no more. Read first, written after: the results that come
    // in meanwhile never wait for this. One that lands behind this point is
    // late, and counts next year.
    std::vector<DbRow> rows;
    std::string sql = "SELECT e.match_id, e.steam_id, e.timestamp, l.match_id FROM elo_history e"
                      " LEFT JOIN year_card_match l ON l.match_id = e.match_id AND l.steam_id = e.steam_id AND l.trial = 0";
    std::vector<DbValue> values;
    if (!afterMatch_.empty()) {
        sql += " WHERE e.match_id >= ? AND (e.match_id > ? OR e.steam_id > ?)";
        values = {afterMatch_, afterMatch_, afterMatchPlayer_};
    }
    sql += " ORDER BY e.match_id, e.steam_id LIMIT " + std::to_string(kRowsAStep);
    if (!database.query(sql, values, rows)) return Step::Fault;
    if (rows.empty()) {
        if (afterMatch_.empty()) {  // not one match in the whole table
            why_ = "the match table is empty, so no year card is made";
            return Step::Fault;
        }
        if (!close(database, season, "every match up to the cut-off", now)) return Step::Fault;
        readyKey_ = season.key;
        return Step::Worked;
    }
    std::vector<std::pair<std::string, unsigned long long>> matches;
    for (const DbRow& row : rows) {
        const long long ended = std::strtoll(col(row, 2).c_str(), nullptr, 10);
        if (ended >= from && ended < season.to && !(row.columns.size() > 3 && row.columns[3])) {
            matches.emplace_back(col(row, 0), col_ull(row, 1));
        }
    }
    if (!add(database, season, matches)) return Step::Fault;
    afterMatch_ = col(rows.back(), 0);
    afterMatchPlayer_ = col_ull(rows.back(), 1);
    return Step::Worked;
}

// The saved list, when it is there, whole, and says what the cards say.
bool List::read_saved_list(DatabaseManager& database, const Season& season)
{
    saved_.clear();
    if (folder_.empty() || season.key != year_card_season::kFirstYear) return true;
    std::ifstream in(folder_ / kSavedList2026, std::ios::binary);
    if (!in) return true;  // not there: the cards' own numbers are used
    // "YEAR 2026", "JOB done", "DIFFERENT 0", a line "M <match> <Steam ID>" for
    // each match, and "END <how many>".
    bool year = false, job = false, same = false;
    long long end = -1;
    std::vector<std::pair<std::string, unsigned long long>> found;
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line == "YEAR 2026") year = true;
        if (line == "JOB done") job = true;
        if (line == "DIFFERENT 0") same = true;
        if (line.rfind("END ", 0) == 0) end = std::strtoll(line.c_str() + 4, nullptr, 10);
        if (line.rfind("M ", 0) != 0) continue;
        const std::size_t gap = line.rfind(' ');
        const unsigned long long steamId = std::strtoull(line.c_str() + gap + 1, nullptr, 10);
        if (gap <= 2 || steamId == 0) return true;  // not a whole line: not our file
        found.emplace_back(line.substr(2, gap - 2), steamId);
    }
    long long onCards = 0;
    if (!one_number(database, "SELECT COALESCE(SUM(rows_all), 0) FROM year_card WHERE year = ?", {season.key}, onCards)) return false;
    if (year && job && same && end == static_cast<long long>(found.size()) && end == onCards) saved_ = std::move(found);
    return true;
}

// Takes the matches out of cards that are finished.
List::Step List::from_finished_cards(DatabaseManager& database, const Season& season, long long now)
{
    if (!savedLooked_) {
        if (!read_saved_list(database, season)) return Step::Fault;
        savedLooked_ = true;
        fromSaved_ = !saved_.empty();
    }
    if (!saved_.empty()) {
        const std::size_t many = std::min(saved_.size(), kAddAtOnce);
        const auto from = saved_.end() - static_cast<std::ptrdiff_t>(many);
        if (!add_some(database, season, {from, saved_.end()})) return Step::Fault;
        saved_.erase(from, saved_.end());
        return Step::Worked;
    }
    std::vector<DbRow> players;
    if (!fromSaved_ &&
        !database.query("SELECT steam_id, rows_all FROM year_card WHERE year = ? AND rows_all > 0 AND steam_id > ?"
                        " ORDER BY steam_id LIMIT " + std::to_string(kPlayersAStep),
                        {season.key, afterPlayer_}, players)) {
        return Step::Fault;
    }
    if (players.empty()) {
        // Closed only when nearly every card has its matches: with an empty or
        // half restored match table all of 2026 would count again in 2027.
        // A few accounts may have been deleted since, up to one in twenty: this
        // can be a year later, and must not keep 2027's cards from being made.
        long long without = 0, cards = 0;
        if (!one_number(database, "SELECT COUNT(*) FROM year_card WHERE year = ? AND rows_all > 0", {season.key}, cards) ||
            !one_number(database,
                        "SELECT COUNT(*) FROM year_card y WHERE y.year = ? AND y.rows_all > 0 AND NOT EXISTS"
                        " (SELECT 1 FROM year_card_match l WHERE l.trial = 0 AND l.year = y.year AND l.steam_id = y.steam_id)",
                        {season.key}, without)) {
            return Step::Fault;
        }
        afterPlayer_ = 0;
        if (without > std::max(kFewPlayers, cards / 20)) {
            why_ = std::to_string(without) + " players with a card of " + std::to_string(season.year) +
                   " have no match left, so the list waits: is the match table whole?";
            guessed_ = 0;
            savedLooked_ = false;
            return Step::Fault;
        }
        const std::string note = fromSaved_ ? std::string("from the list saved on 31 December")
                                            : "from the finished cards, " + std::to_string(guessed_) + " players guessed";
        if (!close(database, season, note, now)) return Step::Fault;
        return Step::Worked;
    }
    for (const DbRow& player : players) {
        const unsigned long long steamId = col_ull(player, 0);
        const std::size_t onCard = static_cast<std::size_t>(col_ull(player, 1));
        std::vector<DbRow> rows;
        if (!database.query("SELECT match_id FROM elo_history WHERE steam_id = ? AND timestamp >= ? AND timestamp < ?"
                            " ORDER BY timestamp, match_id LIMIT " + std::to_string(onCard + 1),
                            {steamId, season.from, season.to}, rows)) {
            return Step::Fault;
        }
        if (rows.size() > onCard) {
            ++guessed_;
            rows.resize(onCard);
        }
        std::vector<std::pair<std::string, unsigned long long>> matches;
        for (const DbRow& row : rows) matches.emplace_back(col(row, 0), steamId);
        if (!add(database, season, matches)) return Step::Fault;
        afterPlayer_ = steamId;
    }
    return Step::Worked;
}

bool take_away(DatabaseManager& database, const Season& season)
{
    return database.execute("DELETE FROM year_card_job WHERE year = ?", {closed_row(season)}) &&
           delete_lists(database, season.trial, "year = ?", season.key);
}

bool take_trial_lists_away(DatabaseManager& database, long long keepKey)
{
    return delete_lists(database, true, "year <> ?", keepKey);
}

bool players_without_matches(DatabaseManager& database, const Season& season, long long& countOut)
{
    long long onList = 0, withMatches = 0;
    if (!one_number(database, "SELECT COUNT(DISTINCT steam_id) FROM year_card_match WHERE trial = ? AND year = ?",
                    {static_cast<long long>(season.trial ? 1 : 0), season.key}, onList) ||
        !one_number(database, "SELECT COUNT(DISTINCT e.steam_id) FROM elo_history e" + on_the_list(season), {}, withMatches)) {
        return false;
    }
    countOut = onList - withMatches;
    return true;
}

}  // namespace cs::year_card_matches
