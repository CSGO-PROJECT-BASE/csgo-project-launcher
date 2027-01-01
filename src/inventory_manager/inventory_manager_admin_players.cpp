// ---------------------------------------------------------------------------
// What an admin does to a player: bans, invites, reports, restoring items, rating given back,
// Case Watch access, wallet top-ups.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

#ifndef CS_ADMIN_BUILD
namespace {

// ---------------------------------------------------------------------------
// Admin actions: bans, invites, reports. Thin client wrappers — the hosted
// service re-authorises the sender against admin_whitelist on every call.
// Player builds compile inert stubs only.
// ---------------------------------------------------------------------------

bool admin_stub(std::string& errorOut)
{
    errorOut = "This launcher build has no admin capabilities.";
    return false;
}

}  // namespace

bool InventoryManager::admin_ban_player(unsigned long long, const std::string&, std::time_t, BanScope,
                                        std::string& errorOut)
{ return admin_stub(errorOut); }

bool InventoryManager::admin_unban_player(unsigned long long, BanScope, const std::string&, std::string& errorOut)
{ return admin_stub(errorOut); }

bool InventoryManager::admin_list_bans(std::vector<BanRow>& bansOut, std::string& errorOut)
{ bansOut.clear(); return admin_stub(errorOut); }

bool InventoryManager::admin_generate_invite(int, std::string& codeOut, std::string& errorOut)
{ codeOut.clear(); return admin_stub(errorOut); }

bool InventoryManager::admin_revoke_invite(const std::string&, std::string& errorOut)
{ return admin_stub(errorOut); }

bool InventoryManager::admin_list_invites(std::vector<InviteCodeRow>& codesOut,
                                          std::vector<InviteRedemptionRow>& redemptionsOut,
                                          std::string& errorOut)
{ codesOut.clear(); redemptionsOut.clear(); return admin_stub(errorOut); }

bool InventoryManager::admin_list_reports(std::vector<ReportRow>& reportsOut, std::string& errorOut)
{ reportsOut.clear(); return admin_stub(errorOut); }

bool InventoryManager::admin_player_names(const std::vector<unsigned long long>&,
                                          std::vector<std::pair<unsigned long long, std::string>>& namesOut,
                                          std::string& errorOut)
{ namesOut.clear(); return admin_stub(errorOut); }

bool InventoryManager::admin_resolve_report(unsigned long long, std::string& errorOut)
{ return admin_stub(errorOut); }

bool InventoryManager::admin_restore_items(unsigned long long, const std::string&, long long, long long, bool,
                                           InventoryRepository::RestoreResult& resultOut, std::string& errorOut)
{ resultOut = InventoryRepository::RestoreResult{}; return admin_stub(errorOut); }

bool InventoryManager::admin_elo_refund(const std::string&, unsigned long long, const std::string&, const std::string&,
                                        std::string& jsonOut, std::string& errorOut)
{ jsonOut.clear(); return admin_stub(errorOut); }

bool InventoryManager::admin_watch_access(const std::string&, unsigned long long, const std::string&,
                                          std::string& jsonOut, std::string& errorOut)
{ jsonOut.clear(); return admin_stub(errorOut); }

// The Montage Maker's server recordings (28 Nov 2026): only the host answers
// these, but host_runtime.cpp is in the player build too, so it needs them to
// link (29 Nov 2026: the first real build of the Montage Maker stopped here).
bool InventoryManager::player_match_demos(unsigned long long, int, std::vector<PlayerMatchDemo>& out)
{ out.clear(); std::string unused; return admin_stub(unused); }

bool InventoryManager::player_match_demo_link(unsigned long long, const std::string&, std::string& urlOut,
                                              std::string& errorOut)
{ urlOut.clear(); return admin_stub(errorOut); }

// Case Watch's recording link (7 Dec 2026): only the host answers cases,
// but inventory_progression.cpp is in the player build too, so it needs this to link.
bool InventoryManager::watch_box_demo_link(const std::string&, std::string& urlOut, std::string& errorOut) const
{ urlOut.clear(); return admin_stub(errorOut); }

// The case-copy links (8 Dec 2026): the same reason as above. Without these the
// player build stopped at the link step ("unresolved external symbol").
bool InventoryManager::watch_box_case_link(unsigned long long, const std::string&, unsigned long long,
                                           std::string& urlOut, std::string& errorOut) const
{ urlOut.clear(); return admin_stub(errorOut); }

bool InventoryManager::watch_box_delete_link(unsigned long long, std::string& urlOut, std::string& errorOut) const
{ urlOut.clear(); return admin_stub(errorOut); }

#endif

#ifdef CS_ADMIN_BUILD

