// ---------------------------------------------------------------------------
// The check that notices a queue that should have made a match and has not.
//
// Split out of matchmaking_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "matchmaking_service_internal.hpp"

namespace cs {

namespace {

// Anti-AFK. A group searching this long is asked whether it is still there,
// and is dropped if nobody answers within the grace period. Confirming (or
// starting a fresh search) restarts the clock.
constexpr long long kQueueConfirmIntervalSeconds = 10 * 60;
// A player whose launcher says the keyboard or mouse was touched this
// recently is at their PC, and is not asked "still searching?" (19 Nov 2026).
constexpr long long kAtPcIdleSeconds             = 120;
}  // namespace

void MatchmakingService::tick_queue_health_locked(long long now)
{
    // 1. Ask long-running searches to confirm, and drop the ones that do not.
    //
    // PLAYERS WHO ARE PLAINLY THERE ARE NOT ASKED (19 Nov 2026). The question
    // exists to clear out players who have walked away. In four weeks it ended
    // 415 searches, and six of the 51 new players whose first search found
    // nothing were dropped by it at exactly 11 minutes -- people who never
    // pressed Cancel. The launcher now says how long ago the keyboard or
    // mouse was last touched (game included). When every player in the group
    // has a fresh note saying "within the last two minutes", the group counts
    // as having answered: no prompt, and a prompt already showing goes away.
    // A group with anyone away, or on a launcher that does not say, is asked
    // exactly as before.
    const auto everyone_at_pc = [this, now](const QueueGroup& group) {
        if (group.players.empty()) {
            return false;
        }
        for (const Player& player : group.players) {
            const auto note = activityByPlayer_.find(player.id);
            if (note == activityByPlayer_.end() || now - note->second.at > kLauncherHeartbeatSeconds + 30 ||
                note->second.idleSeconds < 0 || note->second.idleSeconds >= kAtPcIdleSeconds) {
                return false;
            }
        }
        return true;
    };
    std::vector<std::string> abandoned;
    for (auto group = queue_.begin(); group != queue_.end();) {
        const long long since = std::max(group->queuedAt, group->lastConfirmedAt);
        if (group->confirmAskedAt == 0) {
            if (since != 0 && now - since >= kQueueConfirmIntervalSeconds) {
                if (everyone_at_pc(*group)) {
                    group->lastConfirmedAt = now;
                    ++group;
                    continue;
                }
                group->confirmAskedAt = now;
                log("MM: asking a queued group of " + std::to_string(group->players.size()) +
                    " to confirm they are still searching.");
                emit_state_nudge("", "searching");
            }
            ++group;
            continue;
        }
        // Asked, and now everyone is back at their PC: that is the answer.
        if (everyone_at_pc(*group)) {
            group->confirmAskedAt = 0;
            group->lastConfirmedAt = now;
            log("MM: a queued group of " + std::to_string(group->players.size()) +
                " is back at the PC; counted as still searching.");
            emit_state_nudge("", "searching");
            ++group;
            continue;
        }
        if (now - group->confirmAskedAt <= kQueueConfirmGraceSeconds) {
            ++group;
            continue;
        }
        for (const Player &player : group->players) {
            abandoned.push_back(player.name + " (" + player.id + ")");
            searchEndHint_[player.id] = "no_confirm";
        }
        if (!group->partyId.empty()) {
            const auto party = partiesById_.find(group->partyId);
            if (party != partiesById_.end() && party->second) {
                party->second->searching = false;
            }
        }
        group = queue_.erase(group);
    }
    if (!abandoned.empty()) {
        std::string names;
        for (const std::string &entry : abandoned) {
            names += (names.empty() ? "" : ", ") + entry;
        }
        log("MM: dropped from the queue - no confirmation within " +
            std::to_string(kQueueConfirmGraceSeconds) + "s: " + names);
        emit_state_nudge("", "searching");
    }

    // 2. Launchers that stopped checking in: out of the queue, out of the lobby.
    std::vector<std::string> gone;
    for (const QueueGroup &group : queue_) {
        for (const Player &player : group.players) {
            const auto seen = lastSeenAt_.find(player.id);
            if (seen == lastSeenAt_.end() || now - seen->second > kLauncherHeartbeatSeconds) {
                gone.push_back(player.id);
                searchEndHint_[player.id] = "launcher_closed";
            }
        }
    }
    if (!gone.empty()) {
        std::string names;
        for (const std::string &id : gone) {
            names += (names.empty() ? "" : ", ") + id;
        }
        log("MM: launcher gone, removing from the queue: " + names);
        dequeue_players_locked(gone);
        emit_state_nudge("", "searching");
    }

    // Lobby seats. Collected first, acted on after, because cancelling a lobby
    // rewrites lobbyIdByPlayer_ underneath us.
    std::vector<std::pair<std::string, std::string>> lostSeats;  // playerId, lobbyId
    for (const auto &mapping : lobbyIdByPlayer_) {
        const auto seen = lastSeenAt_.find(mapping.first);
        if (seen == lastSeenAt_.end() || now - seen->second > kLauncherHeartbeatSeconds) {
            lostSeats.emplace_back(mapping.first, mapping.second);
        }
    }
    for (const auto &entry : lostSeats) {
        const auto found = lobbiesById_.find(entry.second);
        if (found == lobbiesById_.end() || !found->second) {
            lobbyIdByPlayer_.erase(entry.first);
            continue;
        }
        Lobby &lobby = *found->second;
        // A launcher going quiet during a live match cancels nothing: the
        // other nine keep playing instead of being requeued into a ready check
        // they cannot answer, and the seat is kept so a launcher that crashed
        // and came back lands on the CONNECT page for the match it is still
        // in. The retention sweep releases the whole lobby when it ends.
        if (!lobby_is_abandonable(lobby)) {
            continue;
        }
        // Before the handoff, a player dropping breaks the 5v5, so the lobby
        // ends. Everyone still present is put back in the queue with priority -
        // their game was cancelled through no fault of their own.
        const bool duringVeto = lobby.phase == "veto";
        // 18 Nov 2026: a launcher closing while the server switches to the
        // decided map is the same as not joining the game.
        const bool duringMapChange = leaving_is_no_show_locked(lobby, entry.first);
        std::string leaverName;
        if (duringVeto || duringMapChange) {
            for (const Team &team : lobby.teams) {
                for (const Player &player : team.players) {
                    if (player.id == entry.first) {
                        leaverName = player.name;
                    }
                }
            }
        }
        // 6 Dec 2026: closing the launcher costs the same rating as pressing
        // Leave, or it would be the free way out. Worked out before the
        // cancel erases the lobby.
        const int ratingCost = leave_rating_cost_locked(lobby, entry.first);
        const std::string leftMode = lobby.mode;
        const auto failed = lobby.gameFailed.find(entry.first);
        const std::string gameFailed = failed == lobby.gameFailed.end() ? std::string() : failed->second;
        lobby.endReason = "launcher_closed";
        cancel_lobby_and_requeue_locked(lobby, entry.first, "a player's launcher closed");
        // A launcher closing during the map ban phase is the same offence as
        // leaving it by hand; recorded after the cancel so its message wins.
        if (duringVeto) {
            record_match_offense_locked(entry.first, leaverName, OffenseKind::LeaveVeto);
        } else if (duringMapChange) {
            settle_no_show_locked(entry.second, leftMode, entry.first, leaverName, gameFailed, ratingCost);
            continue;
        }
        charge_leave_rating_locked(entry.second, entry.first, ratingCost, leftMode);
    }
}

}  // namespace cs
