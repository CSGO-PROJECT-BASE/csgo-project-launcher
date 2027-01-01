// ---------------------------------------------------------------------------
// A lobby's life: veto, finished, failed, who turned up, the end of the match.
//
// Split out of matchmaking_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "matchmaking_service_internal.hpp"

namespace cs {

int MatchmakingService::roster_size(const Lobby& lobby)
{
    int total = 0;
    for (const Team& team : lobby.teams) {
        total += static_cast<int>(team.players.size());
    }
    return total;
}

// Everyone answered. This is the ONE door from ready_check into veto: the ban
// clock starts here and nowhere else, so a lobby can never be banning maps
// while a player is still being asked whether they are there.
void MatchmakingService::begin_veto_locked(Lobby& lobby)
{
    if (lobby.phase != "ready_check") {
        return;
    }
    if (lobby.cup) {
        // The Weekly Cup (25 Oct 2026): the map was picked by the cup, so
        // there is no ban -- straight to switching the server to it.
        lobby.phase = "changing_map";
        lobby.mapChangeStartedAt = now_epoch_seconds();
        lobby.readyEndsAt = 0;
        lobby.turnEndsAt = 0;
        log("MM: cup lobby " + lobby.lobbyId + " - all " + std::to_string(roster_size(lobby)) +
            " players accepted. No map ban: switching the game server to " +
            (lobby.maps.empty() ? std::string("?") : lobby.maps.front()) + ".");
        start_server_allocation_locked(lobby);
        push_map_to_game_server_locked(lobby);
        emit_state_nudge(lobby.lobbyId, lobby.phase);
        return;
    }
    check_lobby_bans_locked(lobby);  // banned while the ready check was up
    lobby.phase = "veto";
    lobby.readyEndsAt = 0;
    lobby.turnEndsAt = now_epoch_seconds() + turnSeconds_;
    // 11 Nov 2026: a matchmaking team is named after its captain -- the player
    // who bans for it -- from here on: "Team <launcher username>". Team A /
    // Team B until now. League and Major teams keep their own names.
    // Only the name changes: which team a player is on, and everything the
    // result is worked out from, still go by team 0 and team 1.
    if (lobby.teamIds[0].empty() && lobby.teamIds[1].empty()) {
        name_teams_after_captains(lobby);
    }
    log("MM: lobby " + lobby.lobbyId + " - all " + std::to_string(roster_size(lobby)) +
        " players accepted. Veto begins (team 0 bans first, " + std::to_string(turnSeconds_) +
        "s per turn). Teams: " + lobby.teams[0].name + " and " + lobby.teams[1].name + ".");
    // Idempotent: formation already asked for a server, and this is the retry
    // for the case where the pool was busy when it did.
    start_server_allocation_locked(lobby);
    emit_state_nudge(lobby.lobbyId, lobby.phase);
}

// Marks the lobby "complete" (unlocks the clients' CONNECT button) and
// broadcasts the transition. Idempotent.
void MatchmakingService::finalize_match_locked(Lobby& lobby, const std::string& reason)
{
    if (lobby.phase == "complete" || lobby.phase == "failed") {
        return;
    }
    // "complete" is not a description of the veto. It is THE flag that unlocks
    // CONNECT -- MatchmakingSnapshot::server_ready() is `phase == "complete"`,
    // nothing else -- so a lobby that reaches it without an address is a
    // CONNECT button that fails the moment it is pressed.
    //
    // Three paths used to arrive here having just logged that no server could
    // be allocated, one of them passing the words "(CONNECT stays disabled)"
    // as the reason for a state whose entire meaning is that CONNECT is now
    // enabled. The player saw "Match ready", pressed CONNECT and got "host is
    // missing server_ip" -- which reads as a broken config file on a host
    // whose config file is fine, and buries the real cause (the pool had no
    // idle server, or RCON could not be reached) in a log they cannot see.
    //
    // Enforced here rather than at each call site so the invariant cannot be
    // lost again by a fourth path added later: no address, not complete.
    if (lobby.serverConnect.empty()) {
        fail_match_locked(lobby, reason);
        return;
    }
    lobby.phase = "complete";
    lobby.turnEndsAt = 0;
    lobby.completedAt = now_epoch_seconds();
    lobby.statusMessage = reason;
    log("MM: lobby " + lobby.lobbyId + " ready - " + reason + " Players can now connect.");
    emit_state_nudge(lobby.lobbyId, lobby.phase);
}

// Terminal failure state: CONNECT never unlocks; clients are told the server
// request timed out and to search again. The game server seat is released
// immediately and a "search" from any member drops their lobby membership.
void MatchmakingService::fail_match_locked(Lobby& lobby, const std::string& reason)
{
    if (lobby.phase == "complete" || lobby.phase == "failed") {
        return;
    }
    note_cup_outcome_locked(lobby, "failed", reason);
    lobby.phase = "failed";
    lobby.turnEndsAt = 0;
    lobby.completedAt = now_epoch_seconds();
    lobby.statusMessage = reason;
    log("MM: lobby " + lobby.lobbyId + " failed - " + reason + " Players must search again.");
    emit_state_nudge(lobby.lobbyId, lobby.phase);
}

// The match is over. Not cancelled, not failed -- played.
//
// The lobby record is what puts a player on the veto page: their next state
// poll finds the lobby, and the launcher draws the map ban screen and the
// CONNECT button from it. So the page only leaves when the record does, and
// until this existed the record outlived the match by between fifteen minutes
// and six hours -- the retention rules are written for "the match might still
// be running", and nothing ever told them it was not.
//
// Everyone gets the reason, because "your lobby disappeared" and "your match
// ended" look identical from the launcher and only one of them is worth
// worrying about.
void MatchmakingService::record_arrivals_locked(const Lobby& lobby, const std::string& outcome)
{
    // Only lobbies that got as far as the server handoff: a ready check or a
    // veto that fell through is counted by the searches, not here.
    if (!statsSink_ || lobby.completedAt == 0 || pendingArrivals_.size() > 5000) {
        return;
    }
    const std::string mode = lobby_mode(lobby);
    for (const Team& team : lobby.teams) {
        for (const Player& player : team.players) {
            const auto seat = lobbyIdByPlayer_.find(player.id);
            StatsMatchArrival arrival;
            arrival.movedOn = seat == lobbyIdByPlayer_.end() || seat->second != lobby.lobbyId;
            arrival.thereAtEnd = there_now_locked(lobby, player.id);
            arrival.lobbyId = lobby.lobbyId;
            arrival.steamId = player.id;
            arrival.mode = mode;
            arrival.outcome = outcome;
            arrival.handedOverAt = lobby.completedAt;
            arrival.known = !rconPassword_.empty();
            // In the game, not only on the loading screen (23 Dec 2026).
            const auto at = lobby.inGameAt.find(player.id);
            arrival.arrived = at != lobby.inGameAt.end();
            if (arrival.arrived) {
                arrival.arrivedAfterSeconds = std::max(0LL, at->second - lobby.completedAt);
            }
            if (const auto party = partyIdByPlayer_.find(player.id); party != partyIdByPlayer_.end()) {
                const auto found = partiesById_.find(party->second);
                if (found != partiesById_.end() && found->second) {
                    arrival.partySize = std::max(1, static_cast<int>(found->second->members.size()));
                }
            }
            pendingArrivals_.push_back(std::move(arrival));
        }
    }
}

// Releases a lobby whose match is over: the record is erased and everyone who
// was in it is told why, so their launcher leaves the veto page with a sentence
// instead of blinking to an empty matchmaking tab.
void MatchmakingService::end_match_locked(Lobby& lobby, const std::string& reason, bool completed)
{
    const std::string lobbyId = lobby.lobbyId;
    if (lobby.phase != "failed") {
        note_cup_outcome_locked(lobby, "ended", reason);
    }
    const long long endedAt = now_epoch_seconds();
    int roster = 0;
    for (const Team& team : lobby.teams) {
        for (const Player& player : team.players) {
            // Only the players still seated here. A failed lobby is collected
            // long after its members were allowed to search again, and telling
            // one of them "the match was cancelled before it started" while
            // they are in a live match names the wrong match.
            const auto seat = lobbyIdByPlayer_.find(player.id);
            if (seat == lobbyIdByPlayer_.end() || seat->second != lobbyId) {
                continue;
            }
            lobbyEndedByPlayer_[player.id] = LobbyEnded{endedAt, reason, completed};
            ++roster;
        }
    }
    // 16 Dec 2026: players banned for leaving this match while it was played.
    // Their notice is the ban, and a timed ban starts again from now: they
    // could not search while the match held them, so the time sat out until
    // the end must not count towards it.
    for (const auto& banned : lobby.leaveBanMessage) {
        const auto seat = lobbyIdByPlayer_.find(banned.first);
        if (seat == lobbyIdByPlayer_.end() || seat->second != lobbyId) {
            continue;  // already free of this match: their ban has been running
        }
        lobbyEndedByPlayer_[banned.first] = LobbyEnded{endedAt, banned.second, completed};
        auto offense = matchOffenses_.find(banned.first);
        if (offense != matchOffenses_.end() && !offense->second.permanent &&
            offense->second.lastKind == OffenseKind::LeaveMatch && offense->second.banUntil > endedAt) {
            const long long length = offense->second.banUntil - offense->second.lastOffenseAt;
            offense->second.banUntil = endedAt + length;
            offense->second.lastOffenseAt = endedAt;
        }
    }
    if (!lobby.leaveBanMessage.empty()) {
        save_match_bans_locked();
    }
    for (auto it = endedLobbyLeaveBans_.begin(); it != endedLobbyLeaveBans_.end();) {
        it = endedAt - it->second.second > 6 * 60 * 60 ? endedLobbyLeaveBans_.erase(it) : std::next(it);
    }
    endedLobbyLeaveBans_[lobbyId] = {lobby_gives_leave_ban(lobby), endedAt};
    // 18 Nov 2026: the server this match was on gets a rest before the next
    // match is sent to it (see start_server_allocation_locked).
    if (!lobby.serverConnect.empty() && (lobby.phase == "complete" || lobby.phase == "changing_map")) {
        serverLastFreedAt_[lobby.serverConnect] = endedAt;
    }
    record_arrivals_locked(lobby, completed ? "played" : lobby.phase == "failed" ? "no_server" : "cancelled");
    note_lobby_end_locked(lobby, completed ? "played" : lobby.phase == "failed" ? "no_server" : "cancelled");
    // Read from the roster BEFORE the erase; after it there is nothing left to
    // enumerate. (`lobby` is a reference into the map being erased from, so
    // nothing below may touch it either.)
    for (auto it = lobbyIdByPlayer_.begin(); it != lobbyIdByPlayer_.end();) {
        it = (it->second == lobbyId) ? lobbyIdByPlayer_.erase(it) : ++it;
    }
    lobbiesById_.erase(lobbyId);
    log("MM: lobby " + lobbyId + " released - " + reason + " (" + std::to_string(roster) +
        " player(s) returned to idle).");
    emit_state_nudge(lobbyId, "idle");
}

}  // namespace cs