// Bans a player, and notes who did it.
bool InventoryManager::admin_ban_player(unsigned long long targetSteamId, const std::string& reason,
                                        std::time_t expiresAt, BanScope scope, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (targetSteamId == 0) {
        errorOut = "Invalid target steam id.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) ||
            !isAdmin || !perms.banPlayers) {
            errorOut = "Admin access denied.";
            return false;
        }
        if (!repository_->ban_player(targetSteamId, reason, status_.steamId64, expiresAt, scope, errorOut)) {
            return false;
        }
        repository_->audit_admin_action(status_.steamId64, "ban", targetSteamId,
            "reason=" + reason + " scope=" + ban_scope_text(scope) +
            " expires=" + (expiresAt == 0 ? "never" : std::to_string(expiresAt)));
        if (eventBroadcaster_) {
            eventBroadcaster_("player.banned", "{\"steamId\":\"" + std::to_string(targetSteamId) + "\"}");
        }
        if (banEnforcer_) {
            banEnforcer_(targetSteamId, true, reason);
        }
        return true;
    }
    std::ostringstream request;
    request << own_request_header()
            << "target=" << targetSteamId << '\n'
            << "reason=" << encode_field(reason) << '\n'
            << "scope=" << ban_scope_text(scope) << '\n'
            << "expires=" << static_cast<long long>(expiresAt) << '\n';
    std::vector<std::string> lines;
    return remote_call("aban", request.str(), lines, errorOut);
}

// `reason` is required (11 Dec 2026, see kLiftReasonNeeded).
bool InventoryManager::admin_unban_player(unsigned long long targetSteamId, BanScope scope,
                                          const std::string& reason, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (targetSteamId == 0) {
        errorOut = "Invalid target steam id.";
        return false;
    }
    if (!lift_reason_ok(reason)) {
        errorOut = kLiftReasonNeeded;
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) ||
            !isAdmin || !perms.banPlayers) {
            errorOut = "Admin access denied.";
            return false;
        }
        if (!repository_->unban_player(targetSteamId, status_.steamId64, &scope, reason, errorOut)) {
            return false;
        }
        repository_->audit_admin_action(status_.steamId64, "unban", targetSteamId,
                                        std::string("scope=") + ban_scope_text(scope) + " reason="
                                            + trim_lift_reason(reason));
        notify_ban_lifted_locked(targetSteamId);
        return true;
    }
    std::ostringstream request;
    request << own_request_header() << "target=" << targetSteamId << '\n'
            << "scope=" << ban_scope_text(scope) << '\n'
            << "reason=" << encode_field(trim_lift_reason(reason)) << '\n';
    std::vector<std::string> lines;
    return remote_call("aunban", request.str(), lines, errorOut);
}

// The list of bans.
bool InventoryManager::admin_list_bans(std::vector<BanRow>& bansOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    bansOut.clear();
    errorOut.clear();
    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) ||
            !isAdmin || !perms.banPlayers) {
            errorOut = "Admin access denied.";
            return false;
        }
        if (!repository_->list_bans(bansOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("abans", own_request_header(), lines, errorOut)) {
        return false;
    }
    for (const auto& line : lines) {
        if (line.rfind("BAN\t", 0) != 0) {
            continue;
        }
        const std::vector<std::string> parts = split_tabs(line);
        if (parts.size() < 7) {
            continue;
        }
        BanRow ban;
        ban.steamId = std::strtoull(parts[1].c_str(), nullptr, 10);
        ban.persona = decode_field(parts[2]);
        ban.reason = decode_field(parts[3]);
        ban.bannedBy = std::strtoull(parts[4].c_str(), nullptr, 10);
        ban.createdAt = static_cast<std::time_t>(std::strtoll(parts[5].c_str(), nullptr, 10));
        ban.expiresAt = static_cast<std::time_t>(std::strtoll(parts[6].c_str(), nullptr, 10));
        // Appended after the original six fields, so an older host that does
        // not send it leaves the historical "everything" default in place.
        if (parts.size() >= 8) {
            ban.scope = ban_scope_from_text(parts[7]);
        }
        bansOut.push_back(std::move(ban));
    }
    return true;
}

