#include "csgo_project/cheat_refunds.hpp"

#include "csgo_project/season.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <map>
#include <set>

// See cheat_refunds.hpp for what this does and why.

namespace cs {

namespace {

constexpr int kBansPerPass = 10;
constexpr long long kNoticeDays = 30;

long long cell_ll(const std::optional<std::string>& cell)
{
    return cell ? std::strtoll(cell->c_str(), nullptr, 10) : 0;
}

unsigned long long cell_ull(const std::optional<std::string>& cell)
{
    return cell ? std::strtoull(cell->c_str(), nullptr, 10) : 0ULL;
}

std::string cell_text(const std::optional<std::string>& cell)
{
    return cell ? *cell : std::string();
}

std::string lower(std::string text)
{
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

// Cuts to at most `bytes` bytes without splitting a UTF-8 character.
std::string cut(const std::string& text, std::size_t bytes)
{
    if (text.size() <= bytes) {
        return text;
    }
    std::size_t end = bytes;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) {
        --end;
    }
    return text.substr(0, end);
}

// Writes a text so it is safe inside JSON.
std::string json_text(const std::string& text)
{
    std::string out = "\"";
    for (const char c : text) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                out += ' ';
            } else {
                out += c;
            }
        }
    }
    out += '"';
    return out;
}

bool ensure_tables(DatabaseManager& database, std::string& errorOut)
{
    static const char* const kTables[] = {
        // One row per ban looked at. status: done (rating moved), reversed
        // (the ban was lifted and every change undone), not_cheating (a ban
        // for something else, never looked at again).
        "CREATE TABLE IF NOT EXISTS cheat_refund_runs ("
        " ban_id BIGINT UNSIGNED NOT NULL,"
        " cheater_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
        " status VARCHAR(16) NOT NULL DEFAULT 'done',"
        " players INT NOT NULL DEFAULT 0,"
        " done_at BIGINT NOT NULL DEFAULT 0,"
        " reversed_at BIGINT NOT NULL DEFAULT 0,"
        " PRIMARY KEY (ban_id),"
        " KEY ix_cheat_refund_runs_status (status)"
        ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
        // One row per player per map changed. kind: given (lost to the
        // cheater, got it back) or taken (won in a party with the cheater,
        // lost it). amount is what was added to the rating (negative when taken).
        "CREATE TABLE IF NOT EXISTS cheat_refund_lines ("
        " ban_id BIGINT UNSIGNED NOT NULL,"
        " match_id VARCHAR(190) NOT NULL,"
        " steam_id BIGINT UNSIGNED NOT NULL,"
        " cheater_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
        " amount INT NOT NULL DEFAULT 0,"
        " mode VARCHAR(16) NOT NULL DEFAULT 'competitive',"
        " kind VARCHAR(8) NOT NULL DEFAULT 'given',"
        " map_name VARCHAR(64) NOT NULL DEFAULT '',"
        " played_at BIGINT NOT NULL DEFAULT 0,"
        " created_at BIGINT NOT NULL DEFAULT 0,"
        " reversed_at BIGINT NOT NULL DEFAULT 0,"
        " PRIMARY KEY (ban_id, match_id, steam_id),"
        " KEY ix_cheat_refund_lines_player (steam_id, created_at)"
        ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
        // Who queued together, per lobby (the lobby id is the start of
        // elo_history.match_id, before "#m"). Written when the lobby forms.
        "CREATE TABLE IF NOT EXISTS match_parties ("
        " match_id VARCHAR(190) NOT NULL,"
        " steam_id BIGINT UNSIGNED NOT NULL,"
        " party_key VARCHAR(64) NOT NULL DEFAULT '',"
        " created_at BIGINT NOT NULL DEFAULT 0,"
        " PRIMARY KEY (match_id, steam_id),"
        " KEY ix_match_parties_time (created_at),"
        " KEY ix_match_parties_player (steam_id, created_at)"
        ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
    };
    for (const char* sql : kTables) {
        if (!database.execute(sql)) {
            errorOut = database.last_error();
            return false;
        }
    }
    return true;
}

