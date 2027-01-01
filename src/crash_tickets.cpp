#include "csgo_project/crash_tickets.hpp"

#include "csgo_project/database_manager.hpp"
#include "csgo_project/json.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <vector>

// Crash tickets (22 Dec 2026). See crash_tickets.hpp.

namespace cs::crash_tickets {
namespace {

std::atomic<bool> tablesReady{false};

// One row per press of the launcher's "Open a ticket for me" button.
// status: new (the bot has not handled it), posted, not_in_server, failed.
const char* const kTable =
    "CREATE TABLE IF NOT EXISTS crash_tickets ("
    " ticket_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " crashed_at BIGINT NOT NULL DEFAULT 0,"
    " place VARCHAR(200) NOT NULL DEFAULT '',"
    " code VARCHAR(200) NOT NULL DEFAULT '',"
    " reason VARCHAR(300) NOT NULL DEFAULT '',"
    " launcher_version VARCHAR(32) NOT NULL DEFAULT '',"
    " game_version VARCHAR(32) NOT NULL DEFAULT '',"
    " dump_path VARCHAR(400) NOT NULL DEFAULT '',"
    " file_size BIGINT NOT NULL DEFAULT 0,"
    " log_path VARCHAR(400) NOT NULL DEFAULT '',"
    " in_match TINYINT(1) NOT NULL DEFAULT 0,"
    " signature VARCHAR(80) NOT NULL DEFAULT '',"
    " status VARCHAR(16) NOT NULL DEFAULT 'new',"
    " guild_id VARCHAR(24) NOT NULL DEFAULT '',"
    " channel_id VARCHAR(24) NOT NULL DEFAULT '',"
    " done_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (ticket_id),"
    " KEY ix_crash_tickets_status (status, created_at),"
    " KEY ix_crash_tickets_steam (steam_id, created_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci";

// Round 2 (22 Dec 2026): for a table made by the first version.
const char* const kAddFileSize =
    "ALTER TABLE crash_tickets ADD COLUMN IF NOT EXISTS file_size BIGINT NOT NULL DEFAULT 0 AFTER dump_path";

long long to_ll(const std::optional<std::string>& value)
{
    return value ? std::strtoll(value->c_str(), nullptr, 10) : 0;
}

unsigned long long to_ull(const std::optional<std::string>& value)
{
    return value ? std::strtoull(value->c_str(), nullptr, 10) : 0ULL;
}

std::string text(const std::optional<std::string>& value)
{
    return value ? *value : std::string();
}

bool ends_with_lower(const std::string& value, const std::string& end)
{
    if (value.size() < end.size()) {
        return false;
    }
    for (std::size_t i = 0; i < end.size(); ++i) {
        const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(value[value.size() - end.size() + i])));
        if (c != end[i]) {
            return false;
        }
    }
    return true;
}

// A Windows path ending in `extension`, with the user name swapped, or empty.
std::string clean_path(const std::string& raw, const std::string& extension)
{
    std::string path = clean_text(raw, 400);
    for (char& c : path) {
        if (c == '/') {
            c = '\\';
        }
    }
    // A drive path ("C:\...") or an environment path ("%LOCALAPPDATA%\...").
    const bool drive = path.size() > 3 && std::isalpha(static_cast<unsigned char>(path[0])) && path[1] == ':' &&
                       path[2] == '\\';
    const bool environment = path.size() > 2 && path[0] == '%';
    if ((!drive && !environment) || !ends_with_lower(path, extension)) {
        return std::string();
    }
    // Characters a path never needs and Discord would read as formatting.
    for (const char c : path) {
        if (c == '`' || c == '<' || c == '>' || c == '|' || c == '"' || c == '*' || c == '?') {
            return std::string();
        }
    }
    // "\Users\<anything>\" always becomes "\Users\%USERNAME%\".
    std::string lower = path;
    for (char& c : lower) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    const std::string marker = "\\users\\";
    const std::size_t at = lower.find(marker);
    if (at != std::string::npos) {
        const std::size_t nameStart = at + marker.size();
        const std::size_t nameEnd = path.find('\\', nameStart);
        if (nameEnd == std::string::npos) {
            return std::string();
        }
        path = path.substr(0, nameStart) + "%USERNAME%" + path.substr(nameEnd);
    }
    return path.size() <= 400 ? path : std::string();
}

}  // namespace

