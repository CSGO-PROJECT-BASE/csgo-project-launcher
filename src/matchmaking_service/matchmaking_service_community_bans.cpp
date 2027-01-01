// ---------------------------------------------------------------------------
// Taking a banned player off the game servers, and letting them back.
//
// Split out of matchmaking_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "matchmaking_service_internal.hpp"
#include "matchmaking_service_rcon.hpp"

namespace cs {

namespace {

// The engine's own id for a player ("userid", the first number on their
// `status` row), found by their steam64. -1 when they are not on the server.
int status_userid_for(const std::string& statusBody, const std::string& steamId64)
{
    std::istringstream stream(statusBody);
    std::string line;
    while (std::getline(stream, line)) {
        const std::string entry = trim(line);
        if (entry.size() < 2 || entry[0] != '#' || entry.rfind("# userid", 0) == 0) {
            continue;
        }
        // The id is searched for AFTER the quoted name, so a player cannot
        // get somebody else kicked by putting their id in a name.
        const std::size_t lastQuote = entry.rfind('"');
        std::istringstream tokens(lastQuote == std::string::npos ? entry : entry.substr(lastQuote + 1));
        std::string token;
        bool match = false;
        while (tokens >> token) {
            if (status_uniqueid_to_steam64(token) == steamId64) {
                match = true;
                break;
            }
        }
        if (!match) {
            continue;
        }
        std::size_t index = 1;
        while (index < entry.size() && entry[index] == ' ') {
            ++index;
        }
        std::size_t end = index;
        while (end < entry.size() && entry[end] >= '0' && entry[end] <= '9') {
            ++end;
        }
        if (end == index || end - index > 9) {
            return -1;
        }
        return std::atoi(entry.substr(index, end - index).c_str());
    }
    return -1;
}

}  // namespace

void MatchmakingService::enforce_community_ban(const std::string& steamId64, const std::string& reason)
{
    // The id goes into a command line too. It is always a number the host
    // produced itself, and it is checked anyway.
    if (!is_steam64_text(steamId64) || !may_send_community_bans()) {
        return;
    }
    start_community_ban_worker(steamId64, rcon_safe_text(reason, 120));
}

// Bans a player by themselves after enough reports, on a thread of its own.
void MatchmakingService::start_community_ban_worker(const std::string& steamId64, const std::string& reason)
{
    spawn_worker("mm-community-ban", [this, steamId64, reason]() {
        std::string password;
        std::vector<std::string> targets;
        {
            StateLock lock(*this);
            if (communityBans_.size() >= 512 && communityBans_.count(steamId64) == 0) {
                communityBans_.clear();
            }
            communityBans_[steamId64] = reason;
            // Out of the search queue, with whoever they were queued with: a
            // banned player must not be dealt into a new match while the
            // kick from the old one is still on its way.
            // Nor stay in a lobby that has not started (23 Dec 2026).
            remove_banned_player_locked(steamId64, reason.empty()
                ? std::string("You are banned from CS:GO Project.")
                : "You are banned from CS:GO Project. Reason: " + reason);
            password = rconPassword_;
            targets.reserve(servers_.size());
            for (const GameServer& server : servers_) {
                targets.push_back(server.rcon.empty() ? server.connect : server.rcon);
            }
        }
        if (password.empty() || targets.empty()) {
            log("MM: community ban for " + steamId64 +
                " could not be sent to the game servers - no rcon_password or no servers are configured.");
            return;
        }

        const std::string command = "csgop_communityban " + steamId64 +
                                    (reason.empty() ? std::string() : " \"" + reason + "\"");
        const std::string kickMessage = reason.empty()
            ? std::string("You have been banned from CS:GO Project.")
            : "You have been banned from CS:GO Project. Reason: " + reason;
        int told = 0;
        int kicked = 0;
        for (const std::string& target : targets) {
            if (!may_send_community_bans()) {
                return;
            }
            std::string reply;
            std::string error;
            if (!send_rcon_query(target, password, command, reply, error)) {
                log("MM: community ban for " + steamId64 + " did not reach " + target + ": " +
                    (error.empty() ? std::string("no RCON answer") : error));
                continue;
            }
            // The plugin answers every one of these with a line that starts
            // with the command's own name. No such line means the plugin on
            // that server is older than the command.
            if (reply.find("csgop_communityban:") != std::string::npos) {
                ++told;
                if (reply.find("csgop_communityban: kicked") != std::string::npos) {
                    ++kicked;
                    log("MM: community ban - " + steamId64 + " was kicked from " + target + ".");
                }
                continue;
            }
            std::string status;
            if (!send_rcon_query(target, password, "status", status, error)) {
                continue;
            }
            const int userId = status_userid_for(status, steamId64);
            if (userId < 0) {
                continue;
            }
            if (send_rcon_command(target, password, "kickid " + std::to_string(userId) + " " + kickMessage, error)) {
                ++kicked;
                log("MM: community ban - " + steamId64 + " was kicked from " + target +
                    " with the engine's own kick (the plugin there is older than csgop_communityban, "
                    "so it cannot stop them rejoining - update the plugin).");
            } else {
                log("MM: community ban - could not kick " + steamId64 + " from " + target + ": " + error);
            }
        }
        if (kicked == 0) {
            log("MM: community ban for " + steamId64 + " sent to " + std::to_string(told) + " of " +
                std::to_string(targets.size()) + " game server(s); they were not on any of them.");
        }
    });
}

// The ban was lifted: forget it, and tell the game servers to let the player
// back in.
void MatchmakingService::lift_community_ban(const std::string& steamId64)
{
    if (!is_steam64_text(steamId64) || !may_send_community_bans()) {
        return;
    }
    spawn_worker("mm-community-unban", [this, steamId64]() {
        std::string password;
        std::vector<std::string> targets;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            communityBans_.erase(steamId64);
            password = rconPassword_;
            for (const GameServer& server : servers_) {
                targets.push_back(server.rcon.empty() ? server.connect : server.rcon);
            }
        }
        if (password.empty()) {
            return;
        }
        for (const std::string& target : targets) {
            if (!may_send_community_bans()) {
                return;
            }
            std::string error;
            // Best effort. A server that misses it forgets the ban at its
            // next restart, and a player who is no longer banned can be in a
            // match on any of the others meanwhile.
            send_rcon_command(target, password, "csgop_communityunban " + steamId64, error);
        }
    });
}

}  // namespace cs
