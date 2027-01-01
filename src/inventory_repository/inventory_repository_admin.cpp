// ---------------------------------------------------------------------------
// Admin permissions and the admin audit log.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

#include "csgo_project/admin_proof.hpp"

namespace cs {

// ---------------------------------------------------------------------------
// Admin whitelist / audit
// ---------------------------------------------------------------------------

bool InventoryRepository::get_admin_permissions(unsigned long long steamId64, AdminPermissions& permsOut,
                                                bool& isAdminOut, bool* needsProofOut)
{
    if (needsProofOut != nullptr) {
        *needsProofOut = false;
    }
    if (!get_listed_admin_permissions(steamId64, permsOut, isAdminOut)) {
        return false;
    }
    if (!isAdminOut) {
        return true;
    }
    bool proved = false;
    const bool answered = admin_proof::proved(database_, steamId64, proved);
    if (!proved) {
        permsOut = AdminPermissions{};
        isAdminOut = false;
        if (needsProofOut != nullptr) {
            *needsProofOut = answered;
        }
    }
    return answered;
}

// The bare list, for what admin_proof.hpp says is not a right being used.
bool InventoryRepository::get_listed_admin_permissions(unsigned long long steamId64,
                                                       AdminPermissions& permsOut, bool& isAdminOut)
{
    permsOut = AdminPermissions{};
    isAdminOut = false;
    std::vector<DbRow> rows;
    // The five-column read, then the original four if the database has never
    // heard of the fifth.
    //
    // THE FALLBACK IS NOT DEFENSIVENESS FOR ITS OWN SAKE. The migration that
    // adds can_credit_wallet is `ADD COLUMN IF NOT EXISTS`, which is MariaDB
    // syntax that MySQL 8 rejects outright -- and kMigrationStatements is
    // deliberately non-fatal and silent, because a repair that refuses to start
    // the host is worse than the fault it fixes. So there is a real host on
    // which that column never appears. Without this fallback, the SELECT would
    // error and EVERY admin check on that host would answer "not an admin" --
    // bans, invites, reports and the shop, none of which have anything to do
    // with wallets. One missing capability must not cost an operator the other
    // four.
    if (!database_.query(
            "SELECT can_spawn_items, can_ban_players, can_manage_invites, can_moderate_reports, "
            "can_credit_wallet FROM admin_whitelist WHERE steam_id=?",
            {steamId64}, rows) &&
        !database_.query(
            "SELECT can_spawn_items, can_ban_players, can_manage_invites, can_moderate_reports "
            "FROM admin_whitelist WHERE steam_id=?",
            {steamId64}, rows)) {
        return false;
    }
    if (rows.empty()) {
        return true;  // not an admin — not an error
    }
    permsOut.spawnItems = to_int(rows.front().columns[0]) != 0;
    permsOut.banPlayers = to_int(rows.front().columns[1]) != 0;
    permsOut.manageInvites = to_int(rows.front().columns[2]) != 0;
    permsOut.moderateReports = to_int(rows.front().columns[3]) != 0;
    // A host whose migration has not applied answers four columns, not five.
    // Reading past the end would be undefined; a missing column reads as "not
    // granted", which is the safe direction for a permission to fail in.
    permsOut.creditWallet =
        rows.front().columns.size() > 4 && to_int(rows.front().columns[4]) != 0;
    isAdminOut = true;
    return true;
}

namespace {

// H4: every one of the ~30 call sites ignores this bool, and that is not
// going to change -- an audit write must never fail the admin action it is
// describing. What it must not do is fail SILENTLY: "an admin action can
// succeed unaudited" with nothing anywhere saying so is how an audit log
// becomes evidence of the wrong thing. So the failure is reported here, once,
// where it happens, and counted so the host heartbeat can show it.
static std::atomic<unsigned long long> g_auditFailures{0};
}  // namespace

unsigned long long admin_audit_failure_count()
{
    return g_auditFailures.load();
}

// Append-only audit trail for every privileged action (who, what, target, when +
// free-form detail). This method only ever INSERTs.
bool InventoryRepository::audit_admin_action(unsigned long long actorSteamId, const std::string& action,
                                             unsigned long long targetSteamId, const std::string& detail)
{
    const bool ok = database_.execute(
        "INSERT INTO admin_audit_log (actor_steam_id, action, target_steam_id, detail, created_at) "
        "VALUES (?,?,?,?,?)",
        {actorSteamId, action, targetSteamId,
         cut_utf8_bytes(detail, 1024),
         static_cast<long long>(std::time(nullptr))});
    if (!ok) {
        g_auditFailures.fetch_add(1);
        log_error("audit", "UNAUDITED admin action '" + action + "' by " +
                               std::to_string(actorSteamId) + " on " + std::to_string(targetSteamId) +
                               ": " + database_.last_error());
    }
    return ok;
}

// ---------------------------------------------------------------------------
// Bans
// ---------------------------------------------------------------------------

const char* ban_scope_text(BanScope scope)
{
    switch (scope) {
        case BanScope::Launcher: return "launcher";
        case BanScope::Matchmaking: return "matchmaking";
        case BanScope::All: break;
    }
    return "all";
}

BanScope ban_scope_from_text(const std::string& text)
{
    if (text == "launcher") {
        return BanScope::Launcher;
    }
    if (text == "matchmaking") {
        return BanScope::Matchmaking;
    }
    return BanScope::All;
}

}  // namespace cs
