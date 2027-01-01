// ---------------------------------------------------------------------------
// Season dates and names.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

namespace {

bool parse_season_line(const std::string& line, SeasonRow& seasonOut, bool& paidOut)
{
    const std::vector<std::string> parts = split_tabs(line);
    if (parts.size() < 8) {
        return false;
    }
    seasonOut.seasonNumber = std::atoi(parts[1].c_str());
    seasonOut.startsAt = static_cast<std::time_t>(std::strtoll(parts[2].c_str(), nullptr, 10));
    seasonOut.endsAt = static_cast<std::time_t>(std::strtoll(parts[3].c_str(), nullptr, 10));
    seasonOut.overridden = std::atoi(parts[4].c_str()) != 0;
    seasonOut.updatedBy = std::strtoull(parts[5].c_str(), nullptr, 10);
    seasonOut.updatedAt = static_cast<std::time_t>(std::strtoll(parts[6].c_str(), nullptr, 10));
    paidOut = std::atoi(parts[7].c_str()) != 0;
    // Ninth field, optional: an older host does not send it, and its absence
    // means the same as an empty one -- derive the name from the number.
    seasonOut.displayName = parts.size() > 8 ? decode_field(parts[8]) : std::string();
    return true;
}

}  // namespace

// --- season windows -------------------------------------------------------

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::seasons_state(std::vector<SeasonRow>& seasonsOut,
                                     std::vector<bool>& paidOut, SeasonRow& currentOut,
                                     std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    seasonsOut.clear();
    paidOut.clear();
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
        if (!resolve_current_season_locked(std::time(nullptr), currentOut)) {
            errorOut = "The current season could not be resolved.";
            return false;
        }
        // A window either side of the live one. Far enough back to fix a season
        // that has just ended and far enough forward to schedule the next two,
        // and no further: a list of every season since January 2026 is a list
        // nobody scrolls, and every row on it is one an admin must not touch.
        const int from = currentOut.seasonNumber - 3;
        const int to = currentOut.seasonNumber + 2;
        std::vector<SeasonRow> stored;
        if (!repository_->list_seasons(from < 1 ? 1 : from, to, stored)) {
            errorOut = repository_->last_error();
            return false;
        }
        // Seasons that have never been stored are shown too, derived, so an
        // operator can schedule one BEFORE anybody has shopped in it -- which
        // is the whole point of being able to edit the future.
        for (int number = (from < 1 ? 1 : from); number <= to; ++number) {
            SeasonRow row;
            bool found = false;
            for (const SeasonRow& candidate : stored) {
                if (candidate.seasonNumber == number) {
                    row = candidate;
                    found = true;
                    break;
                }
            }
            if (!found) {
                const SeasonWindow derived = season_window_for_number(number);
                row.seasonNumber = number;
                row.startsAt = derived.startsAt;
                row.endsAt = derived.endsAt;
            }
            bool paid = false;
            repository_->season_rewards_are_paid(number, paid);
            seasonsOut.push_back(row);
            paidOut.push_back(paid);
        }
        return true;
    }

    std::vector<std::string> lines;
    if (!remote_call("seasons", own_request_header(), lines, errorOut)) {
        return false;
    }
    for (const auto& line : lines) {
        if (line.rfind("SEASON\t", 0) != 0) {
            continue;
        }
        SeasonRow row;
        bool paid = false;
        if (parse_season_line(line, row, paid)) {
            seasonsOut.push_back(row);
            paidOut.push_back(paid);
        }
    }
    currentOut.seasonNumber = std::atoi(line_value(lines, "current").c_str());
    for (const SeasonRow& row : seasonsOut) {
        if (row.seasonNumber == currentOut.seasonNumber) {
            currentOut = row;
            break;
        }
    }
    return true;
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::season_window_set(int seasonNumber, std::time_t startsAt,
                                         std::time_t endsAt, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (!validate_season_window(startsAt, endsAt, errorOut)) {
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
        if (!repository_->set_season_window(seasonNumber, startsAt, endsAt, status_.steamId64,
                                            errorOut)) {
            return false;
        }
        repository_->audit_admin_action(status_.steamId64, "season_window", 0,
                                        "season=" + std::to_string(seasonNumber) + " " +
                                            std::to_string(static_cast<long long>(startsAt)) +
                                            "->" +
                                            std::to_string(static_cast<long long>(endsAt)));
        if (eventBroadcaster_) {
            // Every launcher's countdown and shelf hang off this window.
            eventBroadcaster_("shop.changed", "{}");
        }
        return true;
    }

    std::ostringstream request;
    request << own_request_header() << "season=" << seasonNumber << '\n'
            << "starts=" << static_cast<long long>(startsAt) << '\n'
            << "ends=" << static_cast<long long>(endsAt) << '\n';
    std::vector<std::string> lines;
    return remote_call("seasonwin", request.str(), lines, errorOut);
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::season_name_set(int seasonNumber, const std::string& name,
                                       std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (seasonNumber <= 0) {
        errorOut = "Which season?";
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
        if (!repository_->set_season_name(seasonNumber, name, status_.steamId64, errorOut)) {
            return false;
        }
        repository_->audit_admin_action(status_.steamId64, "season_name", 0,
                                        "season=" + std::to_string(seasonNumber) + " name=" + name);
        if (eventBroadcaster_) {
            // The name is drawn beside the countdown and on the shop header,
            // so it rides the same event the window does.
            eventBroadcaster_("shop.changed", "{}");
        }
        return true;
    }

    std::ostringstream request;
    request << own_request_header() << "season=" << seasonNumber << '\n'
            << "name=" << name << '\n';
    std::vector<std::string> lines;
    return remote_call("seasonname", request.str(), lines, errorOut);
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::season_create_days(int days, const std::string& name,
                                         std::string& messageOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    messageOut.clear();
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
        SeasonRow created;
        if (!repository_->create_season(days, name, status_.steamId64, created, errorOut)) {
            return false;
        }
        repository_->audit_admin_action(
            status_.steamId64, "season_create", 0,
            "season=" + std::to_string(created.seasonNumber) + " " +
                std::to_string(static_cast<long long>(created.startsAt)) + "->" +
                std::to_string(static_cast<long long>(created.endsAt)) + " name=" + name);
        // The name as it will actually be shown: what the operator typed, or
        // the derived one when they typed nothing. Built here rather than on
        // the page so the confirmation names the season the way every other
        // surface will.
        const std::string shown = created.displayName.empty() ? season_name(created.seasonNumber)
                                                              : created.displayName;
        messageOut = shown + " runs for " +
                     std::to_string((created.endsAt - created.startsAt) / 86400) +
                     " days, starting when the season before it ends.";
        if (eventBroadcaster_) {
            eventBroadcaster_("shop.changed", "{}");
        }
        return true;
    }

    std::ostringstream request;
    request << own_request_header() << "days=" << days << '\n' << "name=" << name << '\n';
    std::vector<std::string> lines;
    if (!remote_call("seasonadd", request.str(), lines, errorOut)) {
        return false;
    }
    messageOut = line_value(lines, "message");
    if (messageOut.empty()) {
        messageOut = "The season was created.";
    }
    return true;
}

// Unschedules the newest season, when nothing has happened in it. Admin only,
// re-authorised server-side.
bool InventoryManager::season_delete(int seasonNumber, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (seasonNumber <= 0) {
        errorOut = "Which season?";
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
        // The LIVE season is refused here rather than in the repository,
        // because "which season is it right now" is resolved against the
        // stored windows and that resolution belongs to this layer. The
        // repository's own started-check catches it too on any sane clock;
        // this is the one that produces the sentence an operator understands.
        SeasonRow live;
        if (resolve_current_season_locked(std::time(nullptr), live) &&
            live.seasonNumber == seasonNumber) {
            errorOut = "That is the season running right now.";
            return false;
        }
        if (!repository_->delete_season(seasonNumber, errorOut)) {
            return false;
        }
        repository_->audit_admin_action(status_.steamId64, "season_delete", 0,
                                        "season=" + std::to_string(seasonNumber));
        if (eventBroadcaster_) {
            eventBroadcaster_("shop.changed", "{}");
        }
        return true;
    }

    std::ostringstream request;
    request << own_request_header() << "season=" << seasonNumber << '\n';
    std::vector<std::string> lines;
    return remote_call("seasondel", request.str(), lines, errorOut);
}

}  // namespace cs
