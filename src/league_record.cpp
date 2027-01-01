// LeagueRecord: see league_record.hpp for what it keeps and why.

#include "csgo_project/league_record.hpp"

#include "csgo_project/json.hpp"
#include "csgo_project/launcher_log.hpp"
#include "csgo_project/league_points.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <system_error>

namespace cs {

namespace {

constexpr int kTeamPlaces = 4;  // of five: the team's own members, the fifth may be a stand-in
constexpr int kRetrySeconds = 5;
constexpr long long kFailureLogSeconds = 60;

// Additions only, safe to run any number of times. An older host knows
// neither table and leaves them alone. The same statements belong in
// sql/csgo_project_schema.sql.
const char* const kTables[] = {
    "CREATE TABLE IF NOT EXISTS league_lobby_sides ("
    " lobby_id VARCHAR(64) NOT NULL,"
    " map_number INT NOT NULL DEFAULT 0,"
    " side TINYINT NOT NULL,"
    " formed_at BIGINT NOT NULL DEFAULT 0,"
    " one_party TINYINT(1) NOT NULL DEFAULT 0,"
    " team_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " team_members INT NOT NULL DEFAULT 0,"
    " stand_in_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " same_team TINYINT(1) NOT NULL DEFAULT 0,"
    " players VARCHAR(512) NOT NULL DEFAULT '',"
    " saved_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (lobby_id, map_number, side),"
    " KEY ix_league_lobby_sides_team (team_id, formed_at),"
    " KEY ix_league_lobby_sides_formed (formed_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS league_results ("
    " lobby_id VARCHAR(64) NOT NULL,"
    " map_number INT NOT NULL DEFAULT 0,"
    " map VARCHAR(64) NOT NULL DEFAULT '',"
    " rounds_a INT NOT NULL DEFAULT 0,"
    " rounds_b INT NOT NULL DEFAULT 0,"
    " winner_side TINYINT NOT NULL DEFAULT -1,"
    " forfeit TINYINT(1) NOT NULL DEFAULT 0,"
    " left_players VARCHAR(255) NOT NULL DEFAULT '',"
    " played_at BIGINT NOT NULL DEFAULT 0,"
    " saved_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (lobby_id, map_number),"
    " KEY ix_league_results_played (played_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // 24 Dec 2026: lobbies that ended without being played (nobody waits for
    // their result) -- the first note stays.
    "CREATE TABLE IF NOT EXISTS league_lobby_ends ("
    " lobby_id VARCHAR(64) NOT NULL,"
    " outcome VARCHAR(16) NOT NULL DEFAULT '',"
    " ended_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (lobby_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // 24 Dec 2026: the league points. The key makes a match count once per
    // team however often it is scored; removed_* is for the Fair play check.
    "CREATE TABLE IF NOT EXISTS league_scores ("
    " lobby_id VARCHAR(64) NOT NULL,"
    " map_number INT NOT NULL DEFAULT 0,"
    " team_id BIGINT UNSIGNED NOT NULL,"
    " team_season_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " side TINYINT NOT NULL DEFAULT 0,"
    " formed_at BIGINT NOT NULL DEFAULT 0,"
    " played_at BIGINT NOT NULL DEFAULT 0,"
    " map VARCHAR(64) NOT NULL DEFAULT '',"
    " opponent_team_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " opponent_five TINYINT(1) NOT NULL DEFAULT 0,"
    " opponent_players VARCHAR(255) NOT NULL DEFAULT '',"
    " result VARCHAR(16) NOT NULL DEFAULT '',"
    " points INT NOT NULL DEFAULT 0,"
    " rounds_for INT NOT NULL DEFAULT 0,"
    " rounds_against INT NOT NULL DEFAULT 0,"
    " round_diff INT NOT NULL DEFAULT 0,"
    " scored TINYINT(1) NOT NULL DEFAULT 0,"
    " reason VARCHAR(32) NOT NULL DEFAULT '',"
    " scored_at BIGINT NOT NULL DEFAULT 0,"
    " removed_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " removed_reason VARCHAR(255) NOT NULL DEFAULT '',"
    " removed_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (lobby_id, map_number, team_id),"
    " KEY ix_league_scores_season (team_season_id, team_id, formed_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
};

long long now_seconds()
{
    return static_cast<long long>(std::time(nullptr));
}

unsigned long long cell_ull(const std::optional<std::string>& cell)
{
    return cell ? std::strtoull(cell->c_str(), nullptr, 10) : 0ULL;
}

long long cell_ll(const std::optional<std::string>& cell)
{
    return cell ? std::strtoll(cell->c_str(), nullptr, 10) : 0LL;
}

unsigned long long id_from(const json::Value& value)
{
    return std::strtoull(value.as_string().c_str(), nullptr, 10);
}

std::vector<std::string> split(const std::string& text, char by)
{
    std::vector<std::string> parts;
    std::string part;
    std::istringstream in(text);
    while (std::getline(in, part, by)) {
        parts.push_back(part);
    }
    return parts;
}

/** The team holding four or five of these places, or 0. */
unsigned long long team_in_charge(const std::vector<unsigned long long>& teams, int& membersOut)
{
    membersOut = 0;
    for (const unsigned long long team : teams) {
        const int members = static_cast<int>(std::count(teams.begin(), teams.end(), team));
        if (team != 0 && members >= kTeamPlaces) {
            membersOut = members;
            return team;
        }
    }
    return 0;
}

/** "steam:team:party,..." with the parties numbered 1, 2, 3 in the lobby; 0 = queued alone. */
std::string players_text(const LeagueSide& side, std::map<std::string, int>& partyNumbers)
{
    std::string text;
    for (std::size_t i = 0; i < side.players.size(); ++i) {
        int party = 0;
        if (!side.players[i].party.empty()) {
            party = partyNumbers.emplace(side.players[i].party, static_cast<int>(partyNumbers.size()) + 1)
                        .first->second;
        }
        text += (text.empty() ? "" : ",") + std::to_string(side.players[i].steamId) + ":" +
                std::to_string(side.playerTeams[i]) + ":" + std::to_string(party);
    }
    return text;
}

}  // namespace

// Works out both sides from who sat where and each player's team at that moment.
// Pure.
LeagueLobbyRecord league_lobby_record(const LeagueLobby& lobby,
                                      const std::map<unsigned long long, unsigned long long>& teamOf)
{
    LeagueLobbyRecord record;
    record.lobbyId = lobby.lobbyId;
    record.mapNumber = lobby.mapNumber;
    record.formedAt = lobby.formedAt;
    std::array<unsigned long long, 2> inCharge{{0, 0}};
    for (std::size_t s = 0; s < 2; ++s) {
        LeagueSide& side = record.sides[s];
        side.players = lobby.sides[s];
        for (const LeagueSeat& seat : side.players) {
            const auto team = teamOf.find(seat.steamId);
            side.playerTeams.push_back(team == teamOf.end() ? 0ULL : team->second);
        }
        side.oneParty = side.players.size() == 5 && !side.players.front().party.empty() &&
                        std::all_of(side.players.begin(), side.players.end(), [&](const LeagueSeat& seat) {
                            return seat.party == side.players.front().party;
                        });
        int members = 0;
        inCharge[s] = team_in_charge(side.playerTeams, members);
        if (side.oneParty && inCharge[s] != 0) {
            side.teamId = inCharge[s];
            side.teamMembers = members;
            for (std::size_t i = 0; i < side.players.size(); ++i) {
                if (side.playerTeams[i] != side.teamId) {
                    side.standIn = side.players[i].steamId;
                }
            }
        }
    }
    // Four places on both sides is enough, in one party or not: a team of
    // eight that splits up must not win against itself.
    record.sameTeam = inCharge[0] != 0 && inCharge[0] == inCharge[1];
    return record;
}

LeagueRecord::~LeagueRecord()
{
    stop();
}

void LeagueRecord::configure(DatabaseSettings settings, const std::filesystem::path& waitingFile)
{
    std::lock_guard<std::mutex> db(dbMutex_);
    settings_ = std::move(settings);
    waitingFile_ = waitingFile;
}

void LeagueRecord::set_logger(Logger logger)
{
    std::lock_guard<std::mutex> lock(mutex_);
    logger_ = std::move(logger);
}

void LeagueRecord::log(const std::string& line) const
{
    Logger logger;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        logger = logger_;
    }
    if (logger) {
        logger("[league] " + line);
    } else {
        log_info("league", line);
    }
}