long long season_start(DatabaseManager& database, long long now)
{
    // An admin can stretch a season; the stored window wins over the calendar.
    std::vector<DbRow> rows;
    if (database.query("SELECT starts_at FROM shop_seasons WHERE starts_at <= ? AND ends_at > ?"
                       " ORDER BY season_number DESC LIMIT 1",
                       {now, now}, rows) &&
        !rows.empty() && !rows.front().columns.empty() && rows.front().columns[0]) {
        return cell_ll(rows.front().columns[0]);
    }
    return static_cast<long long>(season_for(static_cast<std::time_t>(now)).startsAt);
}

std::string shown_name(DatabaseManager& database, unsigned long long steamId)
{
    std::vector<DbRow> rows;
    if (database.query("SELECT COALESCE(NULLIF(display_name, ''), persona_name) FROM players WHERE steam_id = ?",
                       {steamId}, rows) &&
        !rows.empty() && !rows.front().columns.empty()) {
        const std::string name = cell_text(rows.front().columns[0]);
        if (!name.empty()) {
            return name;
        }
    }
    return "a player";
}

void notify(DatabaseManager& database, unsigned long long steamId, const std::string& title,
            const std::string& detail, long long now)
{
    // The same table every other host notice goes in; the push service sends
    // it on to the player's phone (kind rating_adjusted, "match" switch).
    database.execute("INSERT INTO team_notifications (steam_id, kind, title, detail, payload, created_at)"
                     " VALUES (?,?,?,?,?,?)",
                     {steamId, std::string("rating_adjusted"), cut(title, 120), cut(detail, 240), std::string("{}"),
                      now});
}

std::string signed_number(long long value)
{
    return (value > 0 ? "+" : "") + std::to_string(value);
}

struct Line {
    std::string matchId;
    unsigned long long steamId = 0;
    long long amount = 0;  // added to the rating
    std::string mode;
    std::string kind;      // given | taken
    std::string mapName;
    long long playedAt = 0;
};

// Works out every change one cheater's ban makes, without changing anything.
bool plan_lines(DatabaseManager& database, unsigned long long cheater, long long since, std::vector<Line>& linesOut,
                std::string& errorOut)
{
    linesOut.clear();
    std::vector<DbRow> maps;
    if (!database.query("SELECT match_id, rounds_won, rounds_lost, mode, timestamp, map_name FROM elo_history"
                        " WHERE steam_id = ? AND timestamp >= ? AND mode IN ('competitive', 'wingman')",
                        {cheater, since}, maps)) {
        errorOut = database.last_error();
        return false;
    }
    for (const DbRow& map : maps) {
        if (map.columns.size() < 6 || !map.columns[0]) {
            continue;
        }
        const std::string matchId = *map.columns[0];
        const long long won = cell_ll(map.columns[1]);
        const long long lost = cell_ll(map.columns[2]);
        const std::string mode = cell_text(map.columns[3]) == "wingman" ? "wingman" : "competitive";
        const long long playedAt = cell_ll(map.columns[4]);
        const std::string mapName = cell_text(map.columns[5]);

        // Who queued with whom in this lobby (empty for maps from before
        // parties were written down).
        std::map<unsigned long long, std::string> partyOf;
        std::vector<DbRow> parties;
        const std::string lobbyId = matchId.substr(0, matchId.find("#m"));
        if (database.query("SELECT steam_id, party_key FROM match_parties WHERE match_id = ?", {lobbyId}, parties)) {
            for (const DbRow& row : parties) {
                if (row.columns.size() >= 2) {
                    partyOf[cell_ull(row.columns[0])] = cell_text(row.columns[1]);
                }
            }
        }
        const auto cheaterParty = partyOf.find(cheater);
        const std::string theirParty = cheaterParty == partyOf.end() ? std::string() : cheaterParty->second;

        std::vector<DbRow> others;
        if (!database.query("SELECT steam_id, rounds_won, rounds_lost, elo_delta FROM elo_history"
                            " WHERE match_id = ? AND steam_id <> ?",
                            {matchId, cheater}, others)) {
            errorOut = database.last_error();
            return false;
        }
        for (const DbRow& other : others) {
            if (other.columns.size() < 4) {
                continue;
            }
            const unsigned long long steamId = cell_ull(other.columns[0]);
            const long long otherWon = cell_ll(other.columns[1]);
            const long long otherLost = cell_ll(other.columns[2]);
            const long long delta = cell_ll(other.columns[3]);
            if (steamId == 0 || delta == 0) {
                continue;
            }
            const bool draw = won == lost;
            const bool opponent = !draw && otherWon == lost && otherLost == won;
            const auto party = partyOf.find(steamId);
            const bool partyMate = !theirParty.empty() && party != partyOf.end() && party->second == theirParty;
            const bool teammate = partyMate || (!draw && otherWon == won && otherLost == lost);

            Line line;
            line.matchId = matchId;
            line.steamId = steamId;
            line.mode = mode;
            line.mapName = mapName;
            line.playedAt = playedAt;
            if (opponent && delta < 0) {
                line.kind = "given";
                line.amount = -delta;
            } else if (teammate && partyMate && delta > 0) {
                line.kind = "taken";
                line.amount = -delta;
            } else {
                continue;
            }
            linesOut.push_back(line);
        }
    }
    return true;
}

