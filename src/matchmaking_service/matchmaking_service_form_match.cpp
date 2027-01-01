// ---------------------------------------------------------------------------
// Making a match out of the queue: picking players, balancing the teams, seating the lobby.
//
// Split out of matchmaking_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "matchmaking_service_internal.hpp"

namespace cs {

namespace {

constexpr long long kNewcomerProtectMaxWaitSeconds = 300;
constexpr long long kNewcomerStrongMaxWaitSeconds  = 120;
// How many recent maps of form the veto page shows per player.
constexpr int kFormMaps = 5;
}  // namespace

// Attempts to form a lobby by first-fit packing queued groups into two teams of
// needed_/2 without ever splitting a party. Returns true (and pops the selected
// groups) when a full lobby was formed.
bool MatchmakingService::try_form_lobby_locked()
{
    const int teamSize = needed_ / 2;
    if (teamSize < 1) {
        return false;
    }

    // Nobody who is already in a lobby may be dealt into another one. A queue
    // entry for a seated player is stale by construction -- formation removes
    // the entry it consumes -- so it is dropped here rather than skipped, or
    // it would be reconsidered on every pass for as long as the queue lives.
    // This is the last line of defence behind the requeue guard in
    // cancel_lobby_and_requeue_locked: being dragged into a second ready check
    // mid-match is what earned players a matchmaking ban for a host-side bug.
    for (auto group = queue_.begin(); group != queue_.end();) {
        const bool seated = std::any_of(group->players.begin(), group->players.end(),
                                        [&](const Player& p) {
                                            const auto seat = lobbyIdByPlayer_.find(p.id);
                                            return (seat != lobbyIdByPlayer_.end() &&
                                                    lobbiesById_.count(seat->second) != 0) ||
                                                   // Nor anybody in an honour duel (22 Dec 2026).
                                                   duel_hold_locked(p.id) != nullptr;
                                        });
        if (!seated) {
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
            " - one of its players is already in a lobby or an honour duel.");
        group = queue_.erase(group);
    }

    // No free server means no match: a lobby that formed here would run the
    // whole ready check and veto only to fail at the handoff with "every game
    // server is in use". Instead the queued groups stay searching until a
    // server frees up (a live lobby ending releases its seat, and formation is
    // retried from the timer/next enqueue), so players never enter the ban
    // phase without somewhere to play.
    //
    // 9 Dec 2026: before waiting, the deathmatch server may be lent out as a
    // match server for one match (lend_deathmatch_server_locked).
    if (!a_server_seat_is_free_locked() && !(lend_deathmatch_server_locked() && a_server_seat_is_free_locked())) {
        const long long now = now_epoch_seconds();
        if (now - lastNoServerFormLogAt_ >= 30) {
            lastNoServerFormLogAt_ = now;
            log("MM: enough players are queued to form a match, but all " +
                std::to_string(servers_.size()) +
                " game server(s) are in use; keeping everyone searching until a server frees up.");
        }
        return false;
    }

    // First-fit packing: two bins of capacity teamSize, filled from queued
    // groups in FIFO order. A party is always assigned to a single bin, so
    // its members can never be split across teams. A group that fits neither
    // (both bins too full for it) is left queued and we keep scanning.
    //
    // A player id may be dealt AT MOST ONCE across both bins. The queue is
    // supposed to hold one entry per player (dequeue_players_locked enforces
    // that on every enqueue), but this is the invariant that actually matters
    // — one player on both teams — so it is checked here as well, where it
    // cannot be bypassed by any future queue path.
    // Team groups first, and only against each other. A team that queued as
    // a team is never dealt into an ordinary match and never backfilled --
    // that is the whole promise of the team queue (docs/TEAM_MODE.md).
    if (try_form_team_lobby_locked()) {
        return true;
    }

    // Then each ordinary mode in turn, with its own team size: groups only
    // ever meet groups that asked for the same mode.
    struct ModeSize {
        const char* mode;
        int teamSize;
    };
    const ModeSize modes[] = {{"competitive", teamSize}, {"wingman", 2}};
    for (const ModeSize& modeSize : modes) {
    const std::string formMode = modeSize.mode;
    const int formTeamSize = modeSize.teamSize;
    // Wingman may only use so many servers at once (normally one), so the
    // 5v5 queue always has somewhere to play. Wingman searchers keep
    // searching and are matched as soon as the Wingman match ends.
    if (formMode == "wingman" && wingman_full_locked()) {
        const long long nowFull = now_epoch_seconds();
        if (nowFull - lastWingmanFullLogAt_ >= 60) {
            lastWingmanFullLogAt_ = nowFull;
            log(std::string("MM: Wingman is using every server it may have right now (") +
                (wingman_off_peak_locked() ? "off peak, one server is kept free for 5v5"
                                           : "busy hours, wingman_max_servers=" + std::to_string(wingmanMaxServers_)) +
                "); Wingman searches wait for a Wingman match to finish.");
        }
        continue;
    }
    std::array<std::vector<std::size_t>, 2> binGroups;  // queue_ indices per team
    std::array<int, 2> fill{0, 0};
    // Two passes at most. The first keeps a new player (fewer than ten
    // matches) out of a match with the community's stronger players, but
    // only while those players' searches are young: top rated players
    // (newcomer_avoid_rating, A and up) for five minutes, strong ones
    // (newcomer_strong_rating, B and up) for two. If that cannot fill both
    // teams, the second pass is the plain first-come packing, so the rule
    // never makes a match that could start wait.
    //
    // 5 Dec 2026: the new player is never the one held back any more. A
    // strong player already dealt into this match is put back for the next
    // one when a new player comes along, instead of the new player being
    // passed over (half of new players cancelled their first search).
    for (int pass = 0; pass < 2; ++pass) {
    const bool protectNewcomers = pass == 0 && newcomerAvoidRating_ > 0;
    if (pass == 1 && newcomerAvoidRating_ <= 0) {
        break;  // the first pass was already the plain one
    }
    binGroups = {};
    fill = {0, 0};
    std::unordered_set<std::string> dealtPlayerIds;
    bool dealtNewcomer = false;
    std::unordered_set<std::size_t> dealtMakeWay;  // strong groups dealt that may still make way
    for (std::size_t i = 0; i < queue_.size(); ++i) {
        if (!queue_[i].teamId.empty()) {
            continue;  // a team group waits for a team group
        }
        if (queue_[i].mode != formMode) {
            continue;  // another mode's search
        }
        const int size = static_cast<int>(queue_[i].players.size());
        const bool collides = std::any_of(queue_[i].players.begin(), queue_[i].players.end(),
                                          [&](const Player& p) { return dealtPlayerIds.count(p.id) != 0; });
        if (collides) {
            log("MM: queue group of " + std::to_string(size) +
                " skipped - one of its players is already on a team for this lobby (duplicate queue entry).");
            continue;
        }
        bool groupNewcomer = false;
        bool groupMakesWay = false;
        const long long waited = now_epoch_seconds() - queue_[i].queuedAt;
        for (const Player& player : queue_[i].players) {
            const auto played = matchesByPlayer_.find(player.id);
            if (played != matchesByPlayer_.end() && played->second < kNewcomerMatchCount) {
                groupNewcomer = true;
            }
            const auto rating = ratingByPlayer_.find(player.id);
            if (rating != ratingByPlayer_.end()) {
                if (rating->second >= newcomerAvoidRating_ && waited < kNewcomerProtectMaxWaitSeconds) {
                    groupMakesWay = true;
                }
                if (newcomerStrongRating_ > 0 && rating->second >= newcomerStrongRating_ &&
                    waited < kNewcomerStrongMaxWaitSeconds) {
                    groupMakesWay = true;
                }
            }
        }
        if (groupNewcomer) {
            groupMakesWay = false;  // a party with a new player in it plays together, and plays now
        }
        if (protectNewcomers && groupMakesWay && dealtNewcomer) {
            continue;  // leave them for the next match rather than play a new player's early one
        }
        if (protectNewcomers && groupNewcomer && !dealtMakeWay.empty()) {
            // Put the strong groups dealt so far back for the next match, if
            // that leaves room for this new player.
            std::array<int, 2> without = fill;
            for (int t = 0; t < 2; ++t) {
                for (std::size_t index : binGroups[t]) {
                    if (dealtMakeWay.count(index) != 0) {
                        without[t] -= static_cast<int>(queue_[index].players.size());
                    }
                }
            }
            if (without[0] + size <= formTeamSize || without[1] + size <= formTeamSize) {
                for (int t = 0; t < 2; ++t) {
                    auto& bin = binGroups[t];
                    for (auto it = bin.begin(); it != bin.end();) {
                        if (dealtMakeWay.count(*it) != 0) {
                            for (const Player& player : queue_[*it].players) {
                                dealtPlayerIds.erase(player.id);
                            }
                            it = bin.erase(it);
                        } else {
                            ++it;
                        }
                    }
                }
                fill = without;
                dealtMakeWay.clear();
            }
        }
        int target = -1;
        if (fill[0] + size <= formTeamSize) {
            target = 0;
        } else if (fill[1] + size <= formTeamSize) {
            target = 1;
        }
        if (target >= 0) {
            binGroups[target].push_back(i);
            fill[target] += size;
            for (const Player& player : queue_[i].players) {
                dealtPlayerIds.insert(player.id);
            }
            dealtNewcomer = dealtNewcomer || groupNewcomer;
            if (groupMakesWay) {
                dealtMakeWay.insert(i);
            }
        }
        if (fill[0] == formTeamSize && fill[1] == formTeamSize) {
            break;
        }
    }
    if (fill[0] == formTeamSize && fill[1] == formTeamSize) {
        break;  // this pass filled both teams
    }
    }  // pass
    if (fill[0] != formTeamSize || fill[1] != formTeamSize) {
        // 6 Dec 2026: the first come, first served packing above could not
        // make two full teams, but enough players are searching. That packing
        // can get stuck on the ORDER of the groups: with a 4 at the front and
        // duos behind it, the duos were held back waiting for the 4 even when
        // they could make a full match of their own with the others. So try
        // every way of fitting the waiting groups into two FULL teams, longest
        // waiting groups first: a group plays if any full match can hold it,
        // and is only skipped when none can. Right away, with no wait.
        //
        // Only ever a full match (5v5, or 2v2 in Wingman). Never a smaller
        // one: the 4v4 / 3v3 fallback that was here earlier the same day was
        // taken out at the owner's request. Parties are never split. Team
        // groups are never used here.
        std::vector<std::size_t> waiting;  // queue_ indices, oldest first (queue order)
        std::unordered_set<std::string> seenIds;
        int searchingPlayers = 0;
        for (std::size_t i = 0; i < queue_.size(); ++i) {
            const QueueGroup& group = queue_[i];
            if (!group.teamId.empty() || group.mode != formMode) {
                continue;
            }
            const bool duplicate = std::any_of(group.players.begin(), group.players.end(),
                                               [&](const Player& p) { return seenIds.count(p.id) != 0; });
            if (duplicate || group.players.empty()) {
                continue;
            }
            for (const Player& player : group.players) {
                seenIds.insert(player.id);
            }
            waiting.push_back(i);
            searchingPlayers += static_cast<int>(group.players.size());
        }
        if (searchingPlayers < 2 * formTeamSize) {
            continue;  // not enough players for a full match yet
        }
        std::vector<int> sizes;
        sizes.reserve(waiting.size());
        for (std::size_t index : waiting) {
            sizes.push_back(static_cast<int>(queue_[index].players.size()));
        }
        std::array<std::vector<std::size_t>, 2> teams;
        if (!csgo_project::fit_two_teams(sizes, formTeamSize, teams)) {
            continue;  // no full match fits these groups without splitting a party
        }
        for (int t = 0; t < 2; ++t) {
            binGroups[t].clear();
            for (std::size_t position : teams[t]) {
                binGroups[t].push_back(waiting[position]);
            }
        }
        fill = {formTeamSize, formTeamSize};
        log("MM: " + formMode + " - the groups in queue order could not fill both teams, so every way of "
            "fitting them was tried and a full match was found (" + std::to_string(searchingPlayers) +
            " searching, no party split).");
    }

    // Who plays was decided above, oldest searches first. Which SIDE each
    // group plays on is decided here: of every way to split these groups
    // into two full teams (parties are never split), take the fairest. It
    // never makes anyone wait longer -- it only changes the split of players
    // who are already matched.
    //
    // Fairest means the two teams' ratings are as close as they can be
    // (team_split.hpp).
    {
        std::vector<std::size_t> chosen;
        for (int t = 0; t < 2; ++t) {
            chosen.insert(chosen.end(), binGroups[t].begin(), binGroups[t].end());
        }
        std::sort(chosen.begin(), chosen.end());
        const std::size_t count = chosen.size();
        if (count >= 2 && count <= 16) {
            std::vector<team_split::Group> groups(count);
            for (std::size_t k = 0; k < count; ++k) {
                for (const Player& player : queue_[chosen[k]].players) {
                    const auto rating = ratingByPlayer_.find(player.id);
                    ++groups[k].size;
                    groups[k].rating += rating != ratingByPlayer_.end() ? rating->second : 1000;
                }
            }
            const team_split::Result split = team_split::choose(groups, formTeamSize);
            if (split.mask != 0) {
                binGroups[0].clear();
                binGroups[1].clear();
                for (std::size_t k = 0; k < count; ++k) {
                    binGroups[((split.mask >> k) & 1u) ? 0 : 1].push_back(chosen[k]);
                }
                log("MM: " + formMode + " teams balanced by skill rating; the two teams' totals differ by " +
                    std::to_string(split.diff) + ".");
            }
        }
    }

    auto lobby = std::make_shared<Lobby>();
    lobby->lobbyId = "mm-" + std::to_string(now_epoch_seconds()) + "-" + std::to_string(++lobbyCounter_);
    // Born in the ready check, not in the veto. Ten players being MATCHED is
    // not ten players being PRESENT, and the difference is a veto that stalls
    // on a captain who wandered off mid-queue - which is exactly the thing
    // this phase exists to catch, before any map or server is committed.
    lobby->phase = "ready_check";
    lobby->mode = formMode;
    lobby->maps = formMode == "wingman" ? wingmanMapPool_ : mapPool_;
    lobby->readyEndsAt = now_epoch_seconds() + readySeconds_;
    lobby->teams[0].name = "Team A";
    lobby->teams[1].name = "Team B";

    std::vector<std::size_t> selected;
    seat_lobby_locked(lobby, selected, binGroups);
    return true;
    }
    return false;
}

// Deals each selected group entirely onto its team; the captain is the
// first player dealt (a party's leader is members[0], so a party captains
// its own team). Which team bans first is implicitly random. Shared by the
// ordinary packing above and the team pairing below: from here on a team
// match and an ordinary match are the same lobby.
void MatchmakingService::seat_lobby_locked(std::shared_ptr<Lobby> lobby, const std::vector<std::size_t>& selectedIn,
                                           const std::array<std::vector<std::size_t>, 2>& binGroups)
{
    std::vector<std::size_t> selected = selectedIn;
    for (int t = 0; t < 2; ++t) {
        for (std::size_t index : binGroups[t]) {
            // 6 Dec 2026: who queued together (see Lobby::partyByPlayer).
            const bool partyGroup = !queue_[index].partyId.empty() && queue_[index].players.size() > 1;
            for (const Player& player : queue_[index].players) {
                lobby->teams[static_cast<std::size_t>(t)].players.push_back(player);
                lobbyIdByPlayer_[player.id] = lobby->lobbyId;
                if (partyGroup) {
                    lobby->partyByPlayer[player.id] = queue_[index].partyId;
                }
                // 18 Nov 2026: searched from the "come and play" pop-up in the
                // last 45 minutes (a declined ready check puts them back in the
                // queue, so the next lobby counts too).
                if (const auto nudged = nudgeSearchAt_.find(player.id); nudged != nudgeSearchAt_.end()) {
                    if (now_epoch_seconds() - nudged->second <= 45 * 60) {
                        nudgeLobbyByPlayer_[player.id] = lobby->lobbyId;
                    } else {
                        nudgeSearchAt_.erase(nudged);
                    }
                }
                const auto role = roleByPlayer_.find(player.id);
                if (role != roleByPlayer_.end()) {
                    lobby->roleByPlayer[player.id] = role->second;
                }
            }
            selected.push_back(index);
        }
    }
    for (auto& team : lobby->teams) {
        if (!team.players.empty()) {
            team.captainId = team.players.front().id;
        }
    }

    // 20 Dec 2026: who queued together, for the new League. Only a
    // normal 5v5: not Wingman, not the old team queue or the Major. A note in
    // memory, nothing is waited for (league_record.hpp saves it).
    if (lobby->mode == "competitive" && lobby->teamIds[0].empty() && !lobby->cup && !lobby->major &&
        lobby->teams[0].players.size() == 5 && lobby->teams[1].players.size() == 5) {
        RosterRecorder rosterRecorder;
        {
            std::lock_guard<std::mutex> callbackLock(callbackMutex_);
            rosterRecorder = rosterRecorder_;
        }
        if (rosterRecorder) {
            std::array<std::vector<std::pair<std::string, std::string>>, 2> sides;
            for (std::size_t t = 0; t < 2; ++t) {
                for (const Player& player : lobby->teams[t].players) {
                    const auto party = lobby->partyByPlayer.find(player.id);
                    sides[t].emplace_back(player.id,
                                          party == lobby->partyByPlayer.end() ? std::string() : party->second);
                }
            }
            rosterRecorder(lobby->lobbyId, now_epoch_seconds(), sides);
        }
    }

    check_lobby_bans_locked(*lobby);  // a ban that landed after they pressed Find Match

    // Everyone's recent form, read once now rather than on every state poll:
    // ten indexed reads at formation against a lobby that is polled ten
    // times a second for the next twenty minutes.
    //
    // 7 Oct 2026: read on a worker, with the matchmaking lock NOT held, and
    // written into the lobby when the answers are in (a moment later, while
    // the ready check is still up). These twenty database reads used to
    // happen right here under the lock, so a slow database froze every
    // player's queue, ready check and veto for as long as it took. Rank
    // tiers are read at the same time for the same reason as before: the
    // match config is built from the lobby later and must not go to the
    // database from there. (Started further down, together with the note to
    // the team service: start_lobby_lookups_locked.)

    // Remove the consumed groups from the queue (highest index first) and
    // clear the searching flag on any parties that were popped.
    std::sort(selected.begin(), selected.end(), std::greater<std::size_t>());
    for (std::size_t index : selected) {
        const std::string partyId = queue_[index].partyId;
        if (!partyId.empty()) {
            const auto party = partiesById_.find(partyId);
            if (party != partiesById_.end()) {
                party->second->searching = false;
            }
        }
        queue_.erase(queue_.begin() + static_cast<std::ptrdiff_t>(index));
    }

    lobbiesById_[lobby->lobbyId] = lobby;

    std::ostringstream detail;
    detail << "MM: lobby " << lobby->lobbyId << " formed. Team A captain=" << lobby->teams[0].captainId
           << " Team B captain=" << lobby->teams[1].captainId << ". Ready check: all "
           << roster_size(*lobby) << " players have " << readySeconds_ << "s to accept.";
    if (!lobby->teamIds[0].empty()) {
        detail << " TEAM MATCH " << lobby->teams[0].name << " (" << lobby->teamIds[0] << ") vs "
               << lobby->teams[1].name << " (" << lobby->teamIds[1] << ").";
    }
    log(detail.str());
    std::function<void()> teamLobbyNote;
    if (!lobby->teamIds[0].empty()) {
        TeamLobbyHandler handler;
        {
            std::lock_guard<std::mutex> callbackLock(callbackMutex_);
            handler = teamLobbyHandler_;
        }
        if (handler) {
            std::array<std::vector<std::string>, 2> ids;
            for (int t = 0; t < 2; ++t) {
                for (const Player& player : lobby->teams[static_cast<std::size_t>(t)].players) {
                    ids[static_cast<std::size_t>(t)].push_back(player.id);
                }
            }
            // 7 Oct 2026: the team service is told on the lookup worker, not
            // here. Telling it writes a row to the database and sends a
            // message to every connected launcher, and both used to happen
            // with the matchmaking lock held.
            const std::string teamLobbyId = lobby->lobbyId;
            const std::string teamA = lobby->teamIds[0];
            const std::string teamB = lobby->teamIds[1];
            teamLobbyNote = [handler, teamLobbyId, teamA, teamB, ids]() {
                handler(teamLobbyId, teamA, teamB, ids[0], ids[1]);
            };
        }
        lastOpponentByTeam_[lobby->teamIds[0]] = lobby->teamIds[1];
        lastOpponentByTeam_[lobby->teamIds[1]] = lobby->teamIds[0];
    }
    start_lobby_lookups_locked(*lobby, std::move(teamLobbyNote));
    // Reserve an empty/idle game server for this lobby up front, while the
    // veto runs, so the match config push at completion has a target.
    start_server_allocation_locked(*lobby);
    emit_state_nudge(lobby->lobbyId, lobby->phase);
}

// 7 Oct 2026: recent form and rank for a new lobby's players, read from the
// database on a worker with the lock NOT held, then written into the lobby (it
// used to be read under the lock, at formation). `first`, when given, runs on
// the same worker before the reads: it is the team service being told a team
// lobby formed (a database write and a broadcast, which also used to happen
// under the lock).
void MatchmakingService::start_lobby_lookups_locked(const Lobby& lobby, std::function<void()> first)
{
    FormLookup formLookup;
    RankLookup rankLookup;
    PartyRecorder partyRecorder;
    {
        std::lock_guard<std::mutex> callbackLock(callbackMutex_);
        formLookup = formLookup_;
        rankLookup = rankLookup_;
        partyRecorder = partyRecorder_;
    }
    std::vector<std::pair<std::string, std::string>> parties(lobby.partyByPlayer.begin(), lobby.partyByPlayer.end());
    if (!partyRecorder) {
        parties.clear();
    }
    if (!formLookup && !rankLookup && !first && parties.empty()) {
        return;
    }
    std::vector<std::string> ids;
    for (const Team& team : lobby.teams) {
        for (const Player& player : team.players) {
            ids.push_back(player.id);
        }
    }
    const std::string lobbyId = lobby.lobbyId;
    const std::string mode = lobby.mode;
    try {
        spawn_worker("mm-lobby-lookups", [this, lobbyId, mode, ids, formLookup, rankLookup, first, partyRecorder, parties]() {
            if (first) {
                first();
            }
            // These two are saved also while the host closes; the reading below
            // them is only for the veto page and stops between any two answers.
            if (partyRecorder && !parties.empty()) {
                partyRecorder(lobbyId, parties);
            }
            std::unordered_map<std::string, std::string> formBy;
            std::unordered_map<std::string, std::string> rankBy;
            for (const std::string& id : ids) {
                if (!running_.load()) {
                    return;
                }
                if (formLookup) {
                    formBy[id] = formLookup(id, kFormMaps);
                }
                if (rankLookup && running_.load()) {
                    rankBy[id] = rankLookup(id, mode);
                }
            }
            StateLock lock(*this);
            const auto found = lobbiesById_.find(lobbyId);
            if (found == lobbiesById_.end() || !found->second) {
                return;  // the lobby ended while the answers were being read
            }
            for (auto& entry : formBy) {
                found->second->formByPlayer[entry.first] = std::move(entry.second);
            }
            for (auto& entry : rankBy) {
                found->second->rankByPlayer[entry.first] = std::move(entry.second);
            }
            // So a veto page that is already up draws the form it now has.
            emit_state_nudge(lobbyId, found->second->phase);
        });
    } catch (const std::exception& exception) {
        // No thread to be had: the lobby simply shows no form and no ranks.
        // The team service must still hear about a team lobby, so that is
        // done here after all.
        log(std::string("MM: could not start the form and rank lookup for lobby ") + lobbyId + ": " + exception.what());
        if (first) {
            first();
        }
    }
}

// 7 Oct 2026: who a "search" from this player would queue (their party, or just
// them), read under the lock so the ratings can then be looked up without it.
// Empty when they are already in the queue.
std::vector<std::string> MatchmakingService::search_lookup_ids(const std::string& playerId) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (const QueueGroup& group : queue_) {
        for (const Player& player : group.players) {
            if (player.id == playerId) {
                return {};  // already searching: this request queues nobody
            }
        }
    }
    std::vector<std::string> ids;
    const auto partyId = partyIdByPlayer_.find(playerId);
    if (partyId != partyIdByPlayer_.end()) {
        const auto party = partiesById_.find(partyId->second);
        if (party != partiesById_.end() && party->second) {
            for (const Player& member : party->second->members) {
                ids.push_back(member.id);
            }
            return ids;
        }
    }
    ids.push_back(playerId);
    return ids;
}

