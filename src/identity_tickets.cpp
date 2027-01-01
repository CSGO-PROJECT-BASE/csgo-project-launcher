#include "csgo_project/identity_tickets.hpp"

#include "csgo_project/database_manager.hpp"
#include "csgo_project/json.hpp"

#include <atomic>
#include <cstdlib>
#include <vector>

// Identity token reset requests (14 Nov 2026). See identity_tickets.hpp.

namespace cs::identity_tickets {
namespace {

std::atomic<bool> tablesReady{false};

const char* const kTables[] = {
    // One row per "Open a ticket" press on the launcher's lock screen.
    // status: new (the bot has not seen it), posted (a ticket is open in
    // Discord), reset (a moderator reset the token), refused (closed without
    // a reset). 22 Dec 2026, an admin's while Steam is down: vps (waiting for
    // somebody on the VPS), vps_yes.
    "CREATE TABLE IF NOT EXISTS identity_tickets ("
    " ticket_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " persona VARCHAR(128) NOT NULL DEFAULT '',"
    " note VARCHAR(400) NOT NULL DEFAULT '',"
    " install_id VARCHAR(64) NOT NULL DEFAULT '',"
    " launcher_version VARCHAR(32) NOT NULL DEFAULT '',"
    " pc_name VARCHAR(64) NOT NULL DEFAULT '',"
    " had_local_token TINYINT(1) NOT NULL DEFAULT 0,"
    " peer_address VARCHAR(64) NOT NULL DEFAULT '',"
    " status VARCHAR(12) NOT NULL DEFAULT 'new',"
    " channel_id VARCHAR(24) NOT NULL DEFAULT '',"
    " posted_at BIGINT NOT NULL DEFAULT 0,"
    " done_by VARCHAR(128) NOT NULL DEFAULT '',"
    " done_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (ticket_id),"
    " KEY ix_identity_tickets_status (status),"
    " KEY ix_identity_tickets_steam (steam_id, created_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Every reset, whoever asked for it, so there is a record of who reset
    // which account and when.
    "CREATE TABLE IF NOT EXISTS identity_resets ("
    " reset_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " reset_at BIGINT NOT NULL DEFAULT 0,"
    " reset_by VARCHAR(128) NOT NULL DEFAULT '',"
    " ticket_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " had_token TINYINT(1) NOT NULL DEFAULT 0,"
    " PRIMARY KEY (reset_id),"
    " KEY ix_identity_resets_steam (steam_id, reset_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // 22 Dec 2026: which launcher a yes is for, when it was said, when used.
    "ALTER TABLE identity_tickets ADD COLUMN IF NOT EXISTS challenge VARCHAR(64) NOT NULL DEFAULT ''",
    "ALTER TABLE identity_tickets ADD COLUMN IF NOT EXISTS granted_at BIGINT NOT NULL DEFAULT 0",
    "ALTER TABLE identity_tickets ADD COLUMN IF NOT EXISTS used_at BIGINT NOT NULL DEFAULT 0",
    "ALTER TABLE identity_tickets ADD COLUMN IF NOT EXISTS match_code VARCHAR(12) NOT NULL DEFAULT ''",
    "ALTER TABLE identity_tickets ADD INDEX IF NOT EXISTS ix_identity_tickets_peer (peer_address, created_at)",
};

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

// One number from a COUNT query, or -1 when the query could not run (for
// example the numbers tables are on another database). -1 is shown to staff
// as "unknown", never as zero.
long long count_or_unknown(DatabaseManager& database, const std::string& sql, const std::vector<DbValue>& params)
{
    std::vector<DbRow> rows;
    if (!database.query(sql, params, rows) || rows.empty() || rows.front().columns.empty()) {
        return -1;
    }
    return to_ll(rows.front().columns[0]);
}

}  // namespace

// 30 Dec 2026: only the account's owner is told of a ban, so staff have to see
// it on the request. The same bans that close the launcher's door: one of
// matchmaking only doesn't. Not readable = no word about it, and the request
// still reaches staff.
void add_ban(DatabaseManager& database, unsigned long long steamId, json::Value& answer)
{
    std::vector<DbRow> rows;
    if (!database.query("SELECT reason, expires_at FROM player_bans WHERE steam_id = ? AND lifted_at = 0"
                        " AND (expires_at = 0 OR expires_at > ?) AND scope IN ('all','launcher')"
                        " ORDER BY ban_id DESC LIMIT 1",
                        {steamId, static_cast<long long>(std::time(nullptr))}, rows)) {
        return;
    }
    answer.set("banned", !rows.empty());
    if (!rows.empty()) {
        answer.set("banReason", text(rows.front().columns[0]));
        answer.set("banUntil", to_ll(rows.front().columns[1]));
    }
}

bool valid_steam_id(unsigned long long steamId)
{
    // Individual Steam accounts: 76561197960265728 and up, 17 digits.
    return steamId >= 76561197960265728ULL && steamId <= 76561202255233023ULL;
}

std::string clean_text(const std::string& raw, std::size_t maxLength)
{
    // Control characters (new lines included) become spaces, runs of spaces
    // become one, and it is cut at maxLength bytes without splitting a UTF-8
    // character in half.
    std::string out;
    out.reserve(raw.size());
    bool lastSpace = true;
    for (const unsigned char c : raw) {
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
    }
    return out;
}

// Creates the two tables the first time it is called (cheap after that).
bool ensure_tables(DatabaseManager& database, std::string& errorOut)
{
    errorOut.clear();
    if (tablesReady.load()) {
        return true;
    }
    for (const char* statement : kTables) {
        if (!database.execute(statement)) {
            errorOut = database.last_error();
            return false;
        }
    }
    tablesReady.store(true);
    return true;
}

// Asks the bot to open a ticket for a player who is locked to another PC.
OpenResult open_ticket(DatabaseManager& database, const NewTicket& ticket, std::time_t now,
                       unsigned long long& idOut, std::string& codeOut, std::string& errorOut)
{
    idOut = 0;
    codeOut.clear();
    if (!ensure_tables(database, errorOut)) {
        return OpenResult::Failed;
    }
    // This launcher's own last request: its key is what tells launchers apart.
    // An older launcher has none, so its install is asked instead.
    const std::string challenge = clean_text(ticket.challenge, 64);
    const std::string install = clean_text(ticket.installId, 64);
    std::vector<DbRow> rows;
    if (!database.query("SELECT ticket_id, status, created_at, match_code FROM identity_tickets"
                        " WHERE steam_id = ? AND challenge = ? AND (challenge <> '' OR install_id = ?)"
                        " AND (status IN ('vps', 'vps_yes')) = ? ORDER BY ticket_id DESC LIMIT 1",
                        {ticket.steamId, challenge, install, static_cast<long long>(ticket.forVps ? 1 : 0)}, rows)) {
        errorOut = database.last_error();
        return OpenResult::Failed;
    }
    if (!rows.empty()) {
        const DbRow& last = rows.front();
        const std::string status = text(last.columns[1]);
        const long long age = static_cast<long long>(now) - to_ll(last.columns[2]);
        if (status == "new" || status == "posted" || (status == "vps" && age < 86400)) {
            idOut = to_ull(last.columns[0]);
            codeOut = text(last.columns[3]);
            return OpenResult::AlreadyWaiting;
        }
        if (age < kCooldownSeconds && !ticket.forVps) {
            idOut = to_ull(last.columns[0]);
            return OpenResult::TooSoon;
        }
    }
    const std::string peer = clean_text(ticket.peerAddress, 64);
    if (!peer.empty() && count_or_unknown(database,
                                          "SELECT COUNT(*) FROM identity_tickets WHERE peer_address = ? AND created_at > ?",
                                          {peer, static_cast<long long>(now) - 3600}) >= ticket.mostFromAddress) {
        return OpenResult::TooSoon;
    }
    codeOut = challenge.empty() ? std::string() : clean_text(ticket.matchCode, 12);
    if (!database.execute(
            "INSERT INTO identity_tickets (steam_id, created_at, persona, note, install_id, launcher_version,"
            " pc_name, had_local_token, peer_address, challenge, match_code, status)"
            " VALUES (?,?,?,?,?,?,?,?,?,?,?,?)",
            {ticket.steamId, static_cast<long long>(now), clean_text(ticket.persona, 120),
             clean_text(ticket.note, kMaxNoteLength), install, clean_text(ticket.launcherVersion, 32),
             clean_text(ticket.pcName, 64), static_cast<long long>(ticket.hadLocalToken ? 1 : 0), peer, challenge,
             codeOut, std::string(ticket.forVps ? "vps" : "new")})) {
        errorOut = database.last_error();
        return OpenResult::Failed;
    }
    idOut = database.last_insert_id();
    return OpenResult::Created;
}

// The list of those tickets.
bool feed_json(DatabaseManager& database, std::string& jsonOut, std::string& errorOut)
{
    jsonOut.clear();
    if (!ensure_tables(database, errorOut)) {
        return false;
    }
    std::vector<DbRow> rows;
    if (!database.query(
            "SELECT t.ticket_id, t.steam_id, t.created_at, t.persona, t.note, t.install_id, t.launcher_version,"
            " t.pc_name, t.had_local_token,"
            " COALESCE(NULLIF(p.display_name, ''), p.persona_name, ''), COALESCE(p.created_at, 0),"
            " COALESCE(p.last_seen_at, 0), COALESCE(d.discord_user_id, 0), COALESCE(d.unlinked_at, 0),"
            " COALESCE(d.discord_username, ''),"
            " EXISTS(SELECT 1 FROM admin_whitelist w WHERE w.steam_id = t.steam_id), p.steam_id IS NULL"
            " FROM identity_tickets t"
            " LEFT JOIN players p ON p.steam_id = t.steam_id"
            " LEFT JOIN player_discord d ON d.steam_id = t.steam_id"
            " WHERE t.status = 'new' ORDER BY t.ticket_id LIMIT 20",
            {}, rows)) {
        errorOut = database.last_error();
        return false;
    }
    json::Value list = json::Value::array();
    for (const DbRow& row : rows) {
        const unsigned long long steamId = to_ull(row.columns[1]);
        const std::string installId = text(row.columns[5]);
        json::Value entry = json::Value::object();
        // Ids as text: a Steam64 or Discord id does not survive being a JSON number.
        entry.set("id", std::to_string(to_ull(row.columns[0])));
        entry.set("steamId", std::to_string(steamId));
        entry.set("createdAt", to_ll(row.columns[2]));
        entry.set("steamName", text(row.columns[3]));
        entry.set("note", text(row.columns[4]));
        entry.set("installId", installId);
        entry.set("launcherVersion", text(row.columns[6]));
        entry.set("pcName", text(row.columns[7]));
        entry.set("hadLocalToken", to_ll(row.columns[8]) != 0);
        entry.set("accountName", text(row.columns[9]));
        entry.set("accountCreatedAt", to_ll(row.columns[10]));
        entry.set("lastSeenAt", to_ll(row.columns[11]));
        const unsigned long long discordId = to_ull(row.columns[12]);
        const bool linked = discordId != 0 && to_ll(row.columns[13]) == 0;
        // Only a link that is still in place: the host saves Discord ids from
        // the launcher's Connect Discord button only, so it is a proven link.
        entry.set("discordId", linked ? std::to_string(discordId) : std::string());
        entry.set("discordName", linked ? text(row.columns[14]) : std::string());
        entry.set("isAdmin", to_ll(row.columns[15]) != 0);
        entry.set("newAccount", to_ll(row.columns[16]) != 0);
        // Whether this PC's launcher has signed in to this account before,
        // and to how many other accounts. -1 = unknown.
        entry.set("installSeenWithAccount",
                  installId.empty() ? -1LL
                                    : count_or_unknown(database,
                                                       "SELECT COUNT(*) FROM stats_install_player"
                                                       " WHERE install_id = ? AND steam_id = ?",
                                                       {installId, steamId}));
        entry.set("installOtherAccounts",
                  installId.empty() ? -1LL
                                    : count_or_unknown(database,
                                                       "SELECT COUNT(DISTINCT steam_id) FROM stats_install_player"
                                                       " WHERE install_id = ? AND steam_id <> ?",
                                                       {installId, steamId}));
        entry.set("earlierResets", count_or_unknown(database,
                                                    "SELECT COUNT(*) FROM identity_resets WHERE steam_id = ?",
                                                    {steamId}));
        add_ban(database, steamId, entry);
        list.push_back(std::move(entry));
    }
    json::Value out = json::Value::object();
    out.set("ok", true);
    out.set("tickets", std::move(list));
    jsonOut = out.serialize();
    return true;
}

// The bot opened a ticket channel (or staff post) for request `id`.
bool mark_posted(DatabaseManager& database, unsigned long long id, const std::string& channelId, std::time_t now,
                 std::string& errorOut)
{
    if (!ensure_tables(database, errorOut)) {
        return false;
    }
    if (!database.execute(
            "UPDATE identity_tickets SET status = 'posted', channel_id = ?, posted_at = ?"
            " WHERE ticket_id = ? AND status = 'new'",
            {clean_text(channelId, 24), static_cast<long long>(now), id})) {
        errorOut = database.last_error();
        return false;
    }
    return true;
}

// Empties the account's identity token. byWho is the moderator, as the bot words
// it ("name (Discord id)"). ticketId may be 0 (the slash command). shownNameOut
// is the account's name; hadTokenOut is false when there was no token to reset.
// foundOut is false when there is no such account. 22 Dec 2026: a brand new
// player who cannot open Steam's website has no account yet.
bool reset_token(DatabaseManager& database, unsigned long long steamId, const std::string& byWho,
                 unsigned long long ticketId, std::time_t now, std::string& shownNameOut, bool& foundOut,
                 bool& hadTokenOut, bool& newAccountOut, bool& closedOut, std::string& errorOut)
{
    newAccountOut = false;
    closedOut = false;
    shownNameOut.clear();
    foundOut = false;
    hadTokenOut = false;
    if (!ensure_tables(database, errorOut)) {
        return false;
    }
    std::vector<DbRow> rows;
    if (!database.query(
            "SELECT COALESCE(NULLIF(display_name, ''), persona_name), auth_token FROM players WHERE steam_id = ?",
            {steamId}, rows)) {
        errorOut = database.last_error();
        return false;
    }
    if (rows.empty()) {
        // Nothing to reset, but a yes to this very request lets that launcher
        // make the account.
        if (ticketId == 0) {
            return true;
        }
        if (!database.query("SELECT persona FROM identity_tickets WHERE ticket_id = ? AND steam_id = ?"
                            " AND challenge <> ''",
                            {ticketId, steamId}, rows)) {
            errorOut = database.last_error();
            return false;
        }
        if (rows.empty()) {
            return true;
        }
        newAccountOut = true;
        shownNameOut = text(rows.front().columns[0]);
    } else {
        shownNameOut = text(rows.front().columns[0]);
        hadTokenOut = !text(rows.front().columns[1]).empty();
    }
    foundOut = true;
    if (!database.begin_transaction()) {
        errorOut = database.last_error();
        return false;
    }
    const std::string who = clean_text(byWho, 120);
    if (ticketId != 0) {
        // Only a request that is still open can be answered. Closed in the same
        // step as it is checked, so of two presses at once only one counts, and
        // an old message about a request long over changes nothing.
        if (!database.execute("UPDATE identity_tickets SET status = 'reset', done_by = ?, done_at = ?"
                              " WHERE ticket_id = ? AND steam_id = ? AND status IN ('new', 'posted')",
                              {who, static_cast<long long>(now), ticketId, steamId})) {
            errorOut = database.last_error();
            database.rollback();
            return false;
        }
        if (database.affected_rows() == 0) {
            database.rollback();
            closedOut = true;
            newAccountOut = false;
            return true;
        }
    }
    const bool ok =
        database.execute("UPDATE players SET auth_token = '' WHERE steam_id = ?", {steamId}) &&
        database.execute(
            "INSERT INTO identity_resets (steam_id, reset_at, reset_by, ticket_id, had_token) VALUES (?,?,?,?,?)",
            {steamId, static_cast<long long>(now), who, ticketId, static_cast<long long>(hadTokenOut ? 1 : 0)}) &&
        // Every waiting request for this account is answered by this reset,
        // whichever ticket the moderator pressed it on.
        database.execute(
            "UPDATE identity_tickets SET status = 'reset', done_by = ?, done_at = ?"
            " WHERE steam_id = ? AND status IN ('new', 'posted')",
            {who, static_cast<long long>(now), steamId}) &&
        // A yes from an earlier reset is over, and this one is for the launcher
        // that sent the request the moderator answered.
        database.execute("UPDATE identity_tickets SET granted_at = 0 WHERE steam_id = ? AND used_at = 0"
                         " AND status <> 'vps_yes'",
                         {steamId}) &&
        (ticketId == 0 ||
         database.execute("UPDATE identity_tickets SET granted_at = ? WHERE ticket_id = ? AND steam_id = ?"
                          " AND status = 'reset' AND used_at = 0 AND challenge <> ''",
                          {static_cast<long long>(now), ticketId, steamId}));
    if (!ok) {
        errorOut = database.last_error();
        database.rollback();
        return false;
    }
    if (!database.commit()) {
        errorOut = database.last_error();
        database.rollback();
        return false;
    }
    return true;
}

// Whether anybody ever reset this account's sign-in.
bool was_reset(DatabaseManager& database, unsigned long long steamId, bool& resetOut, std::string& errorOut)
{
    resetOut = false;
    std::vector<DbRow> rows;
    if (!ensure_tables(database, errorOut)) {
        return false;
    }
    if (!database.query("SELECT 1 FROM identity_resets WHERE steam_id = ? LIMIT 1", {steamId}, rows)) {
        errorOut = database.last_error();
        return false;
    }
    resetOut = !rows.empty();
    return true;
}

// The number of this launcher's request that the VPS said yes to, else 0.
bool find_vps_grant(DatabaseManager& database, unsigned long long steamId, const std::string& challenge,
                    std::time_t now, unsigned long long& ticketOut, std::string& errorOut)
{
    ticketOut = 0;
    if (challenge.empty()) {
        return true;
    }
    if (!ensure_tables(database, errorOut)) {
        return false;
    }
    std::vector<DbRow> rows;
    if (!database.query("SELECT ticket_id FROM identity_tickets WHERE steam_id = ? AND challenge = ?"
                        " AND status = 'vps_yes' AND used_at = 0 AND granted_at > ? ORDER BY ticket_id DESC LIMIT 1",
                        {steamId, challenge, static_cast<long long>(now) - kVpsGrantSeconds}, rows)) {
        errorOut = database.last_error();
        return false;
    }
    if (!rows.empty()) {
        ticketOut = to_ull(rows.front().columns[0]);
    }
    return true;
}

// Whether staff said yes to a launcher for this account and it has not come yet,
// and the request's number when `challenge` is that launcher's (else 0).
bool find_grant(DatabaseManager& database, unsigned long long steamId, const std::string& challenge, std::time_t now,
                bool& waitingOut, unsigned long long& ticketOut, std::string& errorOut)
{
    waitingOut = false;
    ticketOut = 0;
    if (!ensure_tables(database, errorOut)) {
        return false;
    }
    std::vector<DbRow> rows;
    if (!database.query("SELECT ticket_id, challenge FROM identity_tickets WHERE steam_id = ? AND granted_at > ?"
                        " AND used_at = 0 AND challenge <> '' AND status = 'reset'",
                        {steamId, static_cast<long long>(now) - kGrantSeconds}, rows)) {
        errorOut = database.last_error();
        return false;
    }
    for (const DbRow& row : rows) {
        waitingOut = true;
        if (!challenge.empty() && text(row.columns[1]) == challenge) {
            ticketOut = to_ull(row.columns[0]);
        }
    }
    return true;
}

// Uses it up. usedOut is false when somebody was quicker.
bool use_grant(DatabaseManager& database, unsigned long long ticketId, std::time_t now, bool& usedOut,
               std::string& errorOut)
{
    usedOut = false;
    if (!database.execute("UPDATE identity_tickets SET used_at = ? WHERE ticket_id = ? AND used_at = 0"
                          " AND granted_at > ?",
                          {static_cast<long long>(now), ticketId, static_cast<long long>(now) - kGrantSeconds})) {
        errorOut = database.last_error();
        return false;
    }
    usedOut = database.affected_rows() == 1;
    return true;
}

// The player let themselves in: their waiting requests are finished, and a yes
// that was not used yet is taken back.
bool close_waiting(DatabaseManager& database, unsigned long long steamId, const std::string& byWho, std::time_t now,
                   std::string& errorOut)
{
    if (!ensure_tables(database, errorOut)) {
        return false;
    }
    if (!database.execute("UPDATE identity_tickets SET granted_at = 0 WHERE steam_id = ? AND used_at = 0", {steamId}) ||
        !database.execute("UPDATE identity_tickets SET status = 'reset', done_by = ?, done_at = ?"
                          " WHERE steam_id = ? AND status IN ('new', 'posted')",
                          {clean_text(byWho, 120), static_cast<long long>(now), steamId})) {
        errorOut = database.last_error();
        return false;
    }
    return true;
}

// Closes a request without a reset.
bool refuse(DatabaseManager& database, unsigned long long id, const std::string& byWho, std::time_t now,
            bool& foundOut, std::string& errorOut)
{
    foundOut = false;
    if (!ensure_tables(database, errorOut)) {
        return false;
    }
    if (!database.execute(
            "UPDATE identity_tickets SET status = 'refused', done_by = ?, done_at = ?"
            " WHERE ticket_id = ? AND status IN ('new', 'posted')",
            {clean_text(byWho, 120), static_cast<long long>(now), id})) {
        errorOut = database.last_error();
        return false;
    }
    foundOut = database.affected_rows() > 0;
    return true;
}

}  // namespace cs::identity_tickets