// Makes an invite code.
bool InventoryManager::admin_generate_invite(int maxUses, std::string& codeOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    codeOut.clear();
    errorOut.clear();
    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) ||
            !isAdmin || !perms.manageInvites) {
            errorOut = "Admin access denied.";
            return false;
        }
        const std::string code = generate_invite_code();
        if (!repository_->create_invite_code(code, status_.steamId64, maxUses)) {
            errorOut = repository_->last_error();
            return false;
        }
        repository_->audit_admin_action(status_.steamId64, "invite_create", 0,
            "code=" + code + " max_uses=" + std::to_string(maxUses < 1 ? 1 : maxUses));
        codeOut = code;
        return true;
    }
    std::ostringstream request;
    request << own_request_header() << "uses=" << (maxUses < 1 ? 1 : maxUses) << '\n';
    std::vector<std::string> lines;
    if (!remote_call("ainvnew", request.str(), lines, errorOut)) {
        return false;
    }
    codeOut = line_value(lines, "code");
    if (codeOut.empty()) {
        errorOut = "The service did not return a code.";
        return false;
    }
    return true;
}

// Stops an invite code.
bool InventoryManager::admin_revoke_invite(const std::string& code, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) ||
            !isAdmin || !perms.manageInvites) {
            errorOut = "Admin access denied.";
            return false;
        }
        if (!repository_->revoke_invite_code(code, errorOut)) {
            return false;
        }
        repository_->audit_admin_action(status_.steamId64, "invite_revoke", 0, "code=" + code);
        return true;
    }
    std::ostringstream request;
    request << own_request_header() << "code=" << encode_field(code) << '\n';
    std::vector<std::string> lines;
    return remote_call("ainvrevoke", request.str(), lines, errorOut);
}

// The list of invite codes.
bool InventoryManager::admin_list_invites(std::vector<InviteCodeRow>& codesOut,
                                          std::vector<InviteRedemptionRow>& redemptionsOut,
                                          std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    codesOut.clear();
    redemptionsOut.clear();
    errorOut.clear();
    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) ||
            !isAdmin || !perms.manageInvites) {
            errorOut = "Admin access denied.";
            return false;
        }
        if (!repository_->list_invite_codes(codesOut, redemptionsOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("ainvlist", own_request_header(), lines, errorOut)) {
        return false;
    }
    for (const auto& line : lines) {
        const std::vector<std::string> parts = split_tabs(line);
        if (line.rfind("CODE\t", 0) == 0 && parts.size() >= 7) {
            InviteCodeRow entry;
            entry.code = decode_field(parts[1]);
            entry.createdBy = std::strtoull(parts[2].c_str(), nullptr, 10);
            entry.createdAt = static_cast<std::time_t>(std::strtoll(parts[3].c_str(), nullptr, 10));
            entry.maxUses = std::atoi(parts[4].c_str());
            entry.useCount = std::atoi(parts[5].c_str());
            entry.revokedAt = static_cast<std::time_t>(std::strtoll(parts[6].c_str(), nullptr, 10));
            // Only when the host sent it. A host that has not been redeployed
            // yet stops at field 6, and 0 there reads as "no deadline" -- the
            // truth about that host, rather than a deadline invented here.
            if (parts.size() >= 8) {
                entry.expiresAt =
                    static_cast<std::time_t>(std::strtoll(parts[7].c_str(), nullptr, 10));
            }
            codesOut.push_back(std::move(entry));
        } else if (line.rfind("RDMP\t", 0) == 0 && parts.size() >= 5) {
            InviteRedemptionRow entry;
            entry.code = decode_field(parts[1]);
            entry.steamId = std::strtoull(parts[2].c_str(), nullptr, 10);
            entry.persona = decode_field(parts[3]);
            entry.redeemedAt = static_cast<std::time_t>(std::strtoll(parts[4].c_str(), nullptr, 10));
            redemptionsOut.push_back(std::move(entry));
        }
    }
    return true;
}