// Applies one cheater's ban: every line in one transaction, then the notices.
bool apply_ban(DatabaseManager& database, unsigned long long banId, unsigned long long cheater, long long since,
               long long now, const std::function<void(const std::string&)>& log, std::string& errorOut)
{
    std::vector<Line> lines;
    if (!plan_lines(database, cheater, since, lines, errorOut)) {
        return false;
    }
    const std::string cheaterName = shown_name(database, cheater);
    const std::string reason = cut("Automatic: " + cheaterName + " was banned for cheating", 255);

    if (!database.begin_transaction()) {
        errorOut = database.last_error();
        return false;
    }
    const auto fail = [&]() {
        errorOut = database.last_error();
        database.rollback();
        return false;
    };

    // Another host thread may have got here first.
    std::vector<DbRow> rows;
    if (!database.query("SELECT status FROM cheat_refund_runs WHERE ban_id = ? FOR UPDATE", {banId}, rows)) {
        return fail();
    }
    if (!rows.empty()) {
        database.rollback();
        return true;
    }

    std::map<unsigned long long, long long> totalGiven;
    std::map<unsigned long long, long long> totalTaken;
    int changed = 0;
    for (const Line& line : lines) {
        // A map a moderator already gave back by hand is left alone.
        rows.clear();
        if (!database.query("SELECT amount FROM elo_refunds WHERE match_id = ? AND steam_id = ? FOR UPDATE",
                            {line.matchId, line.steamId}, rows)) {
            return fail();
        }
        if (!rows.empty()) {
            continue;
        }
        // Always one of these two fixed names.
        const std::string table = line.mode == "wingman" ? "player_elo_wingman" : "player_elo";
        rows.clear();
        if (!database.query("SELECT skill_rating FROM " + table + " WHERE steam_id = ? FOR UPDATE", {line.steamId},
                            rows)) {
            return fail();
        }
        if (rows.empty() || rows.front().columns.empty() || !rows.front().columns[0]) {
            continue;  // no rating of that kind any more
        }
        const long long before = cell_ll(rows.front().columns[0]);
        const long long after = std::max<long long>(0, before + line.amount);
        const long long moved = after - before;
        if (moved == 0) {
            continue;
        }
        // Added to what the rating is now, so a map scored a moment ago is
        // never undone by this.
        if (!database.execute("UPDATE " + table + " SET skill_rating = GREATEST(skill_rating + ?, 0), last_updated = ?"
                              " WHERE steam_id = ?",
                              {moved, now, line.steamId}) ||
            !database.execute("INSERT INTO elo_refunds (match_id, steam_id, amount, mode, given_by, reason,"
                              " rating_before, rating_after, created_at) VALUES (?,?,?,?,0,?,?,?,?)",
                              {line.matchId, line.steamId, moved, line.mode, reason, before, after, now}) ||
            !database.execute("INSERT INTO cheat_refund_lines (ban_id, match_id, steam_id, cheater_id, amount, mode,"
                              " kind, map_name, played_at, created_at) VALUES (?,?,?,?,?,?,?,?,?,?)",
                              {banId, line.matchId, line.steamId, cheater, moved, line.mode, line.kind,
                               cut(line.mapName, 64), line.playedAt, now})) {
            return fail();
        }
        (line.kind == "given" ? totalGiven : totalTaken)[line.steamId] += moved;
        ++changed;
    }
    std::set<unsigned long long> players;
    for (const auto& entry : totalGiven) {
        players.insert(entry.first);
    }
    for (const auto& entry : totalTaken) {
        players.insert(entry.first);
    }
    if (!database.execute("INSERT INTO cheat_refund_runs (ban_id, cheater_id, status, players, done_at)"
                          " VALUES (?,?,'done',?,?)",
                          {banId, cheater, static_cast<long long>(players.size()), now})) {
        return fail();
    }
    if (!database.commit()) {
        errorOut = database.last_error();
        return false;
    }

    for (const auto& entry : totalGiven) {
        notify(database, entry.first, "Rating given back",
               signed_number(entry.second) + " rating: " + cheaterName +
                   " was banned for cheating, so the rating you lost to them this season is back.",
               now);
    }
    for (const auto& entry : totalTaken) {
        notify(database, entry.first, "Rating taken back",
               signed_number(entry.second) + " rating: you queued with " + cheaterName +
                   ", who was banned for cheating, so the rating you won with them this season was taken back.",
               now);
    }
    if (log) {
        log("cheater bans: " + cheaterName + " (" + std::to_string(cheater) + ", ban " + std::to_string(banId) +
            ") - rating changed for " + std::to_string(players.size()) + " player(s) on " + std::to_string(changed) +
            " map row(s).");
    }
    return true;
}