std::string clean_text(const std::string& raw, std::size_t maxLength)
{
    // Control characters (new lines included) become spaces, runs of spaces
    // become one, backticks and @ are dropped (Discord formatting and pings),
    // and it is cut at maxLength bytes without splitting a UTF-8 character.
    std::string out;
    out.reserve(raw.size());
    bool lastSpace = true;
    for (const unsigned char c : raw) {
        if (c == '`' || c == '@') {
            continue;
        }
        const bool space = c < 0x20 || c == 0x7f || c == ' ';
        if (space) {
            if (!lastSpace) {
                out.push_back(' ');
            }
            lastSpace = true;
            continue;
        }
        out.push_back(static_cast<char>(c));
        lastSpace = false;
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    if (out.size() > maxLength) {
        std::size_t cut = maxLength;
        while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) {
            --cut;
        }
        out.resize(cut);
        while (!out.empty() && out.back() == ' ') {
            out.pop_back();
        }
    }
    return out;
}

std::string clean_dump_path(const std::string& raw)
{
    // The launcher's own .dmp, or the game's own .mdmp (about 170 MB).
    const std::string dmp = clean_path(raw, ".dmp");
    return dmp.empty() ? clean_path(raw, ".mdmp") : dmp;
}

// The launcher's "filesize" line as bytes: digits only, 0 to kMaxFileSize,
// anything else (missing, negative, rubbish) is 0, "not known".
long long clean_file_size(const std::string& raw)
{
    if (raw.empty() || raw.size() > 13) {
        return 0;
    }
    long long value = 0;
    for (const char c : raw) {
        if (c < '0' || c > '9') {
            return 0;
        }
        value = value * 10 + (c - '0');
    }
    return value <= kMaxFileSize ? value : 0;
}

std::string clean_log_path(const std::string& raw)
{
    return clean_path(raw, ".txt");
}

bool valid_discord_id(const std::string& id)
{
    if (id.size() < 15 || id.size() > 20) {
        return false;
    }
    for (const char c : id) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    return true;
}

bool valid_result(const std::string& result)
{
    return result == "posted" || result == "not_in_server" || result == "failed";
}

bool ensure_tables(DatabaseManager& database, std::string& errorOut)
{
    errorOut.clear();
    if (tablesReady.load()) {
        return true;
    }
    if (!database.execute(kTable) || !database.execute(kAddFileSize)) {
        errorOut = database.last_error();
        return false;
    }
    tablesReady.store(true);
    return true;
}

