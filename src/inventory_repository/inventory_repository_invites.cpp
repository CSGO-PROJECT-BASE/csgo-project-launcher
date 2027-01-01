// ---------------------------------------------------------------------------
// Invite codes.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

namespace cs {

// ---------------------------------------------------------------------------
// Invite codes
// ---------------------------------------------------------------------------

bool InventoryRepository::player_exists(unsigned long long steamId64, bool& existsOut)
{
    existsOut = false;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT 1 FROM players WHERE steam_id=?", {steamId64}, rows)) {
        return false;
    }
    existsOut = !rows.empty();
    return true;
}

bool InventoryRepository::has_invite_redemption(unsigned long long steamId64, bool& redeemedOut)
{
    redeemedOut = false;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT 1 FROM invite_redemptions WHERE steam_id=?", {steamId64}, rows)) {
        return false;
    }
    redeemedOut = !rows.empty();
    return true;
}

namespace {

// How long an invitation code survives without being used.
//
// The clock runs from the last thing that happened to the code: its creation,
// and then each redemption. A single-use code therefore has a week to be used;
// a ten-use code has a week from its last use to find its next one, which is
// what "after a week of not being used" says.
constexpr long long kInviteIdleSeconds = 7LL * 24LL * 60LL * 60LL;
}  // namespace

bool InventoryRepository::create_invite_code(const std::string& code, unsigned long long createdBy, int maxUses)
{
    const long long now = static_cast<long long>(std::time(nullptr));
    return database_.execute(
        "INSERT INTO invite_codes (code, created_by, created_at, max_uses, expires_at)"
        " VALUES (?,?,?,?,?)",
        {code, createdBy, now,
         static_cast<long long>(maxUses < 1 ? 1 : maxUses),
         now + kInviteIdleSeconds});
}

// The Discord bot's codes (POST /v1/invites/for-player, 28 Sep 2026).
bool InventoryRepository::find_player_invite_code(unsigned long long forSteamId, std::string& codeOut)
{
    codeOut.clear();
    const long long now = static_cast<long long>(std::time(nullptr));
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT code FROM invite_codes WHERE for_steam_id=? AND revoked_at=0 AND use_count<max_uses"
            " AND (expires_at=0 OR expires_at>?) ORDER BY created_at DESC LIMIT 1",
            {forSteamId, now}, rows)) {
        return false;
    }
    if (rows.empty()) {
        return true;
    }
    codeOut = rows.front().columns[0].value_or(std::string());
    if (codeOut.empty()) {
        return true;
    }
    return database_.execute("UPDATE invite_codes SET expires_at=? WHERE code=?",
                             {now + kInviteIdleSeconds, codeOut});
}

bool InventoryRepository::create_player_invite_code(const std::string& code, unsigned long long forSteamId)
{
    const long long now = static_cast<long long>(std::time(nullptr));
    return database_.execute(
        "INSERT INTO invite_codes (code, created_by, created_at, max_uses, expires_at, for_steam_id)"
        " VALUES (?,?,?,?,?,?)",
        {code, 0ULL, now, 1LL, now + kInviteIdleSeconds, forSteamId});
}

// 22 Dec 2026: where a new player's request for a code is up to, for the
// launcher's sign-up screen. has_waiting_ only looks: unlike find_ above it
// never gives the code a fresh week.
bool InventoryRepository::has_waiting_player_invite_code(unsigned long long forSteamId, bool& waitingOut)
{
    waitingOut = false;
    const long long now = static_cast<long long>(std::time(nullptr));
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT 1 FROM invite_codes WHERE for_steam_id=? AND revoked_at=0 AND use_count<max_uses"
            " AND (expires_at=0 OR expires_at>?) LIMIT 1",
            {forSteamId, now}, rows)) {
        return false;
    }
    waitingOut = !rows.empty();
    return true;
}

