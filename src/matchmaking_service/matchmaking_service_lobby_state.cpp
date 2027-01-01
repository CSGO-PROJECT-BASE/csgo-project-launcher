// ---------------------------------------------------------------------------
// What a player's launcher is told about its search, its lobby and its match.
//
// Split out of matchmaking_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "matchmaking_service_internal.hpp"
#include "matchmaking_service_rcon.hpp"

namespace cs {

int MatchmakingService::decider_index(const Lobby& lobby)
{
    // A Major best of 3 (10 Nov 2026): the first map played is the first pick.
    if (!lobby.seriesOrder.empty()) {
        return lobby.seriesOrder.front();
    }
    std::vector<bool> banned(lobby.maps.size(), false);
    for (int index : lobby.banOrder) {
        if (index >= 0 && index < static_cast<int>(banned.size())) {
            banned[static_cast<std::size_t>(index)] = true;
        }
    }
    for (std::size_t i = 0; i < banned.size(); ++i) {
        if (!banned[i]) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

MatchmakingService::Lobby* MatchmakingService::lobby_for_player_locked(const std::string& playerId)
{
    const auto mapping = lobbyIdByPlayer_.find(playerId);
    if (mapping == lobbyIdByPlayer_.end()) {
        return nullptr;
    }
    const auto lobby = lobbiesById_.find(mapping->second);
    return lobby == lobbiesById_.end() ? nullptr : lobby->second.get();
}

std::vector<int> MatchmakingService::available_maps_locked(const Lobby& lobby) const
{
    std::vector<bool> banned(lobby.maps.size(), false);
    for (int index : lobby.banOrder) {
        if (index >= 0 && index < static_cast<int>(banned.size())) {
            banned[static_cast<std::size_t>(index)] = true;
        }
    }
    std::vector<int> available;
    for (std::size_t i = 0; i < banned.size(); ++i) {
        if (!banned[i]) {
            available.push_back(static_cast<int>(i));
        }
    }
    return available;
}

// All the following expect mutex_ to be held.
std::string MatchmakingService::build_state_locked(const std::string& playerId) const
{
    std::ostringstream out;
    out << "ok=1\n";
    // The host's own clock, so a launcher on a PC whose clock is set by hand
    // (and is minutes out) can still count down to the host's deadlines: the
    // accept prompt, the veto turn, the connect window. See
    // MatchmakingSnapshot::hostClockOffset.
    out << "hostNow=" << now_epoch_seconds() << "\n";

    // Global population, emitted first so EVERY branch below (in-lobby,
    // searching, idle) carries it -- the lobby card shows these at all times,
    // not only while this player is searching. `playersSearching` counts every
    // player queued anywhere; `playersInGame` is players_in_game_locked() --
    // seated players of formed lobbies (veto onward), less anyone a fresh
    // sweep proved is not on the server once the connect window has passed.
    // Counting rosters (the previous rule) kept reporting "20 in game" for a
    // 5v5 that had ended without a match_ended, for as long as its record
    // lived (MM-1).
    // 7 Oct 2026: read from the figures the timer keeps (population_, at most
    // half a second old) instead of walking the whole queue four times and
    // every lobby twice for each launcher's each poll.
    const int playersSearching = population_.playersSearching;
    const int playersInGame = population_.playersInGame;
    out << "playersSearching=" << playersSearching << "\n"
        << "playersInGame=" << playersInGame << "\n"
        << "teamsSearching=" << population_.teamsSearching << "\n"
        << "wingmanSearching=" << population_.wingmanSearching << "\n"
        << "wingmanEnabled=" << (wingmanEnabled_ ? 1 : 0) << "\n"
        << "wingmanFull=" << (population_.wingmanFull ? 1 : 0) << "\n"
        // Party rank limits on or off (24 Dec 2026), so the Play page shows the
        // party rank rule only while it is really in force.
        << "partyRankLimits=" << (partyRankLimits_ ? 1 : 0) << "\n";
    // Everyone with a launcher open (heard from in the last 45 seconds), plus
    // anyone searching or seated in a match whose launcher went quiet, so the
    // online figure is never smaller than searching plus in game.
    // Worked out once a second by the timer (refresh_population_locked),
    // not here: every open launcher asks for this every second.
    {
        const int onlineCount = std::max(population_.online, playersSearching + playersInGame);
        out << "playersOnline=" << onlineCount << "\n"
            << "matchesRunning=" << population_.matchesRunning << "\n"
            << "typicalWait=" << population_.typicalWait << "\n"
            << "typicalWaitWingman=" << population_.typicalWaitWingman << "\n"
            << "busyFrom=" << busyFromHour_.load() << "\n"
            << "busyTo=" << busyToHour_.load() << "\n";
    }
    // Server pool use, every phase. serversFull is the fact formation already
    // acts on (it keeps everyone searching rather than start a veto with
    // nowhere to play); until now it reached only the host log, and the
    // player watched a clock with no idea why. Omitted with no pool
    // configured, where "full" would be a setup problem, not a busy evening.
    if (!servers_.empty()) {
        // Where players connect, so a launcher can measure its ping to the
        // servers before searching (players are sent these addresses at
        // CONNECT anyway). Kept by the timer with the figures above.
        out << "pingTargets=" << population_.pingTargets << "\n";
        out << "serversTotal=" << servers_.size() << "\n"
            << "serversBusy=" << population_.serversBusy << "\n"
            << "serversFull=" << (population_.serversFull ? 1 : 0) << "\n";
    }

    const auto mapping = lobbyIdByPlayer_.find(playerId);
    if (mapping != lobbyIdByPlayer_.end()) {
        const auto found = lobbiesById_.find(mapping->second);
        if (found != lobbiesById_.end()) {
            const Lobby& lobby = *found->second;
            int myTeam = 0;
            for (int t = 0; t < 2; ++t) {
                for (const Player& player : lobby.teams[static_cast<std::size_t>(t)].players) {
                    if (player.id == playerId) {
                        myTeam = t;
                    }
                }
            }
            out << "phase=" << lobby.phase << "\n"
                << "lobbyId=" << lobby.lobbyId << "\n"
                << "mode=" << lobby.mode << "\n"
                << "myTeam=" << myTeam << "\n";
            if (!lobby.teamIds[0].empty()) {
                // A team match: both team labels are public (the roster
                // behind the opposing label stays anonymous, as usual).
                const auto labelFor = [&lobby](int side) {
                    const std::size_t index = static_cast<std::size_t>(side);
                    return lobby.teams[index].name +
                           (lobby.teamTags[index].empty() ? std::string() : " [" + lobby.teamTags[index] + "]");
                };
                out << "teamMatch=1\n"
                    << "teamMatchMine=" << labelFor(myTeam) << "\n"
                    << "teamMatchOpponent=" << labelFor(1 - myTeam) << "\n"
                    << "teamMatchMineId=" << lobby.teamIds[static_cast<std::size_t>(myTeam)] << "\n"
                    << "teamMatchOpponentId=" << lobby.teamIds[static_cast<std::size_t>(1 - myTeam)] << "\n";
            }

            if (lobby.phase == "ready_check") {
                // Three numbers and a flag: how long is left, how many have
                // answered, how many there are, and whether THIS player still
                // has to. Deliberately nothing about maps or lineups - none of
                // that is settled, and a roster shown before it is real is a
                // roster somebody screenshots and then loses.
                out << "readyEndsAt=" << lobby.readyEndsAt << "\n"
                    << "readyAccepted=" << lobby.accepted.size() << "\n"
                    << "readyTotal=" << roster_size(lobby) << "\n"
                    << "readyYou=" << (lobby.accepted.count(playerId) != 0 ? 1 : 0) << "\n";
                append_duel_lobby_locked(out, lobby, myTeam, playerId);
                return out.str();
            }

            // 24 Nov 2026: a Weekly Cup match has no map ban, but its final is
            // a best of 3 with the night's map three times (Nuke, Nuke, Nuke).
            // The launcher counts bans as "maps minus one", so three maps drew
            // the ban screen with two bans to make and never the CONNECT
            // button. Every cup game is on the one map, so a cup lobby tells
            // the launcher just that map: nothing to ban, it is the decider,
            // and CONNECT shows once the server is ready. Works with every
            // launcher already out. The game server still gets all three maps
            // (match_config_text uses lobby.maps, not this).
            out << "maps=";
            if (lobby.cup && !lobby.maps.empty()) {
                out << lobby.maps.front();
            } else {
                for (std::size_t i = 0; i < lobby.maps.size(); ++i) {
                    if (i != 0) out << '|';
                    out << lobby.maps[i];
                }
            }
            out << "\n";

            out << "banOrder=";
            for (std::size_t i = 0; i < lobby.banOrder.size(); ++i) {
                if (i != 0) out << ',';
                out << lobby.banOrder[i];
            }
            out << "\n";
            // The Major (10 Nov 2026): a best of 3's ban and pick order, and
            // the maps it plays once the veto is done. Older launchers ignore
            // both lines and draw every step as a ban.
            if (!lobby.vetoPlan.empty()) {
                out << "vetoPlan=" << lobby.vetoPlan << "\n";
                out << "seriesOrder=";
                for (std::size_t i = 0; i < lobby.seriesOrder.size(); ++i) {
                    if (i != 0) out << ',';
                    out << lobby.seriesOrder[i];
                }
                out << "\n";
            }
            if (lobby.major) {
                out << "major=1\n";
            }
            // 6 Dec 2026: how much rating this player loses if they leave
            // now (breaking up a full lobby; Wingman rating in a Wingman
            // lobby). Absent when leaving costs none. The launcher's "are you
            // sure?" window says it.
            if (const int leaveCost = leave_rating_cost_locked(lobby, playerId);
                leaveCost > 0 && (lobby.phase == "veto" || !crash_would_be_let_off_locked(lobby, playerId))) {
                out << "leaveRating=" << leaveCost << "\n";
            }

            // 23 Dec 2026: how many are in the game, while the match waits for
            // everybody. Numbers only: the launcher says how many it is
            // waiting for, never who. Left out when the host cannot see.
            if (lobby.phase == "complete" && now_epoch_seconds() - lobby.completedAt <= kCompleteConnectWindowSeconds) {
                int here = 0;
                bool known = true;
                for (const Team& team : lobby.teams) {
                    for (const Player& player : team.players) {
                        const int there = there_now_locked(lobby, player.id);
                        // Out of the seat (they pressed Leave) is known: not there.
                        known = known && there >= 0;
                        here += there == 1 ? 1 : 0;
                    }
                }
                if (known) {
                    out << "joinExpected=" << roster_size(lobby) << "\n"
                        << "joinHere=" << here << "\n";
                }
            }

            const int activeTeam = turn_team(lobby);
            out << "turnTeam=" << activeTeam << "\n"
                << "turnEndsAt=" << lobby.turnEndsAt << "\n"
                // When the veto resolved and CONNECT unlocked. The connect
                // window is the game server's, so its origin has to be the
                // host's too: the launcher used to stamp it on the page, which
                // restarted the five minutes every time the player navigated
                // away, closed the game, or relaunched. 0 until the lobby
                // reaches complete/failed.
                << "serverReadyAt=" << lobby.completedAt << "\n"
                << "serverIp=" << lobby.serverConnect << "\n"
                // Why this lobby ended the way it did. Empty until the veto
                // resolves; after that it is the same sentence the host wrote
                // to its own log, so a player looking at a cancelled match and
                // an admin reading the log are looking at the same fact.
                << "serverMessage=" << lobby.statusMessage << "\n";

            // THE OTHER TEAM IS ANONYMOUS. Their ids and names never leave
            // the host: a roster you can read is a roster you can dodge, and
            // a veto walkout the moment a known name appears was exactly the
            // pattern. Each opposing seat crosses as a synthetic id
            // ("anon-<team>-<seat>") and a numbered name, and the captain is
            // named by the same synthetic id so the page can still mark whose
            // turn it is. What DOES cross for them is form -- the last few
            // maps as W/L/D, so a player can size up the other side without
            // being able to identify it. Own team crosses as it always has.
            for (int t = 0; t < 2; ++t) {
                const Team& team = lobby.teams[static_cast<std::size_t>(t)];
                const bool anonymous = t != myTeam;
                // 11 Nov 2026: a matchmaking team is "Team <captain>" from the
                // veto on. The other team's name would name their captain, so
                // while the maps are being banned it stays Team A / Team B on
                // this player's screen; it is shown once the veto is over and
                // the match is on its way to the server.
                std::string wireName = team.name;
                if (anonymous && lobby.phase == "veto" && lobby.teamIds[0].empty() && !lobby.cup) {
                    wireName = t == 0 ? "Team A" : "Team B";
                }
                out << "team" << t << "Name=" << wireName << "\n"
                    << "team" << t << "Anonymous=" << (anonymous ? 1 : 0) << "\n";
                std::string captainWire = team.captainId;
                std::string players;
                std::string form;
                std::string roles;
                for (std::size_t i = 0; i < team.players.size(); ++i) {
                    const Player& player = team.players[i];
                    std::string wireId = player.id;
                    std::string wireName = player.name;
                    if (anonymous) {
                        wireId = "anon-" + std::to_string(t) + "-" + std::to_string(i + 1);
                        wireName = "Player " + std::to_string(i + 1);
                        if (player.id == team.captainId) {
                            captainWire = wireId;
                        }
                    }
                    if (i != 0) {
                        players += '|';
                        form += '|';
                        roles += '|';
                    }
                    players += wireId + ':' + wireName;
                    // Their usual role (2 Nov 2026). Shown for the other team
                    // too: it says how a seat plays, not who is in it.
                    const auto role = lobby.roleByPlayer.find(player.id);
                    roles += role == lobby.roleByPlayer.end() ? std::string() : role->second;
                    const auto known = lobby.formByPlayer.find(player.id);
                    form += known == lobby.formByPlayer.end() ? std::string() : known->second;
                }
                out << "team" << t << "Captain=" << captainWire << "\n"
                    << "team" << t << "Players=" << players << "\n"
                    << "team" << t << "Form=" << form << "\n"
                    << "team" << t << "Roles=" << roles << "\n";
            }

            // TEAM CHAT: this player's own team only. The other team's list
            // is never read here, so there is no code path that could send
            // it. One tab-separated line per message; the text was cleaned of
            // tabs and newlines when it was accepted.
            const std::size_t mySide = static_cast<std::size_t>(myTeam);
            const auto& chat = lobby.teamChat[mySide];
            out << "chatLast=" << lobby.teamChatSeq[mySide] << "\n"
                << "chatCount=" << chat.size() << "\n";
            for (std::size_t i = 0; i < chat.size(); ++i) {
                const Lobby::TeamChatLine& line = chat[i];
                out << "chat" << i << '=' << line.seq << '\t' << line.at << '\t'
                    << one_line(line.senderId) << '\t' << one_line(line.senderName) << '\t'
                    << one_line(line.text) << "\n";
            }
            return out.str();
        }
    }

    int totalQueued = 0;
    bool inQueue = false;
    for (const QueueGroup& group : queue_) {
        totalQueued += static_cast<int>(group.players.size());
        for (const Player& entry : group.players) {
            if (entry.id == playerId) {
                inQueue = true;
            }
        }
    }
    // The lobby this player was in and is not in any more. Sent on BOTH
    // lobby-less branches -- requeued and idle -- because "your match was
    // called off" is the same fact whether or not the queue took you back.
    //
    // Emitted for a minute after the fact. Long enough that a launcher which
    // was mid-poll, or briefly offline, still sees it; short enough that it
    // cannot resurface next to an unrelated search half an hour later.
    constexpr long long kLobbyEndedNoticeSeconds = 60;
    const auto ended = lobbyEndedByPlayer_.find(playerId);
    if (ended != lobbyEndedByPlayer_.end() &&
        now_epoch_seconds() - ended->second.at <= kLobbyEndedNoticeSeconds) {
        out << "lobbyEndedAt=" << ended->second.at << "\n"
            << "lobbyEndedReason=" << ended->second.reason << "\n"
            << "lobbyEndedOk=" << (ended->second.completed ? 1 : 0) << "\n";
        if (!ended->second.code.empty()) {
            out << "lobbyEndedCode=" << ended->second.code << "\n"
                << "lobbyEndedDays=" << crashLetOffDays_ << "\n";
        }
    }
    // 6 Dec 2026: this player will be put back in the queue by themselves as
    // soon as they are off the game server (a match that failed to start).
    if (pendingRequeues_.count(playerId) != 0) {
        out << "requeueSoon=1\n";
    }

    append_duel_state_locked(out, playerId);

    if (inQueue) {
        // Queued and needed are for THIS player's mode: four players make a
        // Wingman match, and the other mode's searchers do not help it fill.
        std::string myMode = "competitive";
        for (const QueueGroup &group : queue_) {
            if (std::any_of(group.players.begin(), group.players.end(),
                            [&](const Player &p) { return p.id == playerId; }) && group.teamId.empty()) {
                myMode = group.mode;
            }
        }
        int modeQueued = 0;
        for (const QueueGroup &group : queue_) {
            if (group.teamId.empty() && group.mode == myMode) {
                modeQueued += static_cast<int>(group.players.size());
            }
        }
        out << "phase=searching\n"
            << "mode=" << myMode << "\n"
            << "queued=" << (myMode == "wingman" ? modeQueued : totalQueued) << "\n"
            << "needed=" << (myMode == "wingman" ? 4 : needed_) << "\n";
        for (const QueueGroup &group : queue_) {
            const bool mine = std::any_of(group.players.begin(), group.players.end(),
                                          [&](const Player &p) { return p.id == playerId; });
            if (!mine) {
                continue;
            }
            if (!group.teamId.empty()) {
                out << "teamQueue=1\n"
                    << "teamQueueName=" << group.teamName << "\n";
            }
            // The host owns the queue, so it owns when the queue began. The
            // launcher only stamps this when the host stays silent.
            out << "searchStartedAt=" << group.queuedAt << "\n";
            if (group.confirmAskedAt != 0) {
                out << "confirm=1\n"
                    << "confirmEndsAt=" << (group.confirmAskedAt + kQueueConfirmGraceSeconds) << "\n";
            }
        }
        return out.str();
    }

    out << "phase=idle\n";
    return out.str();
}

}  // namespace cs