// Asks the Discord bot to open a ticket for a crash.
OpenResult open_ticket(DatabaseManager& database, const NewTicket& ticket, std::time_t now,
                       unsigned long long& idOut, long long& waitOut, std::string& errorOut)
{
    idOut = 0;
    waitOut = 0;
    if (!ensure_tables(database, errorOut)) {
        return OpenResult::Failed;
    }
    const long long nowSeconds = static_cast<long long>(now);
    std::vector<DbRow> rows;
    // The last request of this account that starts the hour: "not_in_server"
    // does not, so a player who joins the Discord can press again straight away.
    if (!database.query(
            "SELECT ticket_id, status, created_at FROM crash_tickets WHERE steam_id = ? AND status <> 'not_in_server'"
            " ORDER BY ticket_id DESC LIMIT 1",
            {ticket.steamId}, rows)) {
        errorOut = database.last_error();
        return OpenResult::Failed;
    }
    if (!rows.empty()) {
        const DbRow& last = rows.front();
        const long long createdAt = to_ll(last.columns[2]);
        if (text(last.columns[1]) == "new" && nowSeconds - createdAt < kWaitSeconds) {
            idOut = to_ull(last.columns[0]);
            return OpenResult::AlreadyWaiting;
        }
        if (nowSeconds - createdAt < kCooldownSeconds) {
            idOut = to_ull(last.columns[0]);
            waitOut = kCooldownSeconds - (nowSeconds - createdAt);
            return OpenResult::TooSoon;
        }
    }
    // Every request of the last hour counts towards this player's own limit,
    // whatever the bot answered (round 2), so a player who is not in the
    // Discord cannot fill the hourly limit for everybody.
    rows.clear();
    if (!database.query(
            "SELECT COUNT(*), COALESCE(MIN(created_at), 0) FROM crash_tickets WHERE steam_id = ? AND created_at > ?",
            {ticket.steamId, nowSeconds - kCooldownSeconds}, rows)) {
        errorOut = database.last_error();
        return OpenResult::Failed;
    }
    if (!rows.empty() && rows.front().columns.size() >= 2 && to_ll(rows.front().columns[0]) >= kMaxPerPlayerHour) {
        const long long oldest = to_ll(rows.front().columns[1]);
        waitOut = std::max(1LL, kCooldownSeconds - (nowSeconds - oldest));
        return OpenResult::TooManyTries;
    }
    rows.clear();
    if (!database.query("SELECT COUNT(*) FROM crash_tickets WHERE created_at > ?", {nowSeconds - 3600}, rows)) {
        errorOut = database.last_error();
        return OpenResult::Failed;
    }
    if (!rows.empty() && !rows.front().columns.empty() && to_ll(rows.front().columns[0]) >= kMaxPerHourAll) {
        return OpenResult::Busy;
    }
    // A crash time from the future or from long ago is the launcher's clock:
    // the time the request arrived is used instead.
    long long crashedAt = ticket.crashedAt;
    if (crashedAt > nowSeconds + 300 || crashedAt < nowSeconds - 30LL * 24 * 3600) {
        crashedAt = nowSeconds;
    }
    if (!database.execute(
            "INSERT INTO crash_tickets (steam_id, created_at, crashed_at, place, code, reason, launcher_version,"
            " game_version, dump_path, file_size, log_path, in_match, signature, status)"
            " VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,'new')",
            {ticket.steamId, nowSeconds, crashedAt, clean_text(ticket.place, 200), clean_text(ticket.code, 200),
             clean_text(ticket.reason, 300), clean_text(ticket.launcherVersion, 32),
             clean_text(ticket.gameVersion, 32), clean_dump_path(ticket.dumpPath),
             (ticket.fileSize > 0 && ticket.fileSize <= kMaxFileSize) ? ticket.fileSize : 0LL,
             clean_log_path(ticket.logPath),
             static_cast<long long>(ticket.inMatch ? 1 : 0), clean_text(ticket.signature, 80)})) {
        errorOut = database.last_error();
        return OpenResult::Failed;
    }
    idOut = database.last_insert_id();
    return OpenResult::Created;
}

// Only for the account that asked: another account's number reads "unknown".
bool ticket_state(DatabaseManager& database, unsigned long long id, unsigned long long steamId, std::time_t now,
                  TicketState& stateOut, std::string& errorOut)
{
    stateOut = TicketState{"unknown", ""};
    if (!ensure_tables(database, errorOut)) {
        return false;
    }
    std::vector<DbRow> rows;
    if (!database.query(
            "SELECT status, created_at, guild_id, channel_id FROM crash_tickets WHERE ticket_id = ? AND steam_id = ?",
            {id, steamId}, rows)) {
        errorOut = database.last_error();
        return false;
    }
    if (rows.empty()) {
        return true;
    }
    const DbRow& row = rows.front();
    const std::string status = text(row.columns[0]);
    if (status == "new") {
        stateOut.state =
            static_cast<long long>(now) - to_ll(row.columns[1]) >= kWaitSeconds ? "failed" : "new";
        return true;
    }
    stateOut.state = status;
    if (status == "posted") {
        const std::string guildId = text(row.columns[2]);
        const std::string channelId = text(row.columns[3]);
        if (valid_discord_id(guildId) && valid_discord_id(channelId)) {
            stateOut.channelUrl = "https://discord.com/channels/" + guildId + "/" + channelId;
        }
    }
    return true;
}