namespace {
// A check state older than this is not shown: the player has most likely
// moved on, and the bot will say something new if they apply again.
constexpr long long kInviteCheckStateSeconds = 14LL * 24LL * 60LL * 60LL;
}  // namespace

bool InventoryRepository::get_invite_check_state(unsigned long long steamId64, std::string& stateOut,
                                                 long long& retryAtOut)
{
    stateOut.clear();
    retryAtOut = 0;
    const long long now = static_cast<long long>(std::time(nullptr));
    std::vector<DbRow> rows;
    if (!database_.query("SELECT state, retry_at FROM invite_check_state WHERE steam_id=? AND updated_at>?",
                         {steamId64, now - kInviteCheckStateSeconds}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        stateOut = rows.front().columns[0].value_or(std::string());
        retryAtOut = to_ll(rows.front().columns[1]);
    }
    return true;
}

bool InventoryRepository::set_invite_check_state(unsigned long long steamId64, const std::string& state,
                                                 long long retryAt)
{
    const long long now = static_cast<long long>(std::time(nullptr));
    return database_.execute(
        "REPLACE INTO invite_check_state (steam_id, state, updated_at, retry_at) VALUES (?,?,?,?)",
        {steamId64, state, now, retryAt < 0 ? 0LL : retryAt});
}

bool InventoryRepository::clear_invite_check_state(unsigned long long steamId64)
{
    return database_.execute("DELETE FROM invite_check_state WHERE steam_id=?", {steamId64});
}

bool InventoryRepository::mark_web_verified(unsigned long long steamId64)
{
    const long long now = static_cast<long long>(std::time(nullptr));
    return database_.execute("INSERT IGNORE INTO invite_web_verified (steam_id, verified_at) VALUES (?,?)",
                             {steamId64, now});
}

bool InventoryRepository::record_web_invite_code(const std::string& code, unsigned long long steamId64)
{
    const long long now = static_cast<long long>(std::time(nullptr));
    return database_.execute("INSERT IGNORE INTO invite_web_codes (code, steam_id, made_at) VALUES (?,?,?)",
                             {code, steamId64, now});
}

bool InventoryRepository::web_code_proves(const std::string& code, unsigned long long steamId64, bool& provesOut)
{
    provesOut = false;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT 1 FROM invite_codes c JOIN invite_web_codes w ON w.code = c.code"
                         " JOIN invite_redemptions r ON r.code = c.code AND r.steam_id = ?"
                         " WHERE c.code = ? AND c.for_steam_id = ? AND w.steam_id = ? AND c.revoked_at = 0 LIMIT 1",
                         {steamId64, code, steamId64, steamId64}, rows)) {
        return false;
    }
    provesOut = !rows.empty();
    return true;
}

bool InventoryRepository::is_web_verified(unsigned long long steamId64, bool& verifiedOut)
{
    verifiedOut = false;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT 1 FROM invite_web_verified WHERE steam_id=?", {steamId64}, rows)) {
        return false;
    }
    verifiedOut = !rows.empty();
    return true;
}

