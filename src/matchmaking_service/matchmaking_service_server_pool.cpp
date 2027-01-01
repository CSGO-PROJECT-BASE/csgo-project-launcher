// ---------------------------------------------------------------------------
// Which game servers are free, busy, resting or lent to a match from deathmatch.
//
// Split out of matchmaking_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "matchmaking_service_internal.hpp"
#include "matchmaking_service_rcon.hpp"

namespace cs {

bool MatchmakingService::a_server_seat_is_free_locked() const
{
    // An unconfigured pool is a host setup problem, not a "servers busy" one:
    // let formation proceed so start_server_allocation_locked logs the
    // "no game servers configured" line instead of freezing the queue silently.
    if (servers_.empty()) {
        return true;
    }
    // MM-1: the same question the allocator answers, answered the same way.
    //
    // A lobby before "complete" holds its server for the whole of the ready
    // check, veto and map change -- by address once allocation has named one,
    // as an unnamed hold while it is still probing. A "complete" lobby holds
    // its server only while the match plausibly still needs it: inside the
    // connect window, or until a fresh sweep has seen the server with 0
    // humans. From then on the server is free for formation exactly as it is
    // free for allocation (which skips "complete" records and probes the
    // server instead). The old rule -- every non-failed record is a seat --
    // meant one 5v5 that ended without a match_ended froze a two-server host
    // at half capacity for 15 minutes to 6 hours while both servers sat
    // empty, and the queue said "all game servers are in use".
    //
    // Without a fresh sweep (no rcon_password, or the probe is stalled) a
    // "complete" lobby keeps its hold: an unproved seat is a held seat, which
    // is the conservative side and the side the allocator's probe would land
    // on too.
    int unnamedHolds = 0;  // lobbies that need a server and have none yet
    const std::unordered_set<std::string> held = held_server_addresses_locked(unnamedHolds);
    int freeServers = 0;
    for (const GameServer& server : servers_) {
        if (held.count(server.connect) == 0) {
            ++freeServers;
        }
    }
    return freeServers > unnamedHolds;
}

std::unordered_set<std::string> MatchmakingService::held_server_addresses_locked(int& unnamedHolds) const
{
    // The rule a_server_seat_is_free_locked() documents above, as data: the
    // connect addresses some lobby still needs, and (out) how many lobbies
    // need a server without having one named yet.
    const long long now = now_epoch_seconds();
    const bool probeFresh = presencePollAt_ != 0 && now - presencePollAt_ <= kPresenceFreshSeconds;
    std::unordered_set<std::string> held;  // connect addresses some lobby still needs
    unnamedHolds = 0;
    for (const auto& [lobbyId, lobby] : lobbiesById_) {
        (void)lobbyId;
        if (!lobby || !lobby_holds_server_locked(*lobby, now, probeFresh)) {
            continue;
        }
        if (lobby->serverConnect.empty()) {
            ++unnamedHolds;  // before "complete" only: it needs a server and has none named yet
        } else {
            held.insert(lobby->serverConnect);
        }
    }
    return held;
}

// Whether one lobby still needs its game server, by the rule
// held_server_addresses_locked documents. Shared by that, the Wingman server
// limit and the "matches running" figure so all three agree.
bool MatchmakingService::lobby_holds_server_locked(const Lobby& lobby, long long now, bool probeFresh) const
{
    if (lobby.phase == "failed") {
        return false;
    }
    if (lobby.phase != "complete") {
        return true;  // ready check, veto, map change: the server is spoken for
    }
    if (lobby.serverConnect.empty()) {
        return false;  // finalize_match_locked never allows this; harmless if it did
    }
    const bool inConnectWindow = lobby.completedAt == 0 || now - lobby.completedAt <= kCompleteConnectWindowSeconds;
    const std::string rconTarget = lobby.serverRcon.empty() ? lobby.serverConnect : lobby.serverRcon;
    const bool provedEmpty = probeFresh && presenceEmptyAddresses_.count(rconTarget) != 0;
    return inConnectWindow || !provedEmpty;
}

// How many Wingman lobbies hold (or are about to need) a game server.
int MatchmakingService::wingman_servers_in_use_locked() const
{
    const long long now = now_epoch_seconds();
    const bool probeFresh = presencePollAt_ != 0 && now - presencePollAt_ <= kPresenceFreshSeconds;
    int inUse = 0;
    for (const auto& [lobbyId, lobby] : lobbiesById_) {
        (void)lobbyId;
        // 24 Dec 2026: a 2v2 cup lobby is the cup's own (it has its own cap of
        // servers), so it never uses up the evening Wingman limit.
        if (lobby && lobby->mode == "wingman" && !lobby->cup && lobby_holds_server_locked(*lobby, now, probeFresh)) {
            ++inUse;
        }
    }
    return inUse;
}

// True outside the busy hours (wingman_peak_hours=, UK time).
bool MatchmakingService::wingman_off_peak_locked() const
{
    if (wingmanPeakFromHour_ < 0 || wingmanPeakToHour_ < 0) {
        return true;  // wingman_peak_hours=none
    }
    const long long now = now_epoch_seconds();
    const long long local = now + StatsService::uk_offset_seconds(now);
    const int hour = static_cast<int>((local % 86400) / 3600);
    const bool peak = wingmanPeakFromHour_ < wingmanPeakToHour_
                          ? hour >= wingmanPeakFromHour_ && hour < wingmanPeakToHour_
                          : hour >= wingmanPeakFromHour_ || hour < wingmanPeakToHour_;  // past midnight
    return !peak;
}

// Servers nobody holds, less the lobbies still waiting to be given one.
int MatchmakingService::free_server_seats_locked() const
{
    int unnamedHolds = 0;
    const std::unordered_set<std::string> held = held_server_addresses_locked(unnamedHolds);
    int freeServers = 0;
    for (const GameServer& server : servers_) {
        if (held.count(server.connect) == 0) {
            ++freeServers;
        }
    }
    return freeServers - unnamedHolds;
}

// True when Wingman already uses as many servers as it is allowed.
bool MatchmakingService::wingman_full_locked() const
{
    if (wingmanMaxServers_ <= 0) {
        return false;  // no limit at all
    }
    const int inUse = wingman_servers_in_use_locked();
    if (inUse < wingmanMaxServers_) {
        return false;
    }
    // Over the busy-hours limit. Off peak, Wingman may take another server,
    // but only while that still leaves one free for a 5v5.
    if (!wingman_off_peak_locked()) {
        return true;
    }
    if (wingmanOffPeakMaxServers_ > 0 && inUse >= wingmanOffPeakMaxServers_) {
        return true;
    }
    return free_server_seats_locked() < 2;
}

// How many pool servers are in use right now, by the same rule.
int MatchmakingService::busy_server_count_locked() const
{
    if (servers_.empty()) {
        return 0;
    }
    int unnamedHolds = 0;
    const std::unordered_set<std::string> held = held_server_addresses_locked(unnamedHolds);
    int busy = 0;
    for (const GameServer& server : servers_) {
        if (held.count(server.connect) != 0) {
            ++busy;
        }
    }
    return std::min(static_cast<int>(servers_.size()), busy + unnamedHolds);
}

/**
 * 9 Dec 2026: lend the deathmatch server out for one match.
 *
 * Called by formation when every match server is busy. True when the
 * deathmatch server has just been put in the match pool, so a seat is free.
 *
 * Only when it is worth it: enough players searching for a 5v5 to fill one
 * (or two teams waiting), a fresh sweep, and a deathmatch casual server that
 * answered that sweep and is running deathmatch right now (its name ends
 * "| DM"), which leaves it alone on the Thursday fun modes day. Nothing is
 * sent to the server here: it keeps running deathmatch until a lobby is
 * actually given it and the match config goes out with csgop_dm_lend 1.
 */
bool MatchmakingService::lend_deathmatch_server_locked()
{
    if (!dmLendEnabled_ || lentDm_.active || rconPassword_.empty() || servers_.empty()) {
        return false;
    }
    const long long now = now_epoch_seconds();
    if (now < dmLendBlockedUntil_) {
        return false;
    }
    if (presencePollAt_ == 0 || now - presencePollAt_ > kPresenceFreshSeconds) {
        return false;
    }
    int fiveVersusFivePlayers = 0;
    int teamGroups = 0;
    for (const QueueGroup& group : queue_) {
        if (!group.teamId.empty()) {
            ++teamGroups;
        } else if (group.mode == "competitive") {
            fiveVersusFivePlayers += static_cast<int>(group.players.size());
        }
    }
    if (fiveVersusFivePlayers < needed_ && teamGroups < 2) {
        return false;
    }
    for (std::size_t slot = 0; slot < casualServers_.size(); ++slot) {
        const CasualServer casual = casualServers_[slot];
        if (casual.mode != "deathmatch" || !casual.rconPassword.empty()) {
            continue;  // matches are only handed out with the pool's own rcon_password
        }
        const auto viewIt = std::find_if(casualViews_.begin(), casualViews_.end(),
                                         [&](const ServerView& view) { return view.connect == casual.connect; });
        if (viewIt == casualViews_.end() || !viewIt->reachable ||
            viewIt->hostname.find("| DM") == std::string::npos) {
            continue;
        }
        lentDm_ = LentDeathmatch{};
        lentDm_.active = true;
        lentDm_.server = casual;
        lentDm_.slot = slot;
        lentDm_.lastView = *viewIt;
        lentDm_.lentAt = now;

        ServerView poolView = *viewIt;
        poolView.label = casual.label + " (lent for a match)";
        poolView.mode.clear();
        casualViews_.erase(viewIt);
        casualServers_.erase(casualServers_.begin() + static_cast<std::ptrdiff_t>(slot));
        GameServer lent;
        lent.connect = casual.connect;
        lent.rcon = casual.rcon;
        servers_.push_back(std::move(lent));
        serverViews_.push_back(std::move(poolView));
        log("MM: every match server is busy and " +
            (fiveVersusFivePlayers >= needed_ ? std::to_string(fiveVersusFivePlayers) + " players are searching"
                                              : std::to_string(teamGroups) + " teams are searching") +
            " - lending the deathmatch server " + casual.connect + " (" + casual.label +
            ") out as a match server. It goes back to deathmatch when its match is over.");
        return true;
    }
    return false;
}

/**
 * 9 Dec 2026: after every sweep. Puts the lent deathmatch server back once it
 * is done with, and sends a deathmatch server that is stuck out of deathmatch
 * back to it.
 *
 * Lent and never given a match (the lobby found a real match server, or the
 * players could not be fitted into one): back after two minutes, once no
 * lobby is still looking for a server. Given a match but still running
 * deathmatch (the ready check failed before the match loaded): back as soon
 * as no lobby holds it. Given a match that loaded: back once that match no
 * longer holds it and a fresh sweep has seen it empty, and then the server is
 * told to load deathmatch again.
 *
 * Not lent: a deathmatch casual server that is empty and named as a match
 * server (the host restarted while it was lent, or the send back did not
 * land because the match was still loaded) is sent back, at most once a
 * minute.
 */
void MatchmakingService::review_lent_deathmatch_locked()
{
    const long long now = now_epoch_seconds();
    const bool fresh = presencePollAt_ != 0 && now - presencePollAt_ <= kPresenceFreshSeconds;
    if (lentDm_.active) {
        const std::string connect = lentDm_.server.connect;
        const std::string target = lentDm_.server.rcon.empty() ? connect : lentDm_.server.rcon;
        int unnamedHolds = 0;
        const std::unordered_set<std::string> held = held_server_addresses_locked(unnamedHolds);
        if (held.count(connect) != 0) {
            return;  // a lobby or its match still needs it
        }
        if (unnamedHolds > 0 && now - lentDm_.lentAt < 600) {
            return;  // a lobby is still picking a server and may pick this one
        }
        for (const auto& entry : lobbiesById_) {
            if (entry.second && entry.second->serverAllocationPending) {
                return;
            }
        }
        const auto viewIt = std::find_if(serverViews_.begin(), serverViews_.end(),
                                         [&](const ServerView& view) { return view.connect == connect; });
        const bool stillDeathmatch = viewIt != serverViews_.end() && viewIt->reachable &&
                                     viewIt->hostname.find("| DM") != std::string::npos;
        if (stillDeathmatch) {
            if (!lentDm_.used && now - lentDm_.lentAt < 120) {
                return;
            }
            return_deathmatch_server_locked(lentDm_.used ? "its match never loaded" : "no match needed it");
            return;
        }
        if (!fresh || presenceEmptyAddresses_.count(target) == 0) {
            return;  // a match on it, or players still on it: wait for it to empty
        }
        return_deathmatch_server_locked(lentDm_.used ? "its match is over" : "no match needed it");
        return;
    }
    if (!fresh) {
        return;
    }
    for (const ServerView& view : casualViews_) {
        const auto casual = std::find_if(casualServers_.begin(), casualServers_.end(),
                                         [&](const CasualServer& c) { return c.connect == view.connect; });
        if (casual == casualServers_.end() || casual->mode != "deathmatch" || !casual->rconPassword.empty()) {
            continue;
        }
        if (!view.reachable || view.humans > 0 || view.hostname.empty()) {
            continue;
        }
        const std::string& name = view.hostname;
        if (name.find("| DM") != std::string::npos || name.find("| FUN") != std::string::npos ||
            name.find("| CASUAL") != std::string::npos || name.find("| DUEL") != std::string::npos ||
            name.find(".gg/your-invite") == std::string::npos) {
            continue;  // running deathmatch, a fun mode, or something set by hand
        }
        const auto sent = dmSendBackAt_.find(view.connect);
        if (sent != dmSendBackAt_.end() && now - sent->second < 60) {
            continue;
        }
        send_back_to_deathmatch_locked(view.connect, view.rcon,
                                       "it is empty but named \"" + name + "\" instead of deathmatch");
    }
}

/** 9 Dec 2026: takes the lent deathmatch server out of the pool and lists it again. */
void MatchmakingService::return_deathmatch_server_locked(const std::string& why)
{
    if (!lentDm_.active) {
        return;
    }
    const CasualServer casual = lentDm_.server;
    ServerView back = lentDm_.lastView;
    bool stillDeathmatch = false;
    for (auto it = serverViews_.begin(); it != serverViews_.end(); ++it) {
        if (it->connect == casual.connect) {
            stillDeathmatch = it->reachable && it->hostname.find("| DM") != std::string::npos;
            back = *it;
            serverViews_.erase(it);
            break;
        }
    }
    for (auto it = servers_.begin(); it != servers_.end(); ++it) {
        if (it->connect == casual.connect) {
            servers_.erase(it);
            break;
        }
    }
    back.label = casual.label;
    back.mode = casual.mode;
    const std::size_t slot = std::min(lentDm_.slot, casualServers_.size());
    casualServers_.insert(casualServers_.begin() + static_cast<std::ptrdiff_t>(slot), casual);
    casualViews_.insert(casualViews_.begin() + static_cast<std::ptrdiff_t>(std::min(slot, casualViews_.size())),
                        back);
    lentDm_ = LentDeathmatch{};
    log("MM: the deathmatch server " + casual.connect + " is back on the server list (" + why + ").");
    if (!stillDeathmatch) {
        send_back_to_deathmatch_locked(casual.connect, casual.rcon.empty() ? casual.connect : casual.rcon, why);
    }
}

/**
 * 9 Dec 2026: tells a server to load deathmatch again on a map from the 5v5
 * pool (the plugin's csgop_dm_return switches the game to deathmatch mode and
 * loads the map; the deathmatch rules switch on by themselves there). Never
 * csgop_endmatch: while a match is still loaded the plugin says it is busy and
 * changes nothing, and the review tries again later rather than risk a result
 * being lost or sent twice.
 */
void MatchmakingService::send_back_to_deathmatch_locked(const std::string& connect, const std::string& rcon,
                                                        const std::string& why)
{
    if (rconPassword_.empty() || mapPool_.empty()) {
        return;
    }
    dmSendBackAt_[connect] = now_epoch_seconds();
    static std::mt19937 mapEngine{std::random_device{}()};
    std::uniform_int_distribution<std::size_t> pick(0, mapPool_.size() - 1);
    const std::string mapName = engine_map_name(mapPool_[pick(mapEngine)]);
    const std::string address = rcon.empty() ? connect : rcon;
    const std::string password = rconPassword_;
    log("MM: sending " + connect + " back to deathmatch on " + mapName + " (" + why + ").");
    spawn_worker("mm-dm-back", [this, address, password, mapName, connect]() {
        std::string reply;
        std::string error;
        if (!send_rcon_query(address, password, "csgop_dm_return " + mapName, reply, error)) {
            log("MM: could not send " + connect + " back to deathmatch (" + error + "); trying again later.");
        } else if (reply.find("csgop_dm_return: loading") == std::string::npos) {
            log("MM: " + connect + " did not go back to deathmatch yet (" + one_line(reply.substr(0, 200)) +
                "); trying again later.");
        }
    });
}

}  // namespace cs