// Names for a list of bare Steam ids, so a list that arrives as digits can be
// read by a person.
bool InventoryManager::admin_player_names(const std::vector<unsigned long long>& steamIds,
                                          std::vector<std::pair<unsigned long long, std::string>>& namesOut,
                                          std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    namesOut.clear();
    errorOut.clear();
    if (steamIds.empty()) {
        return true;
    }

    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_) {
            errorOut = "No database on this launcher.";
            return false;
        }
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) ||
            !isAdmin || !perms.banPlayers) {
            errorOut = "Admin access denied.";
            return false;
        }
        if (!repository_->player_names(steamIds, namesOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        return true;
    }

    // REMOTE SERVICE, which is the ordinary case for an admin launcher: the
    // database lives on the host and this machine is a client of it.
    //
    // This used to give up here, and that was the bug -- the panel this
    // feature exists for showed Steam ids on every launcher that is not
    // itself the host, which is every launcher an operator actually uses.
    //
    // ONE CALL PER ID, through `psearch`, which every client may already use
    // and which matches an exact steam id as well as a name. A batch verb
    // would be one round trip instead of twenty, but it would also be a new
    // verb -- and a new verb is only answered by a HOST that has been
    // redeployed, so the names would stay missing until that happened. This
    // works against the host that is already running.
    //
    // Bounded, and it STOPS at the first failure rather than working through
    // sixty timeouts: this is a courtesy on a list that is perfectly readable
    // without it, and it must never be the reason a dashboard takes a minute
    // to load.
    constexpr std::size_t kMaxLookups = 60;

    // Your own id, from the session rather than the service: `psearch` leaves
    // the requesting player out of its results on purpose (it is written for
    // "find someone to add"), so an admin who appears in one of these lists
    // would be the one row that never got a name.
    const unsigned long long self = status_.steamId64;
    const std::string selfName = status_.personaName;

    std::unordered_set<unsigned long long> seen;
    for (const unsigned long long id : steamIds) {
        if (id == 0 || !seen.insert(id).second) {
            continue;
        }
        if (seen.size() > kMaxLookups) {
            break;
        }
        if (id == self) {
            if (!selfName.empty()) {
                namesOut.emplace_back(id, selfName);
            }
            continue;
        }
        std::ostringstream request;
        request << own_request_header() << "q=" << encode_field(std::to_string(id)) << '\n';
        std::vector<std::string> lines;
        std::string callError;
        if (!remote_call("psearch", request.str(), lines, callError)) {
            // The service is unreachable or refused. Every following lookup
            // would fail the same way, so stop and hand back what was found:
            // a partly named list beats a dashboard that stalled.
            if (namesOut.empty()) {
                errorOut = callError.empty() ? "Player name lookup failed." : callError;
            }
            return !namesOut.empty();
        }
        for (const auto& line : lines) {
            if (line.rfind("PLAYER\t", 0) != 0) {
                continue;
            }
            const std::vector<std::string> parts = split_tabs(line);
            if (parts.size() < 3) {
                continue;
            }
            // The exact id only. A search for "76561198..." can also match a
            // player who put digits in their name, and the wrong name on a
            // ban row is worse than no name at all.
            if (std::strtoull(parts[1].c_str(), nullptr, 10) != id) {
                continue;
            }
            const std::string shown = decode_field(parts[2]);
            if (!shown.empty()) {
                namesOut.emplace_back(id, shown);
            }
            break;
        }
    }
    return true;
}

// The list of reports.
bool InventoryManager::admin_list_reports(std::vector<ReportRow>& reportsOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    reportsOut.clear();
    errorOut.clear();
    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) ||
            !isAdmin || !perms.moderateReports) {
            errorOut = "Admin access denied.";
            return false;
        }
        if (!repository_->list_reports(reportsOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        for (ReportRow& report : reportsOut) {
            fill_demo_url(report);
        }
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("areports", own_request_header(), lines, errorOut)) {
        return false;
    }
    for (const auto& line : lines) {
        // A chat message of the report above it (9 Dec 2026).
        if (line.rfind("RCHAT\t", 0) == 0) {
            const std::vector<std::string> parts = split_tabs(line);
            if (parts.size() < 9) {
                continue;
            }
            const unsigned long long reportId = std::strtoull(parts[1].c_str(), nullptr, 10);
            for (auto it = reportsOut.rbegin(); it != reportsOut.rend(); ++it) {
                if (it->reportId != reportId) {
                    continue;
                }
                ReportChatLine chatLine;
                chatLine.at = static_cast<std::time_t>(std::strtoll(parts[2].c_str(), nullptr, 10));
                chatLine.source = decode_field(parts[3]);
                chatLine.teamOnly = parts[4] == "1";
                chatLine.matchId = decode_field(parts[5]);
                chatLine.map = decode_field(parts[6]);
                chatLine.name = decode_field(parts[7]);
                chatLine.text = decode_field(parts[8]);
                it->chat.push_back(std::move(chatLine));
                break;
            }
            continue;
        }
        if (line.rfind("REPORT\t", 0) != 0) {
            continue;
        }
        const std::vector<std::string> parts = split_tabs(line);
        if (parts.size() < 10) {
            continue;
        }
        ReportRow report;
        report.reportId = std::strtoull(parts[1].c_str(), nullptr, 10);
        report.reporterSteamId = std::strtoull(parts[2].c_str(), nullptr, 10);
        report.reporterPersona = decode_field(parts[3]);
        report.subjectSteamId = std::strtoull(parts[4].c_str(), nullptr, 10);
        report.subjectPersona = decode_field(parts[5]);
        report.reason = decode_field(parts[6]);
        report.createdAt = static_cast<std::time_t>(std::strtoll(parts[7].c_str(), nullptr, 10));
        report.resolvedAt = static_cast<std::time_t>(std::strtoll(parts[8].c_str(), nullptr, 10));
        report.resolvedBy = std::strtoull(parts[9].c_str(), nullptr, 10);
        if (parts.size() >= 13) {  // an older host sends ten fields
            report.matchId = decode_field(parts[10]);
            report.demoFile = decode_field(parts[11]);
            report.demoUrl = decode_field(parts[12]);
        }
        reportsOut.push_back(std::move(report));
    }
    return true;
}

