// ---------------------------------------------------------------------------
// Players in an honour duel do not search for a match (22 Dec 2026). See
// duel_gate.hpp.
// ---------------------------------------------------------------------------

#include "matchmaking_service_internal.hpp"
#include "matchmaking_service_rcon.hpp"  // one_line

namespace cs {

const MatchmakingService::DuelHold* MatchmakingService::duel_hold_locked(const std::string& playerId) const
{
    const auto found = duelHolds_.find(playerId);
    if (found == duelHolds_.end() || now_epoch_seconds() - found->second.confirmedAt > duel_gate::kTrustSeconds) {
        return nullptr;
    }
    return &found->second;
}

// In a duel, not only waiting for an answer to a challenge they sent.
bool MatchmakingService::dueling_locked(const std::string& playerId) const
{
    const DuelHold* held = duel_hold_locked(playerId);
    return held != nullptr && !held->open;
}

// True when a player is in a match.
bool MatchmakingService::in_match_locked(const std::string& playerId) const
{
    const auto seat = lobbyIdByPlayer_.find(playerId);
    if (seat == lobbyIdByPlayer_.end()) {
        return false;
    }
    const auto found = lobbiesById_.find(seat->second);
    if (found == lobbiesById_.end() || !found->second || found->second->phase == "failed") {
        return false;
    }
    const Lobby& lobby = *found->second;
    if (lobby.phase != "complete") {
        return true;
    }
    // A finished veto's record stays for hours so a crashed player can get back
    // in. It is a match while they are on the server, or can still be joining.
    const long long now = now_epoch_seconds();
    const long long since = lobby.completedAt == 0 ? 0 : now - lobby.completedAt;
    if (since <= kCompleteConnectWindowSeconds) {
        return true;
    }
    const bool fresh = presencePollAt_ != 0 && now - presencePollAt_ <= kPresenceFreshSeconds;
    return fresh ? connectedSteamIds_.count(playerId) != 0 : since <= kCompleteMinRetentionSeconds;
}

// 0: not searching, 1: alone, 2: with a party. Waiting to be put back in the
// queue after a failed match counts.
int MatchmakingService::searching_with_locked(const std::string& playerId) const
{
    for (const QueueGroup& group : queue_) {
        if (std::any_of(group.players.begin(), group.players.end(),
                        [&](const Player& p) { return p.id == playerId; })) {
            return group.players.size() > 1 ? 2 : 1;
        }
    }
    if (pendingRequeues_.count(playerId) == 0) {
        return 0;
    }
    const auto party = partyIdByPlayer_.find(playerId);
    const auto found = party == partyIdByPlayer_.end() ? partiesById_.end() : partiesById_.find(party->second);
    return found != partiesById_.end() && found->second && found->second->members.size() > 1 ? 2 : 1;
}

// Everybody who was searching with this player stops too, and is told who
// started a duel. The party stays together.
void MatchmakingService::stop_search_for_duel_locked(const std::string& playerId, const std::string& name)
{
    const long long now = now_epoch_seconds();
    std::unordered_set<std::string> others;
    for (auto group = queue_.begin(); group != queue_.end();) {
        const bool mine = std::any_of(group->players.begin(), group->players.end(),
                                      [&](const Player& p) { return p.id == playerId; });
        if (!mine) {
            ++group;
            continue;
        }
        for (const Player& player : group->players) {
            searchEndHint_[player.id] = "duel";
            others.insert(player.id);
        }
        const auto party = partiesById_.find(group->partyId);
        if (party != partiesById_.end() && party->second) {
            party->second->searching = false;
        }
        log("MM: stopped the search of a group of " + std::to_string(group->players.size()) + ": " + playerId +
            " started an honour duel.");
        group = queue_.erase(group);
    }
    if (pendingRequeues_.erase(playerId) != 0) {
        const auto partyId = partyIdByPlayer_.find(playerId);
        const auto party = partyId == partyIdByPlayer_.end() ? partiesById_.end() : partiesById_.find(partyId->second);
        if (party != partiesById_.end() && party->second) {
            for (const Player& member : party->second->members) {
                if (pendingRequeues_.erase(member.id) != 0) {
                    others.insert(member.id);
                }
            }
        }
    }
    others.erase(playerId);
    for (const std::string& other : others) {
        duelStopped_[other] = DuelStopped{now, name};
    }
    for (auto it = duelStopped_.begin(); it != duelStopped_.end();) {
        it = now - it->second.at > 3600 ? duelStopped_.erase(it) : std::next(it);
    }
}

// Honour duels and searching (22 Dec 2026, duel_gate.hpp). Called by the duel
// service.
duel_gate::Answer MatchmakingService::hold_for_duel(const std::vector<duel_gate::Player>& players,
                                                    const std::string& asker, bool agreed, std::string& inMatchOut)
{
    inMatchOut.clear();
    StateLock lock(*this);
    // Everything is looked at before anything is changed.
    for (const duel_gate::Player& player : players) {
        if (in_match_locked(player.id)) {
            inMatchOut = player.id;
            return duel_gate::Answer::InMatch;
        }
    }
    if (!agreed) {
        const int with = searching_with_locked(asker);
        if (with != 0) {
            return with == 2 ? duel_gate::Answer::PartySearching : duel_gate::Answer::Searching;
        }
    }
    const long long now = now_epoch_seconds();
    for (const duel_gate::Player& player : players) {
        // The other player said yes when they sent the challenge.
        stop_search_for_duel_locked(player.id, player.name);
        duelHolds_[player.id] = DuelHold{player.name, player.duelId, player.live, now, player.minutesLeft, player.open};
    }
    emit_state_nudge("", "searching");
    emit_party_nudge();
    return duel_gate::Answer::Held;
}

// Tells matchmaking who is in a duel, so they are not found a match.
void MatchmakingService::sync_duels(const std::vector<duel_gate::Player>& players)
{
    StateLock lock(*this);
    if (players.empty() && duelHolds_.empty()) {
        return;
    }
    const long long now = now_epoch_seconds();
    bool moved = false;
    std::unordered_set<std::string> still;
    for (const duel_gate::Player& player : players) {
        still.insert(player.id);
        const auto held = duelHolds_.find(player.id);
        if (held == duelHolds_.end() || held->second.duelId != player.duelId || held->second.live != player.live) {
            moved = true;
            stop_search_for_duel_locked(player.id, player.name);
        }
        duelHolds_[player.id] = DuelHold{player.name, player.duelId, player.live, now, player.minutesLeft, player.open};
    }
    for (auto held = duelHolds_.begin(); held != duelHolds_.end();) {
        if (still.count(held->first) != 0) {
            ++held;
            continue;
        }
        moved = true;
        held = duelHolds_.erase(held);
    }
    if (moved) {
        emit_state_nudge("", "searching");
    }
}

bool MatchmakingService::is_in_match(const std::string& playerId) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    // A cup match that was called while they are in a duel must not keep them
    // from going back into it.
    if (dueling_locked(playerId)) {
        const auto seat = lobbyIdByPlayer_.find(playerId);
        const auto lobby = seat == lobbyIdByPlayer_.end() ? lobbiesById_.end() : lobbiesById_.find(seat->second);
        if (lobby != lobbiesById_.end() && lobby->second && lobby->second->phase == "ready_check") {
            return false;
        }
    }
    return in_match_locked(playerId);
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
MatchmakingService::LiveMatchView MatchmakingService::live_match_view(const std::string& playerId) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    LiveMatchView view;
    const auto seat = lobbyIdByPlayer_.find(playerId);
    if (playerId.empty() || seat == lobbyIdByPlayer_.end()) {
        return view;
    }
    const auto found = lobbiesById_.find(seat->second);
    if (found == lobbiesById_.end() || !found->second) {
        return view;
    }
    const Lobby& lobby = *found->second;
    // Only a match whose map vote is done and that has a server. A ready
    // check, a map vote, a map change or a failed lobby is not a match yet.
    if (lobby.phase != "complete" || lobby.completedAt == 0 || lobby.serverConnect.empty()) {
        return view;
    }
    view.seatInMatch = true;
    view.mode = lobby.mode;
    view.lobbyId = lobby.lobbyId;
    view.server = lobby.serverConnect;
    const long long now = now_epoch_seconds();
    view.sweepFresh = presencePollAt_ != 0 && now - presencePollAt_ <= kPresenceFreshSeconds
        && presenceSnapshotStartedAt_ >= lobby.completedAt;
    if (!view.sweepFresh) {
        return view;
    }
    // That server's own answer in the last sweep. The match pool only: a
    // casual or deathmatch server is never in serverViews_.
    for (const ServerView& server : serverViews_) {
        if (server.connect != lobby.serverConnect || !server.reachable) {
            continue;
        }
        bool listed = false;
        for (const ServerPlayerView& player : server.players) {
            listed = listed || (!player.steamId.empty() && player.steamId == playerId);
        }
        view.onMatchServer = listed && inGameSteamIds_.count(playerId) != 0
            && inGamePreviousSweep_.count(playerId) != 0;
        view.scoreKnown = server.pluginAnswered && server.scoreKnown;
        view.scoreCt = server.scoreCt;
        view.scoreT = server.scoreT;
        view.map = server.map;
        break;
    }
    const auto since = lobby.inGameAt.find(playerId);
    if (since != lobby.inGameAt.end() && since->second > 0 && now >= since->second) {
        view.inGameSeconds = now - since->second;
    }
    return view;
}

