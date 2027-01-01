// ---------------------------------------------------------------------------
// Leaving a lobby: the rating it costs, and putting the players left behind back in the queue.
//
// Split out of matchmaking_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "matchmaking_service_internal.hpp"

namespace cs {

namespace {

// How long a player whose automatic requeue was withheld (they were in a game
// when their lobby was cancelled) keeps a priority place for their next Find
// Match. Long enough to finish being kicked and get back to the launcher; short
// enough that it is not a standing perk.
constexpr long long kRequeuePriorityWindowSeconds = 15 * 60;
}  // namespace

bool MatchmakingService::lobby_is_abandonable(const Lobby &lobby)
{
    // Only while the match has not been handed to a game server. Once the
    // veto resolves into "complete" the roster is on its way to the knife
    // round, and a departure must not tear the match down - previously a
    // single disconnect during the load-in requeued the other nine mid-match,
    // where the ready check they could not answer earned them a ban. From
    // there only the server itself (match_start_failed) may cancel and requeue.
    return lobby.phase == "ready_check" || lobby.phase == "veto" || lobby.phase == "changing_map";
}

bool MatchmakingService::lobby_charges_leave_rating(const Lobby& lobby) const
{
    // A normal competitive match with all ten players, or (6 Dec 2026, asked
    // for the same day) a Wingman match with all four. The smaller
    // stuck-queue matches, League (which never touches the
    // competitive rating), the Weekly Cup and the Major are left alone.
    const int fullSize = lobby.mode == "wingman" ? 4 : 10;
    return leaveEloPenalty_ > 0 && roster_size(lobby) == fullSize && lobby.teamIds[0].empty() &&
           lobby.teamIds[1].empty() && !lobby.cup && !lobby.major;
}

bool MatchmakingService::lobby_gives_leave_ban(const Lobby& lobby)
{
    // 16 Dec 2026: normal competitive and Wingman matches. League,
    // the Weekly Cup and the Major are left out, as they are for the rating
    // loss for breaking up a lobby.
    return lobby.teamIds[0].empty() && lobby.teamIds[1].empty() && !lobby.cup && !lobby.major;
}

// How much rating `playerId` would lose by leaving `lobby` right now: the cfg
// amount during the map ban, while the server changes map, or on the CONNECT
// screen before they reach the server; 0 at any other time.
int MatchmakingService::leave_rating_cost_locked(const Lobby& lobby, const std::string& playerId) const
{
    if (!lobby_charges_leave_rating(lobby)) {
        return 0;
    }
    // The map ban, and the same "did not join the game" moments the ban
    // ladder already uses: the server changing map, and the CONNECT screen
    // before the player ever reached the server. Leaving once they are in the
    // game is the server's business (the plugin's abandon rules), not this.
    if (lobby.phase == "veto" || leaving_is_no_show_locked(lobby, playerId)) {
        return leaveEloPenalty_;
    }
    return 0;
}

// Takes `amount` rating off the player on a worker thread (see
// LeavePenaltyHandler) and adds a line saying so to the message their launcher
// shows.
void MatchmakingService::charge_leave_rating_locked(const std::string& lobbyId, const std::string& playerId,
                                                    int amount, const std::string& mode)
{
    const std::string ratingMode = mode == "wingman" ? "wingman" : "competitive";
    const std::string ratingWord = ratingMode == "wingman" ? " Wingman rating" : " rating";
    if (playerId.empty() || amount <= 0) {
        return;
    }
    // Said in the message the launcher shows, after the ban or warning that
    // record_match_offense_locked wrote.
    auto ended = lobbyEndedByPlayer_.find(playerId);
    if (ended != lobbyEndedByPlayer_.end()) {
        ended->second.reason += " You also lost " + std::to_string(amount) + ratingWord +
                                " for breaking up the match.";
    } else {
        lobbyEndedByPlayer_[playerId] =
            LobbyEnded{now_epoch_seconds(),
                       "You lost " + std::to_string(amount) + ratingWord + " for breaking up the match.", false};
    }
    log("MM: " + playerId + " broke up lobby " + lobbyId + " - losing " + std::to_string(amount) + ratingWord + ".");
    change_leave_rating_locked(lobbyId, playerId, amount, ratingMode);
}

// Above 0 takes it off, below 0 gives it back.
void MatchmakingService::change_leave_rating_locked(const std::string& lobbyId, const std::string& playerId, int amount,
                                                    const std::string& ratingMode)
{
    LeavePenaltyHandler handler;
    {
        std::lock_guard<std::mutex> callbackLock(callbackMutex_);
        handler = leavePenaltyHandler_;
    }
    if (!handler) {
        log("MM: no rating handler is set, so the rating loss for " + playerId + " was not saved.");
        return;
    }
    // One key per player per lobby: however many paths notice the same leave,
    // the rating only comes off once.
    const std::string key = "leave#" + lobbyId + "#" + playerId;
    spawn_worker("mm-leave-rating", [this, handler, playerId, amount, key, ratingMode]() {
        // The database can be away for a moment; three tries, ten seconds apart.
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (attempt > 0) {
                // In one second steps, so a host shutting down is not held up.
                for (int second = 0; second < 10 && running_.load(); ++second) {
                    std::this_thread::sleep_for(std::chrono::seconds(1));
                }
                if (!running_.load()) {
                    break;
                }
            }
            if (handler(playerId, amount, key, ratingMode)) {
                return;
            }
        }
        log("MM: the rating loss for " + playerId + " (" + key + ") could not be saved.");
    });
}