// Closes a report.
bool InventoryManager::admin_resolve_report(unsigned long long reportId, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) ||
            !isAdmin || !perms.moderateReports) {
            errorOut = "Admin access denied.";
            return false;
        }
        if (!repository_->resolve_report(reportId, status_.steamId64, errorOut)) {
            return false;
        }
        repository_->audit_admin_action(status_.steamId64, "report_resolve", 0,
            "report_id=" + std::to_string(reportId));
        return true;
    }
    std::ostringstream request;
    request << own_request_header() << "report=" << reportId << '\n';
    std::vector<std::string> lines;
    return remote_call("aresolve", request.str(), lines, errorOut);
}

namespace {

// RESTORE<TAB>matched<TAB>restored, then one NAME<TAB>count<TAB>name per row.
void parse_restore_lines(const std::vector<std::string>& lines, InventoryRepository::RestoreResult& out)
{
    out = InventoryRepository::RestoreResult{};
    for (const auto& line : lines) {
        const std::vector<std::string> parts = split_tabs(line);
        if (parts.size() >= 3 && parts[0] == "RESTORE") {
            out.matched = std::atoi(parts[1].c_str());
            out.restored = std::atoi(parts[2].c_str());
        } else if (parts.size() >= 3 && parts[0] == "NAME") {
            out.namesByCount.emplace_back(decode_field(parts[2]), std::atoi(parts[1].c_str()));
        }
    }
}

}  // namespace

// M35 (5.2): restore a player's removed items by delete reason and time window
// (InventoryRepository::restore_removed_items).
bool InventoryManager::admin_restore_items(unsigned long long targetSteamId, const std::string& reason,
                                           long long fromEpoch, long long toEpoch, bool dryRun,
                                           InventoryRepository::RestoreResult& resultOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    resultOut = InventoryRepository::RestoreResult{};
    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) || !isAdmin ||
            !perms.spawnItems) {
            errorOut = "Admin access denied.";
            return false;
        }
        if (!repository_->restore_removed_items(targetSteamId, reason, fromEpoch, toEpoch, dryRun, resultOut,
                                                errorOut)) {
            return false;
        }
        if (!dryRun && resultOut.restored > 0) {
            repository_->audit_admin_action(status_.steamId64, "restore", targetSteamId,
                                            std::to_string(resultOut.restored) + " row(s), reason='" + reason +
                                                "', window " + std::to_string(fromEpoch) + ".." +
                                                std::to_string(toEpoch));
        }
        return true;
    }
    std::ostringstream request;
    request << own_request_header() << "target=" << targetSteamId << '\n'
            << "reason=" << encode_field(reason) << '\n'
            << "from=" << fromEpoch << '\n'
            << "to=" << toEpoch << '\n'
            << "dry=" << (dryRun ? 1 : 0) << '\n';
    std::vector<std::string> lines;
    if (!remote_call("arestore", request.str(), lines, errorOut)) {
        return false;
    }
    parse_restore_lines(lines, resultOut);
    return true;
}

// ---- Rating given back by a moderator (6 Dec 2026) -------------------------
//
// For a player who lost rating through no fault of their own, such as a game
// crash in the final round after being there the whole match. The amount is
// always exactly what that one map took, given back once; nobody types a
// number. Rules in InventoryRepository::elo_refund_give.
bool InventoryManager::elo_refund_action_locked(unsigned long long actorSteamId, const std::string& what,
                                                unsigned long long targetSteamId, const std::string& matchId,
                                                const std::string& reason, std::string& jsonOut,
                                                std::string& errorOut)
{
    jsonOut.clear();
    errorOut.clear();
    if (!repository_) {
        errorOut = "No database on this host.";
        return false;
    }
    if (targetSteamId == 0) {
        errorOut = "That player could not be identified.";
        return false;
    }
    if (what == "list") {
        return repository_->elo_refund_list(targetSteamId, jsonOut, errorOut);
    }
    if (what != "give") {
        errorOut = "Unknown rating action.";
        return false;
    }
    InventoryRepository::EloRefundDone done;
    if (!repository_->elo_refund_give(actorSteamId, targetSteamId, matchId, reason, done, errorOut)) {
        return false;
    }
    repository_->audit_admin_action(actorSteamId, "elo_refund", targetSteamId,
                                    "+" + std::to_string(done.amount) + " " + done.mode + " rating for map " +
                                        matchId + " (" + done.mapName + "), " + std::to_string(done.ratingBefore) +
                                        " to " + std::to_string(done.ratingAfter) + ", reason: " + reason);
    log_info("invsvc", "moderator " + std::to_string(actorSteamId) + " gave back " + std::to_string(done.amount) +
                           " " + done.mode + " rating to " + std::to_string(targetSteamId) + " for " + matchId);
    const std::string who = done.playerName.empty() ? std::to_string(targetSteamId) : done.playerName;
    json::Value result = json::Value::object();
    result.set("amount", done.amount);
    result.set("ratingBefore", done.ratingBefore);
    result.set("ratingAfter", done.ratingAfter);
    result.set("mode", done.mode);
    result.set("message", "Gave " + std::to_string(done.amount) + " " +
                              std::string(done.mode == "wingman" ? "Wingman" : "competitive") +
                              " rating back to " + who + ". Their rating is now " +
                              std::to_string(done.ratingAfter) + ".");
    jsonOut = result.serialize();
    return true;
}