bool MatchmakingService::is_in_duel(const std::string& playerId) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return dueling_locked(playerId);
}

// A match was called while somebody in it is in an honour duel. Their own team
// is told, never the other one.
void MatchmakingService::append_duel_lobby_locked(std::ostream& out, const Lobby& lobby, int team,
                                                  const std::string& playerId) const
{
    if (dueling_locked(playerId)) {
        out << "duelHold=you\n";
    }
    for (const Player& mate : lobby.teams[static_cast<std::size_t>(team)].players) {
        const DuelHold* held = mate.id == playerId ? nullptr : duel_hold_locked(mate.id);
        if (held != nullptr && !held->open) {
            out << "duelMate=" << one_line(held->name) << "\n"
                << "duelMateMinutes=" << held->minutesLeft << "\n";
            return;
        }
    }
}

// Why this player, or their party, cannot search. Empty when they can.
std::string MatchmakingService::duel_refusal_locked(const std::string& playerId) const
{
    if (duel_hold_locked(playerId) != nullptr) {
        return "You are in an honour duel. You can search again when it's over.";
    }
    const auto partyId = partyIdByPlayer_.find(playerId);
    const auto party = partyId == partyIdByPlayer_.end() ? partiesById_.end() : partiesById_.find(partyId->second);
    if (party != partiesById_.end() && party->second) {
        for (const Player& member : party->second->members) {
            if (const DuelHold* held = duel_hold_locked(member.id)) {
                return one_line(held->name) + " is in an honour duel" +
                       (held->minutesLeft > 0 ? " (about " + std::to_string(held->minutesLeft) +
                                                    (held->minutesLeft == 1 ? " minute left)" : " minutes left)")
                                              : std::string()) +
                       ", so the party can't search until it's over.";
            }
        }
    }
    return std::string();
}