// Undoes one lifted ban: every line it made, then the notices.
bool reverse_ban(DatabaseManager& database, unsigned long long banId, unsigned long long cheater, long long now,
                 const std::function<void(const std::string&)>& log, std::string& errorOut)
{
    if (!database.begin_transaction()) {
        errorOut = database.last_error();
        return false;
    }
    const auto fail = [&]() {
        errorOut = database.last_error();
        database.rollback();
        return false;
    };
    std::vector<DbRow> rows;
    if (!database.query("SELECT status FROM cheat_refund_runs WHERE ban_id = ? FOR UPDATE", {banId}, rows)) {
        return fail();
    }
    if (rows.empty() || rows.front().columns.empty() || cell_text(rows.front().columns[0]) != "done") {
        database.rollback();
        return true;
    }
    std::vector<DbRow> lines;
    if (!database.query("SELECT match_id, steam_id, amount, mode FROM cheat_refund_lines"
                        " WHERE ban_id = ? AND reversed_at = 0 FOR UPDATE",
                        {banId}, lines)) {
        return fail();
    }
    std::map<unsigned long long, long long> totals;
    for (const DbRow& line : lines) {
        if (line.columns.size() < 4 || !line.columns[0]) {
            continue;
        }
        const std::string matchId = *line.columns[0];
        const unsigned long long steamId = cell_ull(line.columns[1]);
        const long long amount = cell_ll(line.columns[2]);
        const std::string table = cell_text(line.columns[3]) == "wingman" ? "player_elo_wingman" : "player_elo";
        if (!database.execute("UPDATE " + table + " SET skill_rating = GREATEST(skill_rating - ?, 0), last_updated = ?"
                              " WHERE steam_id = ?",
                              {amount, now, steamId}) ||
            !database.execute("DELETE FROM elo_refunds WHERE match_id = ? AND steam_id = ? AND given_by = 0",
                              {matchId, steamId}) ||
            !database.execute("UPDATE cheat_refund_lines SET reversed_at = ? WHERE ban_id = ? AND match_id = ?"
                              " AND steam_id = ?",
                              {now, banId, matchId, steamId})) {
            return fail();
        }
        totals[steamId] -= amount;
    }
    if (!database.execute("UPDATE cheat_refund_runs SET status = 'reversed', reversed_at = ? WHERE ban_id = ?",
                          {now, banId})) {
        return fail();
    }
    if (!database.commit()) {
        errorOut = database.last_error();
        return false;
    }
    const std::string cheaterName = shown_name(database, cheater);
    for (const auto& entry : totals) {
        if (entry.second == 0) {
            continue;
        }
        notify(database, entry.first, "Rating change undone",
               signed_number(entry.second) + " rating: the ban on " + cheaterName +
                   " was lifted, so the rating change from their ban was undone.",
               now);
    }
    if (log) {
        log("cheater bans: the ban on " + cheaterName + " (ban " + std::to_string(banId) +
            ") was lifted - rating changes undone for " + std::to_string(totals.size()) + " player(s).");
    }
    return true;
}

}  // namespace