// Give back rating a player lost through no fault of their own (6 Dec 2026), for
// example a game crash in the final round. `what` is "list" (the player's recent
// maps, each saying whether it can be given back) or "give" (one map's loss
// given back, with a reason).
bool InventoryManager::admin_elo_refund(const std::string& what, unsigned long long targetSteamId,
                                        const std::string& matchId, const std::string& reason, std::string& jsonOut,
                                        std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    jsonOut.clear();
    errorOut.clear();
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_) {
            errorOut = "No database on this launcher.";
            return false;
        }
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) || !isAdmin
            || !(perms.moderateReports || perms.banPlayers)) {
            errorOut = "Admin access denied.";
            return false;
        }
        return elo_refund_action_locked(status_.steamId64, what, targetSteamId, matchId, reason, jsonOut, errorOut);
    }
    std::ostringstream request;
    request << own_request_header() << "what=" << encode_field(what) << '\n'
            << "target=" << targetSteamId << '\n'
            << "match=" << encode_field(matchId) << '\n'
            << "reason=" << encode_field(reason) << '\n';
    std::vector<std::string> lines;
    if (!remote_call("aelorefund", request.str(), lines, errorOut)) {
        if (errorOut.find("Unknown action") != std::string::npos) {
            errorOut = "The host has not been updated for giving rating back yet. Put this launcher build on the "
                       "host and restart it.";
        }
        return false;
    }
    jsonOut = line_value(lines, "json");
    if (jsonOut.empty()) {
        errorOut = "The host sent nothing back.";
        return false;
    }
    return true;
}

// The admin fill-in boxes (20 Dec 2026): see admin_find_players in the header.
//
// The whole player list is never read here: backendMutex_ is held, and every
// match, save and quick open would wait on it. A thread of its own reads it
// with its own connection and swaps it in (review, 20 Dec 2026).
void InventoryManager::start_player_lookup_read_locked()
{
    if (playerLookupReading_) {
        return;
    }
    DatabaseSettings settings;
    {
        std::lock_guard<std::mutex> listing(listingReadMutex_);
        if (!listingReadEnabled_) {
            return;  // not the host, or the host is going down
        }
        settings = listingReadSettings_;
    }
    if (playerLookupThread_.joinable()) {
        playerLookupThread_.join();  // the last read, already finished
    }
    playerLookupReading_ = true;
    playerLookupThread_ = std::thread([this, settings]() {
        auto fresh = std::make_shared<PlayerLookup>();
        std::string error;
        bool ok = false;
        {
            DatabaseManager database;
            if (!database.connect(settings)) {
                error = "The player list could not be read: no database connection.";
            } else {
                InventoryRepository repository(database);
                std::vector<PlayerLookupEntry> players;
                if (repository.load_player_lookup(players)) {
                    fresh->replace(std::move(players));  // the folding work, unlocked too
                    ok = true;
                } else {
                    error = "The player list could not be read: " + repository.last_error();
                }
                database.disconnect();
            }
        }
        std::lock_guard<std::mutex> lock(playerLookupMutex_);
        if (ok) {
            playerLookup_ = std::move(fresh);
            playerLookupError_.clear();
        } else {
            playerLookupError_ = error;  // a list that could not be read again is still a good list
        }
        playerLookupReadAt_ = std::chrono::steady_clock::now();
        playerLookupReading_ = false;
    });
}