// Stops an invite code.
bool InventoryRepository::revoke_invite_code(const std::string& code, std::string& errorOut)
{
    errorOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT revoked_at FROM invite_codes WHERE code=?", {code}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (rows.empty()) {
        errorOut = "That invite code does not exist.";
        return false;
    }
    if (to_ll(rows.front().columns[0]) != 0) {
        errorOut = "That invite code is already revoked.";
        return false;
    }
    if (!database_.execute("UPDATE invite_codes SET revoked_at=? WHERE code=?",
                           {static_cast<long long>(std::time(nullptr)), code})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Every invite code.
bool InventoryRepository::list_invite_codes(std::vector<InviteCodeRow>& codesOut,
                                            std::vector<InviteRedemptionRow>& redemptionsOut)
{
    codesOut.clear();
    redemptionsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT code, created_by, created_at, max_uses, use_count, revoked_at, expires_at "
            "FROM invite_codes ORDER BY created_at DESC LIMIT 200",
            {}, rows)) {
        return false;
    }
    codesOut.reserve(rows.size());
    for (const auto& row : rows) {
        InviteCodeRow entry;
        entry.code = row.columns[0].value_or("");
        entry.createdBy = to_ull(row.columns[1]);
        entry.createdAt = static_cast<std::time_t>(to_ll(row.columns[2]));
        entry.maxUses = to_int(row.columns[3]);
        entry.useCount = to_int(row.columns[4]);
        entry.revokedAt = static_cast<std::time_t>(to_ll(row.columns[5]));
        entry.expiresAt = static_cast<std::time_t>(to_ll(row.columns[6]));
        codesOut.push_back(std::move(entry));
    }
    rows.clear();
    if (!database_.query(
            "SELECT r.code, r.steam_id, COALESCE(" CS_SHOWN_NAME("p") ",''), r.redeemed_at "
            "FROM invite_redemptions r LEFT JOIN players p ON p.steam_id = r.steam_id "
            "ORDER BY r.redeemed_at DESC LIMIT 400",
            {}, rows)) {
        return false;
    }
    redemptionsOut.reserve(rows.size());
    for (const auto& row : rows) {
        InviteRedemptionRow entry;
        entry.code = row.columns[0].value_or("");
        entry.steamId = to_ull(row.columns[1]);
        entry.persona = row.columns[2].value_or("");
        entry.redeemedAt = static_cast<std::time_t>(to_ll(row.columns[3]));
        redemptionsOut.push_back(std::move(entry));
    }
    return true;
}

// Atomically consumes one use of the code for the steam id (row lock, validity +
// use-count checks inside the transaction).
bool InventoryRepository::redeem_invite_code(const std::string& code, unsigned long long steamId64,
                                             std::string& errorOut)
{
    errorOut.clear();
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
    if (!database_.query(
            "SELECT max_uses, use_count, revoked_at, expires_at, for_steam_id FROM invite_codes"
            " WHERE code=? FOR UPDATE",
            {code}, rows)) {
        return fail("");
    }
    if (rows.empty()) {
        return fail("That invitation code does not exist.");
    }
    // A code the Discord bot made for one Steam account works for that
    // account only (0 = an admin-made code, usable by anybody).
    const unsigned long long forSteamId = to_ull(rows.front().columns[4]);
    if (forSteamId != 0 && forSteamId != steamId64) {
        return fail("That invitation code was made for a different Steam account. "
                    "Sign in with the Steam account you applied with on Discord.");
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    const int maxUses = to_int(rows.front().columns[0]);
    const int useCount = to_int(rows.front().columns[1]);
    if (to_ll(rows.front().columns[2]) != 0) {
        return fail("That invitation code has been revoked.");
    }
    if (useCount >= maxUses) {
        return fail("That invitation code has already been used.");
    }
    // Expiry is enforced HERE rather than by a sweep that marks codes revoked.
    // A sweep would have to run somewhere, would be wrong for as long as it
    // had not run since the deadline passed, and would rewrite rows nobody
    // asked it to touch. Checking at the only moment it matters is exact.
    const long long expiresAt = to_ll(rows.front().columns[3]);
    if (expiresAt != 0 && expiresAt <= now) {
        return fail("That invitation code has expired. Codes lapse after a week unused.");
    }
    if (!database_.execute(
            "INSERT INTO invite_redemptions (code, steam_id, redeemed_at) VALUES (?,?,?)",
            {code, steamId64, now})) {
        return fail("This Steam account has already redeemed an invitation code.");
    }
    // Both counters in one statement: the use, and the deadline the use pushes
    // forward. A multi-use code that keeps being used keeps living; one that
    // stops being used lapses a week later.
    if (!database_.execute(
            "UPDATE invite_codes SET use_count=use_count+1, expires_at=? WHERE code=?",
            {now + kInviteIdleSeconds, code})) {
        return fail("");
    }
    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

}  // namespace cs