void LeagueRecord::start()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (running_) {
            return;
        }
        running_ = true;
    }
    read_file();
    thread_ = std::thread([this] { run(); });
}

void LeagueRecord::stop()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_) {
            return;
        }
        running_ = false;
    }
    wake_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
    // One last try; what still cannot be saved is in the file.
    if (waiting() != 0) {
        save_waiting();
    }
}

void LeagueRecord::run()
{
    while (true) {
        // A bare thread: nothing may be thrown out of it.
        try {
            save_waiting();
        } catch (const std::exception& exception) {
            log(std::string("saving failed and is tried again: ") + exception.what());
        } catch (...) {
            log("saving failed and is tried again.");
        }
        std::unique_lock<std::mutex> lock(mutex_);
        if (waiting_.empty()) {
            wake_.wait(lock, [this] { return !running_ || !waiting_.empty(); });
        } else {
            wake_.wait_for(lock, std::chrono::seconds(kRetrySeconds), [this] { return !running_; });
        }
        if (!running_) {
            return;
        }
    }
}

std::size_t LeagueRecord::waiting() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return waiting_.size();
}

bool LeagueRecord::add_entry(Entry entry)
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (const Entry& other : waiting_) {
        if (other.key == entry.key) {
            return false;  // already waiting: the first note stays
        }
    }
    waiting_.push_back(std::move(entry));
    return true;
}