// Finds players by a part of their name or their Steam id.
bool InventoryManager::find_players_locked(const std::string& typed, int limit,
                                           std::vector<PlayerLookupHit>& playersOut, bool& moreOut,
                                           std::string& errorOut)
{
    using Clock = std::chrono::steady_clock;
    constexpr int kMostShown = 12;
    const std::size_t shown = static_cast<std::size_t>(std::clamp(limit, 1, kMostShown));
    playersOut.clear();
    moreOut = false;

    // Read again at most every two minutes, and only while somebody is
    // typing. Until the new one is in, the one there is answers.
    std::shared_ptr<const PlayerLookup> list;
    Clock::duration age{};
    {
        std::lock_guard<std::mutex> lock(playerLookupMutex_);
        age = Clock::now() - playerLookupReadAt_;
        if (!playerLookup_ || age > std::chrono::minutes(2)) {
            start_player_lookup_read_locked();
        }
        list = playerLookup_;
        if (!list) {
            errorOut = playerLookupReading_ || playerLookupError_.empty()
                           ? "Getting the player list ready. Type again in a moment."
                           : playerLookupError_;
            if (!playerLookupReading_) {
                return false;
            }
        }
    }
    if (list) {
        playersOut = list->search(typed, shown, moreOut);
    }
    if (playersOut.empty()) {
        const std::size_t from = typed.find_first_not_of(" \t");
        const std::string id = from == std::string::npos ? std::string()
                                                         : typed.substr(from, typed.find_last_not_of(" \t") - from + 1);
        if (id.size() == 17 && id.find_first_not_of("0123456789") == std::string::npos) {
            // A whole Steam ID the list has not got: asked for by itself, one row.
            std::vector<PlayerLookupEntry> one;
            if (repository_->load_player_lookup_one(std::strtoull(id.c_str(), nullptr, 10), one) && !one.empty()) {
                PlayerLookupHit hit;
                hit.player = std::move(one.front());
                hit.matched = "id";
                playersOut.push_back(std::move(hit));
            }
        } else if (list && age > std::chrono::seconds(20)) {
            // Nobody by that name: somebody who joined a moment ago, perhaps.
            // Read again in the background; the next key finds them.
            std::lock_guard<std::mutex> lock(playerLookupMutex_);
            start_player_lookup_read_locked();
        }
    }
    if (!list && playersOut.empty()) {
        return false;  // errorOut says the list is on its way
    }
    errorOut.clear();

    // Bans and "seen" change while the list is kept, so they are read now, for
    // the few players shown.
    std::vector<unsigned long long> ids;
    for (const auto& hit : playersOut) {
        ids.push_back(hit.player.steamId);
    }
    std::set<unsigned long long> banned;
    static_cast<void>(repository_->banned_among(ids, banned));
    for (auto& hit : playersOut) {
        hit.banned = banned.count(hit.player.steamId) != 0;
        hit.player.lastSeenAt = std::max<long long>(hit.player.lastSeenAt,
                                                    repository_->last_heard_from(hit.player.steamId));
    }
    return true;
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::admin_find_players(const std::string& typed, int limit,
                                          std::vector<PlayerLookupHit>& playersOut, bool& moreOut, bool& basicOut,
                                          std::string& errorOut)
{
    std::vector<std::string> lines;
    {
        std::lock_guard<std::mutex> lock(backendMutex_);
        playersOut.clear();
        moreOut = false;
        basicOut = false;
        errorOut.clear();
        if (status_.backendMode == BackendMode::HostDatabase) {
            AdminPermissions perms;
            bool isAdmin = false;
            if (!repository_ || !repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) || !isAdmin) {
                errorOut = "Admin access denied.";
                return false;
            }
            return find_players_locked(typed, limit, playersOut, moreOut, errorOut);
        }
        std::ostringstream request;
        request << own_request_header() << "q=" << encode_field(typed) << '\n' << "limit=" << limit << '\n';
        if (!remote_call("afindplayer", request.str(), lines, errorOut)) {
            if (errorOut.find("Unknown action") == std::string::npos) {
                return false;
            }
            basicOut = true;
        }
    }
    if (basicOut) {
        // A host from before this: the old search, which knows names and ids.
        std::vector<std::pair<unsigned long long, std::string>> players;
        if (!search_players(typed, players, errorOut)) {
            return false;
        }
        for (auto& player : players) {
            PlayerLookupHit hit;
            hit.player.steamId = player.first;
            hit.player.name = std::move(player.second);
            hit.matched = "name";
            playersOut.push_back(std::move(hit));
        }
        for (auto& hit : playersOut) {
            const std::string name = fold_player_name(hit.player.name);
            hit.sameName = static_cast<int>(std::count_if(playersOut.begin(), playersOut.end(), [&name](const auto& other) {
                               return fold_player_name(other.player.name) == name;
                           })) - 1;
        }
        return true;
    }
    moreOut = line_value(lines, "more") == "1";
    for (const auto& line : lines) {
        if (line.rfind("FOUND\t", 0) != 0) {
            continue;
        }
        const std::vector<std::string> parts = split_tabs(line);
        if (parts.size() < 10) {
            continue;
        }
        PlayerLookupHit hit;
        hit.player.steamId = std::strtoull(parts[1].c_str(), nullptr, 10);
        hit.player.name = decode_field(parts[2]);
        hit.player.steamName = decode_field(parts[3]);
        hit.player.discord = decode_field(parts[4]);
        hit.player.lastSeenAt = std::strtoll(parts[5].c_str(), nullptr, 10);
        hit.player.createdAt = std::strtoll(parts[6].c_str(), nullptr, 10);
        hit.banned = parts[7] == "1";
        hit.sameName = std::atoi(parts[8].c_str());
        hit.matched = parts[9];
        for (std::size_t i = 10; i < parts.size(); ++i) {
            hit.player.earlier.push_back(decode_field(parts[i]));
        }
        playersOut.push_back(std::move(hit));
    }
    return true;
}

