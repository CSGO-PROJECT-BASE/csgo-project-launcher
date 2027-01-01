// ---------------------------------------------------------------------------
// The Season Pass, admin side: Stars by hand and the pass for everyone.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::admin_grant_stars(unsigned long long targetSteamId, long long stars, bool earned,
                                         const std::string& note, long long& earnedOut, long long& balanceOut,
                                         std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    earnedOut = 0;
    balanceOut = 0;
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (targetSteamId == 0) {
        errorOut = "Choose a player.";
        return false;
    }
    if (stars == 0 || stars < -100000 || stars > 100000) {
        errorOut = "A Star grant is between -100000 and 100000, and not 0.";
        return false;
    }

    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) || !isAdmin ||
            !perms.spawnItems) {
            errorOut = "Admin access denied.";
            return false;
        }
        bool exists = false;
        if (!repository_->player_exists(targetSteamId, exists) || !exists) {
            errorOut = "That player is not registered on this backend.";
            return false;
        }
        const InventoryRepository::StarSeason season =
            repository_->star_season_at(static_cast<long long>(std::time(nullptr)));
        bool alreadyApplied = false;
        if (!repository_->credit_stars(targetSteamId, season.number, earned ? stars : 0, earned ? 0 : stars, "admin",
                                       "admin:" + generate_wallet_ref(), status_.steamId64, note, alreadyApplied,
                                       errorOut)) {
            return false;
        }
        repository_->audit_admin_action(status_.steamId64, "stars_grant", targetSteamId,
                                        std::to_string(stars) + (earned ? " earned" : " balance") +
                                            (note.empty() ? std::string() : " -- " + note));
        InventoryRepository::StarTotals totals;
        repository_->star_totals(targetSteamId, season, totals);
        earnedOut = totals.earned;
        balanceOut = totals.balance;
        return true;
    }

    std::ostringstream request;
    request << own_request_header() << "target=" << targetSteamId << '\n'
            << "stars=" << stars << '\n'
            << "earned=" << (earned ? 1 : 0) << '\n'
            << "note=" << encode_field(note) << '\n';
    std::vector<std::string> lines;
    if (!remote_call("astars", request.str(), lines, errorOut)) {
        return false;
    }
    earnedOut = std::strtoll(line_value(lines, "earned").c_str(), nullptr, 10);
    balanceOut = std::strtoll(line_value(lines, "balance").c_str(), nullptr, 10);
    return true;
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::admin_set_pass_everyone(bool on, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) || !isAdmin ||
            !perms.spawnItems) {
            errorOut = "Admin access denied.";
            return false;
        }
        if (!repository_->set_season_pass_everyone(on, status_.steamId64)) {
            errorOut = repository_->last_error();
            return false;
        }
        return true;
    }
    std::ostringstream request;
    request << own_request_header() << "on=" << (on ? 1 : 0) << '\n';
    std::vector<std::string> lines;
    if (!remote_call("passall", request.str(), lines, errorOut)) {
        if (errorOut.find("Unknown action") != std::string::npos) {
            errorOut = kSeasonPassNotLive;
        }
        return false;
    }
    return true;
}

}  // namespace cs
