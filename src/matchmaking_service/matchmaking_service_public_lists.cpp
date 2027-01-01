// ---------------------------------------------------------------------------
// The server lists and live numbers shown outside a match: the Servers tab, the website, Discord.
//
// Split out of matchmaking_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "matchmaking_service_internal.hpp"
#include "matchmaking_service_rcon.hpp"

namespace cs {

// The public server list lines (the "servers" action). Lock held.
std::string MatchmakingService::public_servers_locked()
{
    std::ostringstream out;
    out << "ok=1\n";
    out << "polledAt=" << presencePollAt_ << '\n';
    out << "sweepSeconds=" << std::max(1, presencePollTicks_ / 2) << '\n';
    int index = 0;
    for (std::size_t slot = 0; slot < casualViews_.size(); ++slot) {
        const ServerView& view = casualViews_[slot];
        // 6 Dec 2026: the Thursday fun modes day. A server running one names
        // itself ".gg/your-invite | FUN - Arms Race" (the plugin's
        // funmodes.sp); it is listed as mode "fun" with the mode's name as its
        // label. A "funday" line (the honour duel server) is only listed then.
        std::string funTitle;
        const std::string funMark = "| FUN - ";
        if (const std::size_t at = view.hostname.find(funMark); at != std::string::npos) {
            funTitle = trim(view.hostname.substr(at + funMark.size()));
        }
        if (view.mode == "funday" && funTitle.empty()) {
            continue;
        }
        const std::string label = funTitle.empty() ? view.label : funTitle;
        const std::string mode = !funTitle.empty() ? std::string("fun")
                                 : view.mode.empty() || view.mode == "funday" ? std::string("casual")
                                                                             : view.mode;
        out << "server" << index++ << '=' << "casual-" << (slot + 1) << '\t'
            << kv_escape(one_line(label)) << "\tcasual\t"
            << (view.reachable ? "casual" : "offline") << '\t'
            << kv_escape(one_line(view.map)) << '\t'
            << view.humans << '\t' << view.maxPlayers << "\t0\t0\t0\t"
            << kv_escape(one_line(view.connect)) << '\t'
            << mode << '\n';
    }
    for (std::size_t slot = 0; slot < serverViews_.size(); ++slot) {
        const ServerView& view = serverViews_[slot];
        // In a match: somebody is on it, or a lobby is changing map onto
        // it or has just been handed it (the ten minutes covers the
        // connect window). A finished lobby is kept for hours as the
        // players' way back, so an older "complete" proves nothing --
        // the head count decides then. Otherwise it is waiting.
        const long long nowSeconds = now_epoch_seconds();
        bool held = false;
        // The newest lobby handed this server, for naming the teams. Its
        // players are checked against who is on the server below, so a
        // lobby from hours ago names nobody.
        const Lobby* newest = nullptr;
        for (const auto& entry : lobbiesById_) {
            const Lobby& lobby = *entry.second;
            if (lobby.serverConnect != view.connect) {
                continue;
            }
            if (lobby.phase == "changing_map" ||
                (lobby.phase == "complete" && lobby.completedAt != 0 && nowSeconds - lobby.completedAt <= 600)) {
                held = true;
            }
            if ((lobby.phase == "complete" || lobby.phase == "changing_map") &&
                (newest == nullptr || lobby.completedAt > newest->completedAt)) {
                newest = &lobby;
            }
        }
        const char* state = !view.reachable ? "offline" : (held || view.humans > 0) ? "match" : "free";

        // Team A and Team B. The side (2 = T, 3 = CT) Team A's players
        // are on right now decides which of the server's two scores is
        // theirs, so the line does not flip at half time.
        int scoreA = view.scoreCt;
        int scoreB = view.scoreT;
        bool teamsNamed = false;
        if (view.scoreKnown && newest != nullptr) {
            const auto side_of = [&view](const Team& team) -> int {
                for (const Player& member : team.players) {
                    for (const ServerPlayerView& seen : view.players) {
                        if (!member.id.empty() && seen.steamId == member.id &&
                            (seen.team == 2 || seen.team == 3)) {
                            return seen.team;
                        }
                    }
                }
                return 0;
            };
            int sideA = side_of(newest->teams[0]);
            if (sideA == 0) {
                const int sideB = side_of(newest->teams[1]);
                sideA = sideB == 3 ? 2 : sideB == 2 ? 3 : 0;
            }
            if (sideA != 0) {
                scoreA = sideA == 3 ? view.scoreCt : view.scoreT;
                scoreB = sideA == 3 ? view.scoreT : view.scoreCt;
                teamsNamed = true;
            }
        }
        if (!teamsNamed && scoreA < scoreB) {
            std::swap(scoreA, scoreB);
        }

        out << "server" << index++ << '=' << "server-" << (slot + 1) << '\t'
            << kv_escape(one_line(view.label)) << "\tmatch\t" << state << '\t'
            << kv_escape(one_line(view.map)) << '\t'
            << view.humans << '\t' << view.maxPlayers << '\t'
            << (view.scoreKnown ? 1 : 0) << '\t' << scoreA << '\t' << scoreB
            << "\t-\t-\t" << (teamsNamed ? 1 : 0);
        if (teamsNamed && newest != nullptr) {
            out << '\t' << kv_escape(one_line(newest->teams[0].name)) << '\t'
                << kv_escape(one_line(newest->teams[1].name));
        }
        out << '\n';
    }
    out << "serverCount=" << index << '\n';
    return out.str();
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::string MatchmakingService::public_overview()
{
    StateLock lock(*this);
    std::ostringstream out;
    // The same figures and the same rule as every state answer
    // (build_state_locked): online is never smaller than searching plus in game.
    const int playersSearching = population_.playersSearching;
    const int playersInGame = population_.playersInGame;
    out << "playersOnline=" << std::max(population_.online, playersSearching + playersInGame) << '\n'
        << "playersSearching=" << playersSearching << '\n'
        << "playersInGame=" << playersInGame << '\n'
        << "matchesRunning=" << population_.matchesRunning << '\n'
        << "wingmanSearching=" << population_.wingmanSearching << '\n'
        << "teamsSearching=" << population_.teamsSearching << '\n'
        << "wingmanEnabled=" << (wingmanEnabled_ ? 1 : 0) << '\n'
        << "serversTotal=" << servers_.size() << '\n'
        << "serversBusy=" << population_.serversBusy << '\n';
    out << public_servers_locked();
    return out.str();
}

int MatchmakingService::presence_code_for(const std::string& playerId) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    // Only trust a probe sweep that finished recently — a stalled probe must
    // never freeze someone as "in game".
    const bool probeFresh = presencePollAt_ != 0 && now_epoch_seconds() - presencePollAt_ <= 60;
    if (probeFresh && connectedSteamIds_.count(playerId) != 0) {
        return 4;
    }
    for (const QueueGroup& group : queue_) {
        for (const Player& player : group.players) {
            if (player.id == playerId) {
                return 3;
            }
        }
    }
    const auto lobbyIt = lobbyIdByPlayer_.find(playerId);
    if (lobbyIt != lobbyIdByPlayer_.end()) {
        const auto entry = lobbiesById_.find(lobbyIt->second);
        if (entry != lobbiesById_.end() && entry->second) {
            const Lobby& lobby = *entry->second;
            if (lobby.phase == "ready_check" || lobby.phase == "veto" || lobby.phase == "changing_map") {
                return 4;
            }
            if (lobby.phase == "complete") {
                const std::string rconTarget = lobby.serverRcon.empty() ? lobby.serverConnect : lobby.serverRcon;
                // A fresh, successful probe of the lobby's own server proves
                // the player is NOT connected (the set check above missed) —
                // they left the server, so stop reporting them as in game.
                if (probeFresh && !rconTarget.empty() && presencePolledAddresses_.count(rconTarget) != 0) {
                    return 1;
                }
                return 4;  // connect window / unverifiable server
            }
        }
    }
    // Not searching or in a live lobby (both handled above and take priority):
    // report "in a party" so friends can see grouped players. Solo parties
    // (size 1) are invisible — only a real group of 2+ shows the badge.
    const auto partyMapping = partyIdByPlayer_.find(playerId);
    if (partyMapping != partyIdByPlayer_.end()) {
        const auto party = partiesById_.find(partyMapping->second);
        if (party != partiesById_.end() && party->second && party->second->members.size() >= 2) {
            return 5;
        }
    }
    return -1;
}

}  // namespace cs