// Case Watch access given by hand (7 Dec 2026). Same people as giving
// rating back: moderateReports or banPlayers. Rules in
// watch_access_action_locked (inventory_progression.cpp).
bool InventoryManager::admin_watch_access(const std::string& what, unsigned long long targetSteamId,
                                          const std::string& reason, std::string& jsonOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    jsonOut.clear();
    errorOut.clear();
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_) {
            errorOut = "No database on this launcher.";
            return false;
        }
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) || !isAdmin
            || !(perms.moderateReports || perms.banPlayers)) {
            errorOut = "Admin access denied.";
            return false;
        }
        return watch_access_action_locked(status_.steamId64, what, targetSteamId, reason, jsonOut, errorOut);
    }
    std::ostringstream request;
    request << own_request_header() << "what=" << encode_field(what) << '\n'
            << "target=" << targetSteamId << '\n'
            << "reason=" << encode_field(reason) << '\n';
    std::vector<std::string> lines;
    if (!remote_call("awatchaccess", request.str(), lines, errorOut)) {
        if (errorOut.find("Unknown action") != std::string::npos) {
            errorOut = "The host has not been updated for Case Watch access yet. Put this launcher build on the "
                       "host and restart it.";
        }
        return false;
    }
    jsonOut = line_value(lines, "json");
    if (jsonOut.empty()) {
        errorOut = "The host sent nothing back.";
        return false;
    }
    return true;
}

#endif

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::admin_credit_wallet(unsigned long long targetSteamId, long long cents,
                                           const std::string& note, long long& balanceAfterOut,
                                           std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    balanceAfterOut = -1;
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    // Blank target = yourself, exactly as the grants panel's empty "Spawn to:"
    // field has always meant.
    const unsigned long long target = targetSteamId == 0 ? status_.steamId64 : targetSteamId;
    if (target == 0) {
        errorOut = "That player could not be identified.";
        return false;
    }
    if (!validate_wallet_topup(cents, errorOut)) {
        return false;
    }

    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) || !isAdmin ||
            !perms.creditWallet) {
            errorOut = "Admin access denied.";
            return false;
        }
        // A FRESH key per press. The season rollover's key is deterministic
        // because a retry must not pay twice; a top-up's must not be, because
        // pressing the button twice means two top-ups and a deterministic key
        // would silently swallow the second.
        bool alreadyApplied = false;
        if (!repository_->credit_wallet_cents(target, cents, "admin_credit",
                                              "admin:" + generate_wallet_ref(), status_.steamId64,
                                              note, balanceAfterOut, alreadyApplied, errorOut)) {
            return false;
        }
        repository_->audit_admin_action(status_.steamId64, "wallet_credit", target,
                                        std::to_string(cents) + "c" +
                                            (note.empty() ? std::string() : " -- " + note));
        if (eventBroadcaster_) {
            eventBroadcaster_("inv.update", "{\"steamId\":\"" + std::to_string(target) + "\"}");
        }
        return true;
    }

    std::ostringstream request;
    request << own_request_header() << "target=" << target << '\n'
            << "amount=" << cents << '\n'
            << "note=" << encode_field(note) << '\n';
    std::vector<std::string> lines;
    if (!remote_call("wcredit", request.str(), lines, errorOut)) {
        return false;
    }
    balanceAfterOut = std::strtoll(line_value(lines, "balance").c_str(), nullptr, 10);
    return true;
}

}  // namespace cs
