// ---------------------------------------------------------------------------
// A player changed their username while they are in a party, the queue, a lobby
// or a match (19 Dec 2026).
//
// Each of those copies a player's name when they join it, and until now the
// copy was only read again at the next search. So a change made after that was
// never seen by the others, and never sent to the game server either.
//
// Nobody is woken for it. The launchers in the same party or lobby already ask
// the host every second or every few seconds, and the name is in the answer.
// ---------------------------------------------------------------------------

#include "matchmaking_service_internal.hpp"
#include "matchmaking_service_rcon.hpp"

#include <system_error>

namespace cs {

void MatchmakingService::player_renamed(const std::string& playerId, const std::string& name)
{
    if (playerId.empty() || trim(name).empty() || !running_.load()) {
        return;
    }
    std::lock_guard<std::mutex> lock(renameMutex_);
    pendingRenames_[playerId] = sanitize_name(name);
}

// Twice a second, from the timer, which already holds the state lock. However
// many names are saved, no thread is started for it, and only the newest one
// of each player counts.
void MatchmakingService::apply_renames_locked()
{
    std::unordered_map<std::string, std::string> renames;
    {
        std::lock_guard<std::mutex> lock(renameMutex_);
        renames.swap(pendingRenames_);
    }
    if (renames.empty()) {
        return;
    }
    // Only the name is ever touched: who is in what, the teams, the
    // captains and the result all go by Steam id.
    const auto rename = [&renames](std::vector<Player>& players) {
        for (Player& player : players) {
            if (const auto found = renames.find(player.id); found != renames.end()) {
                player.name = found->second;
            }
        }
    };
    for (auto& [partyId, party] : partiesById_) {
        (void)partyId;
        rename(party->members);
        for (PartyInvite& invite : party->invites) {
            if (const auto found = renames.find(invite.targetId); found != renames.end()) {
                invite.targetName = found->second;
            }
        }
    }
    for (QueueGroup& group : queue_) {
        rename(group.players);
    }
    for (const auto& [playerId, name] : renames) {
        if (const auto looking = lfg_.find(playerId); looking != lfg_.end()) {
            looking->second.name = name;
        }
        const auto seat = lobbyIdByPlayer_.find(playerId);
        const auto found = seat == lobbyIdByPlayer_.end() ? lobbiesById_.end() : lobbiesById_.find(seat->second);
        if (found == lobbiesById_.end()) {
            continue;
        }
        Lobby& lobby = *found->second;
        // Saving the name they already have is no change, and nobody is
        // told (19 Dec 2026: 200 quick saves of one name sent a live server
        // 177 commands).
        bool changed = false;
        for (Team& team : lobby.teams) {
            for (Player& player : team.players) {
                if (player.id == playerId && player.name != name) {
                    player.name = name;
                    changed = true;
                }
            }
        }
        if (!changed) {
            continue;
        }
        if (lobby.phase == "veto" && lobby.teamIds[0].empty() && lobby.teamIds[1].empty() && !lobby.cup) {
            // Not once the game server may have the match: the team names
            // on the scoreboard and here have to stay the same ones.
            name_teams_after_captains(lobby);
        }
        log("MM: " + playerId + " is now called " + name + " in lobby " + lobby.lobbyId + " (" + lobby.phase + ").");
        if ((lobby.phase == "changing_map" || lobby.phase == "complete") && !lobby.serverConnect.empty() &&
            is_steam64_text(playerId)) {
            // The match is loaded, or loading, with the old name.
            queue_server_name(playerId, lobby.lobbyId);
        }
    }
}

// Asks for a player's new name to be sent to the server their match is on. The
// name itself is read when it is sent, so it is always the newest one.
void MatchmakingService::queue_server_name(const std::string& playerId, const std::string& lobbyId)
{
    std::lock_guard<std::mutex> lock(renameMutex_);
    ServerName& entry = serverNames_[playerId];
    if (entry.lobbyId != lobbyId) {
        entry.lobbyId = lobbyId;
        entry.sentName.clear();
    }
    entry.waiting = true;
    entry.giveUpAt = {};
}

// The lobby a player is still in, and only if it is this one.
MatchmakingService::Lobby* MatchmakingService::seated_lobby_locked(const std::string& playerId,
                                                                   const std::string& lobbyId)
{
    const auto seat = lobbyIdByPlayer_.find(playerId);
    const auto found = lobbiesById_.find(lobbyId);
    return seat == lobbyIdByPlayer_.end() || seat->second != lobbyId || found == lobbiesById_.end()
               ? nullptr
               : found->second.get();
}

// Twice a second, from the timer. This is where a name waits: no thread is
// kept for one, and the sender is only started when a name can go now.
void MatchmakingService::tick_server_names_locked()
{
    {
        std::lock_guard<std::mutex> lock(renameMutex_);
        if (serverNameWorker_ || serverNames_.empty() || !running_.load()) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        bool due = false;
        for (auto it = serverNames_.begin(); it != serverNames_.end();) {
            ServerName& entry = it->second;
            const Lobby* lobby = entry.waiting ? seated_lobby_locked(it->first, entry.lobbyId) : nullptr;
            if (lobby == nullptr) {
                entry.waiting = false;  // the match is over, or they left it
            }
            if (!entry.waiting && now >= entry.nextAt) {
                it = serverNames_.erase(it);
                continue;
            }
            // Nothing is sent while the server changes map.
            due = due || (entry.waiting && now >= entry.nextAt && lobby->phase == "complete");
            ++it;
        }
        if (!due) {
            return;
        }
        serverNameWorker_ = true;
    }
    const auto over = [this]() {
        std::lock_guard<std::mutex> lock(renameMutex_);
        serverNameWorker_ = false;
    };
    try {
        spawn_worker("mm-server-names", [this, over]() {
            try {
                send_server_names();
            } catch (...) {
                over();
                throw;
            }
        });
    } catch (const std::system_error& error) {
        over();  // the next tick tries again
        log(std::string("MM: no thread could be started to send a name: ") + error.what());
    }
}

// Sends the names that can go now, one at a time, and ends. There is only ever
// one of these, so an older name can never arrive after a newer one.
//
// Tried again only when trying again can help: the server cannot be reached,
// or it has not loaded the match yet. Anything else it says is its last word,
// "Unknown command" from a plugin without csgop_setname included.
void MatchmakingService::send_server_names()
{
    for (;;) {
        std::string playerId;
        std::string lobbyId;
        std::string name;
        std::string address;
        std::string password;
        {
            StateLock lock(*this);
            std::lock_guard<std::mutex> renameLock(renameMutex_);
            const auto now = std::chrono::steady_clock::now();
            for (auto& [id, entry] : serverNames_) {
                if (!entry.waiting || now < entry.nextAt) {
                    continue;
                }
                const Lobby* lobby = seated_lobby_locked(id, entry.lobbyId);
                if (lobby != nullptr && lobby->phase != "complete") {
                    continue;
                }
                // Lowered before the name is read: a change made from here on
                // raises it again and is sent after this one.
                entry.waiting = false;
                if (lobby == nullptr) {
                    continue;
                }
                for (const Team& team : lobby->teams) {
                    for (const Player& player : team.players) {
                        if (player.id == id) {
                            name = rcon_safe_text(player.name, 64);
                        }
                    }
                }
                if (name.empty() || name == entry.sentName) {
                    name.clear();
                    continue;
                }
                playerId = id;
                lobbyId = entry.lobbyId;
                address = lobby->serverRcon.empty() ? lobby->serverConnect : lobby->serverRcon;
                break;
            }
            password = rconPassword_;
            if (playerId.empty() || address.empty() || password.empty() || !running_.load()) {
                serverNameWorker_ = false;
                return;
            }
        }

        std::string answer;
        std::string error;
        bool answered = false;
        const bool reached = rcon_execute(address, password, "csgop_setname " + playerId + " \"" + name + "\"", &answer,
                                          error, &answered, kServerNameConnectMs);
        // A refused password is an answer too, and asking again and again with
        // a wrong one gets the host shut out of the server.
        const bool unreachable = reached ? !answered && answer.empty() : error.rfind("RCON password rejected", 0) != 0;
        const bool notLoaded = answer.find("csgop_setname: no match is loaded") != std::string::npos;
        bool firstTry = false;
        bool again = false;
        {
            std::lock_guard<std::mutex> lock(renameMutex_);
            ServerName& entry = serverNames_[playerId];
            const auto now = std::chrono::steady_clock::now();
            entry.nextAt = now + kServerNameGap;
            if (entry.lobbyId == lobbyId) {
                if (unreachable || notLoaded) {
                    entry.sentName.clear();
                    firstTry = entry.giveUpAt == std::chrono::steady_clock::time_point{};
                    if (firstTry) {
                        entry.giveUpAt = now + kServerNameTries;
                    }
                    if (now + kServerNameRetry <= entry.giveUpAt) {
                        entry.waiting = true;
                        entry.nextAt = now + kServerNameRetry;
                    }
                } else {
                    entry.sentName = name;
                }
                again = entry.waiting;
            }
        }
        if (!unreachable && !notLoaded) {
            log("MM: the new name of " + playerId + " was sent to " + address + ": " +
                (reached ? rcon_safe_text(answer, 120) : error));
        } else if (firstTry || !again) {
            log("MM: the new name of " + playerId + " could not be given to " + address + " (" +
                (notLoaded ? std::string("no match is loaded there yet") : reached ? std::string("no answer") : error) +
                (again ? "). It is tried again for up to 2 minutes."
                       : "). They keep the old one there until the match ends."));
        }
    }
}

// "Team <captain>" for both sides, from the captains' names as they are now.
void MatchmakingService::name_teams_after_captains(Lobby& lobby)
{
    std::array<std::string, 2> captainNames;
    for (std::size_t t = 0; t < 2; ++t) {
        for (const Player& player : lobby.teams[t].players) {
            if (player.id == lobby.teams[t].captainId) {
                captainNames[t] = player.name;
            }
        }
    }
    const std::array<std::string, 2> names = captain_team_names(captainNames);
    lobby.teams[0].name = names[0];
    lobby.teams[1].name = names[1];
}

}  // namespace cs
