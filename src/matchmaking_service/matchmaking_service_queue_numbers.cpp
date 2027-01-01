// ---------------------------------------------------------------------------
// The numbers behind the queue: who is searching, usual waits, the minute-by-minute record for the
// stats service.
//
// Split out of matchmaking_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "matchmaking_service_internal.hpp"

namespace cs {

namespace {

// Searches that found a match within this window make up the "typical wait".
constexpr long long kTypicalWaitWindowSeconds    = 3600;
}  // namespace

void MatchmakingService::track_searches_locked(long long now)
{
    // Who is searching right now. A player whose match was found but who is
    // still in the ready check counts as searching: if the check fails they go
    // straight back to the queue, and it is one search, not two.
    std::unordered_map<std::string, std::pair<std::string, long long>> searching;  // id -> mode, queuedAt
    for (const QueueGroup& group : queue_) {
        const std::string mode = group.teamId.empty() ? group.mode : std::string("team");
        for (const Player& player : group.players) {
            searching[player.id] = {mode, group.queuedAt};
        }
    }
    for (const auto& [lobbyId, lobby] : lobbiesById_) {
        if (!lobby || lobby->phase != "ready_check") {
            continue;
        }
        for (const Team& team : lobby->teams) {
            for (const Player& player : team.players) {
                const auto seat = lobbyIdByPlayer_.find(player.id);
                if (seat != lobbyIdByPlayer_.end() && seat->second == lobbyId) {
                    searching.emplace(player.id, std::make_pair(lobby_mode(*lobby), 0LL));
                }
            }
        }
    }

    for (const auto& [id, info] : searching) {
        if (searchTrack_.count(id) == 0) {
            const long long queuedAt = info.second;
            // How many searched together: the party's size, 1 on their own.
            int partySize = 1;
            if (const auto party = partyIdByPlayer_.find(id); party != partyIdByPlayer_.end()) {
                const auto found = partiesById_.find(party->second);
                if (found != partiesById_.end() && found->second) {
                    partySize = std::max(1, static_cast<int>(found->second->members.size()));
                }
            }
            searchTrack_[id] = SearchTrack{(queuedAt > 0 && queuedAt <= now) ? queuedAt : now, info.first, partySize};
            searchEndHint_.erase(id);
        }
    }

    for (auto it = searchTrack_.begin(); it != searchTrack_.end();) {
        if (searching.count(it->first) != 0) {
            ++it;
            continue;
        }
        std::string outcome;
        const auto seat = lobbyIdByPlayer_.find(it->first);
        if (seat != lobbyIdByPlayer_.end()) {
            const auto lobby = lobbiesById_.find(seat->second);
            if (lobby != lobbiesById_.end() && lobby->second && lobby->second->phase != "failed") {
                outcome = "match_found";
            }
        }
        if (outcome.empty()) {
            const auto hint = searchEndHint_.find(it->first);
            if (hint != searchEndHint_.end()) {
                outcome = hint->second;
            } else {
                const auto seen = lastSeenAt_.find(it->first);
                outcome = (seen == lastSeenAt_.end() || now - seen->second > kLauncherHeartbeatSeconds)
                              ? "launcher_closed"
                              : "left_queue";
            }
        }
        if (outcome == "match_found" && now >= it->second.startedAt) {
            recentWaits_.push_back(RecentWait{now, it->second.mode, static_cast<int>(now - it->second.startedAt)});
        }
        StatsSearchEnd ended;
        ended.steamId = it->first;
        ended.mode = it->second.mode;
        const auto country = countryByPlayer_.find(it->first);
        ended.country = country != countryByPlayer_.end() ? country->second : std::string();
        ended.outcome = outcome;
        ended.startedAt = it->second.startedAt;
        ended.endedAt = now;
        ended.partySize = it->second.partySize;
        if (statsSink_ && pendingSearchEnds_.size() < 20000) {
            pendingSearchEnds_.push_back(std::move(ended));
        }
        searchEndHint_.erase(it->first);
        it = searchTrack_.erase(it);
    }
    // A hint for someone who never turns out to have been searching goes stale.
    if (searchEndHint_.size() > 1000) {
        searchEndHint_.clear();
    }
    // Only the last hour is used; keep a little more and never let it grow.
    while (!recentWaits_.empty() &&
           (now - recentWaits_.front().endedAt > kTypicalWaitWindowSeconds * 2 || recentWaits_.size() > 600)) {
        recentWaits_.pop_front();
    }
}

void MatchmakingService::set_busy_window(int fromHour, int toHour)
{
    const bool valid = fromHour >= 0 && fromHour < 24 && toHour >= 0 && toHour < 24;
    busyFromHour_.store(valid ? fromHour : -1);
    busyToHour_.store(valid ? toHour : -1);
}

void MatchmakingService::refresh_population_locked(long long now)
{
    // Launchers heard from in the last 45 seconds, plus anyone searching
    // (a searcher whose launcher went quiet is still in the queue).
    std::unordered_set<std::string> online;
    for (const auto& [id, seenAt] : lastSeenAt_) {
        if (now - seenAt <= kLauncherHeartbeatSeconds) {
            online.insert(id);
        }
    }
    for (const QueueGroup& group : queue_) {
        for (const Player& player : group.players) {
            online.insert(player.id);
        }
    }
    // A match is running from the veto until its server is free again, by
    // the same rule formation uses, so a lobby that never got match_ended
    // stops counting once its server is seen empty.
    int matchesRunning = 0;
    const bool probeFresh = presencePollAt_ != 0 && now - presencePollAt_ <= kPresenceFreshSeconds;
    for (const auto& [lobbyId, lobby] : lobbiesById_) {
        if (lobby && lobby->phase != "ready_check" && lobby_holds_server_locked(*lobby, now, probeFresh)) {
            ++matchesRunning;
        }
    }
    population_.online = static_cast<int>(online.size());
    population_.matchesRunning = matchesRunning;
    // 7 Oct 2026: the queue and server figures every state answer carries,
    // worked out here once per tick (see Population in the header).
    {
        int playersSearching = 0;
        int teamsSearching = 0;
        int wingmanSearching = 0;
        for (const QueueGroup& group : queue_) {
            playersSearching += static_cast<int>(group.players.size());
            if (!group.teamId.empty()) {
                ++teamsSearching;
            } else if (group.mode == "wingman") {
                wingmanSearching += static_cast<int>(group.players.size());
            }
        }
        population_.playersSearching = playersSearching;
        population_.teamsSearching = teamsSearching;
        population_.wingmanSearching = wingmanSearching;
        population_.playersInGame = players_in_game_locked();
        population_.wingmanFull = wingmanEnabled_ && wingman_full_locked();
        population_.serversBusy = servers_.empty() ? 0 : busy_server_count_locked();
        population_.serversFull = !servers_.empty() && !a_server_seat_is_free_locked();
        std::string pingTargets;
        for (const GameServer& server : servers_) {
            if (!server.connect.empty() && pingTargets.find(server.connect) == std::string::npos) {
                pingTargets += (pingTargets.empty() ? "" : ",") + server.connect;
            }
        }
        population_.pingTargets = std::move(pingTargets);
    }
    population_.typicalWait = typical_wait_seconds_locked("competitive", now);
    population_.typicalWaitWingman = typical_wait_seconds_locked("wingman", now);

    // lastSeenAt_ gained one entry per player ever seen and never lost any.
    // Every rule that reads it treats "not there" and "silent for a long
    // time" the same way, so anyone silent for six hours can go.
    if (now - lastSeenPrunedAt_ >= 600) {
        lastSeenPrunedAt_ = now;
        for (auto it = lastSeenAt_.begin(); it != lastSeenAt_.end();) {
            it = now - it->second > 6 * 3600 ? lastSeenAt_.erase(it) : std::next(it);
        }
        for (auto it = activityByPlayer_.begin(); it != activityByPlayer_.end();) {
            it = now - it->second.at > 6 * 3600 ? activityByPlayer_.erase(it) : std::next(it);
        }
        // The same one-entry-per-player-ever growth, in three more maps.
        // The lobby-ended note is only ever shown for a minute; an owed
        // priority place past its deadline can no longer win (it is compared
        // with the time of a NEW search); and the country is resent with every
        // request, so a player gone from lastSeenAt_ gets it back on return.
        for (auto it = lobbyEndedByPlayer_.begin(); it != lobbyEndedByPlayer_.end();) {
            it = now - it->second.at > 3600 ? lobbyEndedByPlayer_.erase(it) : std::next(it);
        }
        for (auto it = priorityUntilByPlayer_.begin(); it != priorityUntilByPlayer_.end();) {
            it = it->second < now ? priorityUntilByPlayer_.erase(it) : std::next(it);
        }
        for (auto it = countryByPlayer_.begin(); it != countryByPlayer_.end();) {
            it = lastSeenAt_.count(it->first) == 0 ? countryByPlayer_.erase(it) : std::next(it);
        }
    }
}

int MatchmakingService::typical_wait_seconds_locked(const std::string& mode, long long now) const
{
    // The middle value of every search in this mode that found a match in the
    // last hour. Fewer than three is not enough to be honest about, so the
    // answer is -1 and the Play screen shows nothing rather than a guess.
    std::vector<int> waits;
    for (const RecentWait& wait : recentWaits_) {
        if (wait.mode == mode && now - wait.endedAt <= kTypicalWaitWindowSeconds) {
            waits.push_back(wait.seconds);
        }
    }
    if (waits.size() < 3) {
        return -1;
    }
    std::sort(waits.begin(), waits.end());
    return waits[waits.size() / 2];
}

// Notes each minute how many are searching.
void MatchmakingService::emit_stats_minute_locked(long long now)
{
    const long long minute = now - (now % 60);
    if (minute == lastStatsMinute_) {
        return;
    }
    const long long finished = lastStatsMinute_;
    lastStatsMinute_ = minute;
    if (finished == 0 || !statsSink_) {
        // The first, partial minute after a start is not counted.
        pendingSearchEnds_.clear();
        return;
    }

    StatsMinute counts;
    counts.minuteAt = finished;
    const auto country_of = [this](const std::string& id) {
        const auto found = countryByPlayer_.find(id);
        return found != countryByPlayer_.end() ? found->second : std::string("--");
    };

    std::unordered_set<std::string> busy;  // searching, loading or in a match
    std::unordered_map<std::string, const char*> busyState;  // the same players: which of the three
    for (const auto& [id, track] : searchTrack_) {
        busyState[id] = "searching";
        ++counts.searching;
        ++counts.byMode[track.mode].searching;
        ++counts.byCountry[country_of(id)].searching;
        counts.longestWaitSeconds = std::max(counts.longestWaitSeconds, static_cast<int>(now - track.startedAt));
        busy.insert(id);
    }

    const bool probeFresh = presencePollAt_ != 0 && now - presencePollAt_ <= kPresenceFreshSeconds;
    for (const auto& [lobbyId, lobby] : lobbiesById_) {
        if (!lobby || (lobby->phase != "veto" && lobby->phase != "changing_map" && lobby->phase != "complete")) {
            continue;
        }
        const bool playing = lobby->phase == "complete";
        const bool pastWindow = playing && lobby->completedAt != 0 &&
                                now - lobby->completedAt > kCompleteConnectWindowSeconds;
        const std::string rconTarget = lobby->serverRcon.empty() ? lobby->serverConnect : lobby->serverRcon;
        const bool serverAnswered = probeFresh && !rconTarget.empty() &&
                                    presencePolledAddresses_.count(rconTarget) != 0;
        const std::string mode = lobby_mode(*lobby);
        for (const Team& team : lobby->teams) {
            for (const Player& player : team.players) {
                const auto seat = lobbyIdByPlayer_.find(player.id);
                if (seat == lobbyIdByPlayer_.end() || seat->second != lobbyId) {
                    continue;
                }
                if (pastWindow && serverAnswered && connectedSteamIds_.count(player.id) == 0) {
                    continue;  // the match is on and they are not on the server
                }
                if (!busy.insert(player.id).second) {
                    continue;
                }
                busyState[player.id] = playing ? "in_match" : "loading";
                if (playing) {
                    ++counts.inMatch;
                    ++counts.byMode[mode].inMatch;
                    ++counts.byCountry[country_of(player.id)].inMatch;
                } else {
                    ++counts.loading;
                }
            }
        }
    }

    std::unordered_set<std::string> online = busy;
    for (const auto& [id, seenAt] : lastSeenAt_) {
        if (now - seenAt <= kLauncherHeartbeatSeconds) {
            online.insert(id);
        }
    }
    counts.online = static_cast<int>(online.size());
    counts.idle = std::max(0, counts.online - static_cast<int>(busy.size()));
    counts.onlineIds.reserve(online.size());
    counts.players.reserve(online.size());
    for (const std::string& id : online) {
        ++counts.byCountry[country_of(id)].online;
        counts.onlineIds.push_back(id);
        StatsPlayerMinute player;
        player.steamId = id;
        const auto note = activityByPlayer_.find(id);
        const bool fresh = note != activityByPlayer_.end() && now - note->second.at <= kLauncherHeartbeatSeconds + 30;
        if (const auto found = busyState.find(id); found != busyState.end()) {
            player.state = found->second;
        } else {
            player.state = fresh ? note->second.state : std::string("unknown");
        }
        if (fresh) {
            player.screen = note->second.screen;
        }
        if (note != activityByPlayer_.end()) {
            player.installId = note->second.installId;
            player.pingMs = note->second.pingMs;
            player.lossPercent = note->second.lossPercent;
        }
        const std::string country = country_of(id);
        player.country = country == "--" ? std::string() : country;
        counts.players.push_back(std::move(player));
    }

    counts.serversTotal = static_cast<int>(servers_.size());
    counts.serversBusy = busy_server_count_locked();
    counts.serversFull = !servers_.empty() && !a_server_seat_is_free_locked();
    for (const QueueGroup& group : queue_) {
        if (!group.teamId.empty()) {
            ++counts.teamsSearching;
        }
    }

    counts.arrivals.swap(pendingArrivals_);
    pendingArrivals_.clear();
    counts.lobbyEnds.swap(pendingLobbyEnds_);
    pendingLobbyEnds_.clear();
    statsSink_(counts, pendingSearchEnds_);
    pendingSearchEnds_.clear();
}

}  // namespace cs