void LeagueRecord::note_lobby(LeagueLobby lobby)
{
    if (lobby.lobbyId.empty() || lobby.lobbyId.size() > 64) {
        return;
    }
    Entry entry;
    entry.key = "L" + lobby.lobbyId + "#" + std::to_string(lobby.mapNumber);
    entry.lobby = std::move(lobby);
    add_entry(std::move(entry));
    wake_.notify_all();
}

// 24 Dec 2026: the lobby ended without being played ("cancelled", "no_server").
// Only remembers it, like note_lobby; safe with any lock held.
void LeagueRecord::note_lobby_end(const std::string& lobbyId, const std::string& outcome)
{
    if (lobbyId.empty() || lobbyId.size() > 64) {
        return;
    }
    Entry entry;
    entry.isEnd = true;
    entry.key = "E" + lobbyId;
    entry.lobby.lobbyId = lobbyId;
    entry.outcome = outcome.substr(0, 16);
    add_entry(std::move(entry));
    wake_.notify_all();
}

// Saves it now. False only when neither the database nor the file took it.
bool LeagueRecord::note_result(LeagueResult result)
{
    if (result.lobbyId.empty() || result.lobbyId.size() > 64) {
        return true;
    }
    Entry entry;
    entry.isResult = true;
    entry.key = "R" + result.lobbyId + "#" + std::to_string(result.mapNumber);
    const std::string key = entry.key;
    entry.result = std::move(result);
    add_entry(std::move(entry));
    save_waiting();
    std::lock_guard<std::mutex> db(dbMutex_);
    std::lock_guard<std::mutex> lock(mutex_);
    const bool still = std::any_of(waiting_.begin(), waiting_.end(), [&](const Entry& e) { return e.key == key; });
    return !still || fileWritten_;
}

// Tries everything that is waiting. True when nothing is left.
bool LeagueRecord::save_waiting()
{
    std::lock_guard<std::mutex> db(dbMutex_);
    std::vector<Entry> entries;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        entries = waiting_;
    }
    if (entries.empty()) {
        return true;
    }
    std::set<std::string> saved;
    std::string error;
    std::string firstError;
    if (ensure_ready(error)) {
        for (const Entry& entry : entries) {
            // Each on its own: one that is refused must not hold up the rest.
            if (entry.isEnd ? save_end(entry, error)
                : entry.isResult ? save_result(entry.result, error)
                                 : save_lobby(entry.lobby, error)) {
                saved.insert(entry.key);
            } else if (firstError.empty()) {
                firstError = error.empty() ? std::string("no reason given") : error;
            }
        }
    } else {
        firstError = error.empty() ? std::string("no reason given") : error;
    }
    std::vector<Entry> left;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        waiting_.erase(std::remove_if(waiting_.begin(), waiting_.end(),
                                      [&](const Entry& entry) { return saved.count(entry.key) != 0; }),
                       waiting_.end());
        left = waiting_;
    }
    if (!firstError.empty()) {
        fileWritten_ = write_file(left);
        const long long now = now_seconds();
        if (now - lastFailureLogAt_ >= kFailureLogSeconds) {
            lastFailureLogAt_ = now;
            log("WARNING: " + std::to_string(left.size()) + " match record(s) for the league could not be saved yet (" +
                firstError + "). They are tried again every " + std::to_string(kRetrySeconds) + " seconds" +
                (fileWritten_ ? " and are also kept in " + waitingFile_.filename().string() + "."
                              : ". WARNING: the waiting file could not be written either."));
        }
        return false;
    }
    if (lastFailureLogAt_ != 0) {
        lastFailureLogAt_ = 0;
        log("saving works again: " + std::to_string(saved.size()) + " waiting match record(s) for the league saved.");
    }
    // Everything the file held is in the database now. A note that arrived in
    // the meantime is tried in a moment and makes its own file if it fails.
    std::error_code ignored;
    std::filesystem::remove(waitingFile_, ignored);
    fileWritten_ = false;
    return left.empty();
}