// The team queue: pairs two whole-team groups.
//
// Candidates are every pair of team groups from different teams. A mutual
// direct challenge pairs at once. Otherwise the pair must sit inside the
// points window, which is the OLDER group's window (its wait has widened it
// furthest): windowStart + windowStep * floor(wait / windowInterval). Among
// eligible pairs the closest points win, ties to the longer wait; a rematch
// of the last pairing is passed over when any other eligible pair exists,
// so two teams cannot farm each other while a third waits.
bool MatchmakingService::try_form_team_lobby_locked()
{
    const int teamSize = needed_ / 2;
    std::vector<std::size_t> teamGroups;
    for (std::size_t i = 0; i < queue_.size(); ++i) {
        if (!queue_[i].teamId.empty() && static_cast<int>(queue_[i].players.size()) == teamSize) {
            teamGroups.push_back(i);
        }
    }
    if (teamGroups.size() < 2) {
        return false;
    }
    const long long now = now_epoch_seconds();
    struct Candidate {
        std::size_t a = 0;
        std::size_t b = 0;
        long long diff = 0;
        long long oldest = 0;
        bool challenge = false;
        bool rematch = false;
    };
    std::vector<Candidate> candidates;
    for (std::size_t x = 0; x < teamGroups.size(); ++x) {
        for (std::size_t y = x + 1; y < teamGroups.size(); ++y) {
            const QueueGroup& ga = queue_[teamGroups[x]];
            const QueueGroup& gb = queue_[teamGroups[y]];
            if (ga.teamId == gb.teamId) {
                continue;  // two parties of one team cannot play each other
            }
            Candidate candidate;
            candidate.a = teamGroups[x];
            candidate.b = teamGroups[y];
            candidate.diff = ga.teamPoints > gb.teamPoints ? ga.teamPoints - gb.teamPoints : gb.teamPoints - ga.teamPoints;
            candidate.oldest = std::min(ga.queuedAt, gb.queuedAt);
            candidate.challenge = ga.challengeTeamId == gb.teamId && gb.challengeTeamId == ga.teamId;
            const auto last = lastOpponentByTeam_.find(ga.teamId);
            candidate.rematch = last != lastOpponentByTeam_.end() && last->second == gb.teamId;
            if (!candidate.challenge) {
                // A challenged team waits for its challenger, and vice versa.
                if (!ga.challengeTeamId.empty() || !gb.challengeTeamId.empty()) {
                    continue;
                }
                const QueueGroup& older = ga.queuedAt <= gb.queuedAt ? ga : gb;
                const long long wait = now - older.queuedAt;
                const long long interval = older.windowInterval > 0 ? older.windowInterval : 30;
                const long long window = older.windowStart + older.windowStep * (wait / interval);
                if (candidate.diff > window) {
                    continue;
                }
            }
            candidates.push_back(candidate);
        }
    }
    if (candidates.empty()) {
        return false;
    }
    const bool anyFresh = std::any_of(candidates.begin(), candidates.end(),
                                      [](const Candidate& c) { return !c.rematch; });
    std::sort(candidates.begin(), candidates.end(), [anyFresh](const Candidate& l, const Candidate& r) {
        if (l.challenge != r.challenge) return l.challenge;
        if (anyFresh && l.rematch != r.rematch) return !l.rematch;
        if (l.diff != r.diff) return l.diff < r.diff;
        return l.oldest < r.oldest;
    });
    const Candidate& pick = candidates.front();
    if (!a_server_seat_is_free_locked()) {
        return false;
    }

    // The older group is team 0 (bans first), like a party captaining its side.
    bool aFirst = queue_[pick.a].queuedAt <= queue_[pick.b].queuedAt;
    // The Major (10 Nov 2026): both teams carry the same Major key. The lobby
    // is named for the Major match, and the better seed bans first.
    const QueueGroup& groupA = queue_[pick.a];
    const QueueGroup& groupB = queue_[pick.b];
    const bool majorMatch = !groupA.majorKey.empty() && groupA.majorKey == groupB.majorKey;
    if (majorMatch && groupA.majorSeed != groupB.majorSeed && groupA.majorSeed > 0 && groupB.majorSeed > 0) {
        aFirst = groupA.majorSeed < groupB.majorSeed;
    }
    const std::size_t first = aFirst ? pick.a : pick.b;
    const std::size_t second = aFirst ? pick.b : pick.a;

    auto lobby = std::make_shared<Lobby>();
    lobby->lobbyId = majorMatch ? "major-" + groupA.majorKey + "-" + std::to_string(now)
                                : "mm-" + std::to_string(now) + "-" + std::to_string(++lobbyCounter_);
    lobby->phase = "ready_check";
    lobby->maps = leagueMapPool_;  // 8 Oct 2026: the league has its own pool
    if (majorMatch) {
        lobby->major = true;
        if (groupA.majorBestOf >= 3) {
            lobby->vetoPlan = major::bo3_veto_plan(static_cast<int>(lobby->maps.size()));
        }
    }
    lobby->readyEndsAt = now + readySeconds_;
    for (int t = 0; t < 2; ++t) {
        const QueueGroup& group = queue_[t == 0 ? first : second];
        lobby->teamIds[static_cast<std::size_t>(t)] = group.teamId;
        lobby->teamTags[static_cast<std::size_t>(t)] = group.teamTag;
        lobby->teamLogos[static_cast<std::size_t>(t)] = group.teamLogo;
        // The plain team name: it is what the plugin puts on the scoreboard
        // (mp_teamname_*), where the tag is carried by the clan tags.
        lobby->teams[static_cast<std::size_t>(t)].name = group.teamName;
    }
    std::array<std::vector<std::size_t>, 2> binGroups;
    binGroups[0].push_back(first);
    binGroups[1].push_back(second);
    std::vector<std::size_t> selected;
    seat_lobby_locked(lobby, selected, binGroups);
    return true;
}

}  // namespace cs
