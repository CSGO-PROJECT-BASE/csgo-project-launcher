// ---------------------------------------------------------------------------
// Matches made for the Weekly Cup and the Major.
//
// Split out of matchmaking_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "matchmaking_service_internal.hpp"

namespace cs {

// ---------------------------------------------------------------------------
// The Weekly Cup (25 Oct 2026)
// ---------------------------------------------------------------------------

void MatchmakingService::note_cup_outcome_locked(const Lobby& lobby, const std::string& state, const std::string& reason)
{
    // The Major (10 Nov 2026): told on a thread of its own, so the team
    // service's database write never happens with the matchmaking lock held.
    if (lobby.major) {
        MajorLobbyEndedHandler handler;
        {
            std::lock_guard<std::mutex> callbackLock(callbackMutex_);
            handler = majorLobbyEndedHandler_;
        }
        if (handler) {
            const std::string lobbyId = lobby.lobbyId;
            try {
                spawn_worker("mm-major-ended", [handler, lobbyId, state, reason]() { handler(lobbyId, state, reason); });
            } catch (...) {
            }
        }
        return;
    }
    if (!lobby.cup) {
        return;
    }
    const long long now = now_epoch_seconds();
    for (auto it = cupOutcomes_.begin(); it != cupOutcomes_.end();) {
        it = now - it->second.endedAt > 86400 ? cupOutcomes_.erase(it) : std::next(it);
    }
    CupLobbyStatus& outcome = cupOutcomes_[lobby.lobbyId];
    if (outcome.ended) {
        return;  // the first ending is the one that counts
    }
    outcome.ended = true;
    outcome.endState = state;
    outcome.reason = reason;
    outcome.endedAt = now;
    outcome.notAccepted.clear();
    if (lobby.phase == "ready_check") {
        for (const Team& team : lobby.teams) {
            for (const Player& player : team.players) {
                if (lobby.accepted.count(player.id) == 0) {
                    outcome.notAccepted.push_back(player.id);
                }
            }
        }
    }
}

// Starts one. False (with the reason) when there is no free server or a player
// is in a live match.
bool MatchmakingService::start_cup_match(const CupMatchSpec& spec, std::string& errorOut)
{
    errorOut.clear();
    if (spec.lobbyId.rfind("cup-", 0) != 0 || spec.maps.empty()) {
        errorOut = "Not a cup match.";
        return false;
    }
    StateLock lock(*this);
    if (lobbiesById_.count(spec.lobbyId) != 0 || cupOutcomes_.count(spec.lobbyId) != 0) {
        errorOut = "That cup match has already been started.";
        return false;
    }
    if (free_server_seats_locked() <= 0) {
        errorOut = "No game server is free.";
        return false;
    }
    // Nobody can be in two matches: a player still seated in a lobby that has
    // not finished (a ready check, a ban, a server being set up, or a match
    // that is being played) holds this one up.
    std::vector<std::string> ids;
    for (const auto& side : spec.players) {
        for (const auto& player : side) {
            ids.push_back(player.first);
            const auto seat = lobbyIdByPlayer_.find(player.first);
            if (seat == lobbyIdByPlayer_.end()) {
                continue;
            }
            const auto other = lobbiesById_.find(seat->second);
            if (other == lobbiesById_.end() || !other->second) {
                continue;
            }
            const Lobby& busy = *other->second;
            const bool onServer = connectedSteamIds_.count(player.first) != 0;
            if (busy.phase == "ready_check" || busy.phase == "veto" || busy.phase == "changing_map" ||
                (busy.phase == "complete" && onServer)) {
                errorOut = player.second + " is still in another match.";
                return false;
            }
        }
    }
    // Out of the queue, and off any finished lobby they were still seated in.
    dequeue_players_locked(ids);
    for (const std::string& id : ids) {
        lobbyIdByPlayer_.erase(id);
    }

    auto lobby = std::make_shared<Lobby>();
    lobby->lobbyId = spec.lobbyId;
    lobby->mode = spec.mode == "wingman" ? "wingman" : "competitive";
    lobby->phase = "ready_check";
    lobby->cup = true;
    lobby->maps = spec.maps;
    lobby->readyEndsAt = now_epoch_seconds() + std::max(20, spec.readySeconds);
    for (int side = 0; side < 2; ++side) {
        Team& team = lobby->teams[static_cast<std::size_t>(side)];
        team.name = spec.teamNames[static_cast<std::size_t>(side)];
        for (const auto& entry : spec.players[static_cast<std::size_t>(side)]) {
            Player player;
            player.id = entry.first;
            player.name = sanitize_name(entry.second);
            team.players.push_back(player);
            lobbyIdByPlayer_[player.id] = lobby->lobbyId;
        }
        if (!team.players.empty()) {
            team.captainId = team.players.front().id;
        }
    }
    // 11 Nov 2026: the cup names its own teams. A team that came without a
    // name is called after its captain, the same as in matchmaking.
    if (lobby->teams[0].name.empty() || lobby->teams[1].name.empty()) {
        std::array<std::string, 2> captainNames;
        for (std::size_t t = 0; t < 2; ++t) {
            if (!lobby->teams[t].players.empty()) {
                captainNames[t] = lobby->teams[t].players.front().name;
            }
        }
        const std::array<std::string, 2> names = captain_team_names(captainNames);
        for (std::size_t t = 0; t < 2; ++t) {
            if (lobby->teams[t].name.empty()) {
                lobby->teams[t].name = names[t];
            }
        }
    }
    lobbiesById_[lobby->lobbyId] = lobby;
    log("MM: cup lobby " + lobby->lobbyId + " formed: " + lobby->teams[0].name + " vs " + lobby->teams[1].name +
        " on " + std::to_string(spec.maps.size()) + " map(s), first " + spec.maps.front() + ". Ready check: " +
        std::to_string(roster_size(*lobby)) + " players have " + std::to_string(std::max(20, spec.readySeconds)) +
        "s to accept.");
    start_lobby_lookups_locked(*lobby, nullptr);
    start_server_allocation_locked(*lobby);
    emit_state_nudge(lobby->lobbyId, lobby->phase);
    return true;
}

MatchmakingService::CupLobbyStatus MatchmakingService::cup_lobby_status(const std::string& lobbyId) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    CupLobbyStatus status;
    const auto live = lobbiesById_.find(lobbyId);
    if (live != lobbiesById_.end() && live->second) {
        status.exists = true;
        status.phase = live->second->phase;
    }
    const auto ended = cupOutcomes_.find(lobbyId);
    if (ended != cupOutcomes_.end()) {
        status.ended = ended->second.ended;
        status.endState = ended->second.endState;
        status.reason = ended->second.reason;
        status.notAccepted = ended->second.notAccepted;
        status.endedAt = ended->second.endedAt;
    }
    return status;
}