// Drops one player out of a live lobby without touching the rest of it: their
// seat is freed and they are told why, the other nine play on and nobody is
// requeued.
void MatchmakingService::release_seat_locked(Lobby &lobby, const std::string &playerId,
                                             const std::string &reason)
{
    const auto seat = lobbyIdByPlayer_.find(playerId);
    if (seat == lobbyIdByPlayer_.end() || seat->second != lobby.lobbyId) {
        return;
    }
    lobbyIdByPlayer_.erase(seat);
    lobbyEndedByPlayer_[playerId] = LobbyEnded{now_epoch_seconds(), reason, true};
    log("MM: " + playerId + " left lobby " + lobby.lobbyId + " mid-match (" + reason +
        "); the match continues and nobody is requeued.");
    emit_state_nudge("", "idle");
    // The last seat out closes the record (MM-1). A lobby nobody is seated in
    // serves no CONNECT button and protects no one's way back; keeping it
    // only kept its roster in the "in game" count and, before the seat rule
    // was fixed, its server out of the pool. `lobby` is not touched after
    // this: end_match_locked erases it.
    if (seats_in_lobby_locked(lobby.lobbyId) == 0) {
        lobby.endReason = "everyone_left";
        end_match_locked(lobby, "everyone left the match", lobby.lastPresenceAt != 0);
    }
}

int MatchmakingService::seats_in_lobby_locked(const std::string& lobbyId) const
{
    int seats = 0;
    for (const auto& mapping : lobbyIdByPlayer_) {
        if (mapping.second == lobbyId) {
            ++seats;
        }
    }
    return seats;
}

// How many players are IN A GAME right now, for the lobby card's population line
// (MM-1).
int MatchmakingService::players_in_game_locked() const
{
    const long long now = now_epoch_seconds();
    const bool probeFresh = presencePollAt_ != 0 && now - presencePollAt_ <= kPresenceFreshSeconds;
    int total = 0;
    for (const auto& [lobbyId, lobby] : lobbiesById_) {
        if (!lobby || (lobby->phase != "veto" && lobby->phase != "changing_map" && lobby->phase != "complete")) {
            continue;
        }
        const bool pastWindow = lobby->phase == "complete" && lobby->completedAt != 0 &&
                                now - lobby->completedAt > kCompleteConnectWindowSeconds;
        const std::string rconTarget = lobby->serverRcon.empty() ? lobby->serverConnect : lobby->serverRcon;
        const bool serverAnswered = probeFresh && !rconTarget.empty() &&
                                    presencePolledAddresses_.count(rconTarget) != 0;
        for (const Team& team : lobby->teams) {
            for (const Player& player : team.players) {
                const auto seat = lobbyIdByPlayer_.find(player.id);
                if (seat == lobbyIdByPlayer_.end() || seat->second != lobbyId) {
                    continue;  // walked away, or already in another lobby
                }
                if (pastWindow && serverAnswered && connectedSteamIds_.count(player.id) == 0) {
                    continue;  // the server answered and they are not on it
                }
                ++total;
            }
        }
    }
    return total;
}

