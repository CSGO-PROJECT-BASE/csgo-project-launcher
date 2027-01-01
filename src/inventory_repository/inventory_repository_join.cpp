// ---------------------------------------------------------------------------
// Join in the launcher, no code (27 Dec 2026, the owner's yes to Q321).
//
// The Discord bot's yes marks a Steam account (POST /v1/bot/join-approved).
// Nothing is made then: the account is made at the player's next sign-in,
// through the same code tables, so every old check still applies and a
// second sign-in can never make a second account (invite_redemptions keeps
// one row per Steam id). See join_launcher_rules.hpp and the one format page.
//
//   join_approvals   steam_id (key), application, via, by_who, approved_at, used_at
//   join_taken_back  steam_id and application (key), taken_at
//
// An unused row counts for 7 days from approved_at (29 Dec 2026). A taken back
// application is remembered for 30 days: an answer that was already on its way
// when the no came can't bring it back.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

#include "csgo_project/join_launcher_rules.hpp"

namespace cs {

namespace {

const char* const kJoinTable =
    "CREATE TABLE IF NOT EXISTS join_approvals ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " application VARCHAR(64) NOT NULL DEFAULT '',"
    " via VARCHAR(16) NOT NULL DEFAULT 'launcher',"
    " by_who VARCHAR(16) NOT NULL DEFAULT '',"
    " approved_at BIGINT NOT NULL DEFAULT 0,"
    " used_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci";

const char* const kTakenBackTable =
    "CREATE TABLE IF NOT EXISTS join_taken_back ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " application VARCHAR(64) NOT NULL DEFAULT '',"
    " taken_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id, application)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci";

constexpr long long kTakenBackSeconds = 30LL * 24LL * 60LL * 60LL;

// A code made at sign-in lives a day; it is used in the same transaction.
constexpr long long kJoinCodeSeconds = 24LL * 60LL * 60LL;

}  // namespace

static bool join_table(DatabaseManager& database)
{
    static bool made = false;
    if (made) {
        return true;
    }
    made = database.execute(kJoinTable) && database.execute(kTakenBackTable);
    return made;
}

// Join in the launcher, no code (27 Dec 2026, inventory_repository_join.cpp).
// One row per Steam account in join_approvals: the Discord bot's yes.
bool InventoryRepository::join_mark(unsigned long long steamId64, const std::string& application,
                                    const std::string& via, const std::string& by, std::string& resultOut,
                                    long long approvedAt)
{
    resultOut.clear();
    if (!join_table(database_)) {
        return false;
    }
    bool redeemed = false;
    if (!has_invite_redemption(steamId64, redeemed)) {
        return false;
    }
    // Only proven applications (launcher or website) make or change a mark (lead, 27 Dec 2026).
    if (via != "launcher" && via != "website") {
        resultOut = "ignored";
        return true;
    }
    const std::string cleanVia = via;
    const long long now = static_cast<long long>(std::time(nullptr));
    const long long from = join_launcher::approval_time(approvedAt, now);
    std::vector<DbRow> rows;
    if (!database_.query("SELECT 1 FROM join_taken_back WHERE steam_id=? AND application=?", {steamId64, application},
                         rows)) {
        return false;
    }
    const bool takenBack = !rows.empty();
    rows.clear();
    if (!database_.query("SELECT used_at, application FROM join_approvals WHERE steam_id=?", {steamId64}, rows)) {
        return false;
    }
    if (redeemed) {
        resultOut = "already";
        return true;
    }
    if (takenBack || !join_launcher::approval_runs(from, now)) {
        resultOut = takenBack ? "taken_back" : "expired";  // writes nothing
        return true;
    }
    if (!rows.empty()) {
        // A newer proven yes (another application) replaces an unused mark, so
        // a later no for that newer application still finds it. A used mark
        // never changes. The Discord bot sends a waiting no before anything
        // newer, so this is the second safety.
        const DbRow& row = rows.front();
        const bool used = to_ll(row.columns[0]) != 0;
        const std::string standingApp = row.columns[1].value_or(std::string());
        if (used || application.empty() || application == standingApp) {
            resultOut = "already";
            return true;
        }
        // used_at=0 in the WHERE: a sign-in using the row at this moment wins.
        if (!database_.execute("UPDATE join_approvals SET application=?, via=?, by_who=?, approved_at=?"
                               " WHERE steam_id=? AND used_at=0",
                               {application, cleanVia, by, from, steamId64})) {
            return false;
        }
        resultOut = "replaced";
        return true;
    }
    // INSERT IGNORE: two yes messages at the same moment leave one row.
    if (!database_.execute("INSERT IGNORE INTO join_approvals (steam_id, application, via, by_who, approved_at, used_at)"
                           " VALUES (?,?,?,?,?,0)",
                           {steamId64, application, cleanVia, by, from})) {
        return false;
    }
    resultOut = "marked";
    return true;
}

// Takes back that somebody may join.
bool InventoryRepository::join_unmark(unsigned long long steamId64, const std::string& application,
                                      std::string& resultOut)
{
    resultOut.clear();
    if (!join_table(database_)) {
        return false;
    }
    // Written down first, also when there is no row yet.
    if (!application.empty()) {
        const long long now = static_cast<long long>(std::time(nullptr));
        if (!database_.execute("DELETE FROM join_taken_back WHERE taken_at<?", {now - kTakenBackSeconds}) ||
            !database_.execute("INSERT IGNORE INTO join_taken_back (steam_id, application, taken_at) VALUES (?,?,?)",
                               {steamId64, application, now})) {
            return false;
        }
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT used_at, application FROM join_approvals WHERE steam_id=?", {steamId64}, rows)) {
        return false;
    }
    if (rows.empty()) {
        resultOut = "none";
        return true;
    }
    if (application.empty() || rows.front().columns[1] != application) {
        resultOut = "other_application";
        return true;
    }
    if (to_ll(rows.front().columns[0]) != 0) {
        resultOut = "already_used";
        return true;
    }
    // used_at=0 in the WHERE too: a sign-in using the row at this very moment wins.
    if (!database_.execute("DELETE FROM join_approvals WHERE steam_id=? AND application=? AND used_at=0",
                           {steamId64, application})) {
        return false;
    }
    resultOut = "removed";
    return true;
}

// Whether somebody may join, and whether they already did.
bool InventoryRepository::join_mark_state(unsigned long long steamId64, bool& markedOut, bool& usedOut,
                                          std::string& viaOut)
{
    markedOut = false;
    usedOut = false;
    viaOut.clear();
    if (!join_table(database_)) {
        return false;
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT used_at, via, approved_at FROM join_approvals WHERE steam_id=?", {steamId64}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        usedOut = to_ll(rows.front().columns[0]) != 0;
        // An unused one counts for 7 days; a used one stays.
        markedOut = usedOut || join_launcher::approval_runs(to_ll(rows.front().columns[2]),
                                                            static_cast<long long>(std::time(nullptr)));
        viaOut = rows.front().columns[1].value_or(std::string());
    }
    return true;
}

// At sign-in: ONE transaction makes a one-use code for this Steam account, uses
// it and marks the row used. usedOut false when there is no unused row.
bool InventoryRepository::join_use_mark(unsigned long long steamId64, const std::string& code, bool& usedOut,
                                        std::string& errorOut)
{
    usedOut = false;
    errorOut.clear();
    if (!join_table(database_)) {
        errorOut = database_.last_error();
        return false;
    }
    if (!database_.begin_transaction()) {
        errorOut = database_.last_error();
        return false;
    }
    const auto fail = [this, &errorOut](const std::string& message) {
        if (errorOut.empty()) {
            errorOut = message.empty() ? database_.last_error() : message;
        }
        database_.rollback();
        return false;
    };
    std::vector<DbRow> rows;
    if (!database_.query("SELECT used_at, approved_at FROM join_approvals WHERE steam_id=? FOR UPDATE", {steamId64}, rows)) {
        return fail("");
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    if (rows.empty() || to_ll(rows.front().columns[0]) != 0 ||
        !join_launcher::approval_runs(to_ll(rows.front().columns[1]), now)) {
        database_.rollback();
        return true;  // no unused row, or its 7 days are over: the caller goes on as before
    }
    if (!database_.execute(
            "INSERT INTO invite_codes (code, created_by, created_at, max_uses, use_count, expires_at, for_steam_id)"
            " VALUES (?,?,?,?,?,?,?)",
            {code, 0ULL, now, 1LL, 1LL, now + kJoinCodeSeconds, steamId64})) {
        return fail("");
    }
    // The table's one row per Steam id: a second account can never be made.
    if (!database_.execute("INSERT INTO invite_redemptions (code, steam_id, redeemed_at) VALUES (?,?,?)",
                           {code, steamId64, now})) {
        return fail("This Steam account has already redeemed an invitation code.");
    }
    if (!database_.execute("UPDATE join_approvals SET used_at=? WHERE steam_id=?", {now, steamId64})) {
        return fail("");
    }
    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }
    usedOut = true;
    return true;
}

}  // namespace cs