// The Major match that is on now.
MatchmakingService::MajorLiveView MatchmakingService::major_live_view() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    MajorLiveView view;
    for (const auto& entry : lobbiesById_) {
        if (entry.second && entry.first.rfind("major-", 0) == 0) {
            view.majorLobbyIds.push_back(entry.first);
        }
    }
    // The same freshness rule as presence_code_for: a stalled sweep proves nothing.
    const bool probeFresh = presencePollAt_ != 0 && now_epoch_seconds() - presencePollAt_ <= 60;
    view.serversChecked = probeFresh && !presencePolledAddresses_.empty();
    if (probeFresh) {
        view.onServers.assign(connectedSteamIds_.begin(), connectedSteamIds_.end());
    }
    for (const QueueGroup& group : queue_) {
        if (!group.teamId.empty()) {
            view.searchingTeams.emplace_back(group.teamId, group.majorKey);
        }
    }
    return view;
}

// A team already searching when its Major match opened (10 Nov 2026, round 2):
// its queued search is given the Major match's key and paired only with its
// opponent, with no cancel and search again.
bool MatchmakingService::retag_major_search(const std::string& teamId, const std::string& opponentTeamId,
                                            const std::string& majorKey, int bestOf, int seed)
{
    if (teamId.empty() || majorKey.empty()) {
        return false;
    }
    StateLock lock(*this);
    bool changed = false;
    for (QueueGroup& group : queue_) {
        if (group.teamId != teamId || group.majorKey == majorKey) {
            continue;
        }
        group.majorKey = majorKey;
        group.majorBestOf = bestOf >= 3 ? bestOf : 1;
        group.majorSeed = seed;
        group.challengeTeamId = opponentTeamId;
        changed = true;
    }
    if (!changed) {
        return false;
    }
    log("MM: team " + teamId + "'s search was switched to Major match " + majorKey + ".");
    emit_state_nudge("", "searching");
    while (try_form_lobby_locked()) {
        // The opponent may be waiting already.
    }
    return true;
}

}  // namespace cs