// A player did not accept: ends the ready check and puts the others back in the
// queue.
void MatchmakingService::cancel_lobby_and_requeue_locked(Lobby &lobby, const std::string &leaverId,
                                                         const std::string &reason)
{
    std::unordered_set<std::string> dropIds;
    if (!leaverId.empty()) {
        dropIds.insert(leaverId);
    }
    // A ready check that ends early ends for everyone who never answered it.
    // Widening the set HERE rather than at each of the three call sites that
    // can end one (decline, cancel, launcher gone) is what stops the three
    // from disagreeing about who deserves their queue place back.
    if (lobby.phase == "ready_check") {
        for (const Team &team : lobby.teams) {
            for (const Player &player : team.players) {
                if (lobby.accepted.count(player.id) == 0) {
                    dropIds.insert(player.id);
                }
            }
        }
    }
    cancel_lobby_and_requeue_locked(lobby, dropIds, reason);
}

// The match could not start: puts everybody back in the queue who is still
// there.
void MatchmakingService::cancel_lobby_and_requeue_locked(Lobby &lobby,
                                                         const std::unordered_set<std::string> &dropIds,
                                                         const std::string &reason,
                                                         bool requeueSurvivors)
{
    const std::string lobbyId = lobby.lobbyId;
    note_cup_outcome_locked(lobby, "cancelled", reason);

    // Who is demonstrably IN A GAME right now, per the last presence sweep --
    // only trusted while that sweep is fresh. (Named differently from the
    // retention sweep's `probeFresh` on purpose: run_matchmaking_tests.sh
    // extracts that block by anchoring on the first "probeFresh =" line at
    // this indent, and this function comes earlier in the file.)
    const long long sweepNow = now_epoch_seconds();
    const bool sweepFresh = presencePollAt_ != 0 && sweepNow - presencePollAt_ <= kPresenceFreshSeconds;

    // Everyone except the leaver goes back to searching, parties intact: a
    // party is re-enqueued as ONE group so it cannot be split across teams the
    // next time a lobby forms.
    std::unordered_map<std::string, QueueGroup> byParty;
    std::vector<QueueGroup> solos;
    int requeued = 0;
    int deferred = 0;
    for (const Team &team : lobby.teams) {
        for (const Player &player : team.players) {
            if (dropIds.count(player.id) != 0) {
                continue;
            }
            // A roster is not proof of membership. A failed lobby lets its
            // players press FIND MATCH again, which drops their seat here and
            // may already have dealt them into a NEW lobby -- but leaves them
            // listed in THIS lobby's teams, because nothing rewrites the
            // roster. Requeueing off that stale list is what put a player in
            // the queue while they were playing, so the next lobby to form
            // pulled them out of the match they were already in and then
            // penalised them for not accepting it. The seat map is the
            // authority on who is still here.
            const auto seat = lobbyIdByPlayer_.find(player.id);
            if (seat == lobbyIdByPlayer_.end() || seat->second != lobbyId) {
                continue;
            }
            // A launcher that is gone does not get put back in the queue.
            const auto seen = lastSeenAt_.find(player.id);
            if (seen == lastSeenAt_.end() ||
                now_epoch_seconds() - seen->second > kLauncherHeartbeatSeconds) {
                continue;
            }
            // A player who is in a game is not put back in the queue either
            // -- see the header. They get the front of the queue when they
            // next press Find Match, which is the courtesy the requeue was
            // trying to extend, minus the ready check they could not see.
            const bool onServer = (sweepFresh && connectedSteamIds_.count(player.id) != 0) ||
                                  duel_hold_locked(player.id) != nullptr;  // or in an honour duel
            // 7 Oct 2026: a League (team) lobby is not put back in
            // the queue by itself either. The group rebuilt below carries no
            // team id, name or points, so the five were going back into the
            // ORDINARY 5v5 queue as a party of five and could be dealt a
            // normal rated match against five strangers. They get the same
            // priority place for their next search instead, and the leader
            // presses Find Match again so the team is checked and queued as a
            // team.
            // The Weekly Cup's lobbies (25 Oct 2026) are never requeued either.
            const bool teamLobby = !lobby.teamIds[0].empty() || lobby.cup;
            if (!requeueSurvivors || onServer || teamLobby) {
                priorityUntilByPlayer_[player.id] = sweepNow + kRequeuePriorityWindowSeconds;
                ++deferred;
                continue;
            }
            const auto partyMapping = partyIdByPlayer_.find(player.id);
            if (partyMapping != partyIdByPlayer_.end()) {
                QueueGroup &group = byParty[partyMapping->second];
                group.partyId = partyMapping->second;
                group.mode = lobby.mode;
                group.players.push_back(player);
            } else {
                QueueGroup group;
                group.mode = lobby.mode;
                group.players.push_back(player);
                solos.push_back(std::move(group));
            }
            ++requeued;
        }
    }

    // A PARTY IS REQUEUED WHOLE OR NOT AT ALL.
    //
    // The loop above rebuilds a party's queue group from the members who
    // survived the cancel -- which is not the party. A trio whose third
    // member let the ready check time out (or declined, or whose launcher was
    // gone) came out of here as a queued DUO carrying the party's id, while
    // the party itself still had three members and its searching flag was
    // false. The two who were requeued saw "searching", the third saw idle
    // and could not tell the leader was searching at all, and the next lobby
    // formed with two of the three on a team. So: a party group that is not
    // the full current roster is not requeued. Its members drop to idle with
    // the reason like everyone else, and the leader presses Find Match again
    // with the whole party. A group that IS whole goes back with the party's
    // searching flag set, so the party card agrees with the queue.
    for (auto it = byParty.begin(); it != byParty.end();) {
        const auto party = partiesById_.find(it->first);
        bool whole = party != partiesById_.end() && party->second &&
                     party->second->members.size() == it->second.players.size();
        if (whole) {
            for (const Player& member : party->second->members) {
                const bool present = std::any_of(it->second.players.begin(), it->second.players.end(),
                                                 [&](const Player& p) { return p.id == member.id; });
                if (!present) {
                    whole = false;
                    break;
                }
            }
        }
        if (whole) {
            party->second->searching = true;
            ++it;
            continue;
        }
        if (party != partiesById_.end() && party->second) {
            party->second->searching = false;
        }
        requeued -= static_cast<int>(it->second.players.size());
        log("MM: party " + it->first + " not requeued from lobby " + lobbyId + " - " +
            std::to_string(it->second.players.size()) + " of its members were still present; the "
            "leader has to search again with the whole party.");
        it = byParty.erase(it);
    }

    // Remember WHY, for everyone who was in it -- the dropped players and the
    // requeued ones alike. A player whose lobby vanished is owed a sentence
    // either way, and the two cases are told apart by whether they are back in
    // the queue afterwards rather than by giving them different reasons.
    //
    // Recorded before the erase below, because after it there is nothing left
    // to enumerate the roster from.
    {
        const long long endedAt = now_epoch_seconds();
        for (const Team &team : lobby.teams) {
            for (const Player &player : team.players) {
                // Same stale-roster rule as above: a player who has already
                // left this lobby for another one must not be told that their
                // (current, live) match was cancelled.
                const auto seat = lobbyIdByPlayer_.find(player.id);
                if (seat == lobbyIdByPlayer_.end() || seat->second != lobbyId) {
                    continue;
                }
                lobbyEndedByPlayer_[player.id] = LobbyEnded{endedAt, reason, false};
            }
        }
    }

    record_arrivals_locked(lobby, lobby.phase == "failed" ? "no_server" : "cancelled");
    note_lobby_end_locked(lobby, lobby.phase == "failed" ? "no_server" : "cancelled");
    for (auto iterator = lobbyIdByPlayer_.begin(); iterator != lobbyIdByPlayer_.end();) {
        iterator = (iterator->second == lobbyId) ? lobbyIdByPlayer_.erase(iterator) : ++iterator;
    }
    lobbiesById_.erase(lobbyId);

    const long long now = now_epoch_seconds();
    // A cancelled game was not these players' fault, so they jump the queue:
    // requeued at the FRONT, they are packed into the next lobby ahead of
    // anyone who was already waiting. A normal finish never reaches here (it
    // goes through end_match_locked), so a completed match never earns this.
    std::vector<QueueGroup> priorityGroups;
    for (auto &entry : byParty) {
        entry.second.queuedAt = now;
        priorityGroups.push_back(std::move(entry.second));
    }
    for (QueueGroup &group : solos) {
        group.queuedAt = now;
        priorityGroups.push_back(std::move(group));
    }
    queue_.insert(queue_.begin(), std::make_move_iterator(priorityGroups.begin()),
                  std::make_move_iterator(priorityGroups.end()));

    log("MM: lobby " + lobbyId + " cancelled (" + reason + "); " + std::to_string(requeued) +
        " player(s) put back in the queue" +
        (deferred > 0 ? ", " + std::to_string(deferred) +
                            " in a game and given a priority place for their next search instead."
                      : std::string(".")));
    emit_state_nudge(lobbyId, "idle");
    emit_state_nudge("", "searching");
    while (try_form_lobby_locked()) {
        // the requeued players may immediately complete another lobby
    }
}

