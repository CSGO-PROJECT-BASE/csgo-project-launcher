// ---------------------------------------------------------------------------
// Parties and looking for group.
//
// Split out of matchmaking_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "matchmaking_service_internal.hpp"

namespace cs {

namespace {

// 7 Oct 2026: party upkeep (tick_party_health_locked). A member whose
// launcher has said nothing for this long -- twice the heartbeat limit, and a
// launcher that is open checks in at least every five seconds -- leaves the
// party, unless they are seated in a match or were just seen on a game server.
// Before this a player who closed the launcher stayed in the party for ever,
// and the leader's next search queued a member who could not accept.
constexpr long long kPartySweepSeconds   = 5;
constexpr long long kPartySilentSeconds  = 2 * kLauncherHeartbeatSeconds;
// An invitation nobody answers runs out after this long (they never did), and
// a party may have only so many waiting at once.
constexpr long long kPartyInviteSeconds  = 5 * 60;
}  // namespace

MatchmakingService::Party* MatchmakingService::party_for_player_locked(const std::string& playerId)
{
    const auto mapping = partyIdByPlayer_.find(playerId);
    if (mapping == partyIdByPlayer_.end()) {
        return nullptr;
    }
    const auto party = partiesById_.find(mapping->second);
    return party == partiesById_.end() ? nullptr : party->second.get();
}

// Removes a player from their party, promoting a new leader or disbanding the
// party when it empties. Also drops any queued group for that party.
void MatchmakingService::leave_party_locked(const std::string& playerId)
{
    const auto mapping = partyIdByPlayer_.find(playerId);
    if (mapping == partyIdByPlayer_.end()) {
        return;
    }
    const std::string partyId = mapping->second;
    partyIdByPlayer_.erase(mapping);

    const auto found = partiesById_.find(partyId);
    if (found == partiesById_.end()) {
        return;
    }
    Party& party = *found->second;
    auto& members = party.members;
    members.erase(std::remove_if(members.begin(), members.end(),
                                 [&](const Player& p) { return p.id == playerId; }),
                  members.end());
    party_invites::member_left(party.invites, playerId);

    // Drop any queued group for this party if its roster changed while it was
    // searching, so a stale (wrong-size) group never forms a lobby.
    const auto queued = std::find_if(queue_.begin(), queue_.end(),
                                     [&](const QueueGroup& g) { return g.partyId == partyId; });
    if (queued != queue_.end()) {
        queue_.erase(queued);
        party.searching = false;
    }

    if (members.empty()) {
        partiesById_.erase(partyId);
        log("MM: party " + partyId + " disbanded (empty).");
        return;
    }
    if (party.leaderId == playerId) {
        party.leaderId = members.front().id;
        log("MM: party " + partyId + " leader left; promoted " + party.leaderId + ".");
    }
}

// Drops every queued group containing ANY of these players, clearing the
// searching flag on the parties behind them.
void MatchmakingService::dequeue_players_locked(const std::vector<std::string>& playerIds)
{
    if (playerIds.empty() || queue_.empty()) {
        return;
    }
    const std::unordered_set<std::string> ids(playerIds.begin(), playerIds.end());
    for (auto group = queue_.begin(); group != queue_.end();) {
        const bool overlaps = std::any_of(group->players.begin(), group->players.end(),
                                          [&](const Player& p) { return ids.count(p.id) != 0; });
        if (!overlaps) {
            ++group;
            continue;
        }
        if (!group->partyId.empty()) {
            const auto party = partiesById_.find(group->partyId);
            if (party != partiesById_.end() && party->second) {
                party->second->searching = false;
            }
        }
        log("MM: dropped a stale queued group of " + std::to_string(group->players.size()) +
            " (one of its players is being re-queued elsewhere).");
        group = queue_.erase(group);
    }
}

// The party as the page shows it.
std::string MatchmakingService::build_party_state_locked(const std::string& playerId) const
{
    std::ostringstream out;
    out << "ok=1\n";

    const auto mapping = partyIdByPlayer_.find(playerId);
    if (mapping != partyIdByPlayer_.end()) {
        const auto found = partiesById_.find(mapping->second);
        if (found != partiesById_.end()) {
            const Party& party = *found->second;
            out << "partyId=" << party.partyId << "\n"
                << "leaderId=" << party.leaderId << "\n"
                << "searching=" << (party.searching ? 1 : 0) << "\n"
                << "members=";
            for (std::size_t i = 0; i < party.members.size(); ++i) {
                if (i != 0) out << '|';
                out << party.members[i].id << ':' << party.members[i].name;
            }
            out << "\n";
            // Each member's usual role, in the same order (2 Nov 2026).
            out << "memberRoles=";
            for (std::size_t i = 0; i < party.members.size(); ++i) {
                if (i != 0) out << '|';
                out << known_role(party.members[i].id);
            }
            out << "\n";
            out << "pending=";
            bool firstPending = true;
            for (const PartyInvite& invite : party.invites) {
                if (!firstPending) out << '|';
                out << invite.targetId << ':' << invite.targetName;
                firstPending = false;
            }
            // 29 Dec 2026: every member may invite. A launcher offers Invite
            // to members only when the host says so.
            out << "\nmembersMayInvite=1\n";
        }
    } else {
        out << "partyId=\n";
    }

    // Invitations addressed to this player (from any party), so their client
    // can render accept/decline prompts.
    out << "invites=";
    bool firstInvite = true;
    for (const auto& [id, party] : partiesById_) {
        (void)id;
        for (const PartyInvite& invite : party->invites) {
            if (invite.targetId == playerId) {
                if (!firstInvite) out << '|';
                out << party->partyId << ':' << party_invites::inviter_name(invite, party->members);
                firstInvite = false;
            }
        }
    }
    out << "\n";
    return out.str();
}

// The players who look for teammates.
std::string MatchmakingService::build_lfg_locked(const std::string& playerId)
{
    constexpr long long kLfgMaxAgeSeconds = 30 * 60;
    constexpr std::size_t kLfgMaxShown = 30;
    const long long now = now_epoch_seconds();

    // Tidy first: anyone who no longer wants or can take teammates goes.
    std::unordered_set<std::string> busy;
    for (const QueueGroup& group : queue_) {
        for (const Player& player : group.players) {
            busy.insert(player.id);
        }
    }
    for (const auto& [id, lobbyId] : lobbyIdByPlayer_) {
        (void)lobbyId;
        busy.insert(id);
    }
    for (auto it = lfg_.begin(); it != lfg_.end();) {
        const auto seen = lastSeenAt_.find(it->first);
        const bool quiet = seen == lastSeenAt_.end() || now - seen->second > kLauncherHeartbeatSeconds;
        const auto partyIt = partyIdByPlayer_.find(it->first);
        bool partyFull = false;
        if (partyIt != partyIdByPlayer_.end()) {
            const auto party = partiesById_.find(partyIt->second);
            partyFull = party != partiesById_.end() && party->second &&
                        static_cast<int>(party->second->members.size()) >=
                            (it->second.mode == "wingman" ? 2 : maxPartySize_);
        }
        if (quiet || partyFull || busy.count(it->first) != 0 || now - it->second.postedAt > kLfgMaxAgeSeconds) {
            it = lfg_.erase(it);
        } else {
            ++it;
        }
    }

    std::vector<std::pair<std::string, const LfgEntry*>> shown;
    for (const auto& [id, entry] : lfg_) {
        if (id != playerId) {
            shown.emplace_back(id, &entry);
        }
    }
    std::sort(shown.begin(), shown.end(),
              [](const auto& a, const auto& b) { return a.second->postedAt > b.second->postedAt; });
    if (shown.size() > kLfgMaxShown) {
        shown.resize(kLfgMaxShown);
    }

    std::ostringstream out;
    out << "ok=1\n"
        << "lfgMine=" << (lfg_.count(playerId) != 0 ? 1 : 0) << "\n";
    if (const auto mine = lfg_.find(playerId); mine != lfg_.end()) {
        out << "lfgMineMode=" << mine->second.mode << "\n"
            << "lfgMineMaps=" << mine->second.maps << "\n";
    }
    out << "lfgCount=" << shown.size() << "\n";
    for (std::size_t i = 0; i < shown.size(); ++i) {
        const LfgEntry& entry = *shown[i].second;
        int partySize = 1;
        if (const auto partyIt = partyIdByPlayer_.find(shown[i].first); partyIt != partyIdByPlayer_.end()) {
            const auto party = partiesById_.find(partyIt->second);
            if (party != partiesById_.end() && party->second) {
                partySize = static_cast<int>(party->second->members.size());
            }
        }
        // 2 Nov 2026: three more fields at the end (older launchers read the
        // first seven and ignore the rest): the rating, the country Windows
        // is set to ("" when unknown) and 1 when posted from the game.
        const auto country = countryByPlayer_.find(shown[i].first);
        out << "lfg" << i << "=" << shown[i].first << '\t' << entry.name << '\t' << entry.tier << '\t'
            << entry.maps << '\t' << entry.mode << '\t' << entry.postedAt << '\t' << partySize << '\t'
            << entry.rating << '\t' << (country != countryByPlayer_.end() ? country->second : std::string())
            << '\t' << (entry.fromGame ? 1 : 0) << "\n";
    }
    // The pools a poster may pick from, so the launcher offers real maps.
    out << "lfgMaps=";
    for (std::size_t i = 0; i < mapPool_.size(); ++i) {
        out << (i ? "," : "") << mapPool_[i];
    }
    out << "\nlfgWingmanMaps=";
    if (wingmanEnabled_) {
        for (std::size_t i = 0; i < wingmanMapPool_.size(); ++i) {
            out << (i ? "," : "") << wingmanMapPool_[i];
        }
    }
    out << "\n";
    return out.str();
}

// 7 Oct 2026: party upkeep, every few seconds from the timer. Members whose
// launcher has been gone a while leave their party, and invitations nobody
// answered run out. mutex_ held.
void MatchmakingService::tick_party_health_locked(long long now)
{
    if (now - lastPartySweepAt_ < kPartySweepSeconds) {
        return;
    }
    lastPartySweepAt_ = now;
    const bool sweepFresh = presencePollAt_ != 0 && now - presencePollAt_ <= kPresenceFreshSeconds;
    std::vector<std::string> gone;
    bool invitesChanged = false;
    for (auto& [partyId, party] : partiesById_) {
        (void)partyId;
        if (!party) {
            continue;
        }
        for (const Player& member : party->members) {
            const auto seen = lastSeenAt_.find(member.id);
            if (seen != lastSeenAt_.end() && now - seen->second <= kPartySilentSeconds) {
                continue;  // their launcher is there
            }
            if (lobbyIdByPlayer_.count(member.id) != 0) {
                continue;  // seated in a match: a crashed launcher comes back to it
            }
            if (sweepFresh && connectedSteamIds_.count(member.id) != 0) {
                continue;  // on a game server right now
            }
            gone.push_back(member.id);
        }
        const std::size_t before = party->invites.size();
        party->invites.erase(std::remove_if(party->invites.begin(), party->invites.end(),
                                            [now](const PartyInvite& invite) {
                                                return now - invite.createdAt > kPartyInviteSeconds;
                                            }),
                             party->invites.end());
        if (party->invites.size() != before) {
            invitesChanged = true;
        }
    }
    for (const std::string& id : gone) {
        log("MM: " + id + " left their party - their launcher has been gone for over " +
            std::to_string(kPartySilentSeconds) + "s.");
        leave_party_locked(id);
    }
    if (!gone.empty() || invitesChanged) {
        emit_party_nudge();
    }
}

}  // namespace cs