// Makes the tables this needs.
bool LeagueRecord::ensure_ready(std::string& errorOut)
{
    errorOut.clear();
    if (!settings_.enabled) {
        errorOut = "no database is configured";
        return false;
    }
    if (!database_.is_connected() && !database_.connect(settings_)) {
        errorOut = database_.last_error();
        return false;
    }
    if (!schemaReady_) {
        for (const char* statement : kTables) {
            if (!database_.execute(statement)) {
                errorOut = database_.last_error();
                return false;
            }
        }
        schemaReady_ = true;
    }
    return true;
}

bool LeagueRecord::save_lobby(const LeagueLobby& lobby, std::string& errorOut)
{
    // Everybody's team at the moment the lobby formed, also when this runs
    // later: the log holds every stay in a team with its start and end.
    std::string marks;
    std::vector<DbValue> ids;
    for (const auto& side : lobby.sides) {
        for (const LeagueSeat& seat : side) {
            marks += marks.empty() ? "?" : ",?";
            ids.emplace_back(seat.steamId);
        }
    }
    std::map<unsigned long long, unsigned long long> teamOf;
    if (!ids.empty()) {
        std::vector<DbValue> params = ids;
        params.emplace_back(lobby.formedAt);
        params.insert(params.end(), ids.begin(), ids.end());
        params.emplace_back(lobby.formedAt);
        params.emplace_back(lobby.formedAt);
        std::vector<DbRow> rows;
        if (!database_.query("SELECT steam_id, team_id FROM team_members WHERE steam_id IN (" + marks +
                                 ") AND joined_at <= ?"
                                 " UNION SELECT steam_id, team_id FROM team_membership_log WHERE steam_id IN (" +
                                 marks + ") AND joined_at <= ? AND left_at > ?",
                             params, rows)) {
            // Not "nobody is on a team": try again.
            errorOut = database_.last_error();
            return false;
        }
        for (const DbRow& row : rows) {
            if (row.columns.size() >= 2) {
                teamOf[cell_ull(row.columns[0])] = cell_ull(row.columns[1]);
            }
        }
    }
    const LeagueLobbyRecord record = league_lobby_record(lobby, teamOf);
    std::map<std::string, int> partyNumbers;
    std::vector<DbValue> params;
    const long long now = now_seconds();
    for (int s = 0; s < 2; ++s) {
        const LeagueSide& side = record.sides[static_cast<std::size_t>(s)];
        params.emplace_back(record.lobbyId);
        params.emplace_back(static_cast<long long>(record.mapNumber));
        params.emplace_back(static_cast<long long>(s));
        params.emplace_back(record.formedAt);
        params.emplace_back(static_cast<long long>(side.oneParty ? 1 : 0));
        params.emplace_back(side.teamId);
        params.emplace_back(static_cast<long long>(side.teamMembers));
        params.emplace_back(side.standIn);
        params.emplace_back(static_cast<long long>(record.sameTeam ? 1 : 0));
        params.emplace_back(players_text(side, partyNumbers));
        params.emplace_back(now);
    }
    // Both sides in one statement: they are stored together or not at all.
    // Stored before (the answer got lost on the way): the first one stays.
    if (!database_.execute("INSERT INTO league_lobby_sides (lobby_id, map_number, side, formed_at, one_party, team_id,"
                           " team_members, stand_in_id, same_team, players, saved_at)"
                           " VALUES (?,?,?,?,?,?,?,?,?,?,?),(?,?,?,?,?,?,?,?,?,?,?)"
                           " ON DUPLICATE KEY UPDATE lobby_id=VALUES(lobby_id)",
                           params)) {
        errorOut = database_.last_error();
        return false;
    }
    for (int s = 0; s < 2; ++s) {
        const LeagueSide& side = record.sides[static_cast<std::size_t>(s)];
        if (side.teamId != 0) {
            log("lobby " + record.lobbyId + ": side " + std::to_string(s + 1) + " queued as a five for team " +
                std::to_string(side.teamId) + (side.standIn != 0 ? " with a stand-in" : "") +
                (record.sameTeam ? ", but the same team is on both sides, so it will not count." : "."));
        }
    }
    return true;
}

