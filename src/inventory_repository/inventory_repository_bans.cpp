// ---------------------------------------------------------------------------
// Bans: checking, giving, lifting and listing them.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

namespace cs {

// True (bannedOut) when the steam id has a ban row that is not lifted, not
// expired, and in force at the door named by `at`: a row scoped `all` answers
// every door, a scoped row only its own.
bool InventoryRepository::get_active_ban(unsigned long long steamId64, bool& bannedOut, BanRow& banOut,
                                         BanScope at)
{
    bannedOut = false;
    banOut = BanRow{};
    const long long now = static_cast<long long>(std::time(nullptr));

    // Auto-lift expired bans so history shows when they ended -- but READ
    // first (M28). The unconditional UPDATE ran on every request of every
    // player (this is the ban gate), and on the VPS an UPDATE that changes
    // nothing still costs a disk flush: the host log showed it at up to
    // 500 ms, holding the host lock. Now a write happens only when a ban
    // has actually expired, which is once per ban, ever.
    {
        std::vector<DbRow> expiredRows;
        if (!database_.query(
                "SELECT 1 FROM player_bans WHERE steam_id=? AND lifted_at=0 AND expires_at<>0 AND expires_at<=? LIMIT 1",
                {steamId64, now}, expiredRows)) {
            return false;
        }
        if (!expiredRows.empty() &&
            !database_.execute(
                "UPDATE player_bans SET lifted_at=expires_at WHERE steam_id=? AND lifted_at=0 "
                "AND expires_at<>0 AND expires_at<=?",
                {steamId64, now})) {
            return false;
        }
    }

    // A row scoped `all` answers at every door; a scoped row only at its own.
    // Asking `at = All` therefore means "is there any active ban", which is
    // what the admin views and the pre-scope callers want.
    std::vector<DbRow> rows;
    const std::string scopeClause =
        at == BanScope::All ? std::string() : std::string(" AND scope IN ('all',?)");
    std::vector<DbValue> params{steamId64};
    if (at != BanScope::All) {
        params.emplace_back(std::string(ban_scope_text(at)));
    }
    if (!database_.query(
            "SELECT ban_id, steam_id, reason, banned_by, created_at, expires_at, scope "
            "FROM player_bans WHERE steam_id=? AND lifted_at=0" + scopeClause +
            " ORDER BY ban_id DESC LIMIT 1",
            params, rows)) {
        return false;
    }
    if (rows.empty()) {
        return true;
    }
    const DbRow& row = rows.front();
    banOut.banId = to_ull(row.columns[0]);
    banOut.steamId = to_ull(row.columns[1]);
    banOut.reason = row.columns[2].value_or("");
    banOut.bannedBy = to_ull(row.columns[3]);
    banOut.createdAt = static_cast<std::time_t>(to_ll(row.columns[4]));
    banOut.expiresAt = static_cast<std::time_t>(to_ll(row.columns[5]));
    banOut.scope = ban_scope_from_text(row.columns[6].value_or("all"));
    bannedOut = true;
    return true;
}

// Inserts a ban row (expiresAt 0 = permanent). Fails when an active ban already
// covers the same door, or the target is whitelisted as an admin.
bool InventoryRepository::ban_player(unsigned long long steamId64, const std::string& reason,
                                     unsigned long long bannedBy, std::time_t expiresAt, BanScope scope,
                                     std::string& errorOut)
{
    errorOut.clear();

    // Admins cannot ban other whitelisted admins (remove the whitelist row
    // first) — prevents a single compromised admin account from locking the
    // rest of the staff out.
    // 22 Dec 2026: an account on the list whose sign-in was not proved through
    // Steam is not protected: it may be somebody holding an admin's old one.
    AdminPermissions targetPerms;
    bool targetIsAdmin = false;
    if (!get_admin_permissions(steamId64, targetPerms, targetIsAdmin)) {
        errorOut = database_.last_error();
        return false;
    }
    if (targetIsAdmin) {
        errorOut = "That player is on the admin whitelist. Remove them from admin_whitelist first.";
        return false;
    }

    // Only a ban that already covers THIS door is a duplicate: a player kept
    // out of matchmaking may still earn a launcher ban, and vice versa.
    bool alreadyBanned = false;
    BanRow existing;
    if (!get_active_ban(steamId64, alreadyBanned, existing, scope)) {
        errorOut = database_.last_error();
        return false;
    }
    if (alreadyBanned) {
        errorOut = std::string("That player already has an active ") +
                   (existing.scope == BanScope::All ? "" : ban_scope_text(existing.scope)) + " ban.";
        return false;
    }

    if (!database_.execute(
            "INSERT INTO player_bans (steam_id, reason, banned_by, created_at, expires_at, scope) "
            "VALUES (?,?,?,?,?,?)",
            {steamId64,
             reason.empty() ? std::string("No reason specified.") : reason,
             bannedBy,
             static_cast<long long>(std::time(nullptr)),
             static_cast<long long>(expiresAt),
             std::string(ban_scope_text(scope))})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Marks the steam id's active ban rows as lifted. `scope` lifts only the rows
// written with exactly that scope; nullptr lifts all of them.
bool InventoryRepository::unban_player(unsigned long long steamId64, unsigned long long liftedBy,
                                       const BanScope* scope, const std::string& reason, std::string& errorOut)
{
    errorOut.clear();
    if (!lift_reason_ok(reason)) {
        errorOut = kLiftReasonNeeded;
        return false;
    }
    bool banned = false;
    BanRow existing;
    if (!get_active_ban(steamId64, banned, existing, BanScope::All)) {
        errorOut = database_.last_error();
        return false;
    }
    if (!banned) {
        errorOut = "That player has no active ban.";
        return false;
    }
    // EXACT scope match, not the "does it cover this door" rule get_active_ban
    // uses: lifting the matchmaking ban must not quietly lift an everything
    // ban that happens to cover matchmaking too.
    std::vector<DbValue> params{static_cast<long long>(std::time(nullptr)), liftedBy, trim_lift_reason(reason),
                                steamId64};
    std::string sql = "UPDATE player_bans SET lifted_at=?, lifted_by=?, lift_reason=? WHERE steam_id=? AND lifted_at=0";
    if (scope != nullptr) {
        sql += " AND scope=?";
        params.emplace_back(std::string(ban_scope_text(*scope)));
    }
    if (!database_.execute(sql, params)) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Currently active bans (not lifted, not expired), newest first.
bool InventoryRepository::list_bans(std::vector<BanRow>& bansOut)
{
    bansOut.clear();
    const long long now = static_cast<long long>(std::time(nullptr));
    std::vector<DbRow> rows;
    if (!database_.query(
            // 11 Nov 2026 crash fix: the loop below reads columns[8] (the
            // Discord id), so the query must return it. Without it the host
            // read past the end of the row and crashed (CRT invalid parameter).
            "SELECT b.ban_id, b.steam_id, COALESCE(" CS_SHOWN_NAME("p") ",''), b.reason, b.banned_by, b.created_at, b.expires_at, b.scope, "
            "COALESCE(d.discord_user_id, 0) "
            "FROM player_bans b LEFT JOIN players p ON p.steam_id = b.steam_id "
            "LEFT JOIN player_discord d ON d.steam_id = b.steam_id "
            "WHERE b.lifted_at=0 AND (b.expires_at=0 OR b.expires_at>?) "
            "ORDER BY b.ban_id DESC LIMIT 200",
            {now}, rows)) {
        return false;
    }
    bansOut.reserve(rows.size());
    for (const auto& row : rows) {
        BanRow ban;
        ban.banId = to_ull(row.columns[0]);
        ban.steamId = to_ull(row.columns[1]);
        ban.persona = row.columns[2].value_or("");
        ban.reason = row.columns[3].value_or("");
        ban.bannedBy = to_ull(row.columns[4]);
        ban.createdAt = static_cast<std::time_t>(to_ll(row.columns[5]));
        ban.expiresAt = static_cast<std::time_t>(to_ll(row.columns[6]));
        ban.scope = ban_scope_from_text(row.columns[7].value_or("all"));
        {
            const unsigned long long discordId = row.columns.size() > 8 ? to_ull(row.columns[8]) : 0;
            ban.discordId = discordId == 0 ? std::string() : std::to_string(discordId);
        }
        bansOut.push_back(std::move(ban));
    }
    return true;
}

bool InventoryRepository::list_permanent_bans(std::vector<BanRow>& bansOut)
{
    // 10 Nov 2026 (round 2): the Discord bot bans the Discord account of every
    // player banned for good. Read-only; ix_player_bans_open answers it.
    bansOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT b.ban_id, b.steam_id, COALESCE(" CS_SHOWN_NAME("p") ",''), b.reason, b.banned_by, b.created_at,"
            " b.expires_at, b.scope, COALESCE(d.discord_user_id, 0)"
            " FROM player_bans b LEFT JOIN players p ON p.steam_id = b.steam_id"
            // 11 Nov 2026: the Discord id the host saved, linked or not, so
            // the bot can still ban the right account (cogs/host_bans.py).
            " LEFT JOIN player_discord d ON d.steam_id = b.steam_id"
            " WHERE b.lifted_at = 0 AND b.expires_at = 0"
            " ORDER BY b.ban_id",
            {}, rows)) {
        return false;
    }
    bansOut.reserve(rows.size());
    for (const auto& row : rows) {
        BanRow ban;
        ban.banId = to_ull(row.columns[0]);
        ban.steamId = to_ull(row.columns[1]);
        ban.persona = row.columns[2].value_or("");
        ban.reason = row.columns[3].value_or("");
        ban.bannedBy = to_ull(row.columns[4]);
        ban.createdAt = static_cast<std::time_t>(to_ll(row.columns[5]));
        ban.expiresAt = static_cast<std::time_t>(to_ll(row.columns[6]));
        ban.scope = ban_scope_from_text(row.columns[7].value_or("all"));
        // 11 Dec 2026: this was selected but never filled in, so the bot never
        // had the host's Discord id to fall back on.
        {
            const unsigned long long discordId = row.columns.size() > 8 ? to_ull(row.columns[8]) : 0;
            ban.discordId = discordId == 0 ? std::string() : std::to_string(discordId);
        }
        bansOut.push_back(std::move(ban));
    }
    return true;
}

// Permanent bans a member of staff lifted since `since` (11 Dec 2026), with the
// reason they gave, so the Discord bot can say why when it lifts the Discord ban
// and tell the player. Newest first, at most 200.
bool InventoryRepository::list_recently_lifted_bans(long long since, std::vector<BanRow>& bansOut)
{
    bansOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT b.ban_id, b.steam_id, COALESCE(" CS_SHOWN_NAME("p") ",''), b.reason, b.scope, b.lifted_at,"
            " b.lift_reason, COALESCE(d.discord_user_id, 0)"
            " FROM player_bans b LEFT JOIN players p ON p.steam_id = b.steam_id"
            " LEFT JOIN player_discord d ON d.steam_id = b.steam_id"
            // Lifted by a person (lifted_by is 0 when a timed ban ran out), and
            // only permanent bans: those are the only ones the bot acts on.
            " WHERE b.lifted_at > ? AND b.lifted_by <> 0 AND b.expires_at = 0"
            " ORDER BY b.lifted_at DESC LIMIT 200",
            {since}, rows)) {
        return false;
    }
    bansOut.reserve(rows.size());
    for (const auto& row : rows) {
        BanRow ban;
        ban.banId = to_ull(row.columns[0]);
        ban.steamId = to_ull(row.columns[1]);
        ban.persona = row.columns[2].value_or("");
        ban.reason = row.columns[3].value_or("");
        ban.scope = ban_scope_from_text(row.columns[4].value_or("all"));
        ban.liftedAt = static_cast<std::time_t>(to_ll(row.columns[5]));
        ban.liftReason = row.columns[6].value_or("");
        const unsigned long long discordId = to_ull(row.columns[7]);
        ban.discordId = discordId == 0 ? std::string() : std::to_string(discordId);
        bansOut.push_back(std::move(ban));
    }
    return true;
}

}  // namespace cs