// The list of tickets the bot has to open.
bool feed_json(DatabaseManager& database, std::time_t now, std::string& jsonOut, std::string& errorOut)
{
    jsonOut.clear();
    if (!ensure_tables(database, errorOut)) {
        return false;
    }
    const long long nowSeconds = static_cast<long long>(now);
    // The launcher has stopped waiting for these: they are failed for good,
    // and mark_done can no longer change them.
    if (!database.execute(
            "UPDATE crash_tickets SET status = 'failed', done_at = ? WHERE status = 'new' AND created_at <= ?",
            {nowSeconds, nowSeconds - kWaitSeconds})) {
        errorOut = database.last_error();
        return false;
    }
    std::vector<DbRow> rows;
    if (!database.query(
            "SELECT t.ticket_id, t.steam_id, t.created_at, t.crashed_at, t.place, t.code, t.reason,"
            " t.launcher_version, t.game_version, t.dump_path, t.log_path, t.in_match, t.signature,"
            " COALESCE(NULLIF(p.display_name, ''), p.persona_name, ''),"
            " COALESCE(d.discord_user_id, 0), COALESCE(d.unlinked_at, 0), t.file_size"
            " FROM crash_tickets t"
            " LEFT JOIN players p ON p.steam_id = t.steam_id"
            " LEFT JOIN player_discord d ON d.steam_id = t.steam_id"
            " WHERE t.status = 'new' AND t.created_at > ? ORDER BY t.ticket_id LIMIT 20",
            {nowSeconds - (kWaitSeconds - kBotMarginSeconds)}, rows)) {
        errorOut = database.last_error();
        return false;
    }
    json::Value list = json::Value::array();
    for (const DbRow& row : rows) {
        json::Value entry = json::Value::object();
        // Ids as text: a Steam64 or Discord id does not survive being a JSON number.
        entry.set("id", std::to_string(to_ull(row.columns[0])));
        entry.set("steamId", std::to_string(to_ull(row.columns[1])));
        entry.set("createdAt", to_ll(row.columns[2]));
        entry.set("crashedAt", to_ll(row.columns[3]));
        entry.set("place", text(row.columns[4]));
        entry.set("code", text(row.columns[5]));
        entry.set("reason", text(row.columns[6]));
        entry.set("launcherVersion", text(row.columns[7]));
        entry.set("gameVersion", text(row.columns[8]));
        entry.set("dumpPath", text(row.columns[9]));
        entry.set("logPath", text(row.columns[10]));
        entry.set("inMatch", to_ll(row.columns[11]) != 0);
        entry.set("signature", text(row.columns[12]));
        entry.set("accountName", text(row.columns[13]));
        // Only a link still in place. The host saves Discord ids from the
        // launcher's Connect Discord button only, so it is a proven link.
        const unsigned long long discordId = to_ull(row.columns[14]);
        const bool linked = discordId != 0 && to_ll(row.columns[15]) == 0;
        entry.set("discordId", linked ? std::to_string(discordId) : std::string());
        entry.set("fileSize", to_ll(row.columns[16]));
        entry.set("expiresIn", to_ll(row.columns[2]) + kWaitSeconds - nowSeconds);
        list.push_back(std::move(entry));
    }
    json::Value out = json::Value::object();
    out.set("ok", true);
    out.set("tickets", std::move(list));
    jsonOut = out.serialize();
    return true;
}

// The bot's answer. result is "posted", "not_in_server" or "failed".
bool mark_done(DatabaseManager& database, unsigned long long id, const std::string& result,
               const std::string& guildId, const std::string& channelId, std::time_t now, bool& foundOut,
               bool& tooLateOut, std::string& errorOut)
{
    foundOut = false;
    tooLateOut = false;
    if (!ensure_tables(database, errorOut)) {
        return false;
    }
    const bool posted = result == "posted";
    if (!database.execute(
            "UPDATE crash_tickets SET status = ?, guild_id = ?, channel_id = ?, done_at = ?"
            " WHERE ticket_id = ? AND status = 'new' AND created_at >= ?",
            {result, posted ? guildId : std::string(), posted ? channelId : std::string(),
             static_cast<long long>(now), id, static_cast<long long>(now) - kWaitSeconds})) {
        errorOut = database.last_error();
        return false;
    }
    foundOut = database.affected_rows() > 0;
    if (foundOut) {
        return true;
    }
    // Round 3: nothing changed. Was it because the answer came after the
    // launcher stopped waiting? Then the row is failed for good (the launcher
    // already said so) and the bot is told, so it can tell the player.
    std::vector<DbRow> rows;
    if (!database.query("SELECT status, created_at FROM crash_tickets WHERE ticket_id = ?", {id}, rows)) {
        errorOut = database.last_error();
        return false;
    }
    if (!rows.empty() && rows.front().columns.size() >= 2) {
        const std::string status = text(rows.front().columns[0]);
        const long long createdAt = to_ll(rows.front().columns[1]);
        if ((status == "new" || status == "failed") && static_cast<long long>(now) - createdAt > kWaitSeconds) {
            tooLateOut = true;
            if (status == "new" &&
                !database.execute("UPDATE crash_tickets SET status = 'failed', done_at = ? WHERE ticket_id = ?"
                                  " AND status = 'new'",
                                  {static_cast<long long>(now), id})) {
                errorOut = database.last_error();
                return false;
            }
        }
    }
    return true;
}

}  // namespace cs::crash_tickets