// The lines a launcher with no lobby reads about duels.
void MatchmakingService::append_duel_state_locked(std::ostream& out, const std::string& playerId) const
{
    constexpr long long kStoppedNoticeSeconds = 60;
    if (const DuelHold* own = duel_hold_locked(playerId)) {
        out << "duelHold=you\n"
            << "duelHoldId=" << one_line(own->duelId) << "\n"
            << "duelHoldLive=" << (own->live ? 1 : 0) << "\n";
    } else {
        const auto partyId = partyIdByPlayer_.find(playerId);
        const auto party =
            partyId == partyIdByPlayer_.end() ? partiesById_.end() : partiesById_.find(partyId->second);
        if (party != partiesById_.end() && party->second) {
            for (const Player& member : party->second->members) {
                if (const DuelHold* held = duel_hold_locked(member.id)) {
                    out << "duelHold=party\nduelHoldName=" << one_line(held->name) << "\n";
                    break;
                }
            }
        }
    }
    const auto stopped = duelStopped_.find(playerId);
    if (stopped != duelStopped_.end() && now_epoch_seconds() - stopped->second.at <= kStoppedNoticeSeconds) {
        out << "duelStoppedAt=" << stopped->second.at << "\n"
            << "duelStoppedBy=" << one_line(stopped->second.name) << "\n";
    }
}

}  // namespace cs