bool is_cheating_ban_reason(const std::string& reasonIn)
{
    const std::string reason = lower(reasonIn);
    // A ban to protect a hacked account is not a cheating ban.
    if (reason.find("hacked account") != std::string::npos || reason.find("account was hacked") != std::string::npos ||
        reason.find("compromised") != std::string::npos) {
        return false;
    }
    static const char* const kWords[] = {
        "cheat", "hack", "aimbot", "aim bot", "aim-bot", "aimlock", "wallhack", "walls", "wall hack",
        "esp", "triggerbot", "trigger bot", "spinbot", "spin bot", "anti-cheat", "anticheat",
        "injector", "dma", "radar hack", "bhop script", "external assistance", "case watch",
    };
    for (const char* word : kWords) {
        const std::string needle = word;
        std::size_t at = reason.find(needle);
        while (at != std::string::npos) {
            // Whole words only for the short ones ("esp" must not match
            // "respect", "dma" not "admin").
            const bool shortWord = needle.size() <= 4;
            const bool startOk = at == 0 || !std::isalnum(static_cast<unsigned char>(reason[at - 1]));
            const std::size_t endAt = at + needle.size();
            const bool endOk = endAt >= reason.size() || !std::isalnum(static_cast<unsigned char>(reason[endAt]));
            if (!shortWord || (startOk && endOk)) {
                return true;
            }
            at = reason.find(needle, at + 1);
        }
    }
    return false;
}