// Tries again to put players back in the queue after a match that did not start.
void MatchmakingService::tick_pending_requeues_locked(long long now)
{
    if (pendingRequeues_.empty()) {
        return;
    }
    // How long after a failed match start the host keeps trying to put the
    // players who joined back in the queue. Someone still on a game server
    // after this is playing something else and searches for themselves.
    constexpr long long kPendingRequeueMaxSeconds = 180;
    // A server check has to START at least this long after the failed start
    // to be believed: the plugin kicks everyone the moment it tells the host,
    // and a kicked player takes a moment to leave the server's player list.
    constexpr long long kKickSettleSeconds = 5;
    // While anyone is waiting on a fresh check, ask for one this often rather
    // than waiting up to 30 seconds for the usual sweep.
    constexpr long long kPendingProbeEverySeconds = 10;

    std::unordered_set<std::string> queued;
    for (const QueueGroup& group : queue_) {
        for (const Player& player : group.players) {
            queued.insert(player.id);
        }
    }
    const bool sweepFresh = presencePollAt_ != 0 && now - presencePollAt_ <= kPresenceFreshSeconds;

    enum class Verdict { Wait, Ready, Drop };
    std::unordered_map<std::string, Verdict> verdicts;
    std::unordered_map<std::string, std::string> dropWhy;
    bool wantProbe = false;
    for (const auto& [id, pending] : pendingRequeues_) {
        Verdict verdict = Verdict::Wait;
        const auto seen = lastSeenAt_.find(id);
        const bool launcherGone = seen == lastSeenAt_.end() || now - seen->second > kLauncherHeartbeatSeconds;
        std::string banMessage;
        if (queued.count(id) != 0 || lobbyIdByPlayer_.count(id) != 0) {
            verdict = Verdict::Drop;
            dropWhy[id] = "already searching or in a match";
        } else if (duel_hold_locked(id) != nullptr) {
            verdict = Verdict::Drop;
            dropWhy[id] = "in an honour duel";
        } else if (launcherGone) {
            verdict = Verdict::Drop;
            dropWhy[id] = "their launcher closed";
        } else if (now - pending.cancelledAt > kPendingRequeueMaxSeconds) {
            verdict = Verdict::Drop;
            dropWhy[id] = "still on a game server (or not seen off one) after 3 minutes";
        } else if (is_match_banned_locked(id, banMessage)) {
            verdict = Verdict::Drop;
            dropWhy[id] = "banned from matchmaking";
        } else if (now < pending.cancelledAt + kKickSettleSeconds) {
            verdict = Verdict::Wait;  // being kicked right now
        } else if (!sweepFresh || presenceSnapshotStartedAt_ < pending.cancelledAt + kKickSettleSeconds) {
            verdict = Verdict::Wait;  // no server check since the kick yet
            wantProbe = true;
        } else if (!pending.serverRcon.empty() && presencePolledAddresses_.count(pending.serverRcon) == 0) {
            verdict = Verdict::Wait;  // that server did not answer: cannot tell
            wantProbe = true;
        } else if (connectedSteamIds_.count(id) != 0) {
            verdict = Verdict::Wait;  // still on a game server: NEVER search
        } else if (now - seen->second > kAcceptLivenessSeconds) {
            verdict = Verdict::Wait;  // launcher slow to answer: it must be able to show the pop-up
        } else {
            verdict = Verdict::Ready;
        }
        verdicts[id] = verdict;
    }

    // A party goes back whole or not at all, the same rule as every other
    // requeue: every member pending from the same lobby and every one ready.
    std::vector<QueueGroup> groups;
    std::unordered_set<std::string> handled;
    for (const auto& [id, pending] : pendingRequeues_) {
        if (handled.count(id) != 0) {
            continue;
        }
        handled.insert(id);
        if (verdicts[id] == Verdict::Drop) {
            continue;
        }
        const auto partyMapping = partyIdByPlayer_.find(id);
        if (partyMapping == partyIdByPlayer_.end()) {
            if (verdicts[id] == Verdict::Ready) {
                QueueGroup group;
                group.mode = pending.mode;
                group.players.push_back(pending.player);
                groups.push_back(std::move(group));
            }
            continue;
        }
        const auto party = partiesById_.find(partyMapping->second);
        bool whole = party != partiesById_.end() && party->second && !party->second->members.empty();
        bool allReady = true;
        bool anyDropped = false;
        if (whole) {
            for (const Player& member : party->second->members) {
                handled.insert(member.id);
                const auto memberPending = pendingRequeues_.find(member.id);
                if (memberPending == pendingRequeues_.end() || memberPending->second.lobbyId != pending.lobbyId) {
                    whole = false;
                    continue;
                }
                const Verdict memberVerdict = verdicts[member.id];
                if (memberVerdict == Verdict::Drop) {
                    anyDropped = true;
                } else if (memberVerdict != Verdict::Ready) {
                    allReady = false;
                }
            }
        }
        if (!whole || anyDropped) {
            // The party changed, or one of them cannot go back: nobody in it
            // is searched for; the leader presses Find Match with the party.
            if (party != partiesById_.end() && party->second) {
                for (const Player& member : party->second->members) {
                    if (pendingRequeues_.count(member.id) != 0 && verdicts[member.id] != Verdict::Drop) {
                        verdicts[member.id] = Verdict::Drop;
                        dropWhy[member.id] = "their party is not all able to search again";
                    }
                }
            }
            if (verdicts[id] != Verdict::Drop) {
                verdicts[id] = Verdict::Drop;
                dropWhy[id] = "their party is not all able to search again";
            }
            continue;
        }
        if (!allReady) {
            continue;  // wait for the rest of the party
        }
        QueueGroup group;
        group.partyId = partyMapping->second;
        group.mode = pending.mode;
        for (const Player& member : party->second->members) {
            group.players.push_back(pendingRequeues_.at(member.id).player);
        }
        party->second->searching = true;
        groups.push_back(std::move(group));
    }

    for (const auto& [id, verdict] : verdicts) {
        if (verdict == Verdict::Drop) {
            log("MM: " + id + " not put back in the queue automatically - " + dropWhy[id] + ".");
            pendingRequeues_.erase(id);
        }
    }

    if (!groups.empty()) {
        int players = 0;
        for (QueueGroup& group : groups) {
            group.queuedAt = now;
            for (const Player& player : group.players) {
                ++players;
                pendingRequeues_.erase(player.id);
                // They have their front place now; it is not kept on top.
                priorityUntilByPlayer_.erase(player.id);
            }
        }
        queue_.insert(queue_.begin(), std::make_move_iterator(groups.begin()), std::make_move_iterator(groups.end()));
        log("MM: " + std::to_string(players) + " player(s) from a match that failed to start are off the game "
            "server and back in the queue at the front.");
        emit_state_nudge("", "searching");
        while (try_form_lobby_locked()) {
        }
    }

    if (wantProbe && now - lastPendingRequeueProbeAt_ >= kPendingProbeEverySeconds) {
        lastPendingRequeueProbeAt_ = now;
        start_presence_probe_locked();
    }
}

}  // namespace cs