bool LeagueRecord::save_end(const Entry& entry, std::string& errorOut)
{
    if (!database_.execute("INSERT INTO league_lobby_ends (lobby_id, outcome, ended_at) VALUES (?,?,?)"
                           " ON DUPLICATE KEY UPDATE lobby_id=VALUES(lobby_id)",
                           {entry.lobby.lobbyId, entry.outcome, now_seconds()})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Saves the result of a league match.
bool LeagueRecord::save_result(const LeagueResult& result, std::string& errorOut)
{
    std::string left;
    for (const unsigned long long id : result.left) {
        if (left.size() + 21 < 255) {
            left += (left.empty() ? "" : ",") + std::to_string(id);
        }
    }
    if (!database_.execute("INSERT INTO league_results (lobby_id, map_number, map, rounds_a, rounds_b, winner_side,"
                           " forfeit, left_players, played_at, saved_at) VALUES (?,?,?,?,?,?,?,?,?,?)"
                           " ON DUPLICATE KEY UPDATE lobby_id=VALUES(lobby_id)",
                           {result.lobbyId, static_cast<long long>(result.mapNumber), result.map.substr(0, 64),
                            static_cast<long long>(result.rounds[0]), static_cast<long long>(result.rounds[1]),
                            static_cast<long long>(result.winnerSide), static_cast<long long>(result.forfeit ? 1 : 0),
                            left, result.playedAt, now_seconds()})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Finds a league match.
LeagueRead LeagueRecord::find(const std::string& lobbyId, int mapNumber, LeagueLobbyRecord& recordOut)
{
    recordOut = LeagueLobbyRecord{};
    std::lock_guard<std::mutex> db(dbMutex_);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string key = "L" + lobbyId + "#" + std::to_string(mapNumber);
        for (const Entry& entry : waiting_) {
            if (entry.key == key) {
                return LeagueRead::CouldNotRead;  // known, but not stored yet
            }
        }
    }
    std::string error;
    std::vector<DbRow> rows;
    if (!ensure_ready(error) ||
        !database_.query("SELECT side, formed_at, one_party, team_id, team_members, stand_in_id, same_team, players"
                         " FROM league_lobby_sides WHERE lobby_id=? AND map_number=? ORDER BY side",
                         {lobbyId, static_cast<long long>(mapNumber)}, rows)) {
        return LeagueRead::CouldNotRead;
    }
    if (rows.empty()) {
        return LeagueRead::NeverSaved;
    }
    if (rows.size() != 2) {
        return LeagueRead::CouldNotRead;
    }
    recordOut.lobbyId = lobbyId;
    recordOut.mapNumber = mapNumber;
    for (std::size_t s = 0; s < 2; ++s) {
        const DbRow& row = rows[s];
        if (row.columns.size() < 8) {
            return LeagueRead::CouldNotRead;
        }
        LeagueSide& side = recordOut.sides[s];
        recordOut.formedAt = cell_ll(row.columns[1]);
        side.oneParty = cell_ll(row.columns[2]) != 0;
        side.teamId = cell_ull(row.columns[3]);
        side.teamMembers = static_cast<int>(cell_ll(row.columns[4]));
        side.standIn = cell_ull(row.columns[5]);
        recordOut.sameTeam = recordOut.sameTeam || cell_ll(row.columns[6]) != 0;
        for (const std::string& one : split(row.columns[7].value_or(std::string()), ',')) {
            const std::vector<std::string> parts = split(one, ':');
            if (parts.size() != 3) {
                return LeagueRead::CouldNotRead;
            }
            LeagueSeat seat;
            seat.steamId = std::strtoull(parts[0].c_str(), nullptr, 10);
            seat.party = parts[2] == "0" ? std::string() : parts[2];
            side.players.push_back(seat);
            side.playerTeams.push_back(std::strtoull(parts[1].c_str(), nullptr, 10));
        }
    }
    return LeagueRead::Saved;
}

// ---------------------------------------------------------------------------
// The waiting file. Ids are written as text: json numbers cannot hold them.
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// League points (24 Dec 2026). Reads and writes only; the scoring itself is
// league_points.hpp, run by TeamService.
// ---------------------------------------------------------------------------

// database could not be read or written: the caller tries again later and never
// takes a failed read for "nothing there".
bool LeagueRecord::unscored(long long from, int limit, std::vector<LeagueUnscored>& out)
{
    out.clear();
    std::lock_guard<std::mutex> db(dbMutex_);
    std::string error;
    std::vector<DbRow> rows;
    if (!ensure_ready(error) ||
        !database_.query("SELECT DISTINCT r.lobby_id, r.map_number, r.map, r.rounds_a, r.rounds_b, r.winner_side,"
                         " r.forfeit, r.played_at, s.formed_at"
                         " FROM league_results r"
                         " JOIN league_lobby_sides s ON s.lobby_id = r.lobby_id AND s.map_number = r.map_number"
                         " LEFT JOIN league_scores c ON c.lobby_id = s.lobby_id AND c.map_number = s.map_number"
                         " AND c.team_id = s.team_id"
                         " WHERE s.team_id <> 0 AND s.formed_at >= ? AND c.lobby_id IS NULL"
                         " ORDER BY s.formed_at, r.lobby_id, r.map_number LIMIT ?",
                         {from, static_cast<long long>(limit)}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() < 9 || !row.columns[0]) {
            return false;
        }
        LeagueUnscored one;
        one.result.lobbyId = *row.columns[0];
        one.result.mapNumber = static_cast<int>(cell_ll(row.columns[1]));
        one.result.map = row.columns[2].value_or(std::string());
        one.result.rounds[0] = static_cast<int>(cell_ll(row.columns[3]));
        one.result.rounds[1] = static_cast<int>(cell_ll(row.columns[4]));
        one.result.winnerSide = static_cast<int>(cell_ll(row.columns[5]));
        one.result.forfeit = cell_ll(row.columns[6]) != 0;
        one.result.playedAt = cell_ll(row.columns[7]);
        one.formedAt = cell_ll(row.columns[8]);
        out.push_back(std::move(one));
    }
    return true;
}

// Saved results of lobbies formed in [from, to) that a team side has no score
// row for yet.
bool LeagueRecord::unscored_count(long long from, long long to, int& countOut)
{
    countOut = 0;
    std::lock_guard<std::mutex> db(dbMutex_);
    std::string error;
    std::vector<DbRow> rows;
    if (!ensure_ready(error) ||
        !database_.query("SELECT COUNT(*) FROM league_results r"
                         " JOIN league_lobby_sides s ON s.lobby_id = r.lobby_id AND s.map_number = r.map_number"
                         " LEFT JOIN league_scores c ON c.lobby_id = s.lobby_id AND c.map_number = s.map_number"
                         " AND c.team_id = s.team_id"
                         " WHERE s.team_id <> 0 AND s.formed_at >= ? AND s.formed_at < ? AND c.lobby_id IS NULL",
                         {from, to}, rows) ||
        rows.empty() || rows[0].columns.empty()) {
        return false;
    }
    countOut = static_cast<int>(cell_ll(rows[0].columns[0]));
    return true;
}

// Team sides of lobbies formed at or after `since` with no result that did not
// end unplayed.
bool LeagueRecord::unfinished(long long since, std::vector<LeagueOpenLobby>& out)
{
    out.clear();
    std::lock_guard<std::mutex> db(dbMutex_);
    std::string error;
    std::vector<DbRow> rows;
    // With the other side of the lobby: only a lobby against the same five
    // can change how a later match counts.
    if (!ensure_ready(error) ||
        !database_.query("SELECT s.team_id, s.formed_at, s.lobby_id, o.one_party, o.players"
                         " FROM league_lobby_sides s"
                         " JOIN league_lobby_sides o ON o.lobby_id = s.lobby_id AND o.map_number = s.map_number"
                         " AND o.side <> s.side"
                         " LEFT JOIN league_results r ON r.lobby_id = s.lobby_id AND r.map_number = s.map_number"
                         " LEFT JOIN league_lobby_ends e ON e.lobby_id = s.lobby_id"
                         " WHERE s.team_id <> 0 AND s.formed_at >= ? AND r.lobby_id IS NULL AND e.lobby_id IS NULL",
                         {since}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() < 5 || !row.columns[2]) {
            return false;
        }
        LeagueOpenLobby one;
        one.teamId = cell_ull(row.columns[0]);
        one.formedAt = cell_ll(row.columns[1]);
        one.lobbyId = *row.columns[2];
        one.opponentFive = cell_ll(row.columns[3]) != 0;
        for (const std::string& seat : split(row.columns[4].value_or(std::string()), ',')) {
            const std::vector<std::string> parts = split(seat, ':');
            if (!parts.empty() && !parts[0].empty()) {
                one.opponentPlayers.push_back(std::strtoull(parts[0].c_str(), nullptr, 10));
            }
        }
        out.push_back(std::move(one));
    }
    return true;
}

// Score rows of one team season, for one team or (0) all, oldest lobby first.
bool LeagueRecord::scores(unsigned long long seasonId, unsigned long long teamId,
                          std::vector<league_points::ScoreRow>& out)
{
    out.clear();
    std::lock_guard<std::mutex> db(dbMutex_);
    std::string error;
    std::vector<DbRow> rows;
    std::vector<DbValue> params{seasonId};
    if (teamId != 0) {
        params.emplace_back(teamId);
    }
    if (!ensure_ready(error) ||
        !database_.query(std::string("SELECT lobby_id, map_number, team_id, team_season_id, side, formed_at, played_at,"
                                     " map, opponent_team_id, opponent_five, opponent_players, result, points,"
                                     " rounds_for, rounds_against, round_diff, scored, reason, scored_at, removed_at"
                                     " FROM league_scores WHERE team_season_id = ?") +
                             (teamId != 0 ? " AND team_id = ?" : "") +
                             " ORDER BY formed_at, lobby_id, map_number, team_id",
                         params, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() < 20 || !row.columns[0]) {
            return false;
        }
        league_points::ScoreRow one;
        one.lobbyId = *row.columns[0];
        one.mapNumber = static_cast<int>(cell_ll(row.columns[1]));
        one.teamId = cell_ull(row.columns[2]);
        one.seasonId = cell_ull(row.columns[3]);
        one.side = static_cast<int>(cell_ll(row.columns[4]));
        one.formedAt = cell_ll(row.columns[5]);
        one.playedAt = cell_ll(row.columns[6]);
        one.map = row.columns[7].value_or(std::string());
        one.opponentTeamId = cell_ull(row.columns[8]);
        one.opponentFive = cell_ll(row.columns[9]) != 0;
        for (const std::string& id : split(row.columns[10].value_or(std::string()), ',')) {
            if (!id.empty()) {
                one.opponentPlayers.push_back(std::strtoull(id.c_str(), nullptr, 10));
            }
        }
        one.result = row.columns[11].value_or(std::string());
        one.points = static_cast<int>(cell_ll(row.columns[12]));
        one.roundsFor = static_cast<int>(cell_ll(row.columns[13]));
        one.roundsAgainst = static_cast<int>(cell_ll(row.columns[14]));
        one.roundDiff = static_cast<int>(cell_ll(row.columns[15]));
        one.scored = cell_ll(row.columns[16]) != 0;
        one.reason = row.columns[17].value_or(std::string());
        one.scoredAt = cell_ll(row.columns[18]);
        one.removedAt = cell_ll(row.columns[19]);
        out.push_back(std::move(one));
    }
    return true;
}

// Stores the rows in one statement. A row already stored stays exactly as it
// was.
bool LeagueRecord::store_scores(const std::vector<league_points::ScoreRow>& rows)
{
    if (rows.empty()) {
        return true;
    }
    std::lock_guard<std::mutex> db(dbMutex_);
    std::string error;
    if (!ensure_ready(error)) {
        return false;
    }
    std::string values;
    std::vector<DbValue> params;
    for (const league_points::ScoreRow& row : rows) {
        values += values.empty() ? "(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)" : ",(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)";
        std::string players;
        for (const unsigned long long id : row.opponentPlayers) {
            if (players.size() + 21 < 255) {
                players += (players.empty() ? "" : ",") + std::to_string(id);
            }
        }
        params.emplace_back(row.lobbyId);
        params.emplace_back(static_cast<long long>(row.mapNumber));
        params.emplace_back(row.teamId);
        params.emplace_back(row.seasonId);
        params.emplace_back(static_cast<long long>(row.side));
        params.emplace_back(row.formedAt);
        params.emplace_back(row.playedAt);
        params.emplace_back(row.map.substr(0, 64));
        params.emplace_back(row.opponentTeamId);
        params.emplace_back(static_cast<long long>(row.opponentFive ? 1 : 0));
        params.emplace_back(players);
        params.emplace_back(row.result);
        params.emplace_back(static_cast<long long>(row.points));
        params.emplace_back(static_cast<long long>(row.roundsFor));
        params.emplace_back(static_cast<long long>(row.roundsAgainst));
        params.emplace_back(static_cast<long long>(row.roundDiff));
        params.emplace_back(static_cast<long long>(row.scored ? 1 : 0));
        params.emplace_back(row.reason);
        params.emplace_back(row.scoredAt);
    }
    // Scored before (two hosts, or an answer lost on the way): the first row stays.
    return database_.execute("INSERT INTO league_scores (lobby_id, map_number, team_id, team_season_id, side, formed_at,"
                             " played_at, map, opponent_team_id, opponent_five, opponent_players, result, points,"
                             " rounds_for, rounds_against, round_diff, scored, reason, scored_at) VALUES " +
                                 values + " ON DUPLICATE KEY UPDATE lobby_id = VALUES(lobby_id)",
                             params);
}

// Saves the open matches to disk.
bool LeagueRecord::write_file(const std::vector<Entry>& entries)
{
    json::Value list = json::Value::array();
    for (const Entry& entry : entries) {
        if (entry.isEnd) {
            continue;  // not kept in the file: an older host would read it as a lobby
        }
        json::Value one = json::Value::object();
        one.set("result", entry.isResult);
        if (entry.isResult) {
            const LeagueResult& r = entry.result;
            one.set("lobbyId", r.lobbyId);
            one.set("mapNumber", r.mapNumber);
            one.set("map", r.map);
            one.set("roundsA", r.rounds[0]);
            one.set("roundsB", r.rounds[1]);
            one.set("winnerSide", r.winnerSide);
            one.set("forfeit", r.forfeit);
            one.set("playedAt", r.playedAt);
            json::Value left = json::Value::array();
            for (const unsigned long long id : r.left) {
                left.push_back(std::to_string(id));
            }
            one.set("left", std::move(left));
        } else {
            one.set("lobbyId", entry.lobby.lobbyId);
            one.set("mapNumber", entry.lobby.mapNumber);
            one.set("formedAt", entry.lobby.formedAt);
            json::Value sides = json::Value::array();
            for (const auto& side : entry.lobby.sides) {
                json::Value seats = json::Value::array();
                for (const LeagueSeat& seat : side) {
                    json::Value s = json::Value::object();
                    s.set("id", std::to_string(seat.steamId));
                    s.set("party", seat.party);
                    seats.push_back(std::move(s));
                }
                sides.push_back(std::move(seats));
            }
            one.set("sides", std::move(sides));
        }
        list.push_back(std::move(one));
    }
    // A new name first, then put in place, so a half written file never
    // replaces a good one.
    std::filesystem::path fresh = waitingFile_;
    fresh += ".new";
    {
        std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
        out << list.serialize();
        out.flush();
        if (!out) {
            return false;
        }
    }
    std::error_code error;
    std::filesystem::rename(fresh, waitingFile_, error);
    return !error;
}

// Reads them back. A damaged file is kept beside it and said, never thrown away.
void LeagueRecord::read_file()
{
    std::filesystem::path file;
    {
        std::lock_guard<std::mutex> db(dbMutex_);
        file = waitingFile_;
    }
    std::string text;
    {
        std::ifstream in(file, std::ios::binary);
        if (!in) {
            return;
        }
        text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    std::string parseError;
    const json::Value list = json::parse(text, parseError);
    if (!parseError.empty() || !list.is_array()) {
        // Never thrown away: kept beside it under another name, and said.
        std::filesystem::path damaged = file;
        damaged += ".damaged-" + std::to_string(now_seconds());
        std::error_code error;
        std::filesystem::rename(file, damaged, error);
        log("WARNING: " + file.filename().string() + " could not be read and was kept as " +
            damaged.filename().string() + ".");
        return;
    }
    int added = 0;
    for (const json::Value& one : list.items()) {
        Entry entry;
        entry.isResult = one["result"].as_bool(false);
        const std::string lobbyId = one["lobbyId"].as_string();
        const int mapNumber = static_cast<int>(one["mapNumber"].as_integer(0));
        if (lobbyId.empty()) {
            continue;
        }
        entry.key = (entry.isResult ? "R" : "L") + lobbyId + "#" + std::to_string(mapNumber);
        if (entry.isResult) {
            LeagueResult& r = entry.result;
            r.lobbyId = lobbyId;
            r.mapNumber = mapNumber;
            r.map = one["map"].as_string();
            r.rounds[0] = static_cast<int>(one["roundsA"].as_integer(0));
            r.rounds[1] = static_cast<int>(one["roundsB"].as_integer(0));
            r.winnerSide = static_cast<int>(one["winnerSide"].as_integer(-1));
            r.forfeit = one["forfeit"].as_bool(false);
            r.playedAt = one["playedAt"].as_integer(0);
            for (const json::Value& id : one["left"].items()) {
                r.left.push_back(id_from(id));
            }
        } else {
            entry.lobby.lobbyId = lobbyId;
            entry.lobby.mapNumber = mapNumber;
            entry.lobby.formedAt = one["formedAt"].as_integer(0);
            for (std::size_t s = 0; s < 2; ++s) {
                for (const json::Value& seat : one["sides"][s].items()) {
                    entry.lobby.sides[s].push_back(LeagueSeat{id_from(seat["id"]), seat["party"].as_string()});
                }
            }
        }
        added += add_entry(std::move(entry)) ? 1 : 0;
    }
    if (added > 0) {
        log(std::to_string(added) + " match record(s) for the league were still waiting from the last run.");
    }
}

}  // namespace cs