// One pass: gives rating back for cheating bans not looked at yet, and undoes it
// for bans staff have lifted since. Never throws. Writes what it did through
// `log`.
bool cheat_refunds_pass(DatabaseManager& database, const std::function<void(const std::string&)>& log,
                        std::string& errorOut)
{
    errorOut.clear();
    static bool tablesReady = false;
    if (!tablesReady) {
        if (!ensure_tables(database, errorOut)) {
            return false;
        }
        // 23 Dec 2026: for "Queued with a member" on the staff page, which read the
        // whole table. Not having it is only slower, so a failure is not a problem.
        // Here and not in ensure_tables: a forming lobby must never wait for it.
        database.execute("ALTER TABLE match_parties ADD KEY IF NOT EXISTS ix_match_parties_player (steam_id, created_at)");
        tablesReady = true;
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    const long long since = season_start(database, now);

    std::vector<DbRow> bans;
    if (!database.query("SELECT b.ban_id, b.steam_id, b.reason, COALESCE(a.entry_id, 0)"
                        " FROM player_bans b"
                        " LEFT JOIN cheat_refund_runs r ON r.ban_id = b.ban_id"
                        " LEFT JOIN watch_staff_list a ON a.ban_id = b.ban_id"
                        " WHERE r.ban_id IS NULL AND b.lifted_at = 0 AND (b.expires_at = 0 OR b.expires_at > ?)"
                        " AND b.scope IN ('all', 'matchmaking')"
                        " ORDER BY b.ban_id LIMIT " + std::to_string(kBansPerPass),
                        {now}, bans) &&
        !database.query("SELECT b.ban_id, b.steam_id, b.reason, 0"
                        " FROM player_bans b LEFT JOIN cheat_refund_runs r ON r.ban_id = b.ban_id"
                        " WHERE r.ban_id IS NULL AND b.lifted_at = 0 AND (b.expires_at = 0 OR b.expires_at > ?)"
                        " AND b.scope IN ('all', 'matchmaking')"
                        " ORDER BY b.ban_id LIMIT " + std::to_string(kBansPerPass),
                        {now}, bans)) {
        errorOut = database.last_error();
        return false;
    }
    for (const DbRow& ban : bans) {
        if (ban.columns.size() < 4) {
            continue;
        }
        const unsigned long long banId = cell_ull(ban.columns[0]);
        const unsigned long long cheater = cell_ull(ban.columns[1]);
        const bool cheating = cell_ull(ban.columns[3]) != 0 || is_cheating_ban_reason(cell_text(ban.columns[2]));
        if (banId == 0) {
            continue;
        }
        if (!cheating || cheater == 0) {
            database.execute("INSERT IGNORE INTO cheat_refund_runs (ban_id, cheater_id, status, done_at)"
                             " VALUES (?,?,'not_cheating',?)",
                             {banId, cheater, now});
            continue;
        }
        std::string error;
        if (!apply_ban(database, banId, cheater, since, now, log, error) && log) {
            log("cheater bans: ban " + std::to_string(banId) + " could not be applied yet: " + error);
        }
    }

    // 2. Bans staff have lifted since (lifted_by set; a ban that simply ran
    //    out keeps lifted_by 0 and is not a false alarm).
    std::vector<DbRow> lifted;
    if (!database.query("SELECT r.ban_id, r.cheater_id FROM cheat_refund_runs r"
                        " JOIN player_bans b ON b.ban_id = r.ban_id"
                        " WHERE r.status = 'done' AND b.lifted_at > 0 AND b.lifted_by > 0 LIMIT 20",
                        {}, lifted)) {
        errorOut = database.last_error();
        return false;
    }
    for (const DbRow& row : lifted) {
        if (row.columns.size() < 2) {
            continue;
        }
        std::string error;
        if (!reverse_ban(database, cell_ull(row.columns[0]), cell_ull(row.columns[1]), now, log, error) && log) {
            log("cheater bans: a lifted ban could not be undone yet: " + error);
        }
    }
    return true;
}

// Who was in a party in a lobby that just formed, for the rule above. `players`
// is each player's Steam id with their party id (players who queued alone are
// left out).
bool cheat_refunds_record_parties(DatabaseManager& database, const std::string& lobbyId,
                                  const std::vector<std::pair<unsigned long long, std::string>>& players,
                                  std::string& errorOut)
{
    errorOut.clear();
    if (lobbyId.empty() || lobbyId.size() > 190 || players.empty()) {
        return true;
    }
    static bool tablesReady = false;
    if (!tablesReady) {
        if (!ensure_tables(database, errorOut)) {
            return false;
        }
        tablesReady = true;
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    for (const auto& player : players) {
        if (player.first == 0 || player.second.empty()) {
            continue;
        }
        if (!database.execute("INSERT IGNORE INTO match_parties (match_id, steam_id, party_key, created_at)"
                              " VALUES (?,?,?,?)",
                              {lobbyId, player.first, cut(player.second, 64), now})) {
            errorOut = database.last_error();
            return false;
        }
    }
    return true;
}

// The player's own recent rating changes from cheater bans, newest first, as
// JSON for the launcher: {"ok":true,"notices":[{...}]}. At most 20, from the
// last 30 days.
std::string cheat_refunds_notices_json(DatabaseManager& database, unsigned long long steamId)
{
    if (steamId == 0) {
        return "{\"ok\":false,\"error\":\"A steamId query parameter is required.\"}";
    }
    std::vector<DbRow> rows;
    const long long since = static_cast<long long>(std::time(nullptr)) - kNoticeDays * 86400;
    // No table yet = nothing has ever happened: an empty list, not an error.
    if (!database.query("SELECT l.ban_id, l.kind, SUM(l.amount), MAX(l.created_at), MAX(l.reversed_at), COUNT(*),"
                        " COALESCE(NULLIF(p.display_name, ''), p.persona_name, '')"
                        " FROM cheat_refund_lines l LEFT JOIN players p ON p.steam_id = l.cheater_id"
                        " WHERE l.steam_id = ? AND l.created_at >= ?"
                        " GROUP BY l.ban_id, l.kind, p.display_name, p.persona_name"
                        " ORDER BY MAX(l.created_at) DESC LIMIT 20",
                        {steamId, since}, rows)) {
        return "{\"ok\":true,\"notices\":[]}";
    }
    std::string out = "{\"ok\":true,\"notices\":[";
    bool first = true;
    for (const DbRow& row : rows) {
        if (row.columns.size() < 7) {
            continue;
        }
        if (!first) {
            out += ',';
        }
        first = false;
        out += "{\"id\":" + json_text("cheatban-" + cell_text(row.columns[0]) + "-" + cell_text(row.columns[1])) +
               ",\"kind\":" + json_text(cell_text(row.columns[1])) +
               ",\"amount\":" + std::to_string(cell_ll(row.columns[2])) +
               ",\"at\":" + std::to_string(cell_ll(row.columns[3])) +
               ",\"undone\":" + std::string(cell_ll(row.columns[4]) > 0 ? "true" : "false") +
               ",\"maps\":" + std::to_string(cell_ll(row.columns[5])) +
               ",\"cheater\":" + json_text(cell_text(row.columns[6])) + "}";
    }
    out += "]}";
    return out;
}

}  // namespace cs
