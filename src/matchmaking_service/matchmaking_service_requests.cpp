// ---------------------------------------------------------------------------
// Every request matchmaking answers ("/v1/mm/...").
//
// Split out of matchmaking_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "matchmaking_service_internal.hpp"
#include "matchmaking_service_rcon.hpp"

namespace cs {

namespace {

// A player id is a 17-digit Steam id; nothing longer than this is kept.
constexpr std::size_t kMaxPlayerIdLength = 32;

std::string error_response(const std::string& message)
{
    return "ok=0\nerror=" + message + "\n";
}

// Checks a pool an admin sent. Every map must be one the page offers for that
// mode, or already in that pool (so a map an operator once added by hand to
// the cfg can be kept). Empty answer = fine; otherwise the reason in words.
std::string pool_problem(const std::vector<std::string>& maps, bool wingman,
                         const std::vector<std::string>& current)
{
    if (maps.size() < kMinPoolMaps) {
        return "A map pool needs at least " + std::to_string(kMinPoolMaps) + " maps.";
    }
    if (maps.size() > kMaxPoolMaps) {
        return "A map pool can have at most " + std::to_string(kMaxPoolMaps) + " maps.";
    }
    for (const std::string& name : maps) {
        if (!pool_choice_allowed(name, wingman) &&
            std::find(current.begin(), current.end(), name) == current.end()) {
            return name + (wingman ? " cannot be played as Wingman." : " cannot be played as a 5v5 map.");
        }
    }
    return std::string();
}

// ---- Team chat -----------------------------------------------------------
//
// Limits for the veto team chat. Kept at namespace scope (not function-local
// constexpr) because of the MSVC lambda-capture rule noted in
// tools/linux-syntax-check/check.sh.
constexpr std::size_t kTeamChatMaxLines = 50;        // kept per team
constexpr std::size_t kTeamChatMaxCodepoints = 160;  // per message
constexpr long long kTeamChatMinGapMs = 600;         // between two messages
constexpr std::size_t kTeamChatBurst = 6;            // messages...
constexpr long long kTeamChatBurstWindowMs = 10000;  // ...per ten seconds

long long steady_now_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// A chat message as it may be stored and sent: one line, no control
// characters (tabs and newlines are the wire's own syntax), runs of spaces
// collapsed, trimmed, and cut to kTeamChatMaxCodepoints WITHOUT splitting a
// UTF-8 character in half.
std::string clean_team_chat_text(const std::string& raw)
{
    std::string spaced;
    spaced.reserve(raw.size());
    for (const char c : raw) {
        const unsigned char u = static_cast<unsigned char>(c);
        const bool control = u < 0x20 || u == 0x7F;
        const char out = control ? ' ' : c;
        if (out == ' ' && (spaced.empty() || spaced.back() == ' ')) {
            continue;
        }
        spaced.push_back(out);
    }
    while (!spaced.empty() && spaced.back() == ' ') {
        spaced.pop_back();
    }
    std::string result;
    result.reserve(spaced.size());
    std::size_t codepoints = 0;
    for (std::size_t i = 0; i < spaced.size();) {
        const unsigned char lead = static_cast<unsigned char>(spaced[i]);
        const std::size_t width = lead < 0x80 ? 1 : (lead >> 5) == 0x6 ? 2 : (lead >> 4) == 0xE ? 3
                                : (lead >> 3) == 0x1E ? 4 : 1;
        if (codepoints == kTeamChatMaxCodepoints || i + width > spaced.size()) {
            break;
        }
        result.append(spaced, i, width);
        i += width;
        ++codepoints;
    }
    while (!result.empty() && result.back() == ' ') {
        result.pop_back();
    }
    return result;
}

}  // namespace

// Every matchmaking request comes in here and goes to the right function.
std::string MatchmakingService::handle_request(const std::string& action, const std::string& body)
{
    const auto values = parse_kv_lines(body);

    if (action == "match_config") {
        // Read-only match config for the game server plugin (served by the
        // coordinator as GET /v1/mm/match_config?lobbyId=<id>). Built live
        // from the lobby — never cached.
        const auto lobbyIt = values.find("lobbyId");
        const std::string lobbyId = lobbyIt == values.end() ? std::string() : lobbyIt->second;
        // Asked for before the matchmaking lock is taken: the answer comes
        // from the database and must not be waited for with the lock held.
        MatchCvarsProvider cvarsProvider;
        {
            std::lock_guard<std::mutex> callbackLock(callbackMutex_);
            cvarsProvider = matchCvarsProvider_;
        }
        const std::string extraCvars = cvarsProvider ? cvarsProvider() : std::string();
        StateLock lock(*this);  // 7 Oct 2026: was a plain lock; this one writes the log lines after unlocking
        const auto found = lobbiesById_.find(lobbyId);
        if (lobbyId.empty() || found == lobbiesById_.end()) {
            log("MM: match_config requested for unknown lobby '" + lobbyId + "'.");
            return error_response("Unknown or expired lobby.");
        }
        if (found->second->phase != "changing_map" && found->second->phase != "complete") {
            log("MM: match_config for lobby " + lobbyId + " rejected (phase " + found->second->phase + ").");
            return error_response("Match is not complete yet.");
        }
        log("MM: match_config served for lobby " + lobbyId + ".");
        return build_match_config_locked(*found->second, extraCvars);
    }

    if (action == "server_ready") {
        // Pushed by the game server plugin (GET /v1/mm/server_ready?lobbyId=
        // <id>&map=<map>) the moment it finished setting up on the decider
        // map - unlocks CONNECT instantly instead of waiting for the poll.
        const auto lobbyIt = values.find("lobbyId");
        const std::string lobbyId = lobbyIt == values.end() ? std::string() : lobbyIt->second;
        const auto mapIt = values.find("map");
        const std::string reportedMap = mapIt == values.end() ? std::string() : mapIt->second;
        StateLock lock(*this);
        const auto found = lobbiesById_.find(lobbyId);
        if (lobbyId.empty() || found == lobbiesById_.end()) {
            log("MM: server_ready received for unknown lobby '" + lobbyId + "'.");
            return error_response("Unknown or expired lobby.");
        }
        Lobby& lobby = *found->second;
        if (lobby.phase == "complete") {
            return "ok=1\n";  // duplicate push after the poll already confirmed
        }
        if (lobby.phase != "changing_map") {
            log("MM: server_ready for lobby " + lobbyId + " ignored (phase " + lobby.phase + ").");
            return error_response("Match is not waiting on the game server.");
        }
        const int decider = decider_index(lobby);
        const std::string expectedMap =
            decider >= 0 ? engine_map_name(lobby.maps[static_cast<std::size_t>(decider)]) : std::string();
        if (!reportedMap.empty() && !expectedMap.empty() && reportedMap != expectedMap) {
            log("MM: server_ready for lobby " + lobbyId + " reported map " + reportedMap +
                " but the decider is " + expectedMap + " - ignoring (the poll will confirm).");
            return error_response("Server is not on the decider map.");
        }
        lobby.mapChangeCheckRunning = false;  // poll thread exits at its next phase check
        finalize_match_locked(lobby, "game server reported ready on " +
                                         (reportedMap.empty() ? expectedMap : reportedMap) +
                                         " (instant ready callback).");
        return "ok=1\n";
    }

    if (action == "match_start_failed") {
        // Pushed by the game server plugin (GET /v1/mm/match_start_failed?
        // lobbyId=<id>) when its 5-minute connect countdown expires without
        // every player connecting and readying up. The plugin kicks everyone
        // off the game server; this tears the lobby down on the coordinator so
        // the same players leave the veto/CONNECT screen in the launcher too.
        // The match was cancelled through no fault of the players who DID show,
        // so everyone still present is requeued with priority (empty drop set)
        // rather than dropped to idle.
        const auto lobbyIt = values.find("lobbyId");
        const std::string lobbyId = lobbyIt == values.end() ? std::string() : lobbyIt->second;
        StateLock lock(*this);
        const auto found = lobbiesById_.find(lobbyId);
        if (lobbyId.empty() || found == lobbiesById_.end()) {
            log("MM: match_start_failed received for unknown lobby '" + lobbyId + "'.");
            return error_response("Unknown or expired lobby.");
        }
        Lobby& lobby = *found->second;
        // Whoever never showed on the game server is the reason the start
        // failed. Only attributable when RCON presence is available -- without
        // it we cannot know who joined, so nobody is penalised for the failure.
        std::vector<std::pair<std::string, std::string>> nonJoiners;
        // 23 Dec 2026: the plugin now says why, and how many were where. Older
        // plugins send neither, and everything below works as it did.
        const match_start::ServerCount count = match_start::server_count_from(values);
        const auto sentReason = values.find("reason");
        lobby.serverCount = count;
        lobby.endReason = match_start::start_failed_reason(sentReason == values.end() ? std::string() : sentReason->second);
        // Everybody was there or still loading: nobody failed to join.
        if (!rconPassword_.empty() && !match_start::everyone_reached_the_server(count, roster_size(lobby))) {
            for (const Team& team : lobby.teams) {
                for (const Player& player : team.players) {
                    if (lobby.connectedPlayers.count(player.id) == 0 &&
                        lobby.noShowPenalised.count(player.id) == 0) {
                        nonJoiners.emplace_back(player.id, player.name);
                    }
                }
            }
        }
        // 6 Dec 2026: the non-joiners broke up a full lobby, so they lose
        // rating as well (the same as pressing Leave). Decided before the
        // cancel erases the lobby.
        const bool chargesRating = lobby_charges_leave_rating(lobby);
        const std::string failedMode = lobby.mode;
        // Whose game crashed or would not start, by their launcher's word or
        // the server's (settle_no_show_locked lets the first one off).
        std::unordered_map<std::string, std::string> gameFailed = lobby.gameFailed;
        if (match_start::all_missing_crashed(count, nonJoiners.size())) {
            for (const auto& entry : nonJoiners) {
                gameFailed.emplace(entry.first, "crash");
            }
        }

        // 6 Dec 2026: the players who DID join are put back in the queue by
        // themselves, at the front -- but not now. Right now they are on the
        // game server this came from, being kicked, and a ready check made
        // for them this second is one they cannot see (the old bug where
        // players were dragged into a new match while in a game and banned
        // for missing it). tick_pending_requeues_locked puts each one back
        // only once a server check that STARTED after the kick shows them on
        // no game server and their launcher is answering, and a party only
        // when every member is ready. Only when the host can see the servers
        // at all (RCON), so "not in a game" is known rather than guessed, and
        // never for League, the Weekly Cup or the Major, which have
        // their own ways back.
        const bool autoRequeue = !rconPassword_.empty() && lobby.teamIds[0].empty() &&
                                 lobby.teamIds[1].empty() && !lobby.cup && !lobby.major;
        std::vector<PendingRequeue> willRequeue;
        if (autoRequeue) {
            const long long failedAt = now_epoch_seconds();
            for (const Team& team : lobby.teams) {
                for (const Player& player : team.players) {
                    const bool nonJoiner = std::any_of(nonJoiners.begin(), nonJoiners.end(),
                                                       [&](const auto& entry) { return entry.first == player.id; });
                    if (nonJoiner || lobby.noShowPenalised.count(player.id) != 0) {
                        continue;
                    }
                    // Still seated here: a player who already left this lobby
                    // (or is in another one) is not pulled back into a search.
                    const auto seat = lobbyIdByPlayer_.find(player.id);
                    if (seat == lobbyIdByPlayer_.end() || seat->second != lobbyId) {
                        continue;
                    }
                    PendingRequeue pending;
                    pending.lobbyId = lobbyId;
                    pending.mode = lobby.mode;
                    pending.serverRcon = lobby.serverRcon.empty() ? lobby.serverConnect : lobby.serverRcon;
                    pending.player = player;
                    pending.cancelledAt = failedAt;
                    willRequeue.push_back(std::move(pending));
                }
            }
        }

        // Nobody is put straight back in the queue by the cancel itself (see
        // above); everyone present keeps a priority place for their next
        // search as well, in case the automatic one cannot happen.
        log("MM: lobby " + lobbyId + " - game server reported the match failed to start "
            "(not all players connected in time; reason " + lobby.endReason + "); cancelling, " + std::to_string(willRequeue.size()) +
            " player(s) will be put back in the queue once they are off the game server.");
        cancel_lobby_and_requeue_locked(lobby, std::unordered_set<std::string>{},
                                        "not all players connected within the connect window "
                                        "(you will be at the front of the queue when you search again)",
                                        /*requeueSurvivors=*/false);
        // After the cancel, so each non-joiner's ban/warning message overrides
        // the neutral line the cancel wrote for them.
        for (const auto& offender : nonJoiners) {
            const auto failed = gameFailed.find(offender.first);
            settle_no_show_locked(lobbyId, failedMode, offender.first, offender.second,
                                  failed == gameFailed.end() ? std::string() : failed->second,
                                  chargesRating ? leaveEloPenalty_ : 0);
        }
        for (PendingRequeue& pending : willRequeue) {
            const std::string id = pending.player.id;
            // A short reason, the way the launcher words it ("The lobby
            // disbanded - <reason>."); requeueSoon says what happens next.
            lobbyEndedByPlayer_[id] = LobbyEnded{pending.cancelledAt, "not everyone joined the game in time", false};
            pendingRequeues_[id] = std::move(pending);
        }
        return "ok=1\n";
    }

    if (action == "match_ended") {
        // The match is over -- played to the end, or ended early by a
        // surrender. Two things can send this:
        //
        //   * the Elo ingest, on every map_elo_result the game server plugin
        //     POSTs to /v1/elo/event. Its "matchid" IS the lobby id (see
        //     build_match_config_locked), so this needs no plugin change and
        //     covers a surrender, which produces a map result like any other
        //     finish;
        //   * the plugin directly, via GET /v1/mm/match_ended?lobbyId=<id>,
        //     for a host with no Elo database or an end that reports no result.
        //
        // Either way it is idempotent and an unknown lobby is not an error:
        // the second delivery of the same finish arrives after the first
        // already released the record, and answering ok=0 there would put a
        // red line in the plugin's log for the system working correctly.
        const auto lobbyIt = values.find("lobbyId");
        const std::string lobbyId = lobbyIt == values.end() ? std::string() : lobbyIt->second;
        if (lobbyId.empty()) {
            return error_response("Missing lobbyId.");
        }
        const auto reasonIt = values.find("reason");
        StateLock lock(*this);
        const auto found = lobbiesById_.find(lobbyId);
        if (found == lobbiesById_.end()) {
            return "ok=1\n";  // already released
        }
        Lobby& lobby = *found->second;
        if (lobby.phase == "ready_check" || lobby.phase == "veto") {
            // A match cannot have ended before it started. Something is
            // reporting a stale lobby id, and acting on it would tear down a
            // veto that ten people are in the middle of.
            log("MM: match_ended for lobby " + lobbyId + " ignored (phase " + lobby.phase + ").");
            return error_response("That match has not started.");
        }
        const std::string reason =
            reasonIt != values.end() && !reasonIt->second.empty() ? reasonIt->second : std::string("the match ended");
        // completed=0: the series ended with no result (an admin cancelled it;
        // see the Elo ingest's series_cancelled). Absent means a normal finish.
        const auto completedIt = values.find("completed");
        const bool completed = completedIt == values.end() || completedIt->second != "0";
        if (!completed) {
            lobby.endReason = "admin_cancel";
        }
        end_match_locked(lobby, reason, completed);
        return "ok=1\n";
    }

    if (action == "match_left") {
        // 16 Dec 2026: a player left a live match and did not come back
        // (the game server's player_abandoned, through the Elo ingest): the
        // 5 minute reconnect clock ran out, or they were still gone when the
        // match ended. They get the matchmaking ban for leaving a match.
        // undo=1 is the game server taking it back (a moderator's csgop_unban,
        // or the last round rule): their standing is put back as it was.
        // Each leave bans once, however often the server repeats it.
        const auto lobbyIt = values.find("lobbyId");
        const auto playerIt = values.find("steamId");
        const auto nameIt = values.find("name");
        const auto undoIt = values.find("undo");
        const std::string lobbyId = lobbyIt == values.end() ? std::string() : lobbyIt->second;
        const std::string leaverId = playerIt == values.end() ? std::string() : playerIt->second;
        const std::string leaverName = nameIt == values.end() ? std::string() : nameIt->second;
        const bool undo = undoIt != values.end() && undoIt->second == "1";
        if (lobbyId.empty() || leaverId.empty() || leaverId.size() > kMaxPlayerIdLength) {
            return error_response("Missing lobbyId or steamId.");
        }
        StateLock lock(*this);
        const long long now = now_epoch_seconds();
        for (auto it = leaveBansGiven_.begin(); it != leaveBansGiven_.end();) {
            it = now - it->second.at > 24 * 60 * 60 ? leaveBansGiven_.erase(it) : std::next(it);
        }
        const std::string key = lobbyId + "#" + leaverId;
        const auto lobbyFound = lobbiesById_.find(lobbyId);
        Lobby* lobby = lobbyFound == lobbiesById_.end() ? nullptr : lobbyFound->second.get();
        const std::string who = leaverName.empty() ? leaverId : leaverName + " (" + leaverId + ")";

        if (undo) {
            auto given = leaveBansGiven_.find(key);
            if (given == leaveBansGiven_.end() || given->second.undone) {
                return "ok=1\nignored=1\n";
            }
            if (given->second.hadBefore) {
                matchOffenses_[leaverId] = given->second.before;
            } else {
                matchOffenses_.erase(leaverId);
            }
            given->second.undone = true;
            if (lobby != nullptr) {
                lobby->leaveBanMessage.erase(leaverId);
            }
            log("MM: " + who + " - the ban for leaving lobby " + lobbyId + " was taken back by the game server.");
            save_match_bans_locked();
            save_leave_bans_locked();
            return "ok=1\n";
        }

        bool gives = false;
        if (lobby != nullptr) {
            gives = lobby_gives_leave_ban(*lobby);
        } else if (const auto ended = endedLobbyLeaveBans_.find(lobbyId); ended != endedLobbyLeaveBans_.end()) {
            gives = ended->second.first;
        } else {
            // Not known here (the host restarted during the match): a normal
            // matchmaking lobby id, but not the Weekly Cup or the Major.
            gives = lobbyId.rfind("mm-", 0) == 0;
        }
        if (!gives) {
            log("MM: " + who + " left lobby " + lobbyId + " (League, Cup or Major): no matchmaking ban.");
            return "ok=1\nignored=1\n";
        }
        const auto given = leaveBansGiven_.find(key);
        if (given != leaveBansGiven_.end() && !given->second.undone) {
            return "ok=1\nrepeat=1\n";  // this leave already has its ban
        }
        LeaveBanGiven record;
        const auto before = matchOffenses_.find(leaverId);
        record.hadBefore = before != matchOffenses_.end();
        if (record.hadBefore) {
            record.before = before->second;
        }
        record.at = now;
        leaveBansGiven_[key] = record;
        record_match_offense_locked(leaverId, leaverName, OffenseKind::LeaveMatch);
        save_leave_bans_locked();
        if (lobby != nullptr) {
            const auto written = lobbyEndedByPlayer_.find(leaverId);
            if (written != lobbyEndedByPlayer_.end()) {
                lobby->leaveBanMessage[leaverId] = written->second.reason;
            }
        }
        return "ok=1\n";
    }

    const auto idIt = values.find("steamId");
    const std::string playerId = idIt == values.end() ? std::string() : idIt->second;
    if (playerId.empty() || playerId.size() > kMaxPlayerIdLength) {
        return error_response("Missing steamId.");
    }

    // 7 Oct 2026: what a search or a "looking for group" post needs from the
    // database is read HERE, before the matchmaking lock is taken, the way
    // match_config above already does it. These reads used to be made with
    // the lock held, so one slow answer from the database stalled every
    // player's once-a-second poll, the ready check clocks and the veto.
    std::unordered_map<std::string, int> searchRatings;
    std::unordered_map<std::string, std::string> searchRoles;
    std::unordered_map<std::string, int> searchMatches;
    std::unordered_map<std::string, std::string> searchNames;
    std::string lfgTier;
    int lfgRating = 0;
    if (action == "search") {
        const auto askedMode = values.find("mode");
        const auto askedTeam = values.find("teamId");
        const bool teamAsked = askedTeam != values.end() && !askedTeam->second.empty();
        // The same rule the search itself applies below (searchMode).
        const std::string lookupMode =
            (!teamAsked && askedMode != values.end() && askedMode->second == "wingman") ? "wingman" : "competitive";
        const std::vector<std::string> lookupIds = search_lookup_ids(playerId);
        if (!lookupIds.empty()) {
            RatingLookup ratingLookup;
            MatchesLookup matchesLookup;
            NameLookup nameLookup;
            RoleLookup roleLookup;
            {
                std::lock_guard<std::mutex> callbackLock(callbackMutex_);
                ratingLookup = ratingLookup_;
                matchesLookup = matchesLookup_;
                nameLookup = nameLookup_;
                roleLookup = roleLookup_;
            }
            for (const std::string& id : lookupIds) {
                if (ratingLookup) {
                    searchRatings[id] = ratingLookup(id, lookupMode);
                }
                // 2 Nov 2026: their usual role, for the lobby screen.
                if (roleLookup) {
                    searchRoles[id] = roleLookup(id);
                }
                if (matchesLookup) {
                    searchMatches[id] = matchesLookup(id);
                }
                // 8 Oct 2026: the name the host has for them right now. Read
                // here with the ratings, before the lock, for the same reason.
                if (nameLookup) {
                    searchNames[id] = nameLookup(id);
                }
            }
            if (!searchRoles.empty()) {
                const long long readAt = now_epoch_seconds();
                std::lock_guard<std::mutex> roleLock(roleMutex_);
                for (const auto& entry : searchRoles) {
                    knownRoles_[entry.first] = {readAt, entry.second};
                }
            }
        }
    } else if (action == "party_create" || action == "party_invite" || action == "party_accept" ||
               action == "lfg_post") {
        // 19 Dec 2026: the name the others see in a party or in "looking for
        // group" is the host's own too, not whatever this launcher sent (which
        // could be an old name, or one that never went through the checks).
        NameLookup nameLookup;
        {
            std::lock_guard<std::mutex> callbackLock(callbackMutex_);
            nameLookup = nameLookup_;
        }
        if (nameLookup) {
            searchNames[playerId] = nameLookup(playerId);
        }
    } else if (action == "party_state") {
        // 2 Nov 2026: the party card shows each member's usual role. Read
        // here, before the lock, and only for members not read in the last
        // hour, so most polls read nothing.
        std::vector<std::string> memberIds;
        {
            std::lock_guard<std::mutex> stateLock(mutex_);
            const auto partyId = partyIdByPlayer_.find(playerId);
            if (partyId != partyIdByPlayer_.end()) {
                const auto party = partiesById_.find(partyId->second);
                if (party != partiesById_.end() && party->second) {
                    for (const Player& member : party->second->members) {
                        memberIds.push_back(member.id);
                    }
                }
            }
        }
        if (!memberIds.empty()) {
            refresh_known_roles(memberIds);
        }
    } else if (action == "lfg_post") {
        const auto askedMode = values.find("mode");
        bool wingmanPost = false;
        {
            std::lock_guard<std::mutex> stateLock(mutex_);
            wingmanPost = askedMode != values.end() && askedMode->second == "wingman" && wingmanEnabled_;
        }
        RankLookup rankLookup;
        RatingLookup ratingLookup;
        {
            std::lock_guard<std::mutex> callbackLock(callbackMutex_);
            rankLookup = rankLookup_;
            ratingLookup = ratingLookup_;
        }
        if (rankLookup) {
            lfgTier = rankLookup(playerId, wingmanPost ? "wingman" : "competitive");
        }
        // 2 Nov 2026: the rating too, for the rank badge the game shows on
        // its Looking to Play list. 0 while in placements.
        if (ratingLookup && !lfgTier.empty()) {
            lfgRating = ratingLookup(playerId, wingmanPost ? "wingman" : "competitive");
        }
    }

    StateLock lock(*this);

    // Every request is proof this player's launcher is alive.
    touch_player_locked(playerId);
    if (const auto countryIt = values.find("country"); countryIt != values.end()) {
        const std::string& country = countryIt->second;
        if (country.size() == 2 && std::isupper(static_cast<unsigned char>(country[0])) &&
            std::isupper(static_cast<unsigned char>(country[1]))) {
            countryByPlayer_[playerId] = country;
        }
    }
    if (const auto activityIt = values.find("activity"); activityIt != values.end()) {
        static const char* const kStates[] = {"game", "away", "active", "background", "minimised"};
        const std::string& state = activityIt->second;
        if (std::any_of(std::begin(kStates), std::end(kStates), [&state](const char* known) { return state == known; })) {
            ActivityNote& note = activityByPlayer_[playerId];
            note.state = state;
            note.at = now_epoch_seconds();
            note.screen.clear();
            // How long since the player touched the PC. Reset with every
            // note, so a launcher that stops saying is never trusted on an
            // old figure.
            note.idleSeconds = -1;
            if (const auto idleIt = values.find("idle"); idleIt != values.end()) {
                char* idleEnd = nullptr;
                const long long idle = std::strtoll(idleIt->second.c_str(), &idleEnd, 10);
                if (idleEnd != idleIt->second.c_str() && idle >= 0 && idle <= 7 * 24 * 3600) {
                    note.idleSeconds = idle;
                }
            }
            if (const auto screenIt = values.find("screen"); screenIt != values.end()) {
                const std::string& screen = screenIt->second;
                if (screen.size() <= 32 && std::all_of(screen.begin(), screen.end(), [](char c) {
                        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
                    })) {
                    note.screen = screen;
                }
            }
            // Best ping to our servers and the share lost, 0 to 5000 ms.
            if (const auto pingIt = values.find("ping"); pingIt != values.end()) {
                const long long ping = std::strtoll(pingIt->second.c_str(), nullptr, 10);
                note.pingMs = (ping >= 0 && ping <= 5000) ? static_cast<int>(ping) : -1;
                const auto lossIt = values.find("loss");
                const long long loss = lossIt == values.end() ? 0 : std::strtoll(lossIt->second.c_str(), nullptr, 10);
                note.lossPercent = (loss >= 0 && loss <= 100) ? static_cast<int>(loss) : -1;
            }
            if (const auto installIt = values.find("install"); installIt != values.end()) {
                const std::string& install = installIt->second;
                if (install.size() == 32 && std::all_of(install.begin(), install.end(), [](char c) {
                        return (c >= 'a' && c <= 'f') || (c >= '0' && c <= '9');
                    })) {
                    note.installId = install;
                }
            }
        }
    }

    if (action == "state") {
        note_launch_problem_locked(playerId, values);
        return build_state_locked(playerId);
    }

    if (action == "game_failed") {
        // Their launcher: the game crashed, or would not start, before they
        // got into this match. kind=crash|launch_failed. Whether it is let
        // off is settled when the match ends, or now if it already has.
        const auto failedLobby = values.find("lobbyId");
        const auto kind = values.find("kind");
        if (failedLobby == values.end() || kind == values.end() ||
            !note_game_failed_locked(playerId, failedLobby->second, trim(kind->second))) {
            return "ok=1\nnoted=0\n";  // an answer all the same: the launcher stops asking
        }
        return "ok=1\nnoted=1\n";
    }

    if (action == "confirm") {
        // "Yes, still searching" - restarts the anti-AFK clock.
        for (QueueGroup &group : queue_) {
            const bool mine = std::any_of(group.players.begin(), group.players.end(),
                                          [&](const Player &p) { return p.id == playerId; });
            if (mine) {
                group.confirmAskedAt = 0;
                group.lastConfirmedAt = now_epoch_seconds();
                log("MM: " + playerId + " confirmed they are still searching.");
                break;
            }
        }
        return build_state_locked(playerId);
    }

    // ---- Admin actions on the matchmaking penalty ladder ----------------
    //
    // These are NOT community bans. A community ban is an admin decision
    // stored in the database; the ladder below is an automatic penalty this
    // service hands out for declining, leaving the veto or never connecting,
    // and it is held only in this process (csgo_project_match_bans.tsv).
    // The admin panel could see and lift the first kind and not the second,
    // so a host-side bug that penalised innocent players was unfixable
    // without editing the file by hand and restarting the coordinator.
    //
    // AUTHORISATION IS NOT DONE HERE. This service has no database and no
    // notion of who is an admin. The coordinator handler that owns this
    // service checks the sender against the admin whitelist before any
    // "admin_" action reaches it -- see CoordinatorBootstrap::start and
    // host_runtime. Wiring one of these up without that check would let any
    // client clear its own ban.
    if (action == "admin_bans") {
        const long long now = now_epoch_seconds();
        std::ostringstream out;
        out << "ok=1\n";
        int index = 0;
        for (const auto& entry : matchOffenses_) {
            const MatchOffense& offense = entry.second;
            const bool active = offense.permanent || offense.banUntil > now;
            if (!active && decayed_offense_level_locked(offense, now) <= 0) {
                continue;  // served and decayed away: nothing left to show or lift
            }
            const OffenseWords words = offense_words(offense.lastKind);
            std::string remaining;
            if (offense.permanent) {
                remaining = "permanent";
            } else if (offense.banUntil > now) {
                remaining = format_remaining(offense.banUntil - now);
            } else {
                remaining = "served";
            }
            // Tab-separated fields inside one value; the reason is the only
            // free text and kv_escape keeps it off the wire's own syntax.
            out << "ban" << index << '=' << kv_escape(entry.first) << '\t'
                << decayed_offense_level_locked(offense, now) << '\t'
                << (offense.permanent ? 1 : 0) << '\t' << offense.banUntil << '\t'
                << offense.lastOffenseAt << '\t' << remaining << '\t'
                << kv_escape(words.reasonNoun) << '\n';
            ++index;
        }
        out << "banCount=" << index << "\n";
        return out.str();
    }

    /**
     * The players' server list (22 Oct 2026): the launcher's Servers tab.
     *
     * One row per server:
     *   id \t label \t kind \t state \t map \t humans \t maxPlayers
     *      \t scoreKnown \t scoreA \t scoreB \t connect \t mode \t teamsNamed
     *      \t nameA \t nameB
     * kind: casual | match. state: casual | free | match | offline.
     * mode (casual rows only, 25 Oct 2026): casual | deathmatch.
     *
     * The score (25 Oct 2026). On a match row the two scores are Team A's and
     * Team B's -- never CT and T, which swap at half time. Team A is the
     * lobby's first team, found by where its players are standing on the
     * server right now; teamsNamed is 0 when that could not be worked out,
     * and then the higher score is sent first so the line still reads right.
     * (A host older than this sent CT then T in the same two places.)
     * Only the score is sent: no player names, no kills, no addresses.
     *
     * nameA and nameB (11 Nov 2026): the two teams' names, sent only when
     * teamsNamed is 1 -- "Team <captain>" in matchmaking, the real team name
     * in League and the Major, the cup's name in the Weekly Cup.
     */
    if (action == "servers") {
        return public_servers_locked();
    }

    /**
     * The moderator's view of the server pool.
     *
     * The wire is the same tab-separated kv the ban list uses. One row per
     * server, then one row per player keyed by server index, so a reader can
     * find a server's players without the value nesting that kv cannot carry.
     */
    if (action == "admin_servers") {
        std::ostringstream out;
        out << "ok=1\n";
        out << "polledAt=" << presencePollAt_ << '\n';
        // The sweep interval, from the timer loop's own counter: a 500ms tick
        // that fires the probe every 30 ticks. Sent rather than assumed so the
        // page's "every Ns" never drifts from what the host actually does.
        out << "sweepSeconds=15\n";
        // The two configuration faults, named. Both are answers a moderator
        // can act on, and neither gets better by waiting -- which is what
        // tells them apart from "the first sweep has not landed yet".
        std::string problem;
        if (servers_.empty()) {
            problem =
                "The matchmaking host has no game servers configured. Add server= lines to "
                "csgo_project_matchmaking.cfg and restart it.";
        } else if (rconPassword_.empty()) {
            problem =
                "The matchmaking host has no rcon_password, so it cannot ask the servers "
                "anything. Set one in csgo_project_matchmaking.cfg (and start the servers "
                "with -usercon) and restart it.";
        }
        out << "problem=" << kv_escape(one_line(problem)) << '\n';
        out << "serverCount=" << serverViews_.size() << '\n';
        for (std::size_t index = 0; index < serverViews_.size(); ++index) {
            const ServerView& view = serverViews_[index];
            // 11 Nov 2026: the names of the two teams in the match on this
            // server, by the side each is standing on right now (the newest
            // lobby handed the server, checked against who is on it, as the
            // players' server list does). Empty when that cannot be told.
            std::string nameOnCt;
            std::string nameOnT;
            const Lobby* newest = nullptr;
            for (const auto& entry : lobbiesById_) {
                const Lobby& lobby = *entry.second;
                if (lobby.serverConnect == view.connect &&
                    (lobby.phase == "complete" || lobby.phase == "changing_map") &&
                    (newest == nullptr || lobby.completedAt > newest->completedAt)) {
                    newest = &lobby;
                }
            }
            if (newest != nullptr) {
                for (std::size_t t = 0; t < 2 && nameOnCt.empty() && nameOnT.empty(); ++t) {
                    for (const Player& member : newest->teams[t].players) {
                        int side = 0;
                        for (const ServerPlayerView& seen : view.players) {
                            if (!member.id.empty() && seen.steamId == member.id && (seen.team == 2 || seen.team == 3)) {
                                side = seen.team;
                            }
                        }
                        if (side != 0) {
                            const std::string& mine = newest->teams[t].name;
                            const std::string& theirs = newest->teams[1 - t].name;
                            nameOnCt = side == 3 ? mine : theirs;
                            nameOnT = side == 3 ? theirs : mine;
                            break;
                        }
                    }
                }
            }
            out << "server" << index << '='
                << kv_escape(one_line(view.connect)) << '\t'
                << kv_escape(one_line(view.label)) << '\t'
                << kv_escape(one_line(view.hostname)) << '\t'
                << kv_escape(one_line(view.map)) << '\t'
                << (view.reachable ? 1 : 0) << '\t'
                << kv_escape(one_line(view.error)) << '\t'
                << view.humans << '\t'
                << view.bots << '\t'
                << view.maxPlayers << '\t'
                << (view.scoreKnown ? 1 : 0) << '\t'
                << view.scoreCt << '\t'
                << view.scoreT << '\t'
                << (view.pluginAnswered ? 1 : 0) << '\t'
                << view.players.size() << '\t'
                << kv_escape(one_line(nameOnCt)) << '\t'
                << kv_escape(one_line(nameOnT)) << '\t'
                << view.waitingForHost << '\t'
                << view.notSent << '\n';
            for (std::size_t slot = 0; slot < view.players.size(); ++slot) {
                const ServerPlayerView& player = view.players[slot];
                out << 'p' << index << '_' << slot << '='
                    << kv_escape(one_line(player.steamId)) << '\t'
                    << kv_escape(one_line(player.name)) << '\t'
                    << player.team << '\t'
                    << player.kills << '\t'
                    << player.deaths << '\t'
                    << player.ping << '\t'
                    << (player.statsKnown ? 1 : 0) << '\t'
                    << player.suspicion << '\t'
                    << kv_escape(one_line(player.suspicionReason)) << '\n';
            }
        }
        return out.str();
    }

    if (action == "admin_clear_ban") {
        const auto targetIt = values.find("targetId");
        const std::string targetId = targetIt == values.end() ? std::string() : targetIt->second;
        if (targetId.empty()) {
            return error_response("Missing the player to clear.");
        }
        if (matchOffenses_.erase(targetId) == 0) {
            return error_response("That player has no matchmaking ban.");
        }
        // The whole ladder goes, not just the current rung: an admin lifting a
        // ban we should not have handed out must not leave the player one
        // offence from the next, longer one.
        save_match_bans_locked();
        log("MM: " + playerId + " (admin) cleared the matchmaking ban and offence history for " +
            targetId + ".");
        return "ok=1\n";
    }

    // ---- Map pools (admin Map Pool page, 8 Oct 2026) ---------------------
    //
    // admin_map_pools reads the three pools and the maps each may hold.
    // admin_set_map_pool saves one pool: mode = competitive, league or
    // wingman; maps = the names, comma separated, in the order the ban phase
    // shows them. A lobby already formed keeps the maps it was formed with;
    // the new pool is used from the next match found.
    //
    // Who may do this is checked in host_runtime.cpp before any "admin_"
    // action gets here, the same as the matchmaking ban list.
    if (action == "admin_map_pools") {
        return map_pools_reply_locked();
    }

    if (action == "admin_set_map_pool") {
        const auto modeIt = values.find("mode");
        const std::string mode = modeIt == values.end() ? std::string() : modeIt->second;
        if (mode != "competitive" && mode != "league" && mode != "wingman") {
            return error_response("Unknown map pool.");
        }
        const auto mapsIt = values.find("maps");
        const std::vector<std::string> maps =
            split_pool(mapsIt == values.end() ? std::string() : mapsIt->second);
        std::vector<std::string>& pool =
            mode == "wingman" ? wingmanMapPool_ : (mode == "league" ? leagueMapPool_ : mapPool_);
        const std::string problem = pool_problem(maps, mode == "wingman", pool);
        if (!problem.empty()) {
            return error_response(problem);
        }
        const std::string before = join_pool(pool);
        pool = maps;
        mapPoolsSavedAt_ = now_epoch_seconds();
        mapPoolsSavedBy_ = playerId;
        save_map_pools_locked();
        const char* label = mode == "wingman" ? "Wingman" : (mode == "league" ? "Major match" : "5v5");
        log("MM: " + playerId + " (admin) changed the " + label + " map pool from [" + before + "] to [" +
            join_pool(pool) + "].");
        return map_pools_reply_locked();
    }

    // ---- Balancing (admin Balancing page, 27 Oct 2026) ------------------
    //
    // admin_balancing reads the party settings. admin_set_balancing saves
    // them all at once (every key is sent each time). A party already
    // searching keeps searching; the new limits are checked at the next
    // FIND MATCH. Who may do this is checked in host_runtime.cpp, the same as
    // every other "admin_" action.
    if (action == "admin_balancing") {
        return balancing_reply_locked();
    }

    if (action == "admin_set_balancing") {
        int numbers[9] = {};
        const char* keys[9] = {"maxPartySize", "starSpread", "starParty", "aSpread", "aParty",
                               "bSpread",      "bParty",     "restSpread", "restParty"};
        for (int k = 0; k < 9; ++k) {
            const auto found = values.find(keys[k]);
            if (found == values.end()) {
                return error_response(std::string("Missing the setting ") + keys[k] + ".");
            }
            try {
                numbers[k] = std::stoi(trim(found->second));
            } catch (...) {
                return error_response(std::string("The setting ") + keys[k] + " is not a number.");
            }
            const bool isSpread = std::string(keys[k]).find("Spread") != std::string::npos;
            const int low = isSpread ? 0 : 1;
            const int high = isSpread ? party_rank::kMaxSpread : 5;
            if (numbers[k] < low || numbers[k] > high) {
                return error_response(std::string("The setting ") + keys[k] + " has to be from " +
                                      std::to_string(low) + " to " + std::to_string(high) + ".");
            }
        }
        const auto onIt = values.find("partyRankLimits");
        partyRankLimits_ = onIt == values.end() || trim(onIt->second) != "0";
        maxPartySize_ = numbers[0];
        partyRankSettings_.star = party_rank::Rule{numbers[1], numbers[2]};
        partyRankSettings_.a = party_rank::Rule{numbers[3], numbers[4]};
        partyRankSettings_.b = party_rank::Rule{numbers[5], numbers[6]};
        partyRankSettings_.rest = party_rank::Rule{numbers[7], numbers[8]};
        balancingSavedAt_ = now_epoch_seconds();
        balancingSavedBy_ = playerId;
        save_balancing_locked();
        log("MM: " + playerId + " (admin) saved balancing - parties of up to " + std::to_string(maxPartySize_) +
            ", rank limits " + (partyRankLimits_ ? "on" : "off") + ", spreads Star " + std::to_string(numbers[1]) +
            " A " + std::to_string(numbers[3]) + " B " + std::to_string(numbers[5]) + " C to E " +
            std::to_string(numbers[7]) + ", party sizes Star " + std::to_string(numbers[2]) + " A " +
            std::to_string(numbers[4]) + " B " + std::to_string(numbers[6]) + " C to E " +
            std::to_string(numbers[8]) + ".");
        return balancing_reply_locked();
    }

    // ---- Party actions -------------------------------------------------
    // A party is a pre-made group of friends who matchmake together and are
    // always placed on the same team. Invites are delivered to friends via
    // the "party.state" WebSocket nudge + their 1 Hz party_state poll.
    const auto nameIt = values.find("name");
    const auto hostName = searchNames.find(playerId);
    const bool hostKnowsName = hostName != searchNames.end() && !trim(hostName->second).empty();
    const std::string playerName = sanitize_name(hostKnowsName          ? hostName->second
                                                 : nameIt == values.end() ? std::string()
                                                                          : nameIt->second);

    if (action == "party_state") {
        note_launch_problem_locked(playerId, values);
        return build_party_state_locked(playerId);
    }

    if (action == "lfg_list") {
        return build_lfg_locked(playerId);
    }

    if (action == "lfg_post") {
        const auto modeIt = values.find("mode");
        const std::string mode =
            modeIt != values.end() && modeIt->second == "wingman" && wingmanEnabled_ ? "wingman" : "competitive";
        // Only maps this host actually plays, and at most three: the list is
        // a hint for whoever reads it, not free text anyone can write into.
        const std::vector<std::string>& pool = mode == "wingman" ? wingmanMapPool_ : mapPool_;
        std::string maps;
        int picked = 0;
        if (const auto mapsIt = values.find("maps"); mapsIt != values.end()) {
            std::string item;
            for (const char ch : mapsIt->second + ",") {
                if (ch != ',') {
                    item.push_back(ch);
                    continue;
                }
                const std::string name = trim(item);
                item.clear();
                if (picked < 3 && std::find(pool.begin(), pool.end(), name) != pool.end() &&
                    maps.find(name) == std::string::npos) {
                    maps += (maps.empty() ? "" : ",") + name;
                    ++picked;
                }
            }
        }
        // 7 Oct 2026: read before the lock was taken (lfgTier, above).
        std::string tier = lfgTier;
        std::string name = playerName;
        std::replace(name.begin(), name.end(), '\t', ' ');
        std::replace(tier.begin(), tier.end(), '\t', ' ');
        // 2 Nov 2026: "source=game" is the game's own Looking to Play button
        // (through the launcher). It never says which maps, so a player who
        // already listed maps from the launcher for the same mode keeps them.
        const auto sourceIt = values.find("source");
        const bool fromGame = sourceIt != values.end() && sourceIt->second == "game";
        if (const auto existing = lfg_.find(playerId);
            fromGame && maps.empty() && existing != lfg_.end() && existing->second.mode == mode) {
            maps = existing->second.maps;
        }
        LfgEntry entry{name, tier, maps, mode, now_epoch_seconds()};
        entry.rating = lfgRating;
        entry.fromGame = fromGame;
        lfg_[playerId] = entry;
        log("MM: " + playerId + " is looking for a group (" + mode + (fromGame ? ", from the game" : "") + ").");
        return build_lfg_locked(playerId);
    }

    if (action == "lfg_remove") {
        lfg_.erase(playerId);
        return build_lfg_locked(playerId);
    }

    if (action == "party_create") {
        if (party_for_player_locked(playerId) == nullptr) {
            auto party = std::make_shared<Party>();
            party->partyId =
                "party-" + std::to_string(now_epoch_seconds()) + "-" + std::to_string(++partyCounter_);
            party->leaderId = playerId;
            party->members.push_back(Player{playerId, playerName});
            partiesById_[party->partyId] = party;
            partyIdByPlayer_[playerId] = party->partyId;
            log("MM: party " + party->partyId + " created by " + playerId + ".");
        }
        return build_party_state_locked(playerId);
    }

    if (action == "party_invite") {
        const auto targetIt = values.find("targetId");
        const std::string targetId = targetIt == values.end() ? std::string() : targetIt->second;
        if (targetId.empty()) {
            return error_response("Missing the friend to invite.");
        }
        if (targetId == playerId) {
            return error_response("You cannot invite yourself.");
        }
        // 7 Oct 2026: an id longer than any real one is refused (it was kept
        // whatever its length).
        if (targetId.size() > kMaxPlayerIdLength) {
            return error_response("That player could not be found.");
        }
        // Auto-create a party for the inviter so the client can invite in one
        // step without a separate "create party" call.
        Party* party = party_for_player_locked(playerId);
        if (party == nullptr) {
            auto created = std::make_shared<Party>();
            created->partyId =
                "party-" + std::to_string(now_epoch_seconds()) + "-" + std::to_string(++partyCounter_);
            created->leaderId = playerId;
            created->members.push_back(Player{playerId, playerName});
            partiesById_[created->partyId] = created;
            partyIdByPlayer_[playerId] = created->partyId;
            party = created.get();
            log("MM: party " + created->partyId + " created by " + playerId + " (via invite).");
        }
        if (static_cast<int>(party->members.size()) >= 5) {
            return error_response("Your party is already full (5 max).");
        }
        if (std::any_of(party->members.begin(), party->members.end(),
                        [&](const Player& p) { return p.id == targetId; })) {
            return error_response("They are already in your party.");
        }
        if (party_for_player_locked(targetId) != nullptr) {
            return error_response("That player is already in a party.");
        }
        const auto targetNameIt = values.find("targetName");
        const std::string targetName =
            sanitize_name(targetNameIt == values.end() ? std::string() : targetNameIt->second);
        // Only so many invitations may be waiting at once (7 Oct 2026), counted
        // for each member since 29 Dec 2026, when every member may invite.
        if (!party_invites::add(party->invites, targetId, targetName, playerId, party->leaderId == playerId,
                                now_epoch_seconds())) {
            return error_response("You have too many invitations waiting. Wait for one to be answered or to run out.");
        }
        log("MM: " + playerId + " invited " + targetId + " to party " + party->partyId + ".");
        emit_party_nudge();
        return build_party_state_locked(playerId);
    }

    if (action == "party_accept") {
        const auto partyIt = values.find("partyId");
        const std::string partyId = partyIt == values.end() ? std::string() : partyIt->second;
        const auto found = partiesById_.find(partyId);
        if (found == partiesById_.end()) {
            return error_response("That party no longer exists.");
        }
        Party& party = *found->second;
        auto invite = std::find_if(party.invites.begin(), party.invites.end(),
                                   [&](const PartyInvite& i) { return i.targetId == playerId; });
        if (invite == party.invites.end()) {
            return error_response("You have no invitation to that party.");
        }
        if (party_for_player_locked(playerId) != nullptr) {
            return error_response("Leave your current party first.");
        }
        if (static_cast<int>(party.members.size()) >= 5) {
            party.invites.erase(invite);
            return error_response("That party is now full.");
        }
        party.members.push_back(Player{playerId, playerName});
        partyIdByPlayer_[playerId] = partyId;
        party.invites.erase(invite);
        // They may have been searching solo when the invite landed. That solo
        // group must go: the party's own search enqueues them again as part of
        // the roster, and two queue entries for one player let the packer put
        // them on both teams of the same lobby.
        dequeue_players_locked({playerId});
        // The party roster just changed, so a group queued by the leader before
        // this join is the wrong size - re-queue deliberately.
        if (party.searching) {
            std::vector<std::string> memberIds;
            memberIds.reserve(party.members.size());
            for (const Player& member : party.members) {
                memberIds.push_back(member.id);
            }
            dequeue_players_locked(memberIds);
            party.searching = false;
        }
        // A player can only be in one party, so drop every other pending
        // invitation addressed to them.
        for (auto& [id, other] : partiesById_) {
            (void)id;
            other->invites.erase(
                std::remove_if(other->invites.begin(), other->invites.end(),
                               [&](const PartyInvite& i) { return i.targetId == playerId; }),
                other->invites.end());
        }
        log("MM: " + playerId + " joined party " + partyId + ".");
        emit_party_nudge();
        return build_party_state_locked(playerId);
    }

    if (action == "party_decline") {
        const auto partyIt = values.find("partyId");
        const std::string partyId = partyIt == values.end() ? std::string() : partyIt->second;
        const auto found = partiesById_.find(partyId);
        if (found != partiesById_.end()) {
            Party& party = *found->second;
            party.invites.erase(
                std::remove_if(party.invites.begin(), party.invites.end(),
                               [&](const PartyInvite& i) { return i.targetId == playerId; }),
                party.invites.end());
            emit_party_nudge();
        }
        return build_party_state_locked(playerId);
    }

    if (action == "party_leave") {
        leave_party_locked(playerId);
        emit_party_nudge();
        return build_party_state_locked(playerId);
    }

    if (action == "party_kick") {
        const auto targetIt = values.find("targetId");
        const std::string targetId = targetIt == values.end() ? std::string() : targetIt->second;
        Party* party = party_for_player_locked(playerId);
        if (party == nullptr || party->leaderId != playerId) {
            return error_response("Only the party leader can remove players.");
        }
        if (targetId.empty() || targetId == playerId) {
            return error_response("Use Leave Party to exit your own party.");
        }
        // 7 Oct 2026: only somebody who is in THIS leader's party is removed.
        // leave_party_locked takes the player out of whichever party they are
        // in, so the leader of any party (even a party of one) could remove
        // any player from somebody else's party by sending their id.
        if (std::any_of(party->members.begin(), party->members.end(),
                        [&](const Player& p) { return p.id == targetId; })) {
            leave_party_locked(targetId);
        }
        emit_party_nudge();
        return build_party_state_locked(playerId);
    }

    if (action == "search") {
        // A player serving a match ban cannot queue, and a banned party member
        // blocks the whole group (a party queues as one).
        std::string banMessage;
        if (is_match_banned_locked(playerId, banMessage)) {
            return error_response(banMessage);
        }
        // 18 Nov 2026: a search started from the "come and play" pop-up
        // (nudge=1). Only counted when this player has not searched for 25
        // minutes, which the pop-up itself needs 30 for. A party leader's
        // pop-up counts for the leader alone.
        {
            const long long searchedAt = now_epoch_seconds();
            const auto previous = lastSearchAt_.find(playerId);
            const bool quiet = previous == lastSearchAt_.end() || searchedAt - previous->second >= 25 * 60;
            const auto nudgeLine = values.find("nudge");
            if (nudgeLine != values.end() && nudgeLine->second == "1" && quiet) {
                nudgeSearchAt_[playerId] = searchedAt;
            }
            lastSearchAt_[playerId] = searchedAt;
            if (lastSearchAt_.size() > 20000) {
                for (auto it = lastSearchAt_.begin(); it != lastSearchAt_.end();) {
                    it = searchedAt - it->second > 86400 ? lastSearchAt_.erase(it) : std::next(it);
                }
            }
        }
        if (Party* party = party_for_player_locked(playerId)) {
            for (const Player& member : party->members) {
                std::string memberBan;
                if (member.id != playerId && is_match_banned_locked(member.id, memberBan)) {
                    return error_response(member.name + " cannot queue: " + memberBan);
                }
            }
        }
        Lobby* existing = lobby_for_player_locked(playerId);
        if (existing != nullptr) {
            // Finished lobbies now stick around for hours so a crashed player
            // can still reconnect, which means FIND MATCH has to be able to
            // walk away from one: release the seat when the connect window has
            // passed and the player is demonstrably not on the server. While
            // they ARE playing (or still inside the window) this resumes, so a
            // relaunch mid-match still lands back on the match page.
            const long long now = now_epoch_seconds();
            const bool probeFresh = presencePollAt_ != 0 && now - presencePollAt_ <= kPresenceFreshSeconds;
            const bool onServer = probeFresh && connectedSteamIds_.count(playerId) != 0;
            const long long sinceCompleted = existing->completedAt == 0 ? 0 : now - existing->completedAt;
            // MM-1: past the CONNECT WINDOW is enough when the lobby's own
            // server answered the sweep and this player is not on it -- the
            // 15-minute floor kept a player whose match never started from
            // searching again for a quarter of an hour. Without that proof the
            // floor still applies.
            const std::string rconTarget = existing->serverRcon.empty() ? existing->serverConnect : existing->serverRcon;
            const bool serverAnswered = probeFresh && !rconTarget.empty() &&
                                        presencePolledAddresses_.count(rconTarget) != 0;
            const bool finishedAndAway = existing->phase == "complete" && !onServer &&
                                         existing->completedAt != 0 &&
                                         (sinceCompleted > kCompleteMinRetentionSeconds ||
                                          (serverAnswered && sinceCompleted > kCompleteConnectWindowSeconds));
            if (existing->phase != "failed" && !finishedAndAway) {
                // Refresh / relaunch mid-match: resume instead of re-queueing.
                return build_state_locked(playerId);
            }
            // Failed match (server request timed out), or a finished one the
            // player has walked away from: release the seat so they can search
            // again right away.
            log("MM: " + playerId + " left lobby " + existing->lobbyId + " (phase " + existing->phase +
                ") to search for a new match.");
            const std::string leftLobbyId = existing->lobbyId;
            lobbyIdByPlayer_.erase(playerId);
            // Last one out closes a finished record (MM-1); a failed one keeps
            // its own 5-minute clock. `existing` is dangling after this.
            if (existing->phase == "complete" && seats_in_lobby_locked(leftLobbyId) == 0) {
                existing->endReason = "everyone_left";
                end_match_locked(*existing, "everyone left the match", existing->lastPresenceAt != 0);
            }
            existing = nullptr;
        }

        // Nobody searches while they, or somebody in their party, is in an
        // honour duel (22 Dec 2026): not for a normal match, the League or the Major.
        {
            const std::string refusal = duel_refusal_locked(playerId);
            if (!refusal.empty()) {
                return error_response(refusal);
            }
        }

        // Nor while somebody else in the party has a game that cannot start.
        {
            const std::string refusal = party_launch_refusal_locked(playerId);
            if (!refusal.empty()) {
                return error_response(refusal);
            }
        }

        // A player in a party matchmakes as a group: only the leader can start
        // the search, and the whole roster is enqueued together so it lands on
        // one team. A player with no party queues solo (a group of one).
        Party* party = party_for_player_locked(playerId);
        std::vector<Player> groupPlayers;
        std::string groupPartyId;
        // The mode this search is for. Anything but "wingman" is the normal
        // 5v5; a team search is always the 5v5 team queue.
        const auto modeLine = values.find("mode");
        const bool teamSearchRequested = values.count("teamId") != 0 && !values.find("teamId")->second.empty();
        const std::string searchMode =
            (!teamSearchRequested && modeLine != values.end() && modeLine->second == "wingman") ? "wingman" : "competitive";
        if (searchMode == "wingman" && !wingmanEnabled_) {
            return error_response("Wingman is switched off right now.");
        }
        if (party != nullptr) {
            if (party->leaderId != playerId) {
                return error_response("Only the party leader can start matchmaking.");
            }
            if (searchMode == "wingman" && party->members.size() > 2) {
                return error_response("Wingman is two against two, so parties of up to 2 can play it.");
            }
            if (static_cast<int>(party->members.size()) > needed_ / 2) {
                return error_response("Your party is too large for this game mode.");
            }
            // The ordinary queue takes parties of up to maxPartySize_ (3):
            // a 4- or 5-stack in the normal queue is a team in everything
            // but name. A real team queues through the team queue (team=1,
            // validated by the host wrapper), which needs exactly five.
            const auto teamIdLine = values.find("teamId");
            const bool teamSearch = teamIdLine != values.end() && !teamIdLine->second.empty();
            if (!teamSearch && static_cast<int>(party->members.size()) > maxPartySize_) {
                if (maxPartySize_ <= 1) {
                    return error_response("Only solo searches are open in the 5v5 queue right now. "
                                          "A team's five queue for an open Major match with Major match "
                                          "(League in an older launcher).");
                }
                return error_response("Parties of up to " + std::to_string(maxPartySize_) +
                                      " can search together. A team's five queue for an open Major match with Major "
                                      "match (League in an older launcher).");
            }
            groupPartyId = party->partyId;
            groupPlayers = party->members;
            party->searching = true;
        } else {
            Player player;
            player.id = playerId;
            const auto nameIt = values.find("name");
            player.name = sanitize_name(nameIt == values.end() ? std::string() : nameIt->second);
            groupPlayers.push_back(player);
        }

        // One entry per player, always. The old check only looked for the
        // ACTING player, so a leader queuing a party whose member was already
        // searching solo left that member in the queue twice - and the
        // first-fit packer below happily dealt the two entries onto opposite
        // teams, which is how one player ended up on both.
        {
            std::vector<Player> unique;
            std::unordered_set<std::string> seen;
            unique.reserve(groupPlayers.size());
            for (const Player& member : groupPlayers) {
                if (member.id.empty() || !seen.insert(member.id).second) {
                    continue;
                }
                unique.push_back(member);
            }
            groupPlayers = std::move(unique);
        }
        // 8 Oct 2026: every searcher carries the name the HOST has for them,
        // not the one their launcher sent. The game server forces whatever
        // name is in the match config, and that used to be the name each
        // launcher reported - or, in a party, the name a member had when they
        // joined it. A player who renamed in the launcher could be shown by
        // the new name on Discord (the bot reads the host) and still be forced
        // to the old one in game ("cutie" on Discord, "tobi" in the match).
        // The party's own list is brought up to date too, so the party panel
        // and the next search agree. A failed read keeps the name as it was.
        for (Player& member : groupPlayers) {
            const auto known = searchNames.find(member.id);
            if (known == searchNames.end() || trim(known->second).empty()) {
                continue;
            }
            member.name = sanitize_name(known->second);
            if (party != nullptr) {
                for (Player& partyMember : party->members) {
                    if (partyMember.id == member.id) {
                        partyMember.name = member.name;
                    }
                }
            }
        }
        if (groupPlayers.empty()) {
            return error_response("Nobody to queue.");
        }
        // 25 Oct 2026: party rank limits, Overwatch 2 style -- the better the
        // party's top player, the closer in rank everyone has to be, and a
        // Star player may only duo (party_rank_rules.hpp has the table).
        // Ordinary 5v5 and Wingman only; League teams are exempt.
        // Switched off with party_rank_limits=0 in the matchmaking cfg.
        if (party != nullptr && !teamSearchRequested && partyRankLimits_ && groupPlayers.size() > 1) {
            std::vector<party_rank::Member> ranked;
            ranked.reserve(groupPlayers.size());
            for (const Player& member : groupPlayers) {
                party_rank::Member entry;
                entry.name = member.name;
                const auto rating = searchRatings.find(member.id);
                entry.known = rating != searchRatings.end();
                entry.rating = entry.known ? rating->second : 0;
                ranked.push_back(entry);
            }
            const party_rank::Result rankCheck = party_rank::check(ranked, partyRankSettings_);
            if (!rankCheck.ok) {
                party->searching = false;
                log("MM: party " + party->partyId + " refused at search (" + searchMode + "): " + rankCheck.message);
                return error_response(rankCheck.message);
            }
        }

        const bool alreadyQueued = std::any_of(queue_.begin(), queue_.end(), [&](const QueueGroup& g) {
            return std::any_of(g.players.begin(), g.players.end(),
                               [&](const Player& p) { return p.id == playerId; });
        });
        if (!alreadyQueued) {
            // Supersede any group that already holds one of these players
            // (a member who queued solo before joining the party).
            std::vector<std::string> memberIds;
            memberIds.reserve(groupPlayers.size());
            for (const Player& member : groupPlayers) {
                memberIds.push_back(member.id);
            }
            dequeue_players_locked(memberIds);

            // Each player's rating, read once now so forming a match never
            // has to wait on the database. Only used to balance the teams.
            //
            // 7 Oct 2026: the reads themselves were made before the lock was
            // taken (searchRatings and searchMatches, above); here they are
            // only copied in. A member who joined the party in the instant
            // between the two has no figure and is treated as unknown: the
            // starting rating for balance, and not a newcomer.
            {
                if (ratingByPlayer_.size() > 20000) {
                    ratingByPlayer_.clear();
                }
                if (matchesByPlayer_.size() > 20000) {
                    matchesByPlayer_.clear();
                }
                if (roleByPlayer_.size() > 20000) {
                    roleByPlayer_.clear();
                }
                for (const Player& member : groupPlayers) {
                    const auto role = searchRoles.find(member.id);
                    if (role != searchRoles.end() && !role->second.empty()) {
                        roleByPlayer_[member.id] = role->second;
                    } else {
                        roleByPlayer_.erase(member.id);
                    }
                    const auto rating = searchRatings.find(member.id);
                    if (rating != searchRatings.end()) {
                        ratingByPlayer_[member.id] = rating->second;
                    } else {
                        ratingByPlayer_.erase(member.id);
                    }
                    // And how many matches each has played, for the newcomer rule.
                    const auto played = searchMatches.find(member.id);
                    if (played != searchMatches.end()) {
                        matchesByPlayer_[member.id] = played->second;
                    } else {
                        matchesByPlayer_.erase(member.id);
                    }
                }
            }
            QueueGroup group;
            group.partyId = groupPartyId;
            group.mode = searchMode;
            group.players = groupPlayers;
            group.queuedAt = now_epoch_seconds();
            group.lastConfirmedAt = group.queuedAt;  // restart the anti-AFK clock
            // Team mode. These lines are written by the host's own search
            // wrapper (host_runtime.cpp) after TeamService checked the party
            // against the roster; a launcher cannot make itself a team by
            // sending them, because the wrapper strips and re-derives them.
            {
                const auto teamIt = values.find("teamId");
                if (teamIt != values.end() && !teamIt->second.empty()) {
                    if (static_cast<int>(groupPlayers.size()) != needed_ / 2) {
                        return error_response("A team queues with exactly " + std::to_string(needed_ / 2) + " players.");
                    }
                    group.teamId = teamIt->second;
                    const auto nameIt = values.find("teamName");
                    const auto tagIt = values.find("teamTag");
                    const auto logoIt = values.find("teamLogo");
                    const auto pointsIt = values.find("teamPoints");
                    const auto challengeIt = values.find("challengeTeamId");
                    const auto startIt = values.find("winStart");
                    const auto stepIt = values.find("winStep");
                    const auto intervalIt = values.find("winInterval");
                    group.teamName = sanitize_name(nameIt == values.end() ? std::string("Team") : nameIt->second);
                    group.teamTag = tagIt == values.end() ? std::string() : tagIt->second;
                    group.teamLogo = logoIt != values.end() && logoIt->second == "1";
                    group.teamPoints = pointsIt == values.end() ? 0 : std::strtoll(pointsIt->second.c_str(), nullptr, 10);
                    group.challengeTeamId = challengeIt == values.end() ? std::string() : challengeIt->second;
                    if (startIt != values.end()) group.windowStart = std::strtoll(startIt->second.c_str(), nullptr, 10);
                    if (stepIt != values.end()) group.windowStep = std::strtoll(stepIt->second.c_str(), nullptr, 10);
                    if (intervalIt != values.end()) group.windowInterval = std::strtoll(intervalIt->second.c_str(), nullptr, 10);
                    // The Major (10 Nov 2026).
                    const auto majorIt = values.find("majorKey");
                    if (majorIt != values.end() && !majorIt->second.empty()) {
                        const auto bestOfIt = values.find("majorBestOf");
                        const auto seedIt = values.find("majorSeed");
                        group.majorKey = majorIt->second;
                        group.majorBestOf = bestOfIt == values.end() ? 1 : std::atoi(bestOfIt->second.c_str());
                        group.majorSeed = seedIt == values.end() ? 0 : std::atoi(seedIt->second.c_str());
                    }
                }
            }
            // A member owed a priority place (their last lobby was cancelled
            // while they were in a game, so the automatic requeue was
            // withheld) takes the group to the front. Consumed here, and
            // expired entries are dropped on the way past.
            bool priority = false;
            for (const Player& member : groupPlayers) {
                const auto owed = priorityUntilByPlayer_.find(member.id);
                if (owed == priorityUntilByPlayer_.end()) {
                    continue;
                }
                priority = priority || owed->second >= group.queuedAt;
                priorityUntilByPlayer_.erase(owed);
            }
            if (priority) {
                queue_.insert(queue_.begin(), group);
            } else {
                queue_.push_back(group);
            }
            int totalQueued = 0;
            for (const QueueGroup& g : queue_) {
                totalQueued += static_cast<int>(g.players.size());
            }
            log("MM: " + groupPlayers.front().name + " (" + playerId + ") queued a group of " +
                std::to_string(groupPlayers.size()) + " (" + std::to_string(totalQueued) + "/" +
                std::to_string(needed_) + ")" + (priority ? " at the front - priority owed." : "."));
            emit_state_nudge("", "searching");
            while (try_form_lobby_locked()) {
                // Keep forming while enough grouped players are waiting.
            }
        }
        return build_state_locked(playerId);
    }

    // "stop_search" (28 Dec 2026) is a launcher ending its player's search by
    // itself (search_steps.hpp). It only ever leaves the queue: a ready check or
    // a match found in the same moment is left alone.
    if (action == "cancel" || action == "stop_search") {
        // 6 Dec 2026: pressing Cancel while waiting to be put back in the
        // queue after a failed match start means "do not search for me".
        if (pendingRequeues_.erase(playerId) != 0) {
            log("MM: " + playerId + " cancelled their automatic search again.");
        }
        const auto queued = std::find_if(queue_.begin(), queue_.end(), [&](const QueueGroup& g) {
            return std::any_of(g.players.begin(), g.players.end(),
                               [&](const Player& p) { return p.id == playerId; });
        });
        if (queued != queue_.end()) {
            if (!queued->partyId.empty()) {
                const auto party = partiesById_.find(queued->partyId);
                if (party != partiesById_.end()) {
                    party->second->searching = false;
                }
            }
            log("MM: " + playerId + " cancelled a queued group.");
            for (const Player& player : queued->players) {
                searchEndHint_[player.id] = "cancelled";
            }
            queue_.erase(queued);
            emit_state_nudge("", "searching");
            return build_state_locked(playerId);
        }
        if (action == "stop_search") {
            return build_state_locked(playerId);
        }
        Lobby* lobby = lobby_for_player_locked(playerId);
        if (lobby != nullptr) {
            // The match is live once the veto handed the roster to a server:
            // one player walking out is the server's problem to end, not a
            // reason to drag the other nine out of the game they are playing.
            if (!lobby_is_abandonable(*lobby)) {
                // 18 Nov 2026: leaving the CONNECT screen without ever
                // reaching the server is not joining the game. The offence is
                // given now, with its message, and the lobby remembers it so
                // the server's match_start_failed does not give a second one.
                if (leaving_is_no_show_locked(*lobby, playerId)) {
                    std::string leaverName;
                    for (const Team& team : lobby->teams) {
                        for (const Player& player : team.players) {
                            if (player.id == playerId) {
                                leaverName = player.name;
                            }
                        }
                    }
                    // 6 Dec 2026: worked out before the seat goes (the
                    // release can end the lobby record).
                    const int ratingCost = leave_rating_cost_locked(*lobby, playerId);
                    const std::string leftLobbyId = lobby->lobbyId;
                    const std::string leftMode = lobby->mode;
                    lobby->noShowPenalised.insert(playerId);
                    const auto failed = lobby->gameFailed.find(playerId);
                    const std::string gameFailed = failed == lobby->gameFailed.end() ? std::string() : failed->second;
                    Lobby& left = *lobby;
                    release_seat_locked(left, playerId, "you left the match");
                    // After the release, so the ban message wins over its line.
                    settle_no_show_locked(leftLobbyId, leftMode, playerId, leaverName, gameFailed, ratingCost);
                    return build_state_locked(playerId);
                }
                release_seat_locked(*lobby, playerId, "you left the match");
                return build_state_locked(playerId);
            }
            // Before the handoff, a player leaving breaks the 5v5, so the
            // lobby ends. Everyone still present is put back in the queue with
            // priority, because their game was cancelled through no fault of
            // their own.
            const bool duringVeto = lobby->phase == "veto";
            std::string leaverName;
            if (duringVeto) {
                for (const Team& team : lobby->teams) {
                    for (const Player& player : team.players) {
                        if (player.id == playerId) {
                            leaverName = player.name;
                        }
                    }
                }
            }
            // 18 Nov 2026: leaving once the map ban is over, while the server
            // switches to the map, is not joining the game.
            const bool duringMapChange = leaving_is_no_show_locked(*lobby, playerId);
            if (duringMapChange && leaverName.empty()) {
                for (const Team& team : lobby->teams) {
                    for (const Player& player : team.players) {
                        if (player.id == playerId) {
                            leaverName = player.name;
                        }
                    }
                }
            }
            const std::string reason = "a player left before the match started";
            log("MM: " + playerId + " left lobby " + lobby->lobbyId + " (phase " + lobby->phase + ").");
            // 6 Dec 2026: before the cancel, which erases the lobby.
            const int ratingCost = leave_rating_cost_locked(*lobby, playerId);
            const std::string leftLobbyId = lobby->lobbyId;
            const std::string leftMode = lobby->mode;
            const auto failed = lobby->gameFailed.find(playerId);
            const std::string gameFailed = failed == lobby->gameFailed.end() ? std::string() : failed->second;
            lobby->endReason = "player_left";
            cancel_lobby_and_requeue_locked(*lobby, playerId, reason);
            // Leaving during the map ban phase is a tracked offence; recorded
            // after the cancel so its message overrides the neutral line.
            if (duringVeto) {
                record_match_offense_locked(playerId, leaverName, OffenseKind::LeaveVeto);
            } else if (duringMapChange) {
                settle_no_show_locked(leftLobbyId, leftMode, playerId, leaverName, gameFailed, ratingCost);
                return build_state_locked(playerId);
            }
            charge_leave_rating_locked(leftLobbyId, playerId, ratingCost, leftMode);
        }
        return build_state_locked(playerId);
    }

    if (action == "accept" || action == "decline") {
        Lobby* lobby = lobby_for_player_locked(playerId);
        if (lobby == nullptr) {
            return error_response("There is no match to accept.");
        }
        if (lobby->phase != "ready_check") {
            // Accepting a prompt the last player already closed is not an
            // error - the state that comes back IS the answer, and the popup
            // closes on it. Declining one that has started is, because the
            // player is asking for something that can no longer happen.
            return action == "accept" ? build_state_locked(playerId)
                                      : error_response("This match has already started.");
        }
        if (action == "decline") {
            lobby->accepted.erase(playerId);
            log("MM: " + playerId + " declined the match in lobby " + lobby->lobbyId + ".");
            std::string declinerName;
            for (const Team& team : lobby->teams) {
                for (const Player& player : team.players) {
                    if (player.id == playerId) {
                        declinerName = player.name;
                    }
                }
            }
            // The decliner AND everyone still silent lose their seat; the
            // players who accepted go straight back in the queue. See
            // cancel_lobby_and_requeue_locked. `lobby` is dangling after this.
            // The Weekly Cup and the Major (10 Nov 2026) cost no matchmaking penalty.
            const bool cupLobby = lobby->cup || lobby->major;
            lobby->endReason = "declined";
            cancel_lobby_and_requeue_locked(*lobby, playerId, "a player declined the match");
            // Declining is the offence the penalty ladder tracks; recorded
            // after the cancel so its message overrides the neutral line the
            // cancel wrote for this player. Not for a Weekly Cup match.
            if (!cupLobby) {
                record_match_offense_locked(playerId, declinerName, OffenseKind::NotAccept);
            }
            return build_state_locked(playerId);
        }
        // A cup match called while they are in an honour duel (22 Dec 2026).
        if (dueling_locked(playerId)) {
            return error_response("You are in an honour duel. Ready up when it's over.");
        }
        if (lobby->accepted.insert(playerId).second) {
            log("MM: " + playerId + " accepted the match in lobby " + lobby->lobbyId + " (" +
                std::to_string(lobby->accepted.size()) + "/" + std::to_string(roster_size(*lobby)) + ").");
            // Everyone looking at the prompt needs the new count, not just the
            // player who pressed the button.
            emit_state_nudge(lobby->lobbyId, lobby->phase);
        }
        if (static_cast<int>(lobby->accepted.size()) >= roster_size(*lobby)) {
            begin_veto_locked(*lobby);
        }
        return build_state_locked(playerId);
    }

    if (action == "ban") {
        Lobby* lobby = lobby_for_player_locked(playerId);
        if (lobby == nullptr) {
            return error_response("You are not in a lobby.");
        }
        if (lobby->phase != "veto") {
            return error_response("The ban phase is complete.");
        }
        const int team = turn_team(*lobby);
        if (lobby->teams[static_cast<std::size_t>(team)].captainId != playerId) {
            const bool onTurnTeam = std::any_of(
                lobby->teams[static_cast<std::size_t>(team)].players.begin(),
                lobby->teams[static_cast<std::size_t>(team)].players.end(),
                [&](const Player& p) { return p.id == playerId; });
            return error_response(onTurnTeam ? "Only your captain can ban maps."
                                             : "It is the other team's turn to ban.");
        }
        const auto mapIt = values.find("map");
        const std::string mapName = mapIt == values.end() ? std::string() : mapIt->second;
        int mapIndex = -1;
        for (std::size_t i = 0; i < lobby->maps.size(); ++i) {
            if (lobby->maps[i] == mapName) {
                mapIndex = static_cast<int>(i);
            }
        }
        if (mapIndex < 0) {
            return error_response("Unknown map.");
        }
        if (std::find(lobby->banOrder.begin(), lobby->banOrder.end(), mapIndex) != lobby->banOrder.end()) {
            return error_response(mapName + " is already banned.");
        }
        apply_ban_locked(*lobby, mapIndex, false);
        return build_state_locked(playerId);
    }

    // Team chat. Only your own team ever receives what you write: the line
    // goes into your team's list, and build_state_locked sends each player
    // their own team's list and nothing else.
    if (action == "team_chat") {
        Lobby* lobby = lobby_for_player_locked(playerId);
        if (lobby == nullptr) {
            return error_response("You are not in a match.");
        }
        if (lobby->phase != "veto" && lobby->phase != "changing_map" && lobby->phase != "complete") {
            return error_response("Team chat opens when the map veto starts.");
        }
        int side = -1;
        std::string senderName;
        for (int t = 0; t < 2 && side < 0; ++t) {
            for (const Player& player : lobby->teams[static_cast<std::size_t>(t)].players) {
                if (player.id == playerId) {
                    side = t;
                    senderName = player.name;
                    break;
                }
            }
        }
        if (side < 0) {
            return error_response("You are not on a team in this match.");
        }
        const auto textIt = values.find("text");
        const std::string text = clean_team_chat_text(textIt == values.end() ? std::string() : textIt->second);
        if (text.empty()) {
            return error_response("Type a message first.");
        }

        // Flood limit: a short gap between messages, and a cap per ten
        // seconds. The veto lasts minutes; nobody needs more than this.
        const long long nowMs = steady_now_ms();
        std::vector<long long>& sent = lobby->teamChatSentMs[playerId];
        sent.erase(std::remove_if(sent.begin(), sent.end(),
                                  [nowMs](long long at) { return nowMs - at > kTeamChatBurstWindowMs; }),
                   sent.end());
        if ((!sent.empty() && nowMs - sent.back() < kTeamChatMinGapMs) || sent.size() >= kTeamChatBurst) {
            return error_response("You are sending messages too quickly. Wait a moment.");
        }
        sent.push_back(nowMs);

        const std::size_t index = static_cast<std::size_t>(side);
        Lobby::TeamChatLine line;
        line.seq = ++lobby->teamChatSeq[index];
        line.at = now_epoch_seconds();
        line.senderId = playerId;
        line.senderName = senderName;
        line.text = text;
        std::vector<Lobby::TeamChatLine>& chat = lobby->teamChat[index];
        chat.push_back(std::move(line));
        if (chat.size() > kTeamChatMaxLines) {
            chat.erase(chat.begin(), chat.begin() + static_cast<std::ptrdiff_t>(chat.size() - kTeamChatMaxLines));
        }
        // Kept in the host log so a moderator can check a complaint later.
        log("MM: team chat, lobby " + lobby->lobbyId + " team " + std::to_string(side + 1) + ", " +
            senderName + " (" + playerId + "): " + text);
        // And kept for abusive chat reports (9 Dec 2026, report_chat.hpp).
        // Written on a worker, so this never waits on the database.
        ChatRecorder chatRecorder;
        {
            std::lock_guard<std::mutex> callbackLock(callbackMutex_);
            chatRecorder = chatRecorder_;
        }
        if (chatRecorder) {
            try {
                spawn_worker("mm-chat-record", [this, chatRecorder, lobbyId = lobby->lobbyId, playerId, senderName, text]() {
                                         chatRecorder(lobbyId, playerId, senderName, text);
                                     });
            } catch (const std::exception& exception) {
                log(std::string("MM: a team chat line was not kept for reports: ") + exception.what());
            }
        }
        // Wakes every launcher's poll now rather than on its next second.
        emit_state_nudge(lobby->lobbyId, lobby->phase);
        return build_state_locked(playerId);
    }

    if (action == "side") {
        return error_response("Side selection is disabled - starting sides are decided by the knife round.");
    }

    return error_response("Unknown matchmaking action.");
}

}  // namespace cs
