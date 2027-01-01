// ---------------------------------------------------------------------------
// Matches that never start (23 Dec 2026): the reason, who was really there,
// letting off a first crash, and banned players taken out before the match.
// The rules themselves are in match_start_rules.hpp.
// ---------------------------------------------------------------------------

#include "matchmaking_service_internal.hpp"

namespace cs {

namespace {

// A launcher that said it cannot start the game counts for this long after it
// last said so; it repeats it with every request while it is true.
constexpr long long kLaunchProblemSeconds = 60;
// While somebody is still missing from a match, look at the servers this often
// (the usual sweep is every 30 seconds).
constexpr long long kConnectWindowSweepSeconds = 15;

}  // namespace

void MatchmakingService::note_lobby_end_locked(const Lobby& lobby, const std::string& outcome)
{
    // 24 Dec 2026: a normal 5v5 lobby that was never played, for the league
    // (the same lobbies the roster recorder is told about).
    if (outcome != "played" && lobby.mode == "competitive" && lobby.teamIds[0].empty() && !lobby.cup &&
        !lobby.major) {
        LobbyEndRecorder recorder;
        {
            std::lock_guard<std::mutex> callbackLock(callbackMutex_);
            recorder = lobbyEndRecorder_;
        }
        if (recorder) {
            recorder(lobby.lobbyId, outcome);
        }
    }
    if (!statsSink_ || pendingLobbyEnds_.size() > 5000) {
        return;
    }
    StatsLobbyEnd end;
    end.lobbyId = lobby.lobbyId;
    end.mode = lobby_mode(lobby);
    end.phase = lobby.phase;
    end.outcome = outcome;
    end.reason = !lobby.endReason.empty() ? lobby.endReason
                 : outcome == "played" || outcome == "no_server" ? outcome : std::string("other");
    end.players = roster_size(lobby);
    end.accepted = static_cast<int>(lobby.accepted.size());
    end.server = lobby.serverCount;
    pendingLobbyEnds_.push_back(std::move(end));
}

int MatchmakingService::there_now_locked(const Lobby& lobby, const std::string& playerId) const
{
    // Already in another match: whatever server they are on is not this one's.
    const auto seat = lobbyIdByPlayer_.find(playerId);
    if (seat == lobbyIdByPlayer_.end() || seat->second != lobby.lobbyId) {
        return 0;
    }
    const std::string rconTarget = lobby.serverRcon.empty() ? lobby.serverConnect : lobby.serverRcon;
    const bool answered = presencePollAt_ != 0 && now_epoch_seconds() - presencePollAt_ <= kPresenceFreshSeconds &&
                          !rconTarget.empty() && presencePolledAddresses_.count(rconTarget) != 0;
    if (!answered) {
        return -1;
    }
    return inGameSteamIds_.count(playerId) != 0 ? 1 : 0;
}

// Sees who really is on the server.
void MatchmakingService::track_in_game_locked(long long now)
{
    if (presencePollAt_ == 0 || now - presencePollAt_ > kPresenceFreshSeconds) {
        return;
    }
    bool someoneMissing = false;
    for (auto& [lobbyId, lobby] : lobbiesById_) {
        if (!lobby || lobby->phase != "complete" || presenceSnapshotStartedAt_ < lobby->completedAt) {
            continue;
        }
        for (const Team& team : lobby->teams) {
            for (const Player& player : team.players) {
                if (there_now_locked(*lobby, player.id) == 1) {
                    lobby->inGameAt.emplace(player.id, presencePollAt_);
                }
            }
        }
        if (now - lobby->completedAt <= kCompleteConnectWindowSeconds &&
            static_cast<int>(lobby->inGameAt.size()) < roster_size(*lobby)) {
            someoneMissing = true;
        }
    }
    if (someoneMissing && now - presencePollAt_ >= kConnectWindowSweepSeconds) {
        start_presence_probe_locked();
    }
}

// ---- let off once for a crash or a failed launch --------------------------------

// A player's game did not start: notes it, so they are not punished.
bool MatchmakingService::note_game_failed_locked(const std::string& playerId, const std::string& lobbyId,
                                                 const std::string& kind)
{
    if (kind != "crash" && kind != "launch_failed") {
        return false;
    }
    Lobby* lobby = lobby_for_player_locked(playerId);
    if (lobby == nullptr || lobby->lobbyId != lobbyId) {
        return let_off_afterwards_locked(playerId, lobbyId, kind);
    }
    // From the map ban on: the launcher opens the game that early.
    if (lobby->phase == "ready_check" || lobby->connectedPlayers.count(playerId) != 0) {
        return false;  // they had already got in
    }
    // Once a crash, always a crash: closing the game normally afterwards, or a
    // failed start, does not change what happened.
    std::string& noted = lobby->gameFailed[playerId];
    if (noted != "crash") {
        noted = kind;
    }
    log("MM: " + playerId + " in lobby " + lobbyId + " - their launcher reports " +
        (kind == "crash" ? "the game crashed" : "the game would not start") + " before they got in.");
    return true;
}

// The crash was reported after the match had already ended and the player had
// been penalised for it. The same rule as in time: let off once in 7 days.
bool MatchmakingService::let_off_afterwards_locked(const std::string& playerId, const std::string& lobbyId,
                                                   const std::string& kind)
{
    const auto found = lastNoShow_.find(playerId);
    const long long now = now_epoch_seconds();
    if (found == lastNoShow_.end() || found->second.lobbyId != lobbyId ||
        now - found->second.at > match_start::kLateReportSeconds) {
        return false;
    }
    std::vector<match_start::LetOff>& earlier = crashLetOffs_[playerId];
    // The 7 days go by when the match was missed, not when the report arrived.
    if (!match_start::may_let_off(earlier, found->second.at, crashLetOffCount_, crashLetOffDays_)) {
        return false;
    }
    const NoShow noShow = found->second;
    lastNoShow_.erase(found);
    earlier.push_back({noShow.at, lobbyId, kind});
    save_crash_let_offs_locked();
    // The ban goes, back to how it was before this match. After another offence
    // since then, or an admin's change, only this one step is taken off.
    const auto offense = matchOffenses_.find(playerId);
    if (offense != matchOffenses_.end()) {
        if (offense->second.lastOffenseAt == noShow.at && offense->second.lastKind == OffenseKind::NotJoin) {
            if (noShow.hadOffense) {
                offense->second = noShow.before;
            } else {
                matchOffenses_.erase(offense);
            }
        } else if (!offense->second.permanent && offense->second.level > 1) {
            --offense->second.level;
        }
        save_match_bans_locked();
    }
    if (noShow.ratingCost > 0) {
        change_leave_rating_locked(lobbyId, playerId, -noShow.ratingCost,
                                   noShow.mode == "wingman" ? "wingman" : "competitive");
    }
    if (lobbyIdByPlayer_.count(playerId) == 0) {
        lobbyEndedByPlayer_[playerId] =
            LobbyEnded{now, match_start::let_off_words(kind, crashLetOffDays_), false,
                       kind == "crash" ? "crash_let_off" : "launch_let_off"};
    }
    log("MM: " + playerId + " - their launcher only now reports that " +
        (kind == "crash" ? "the game crashed" : "the game would not start") + " in lobby " + lobbyId +
        " - let off after all, the ban and the rating loss are taken back.");
    return true;
}

bool MatchmakingService::crash_would_be_let_off_locked(const Lobby& lobby, const std::string& playerId) const
{
    if (lobby.gameFailed.count(playerId) == 0) {
        return false;
    }
    const auto earlier = crashLetOffs_.find(playerId);
    static const std::vector<match_start::LetOff> kNone;
    return match_start::may_let_off(earlier == crashLetOffs_.end() ? kNone : earlier->second, now_epoch_seconds(),
                                    crashLetOffCount_, crashLetOffDays_);
}

// Somebody never got into their match: let off, or the ban and the rating loss
// as always. Call once per player and match, after the lobby is gone.
void MatchmakingService::settle_no_show_locked(const std::string& lobbyId, const std::string& mode,
                                               const std::string& playerId, const std::string& playerName,
                                               const std::string& gameFailed, int ratingCost)
{
    if (!gameFailed.empty()) {
        std::vector<match_start::LetOff>& earlier = crashLetOffs_[playerId];
        const long long now = now_epoch_seconds();
        if (match_start::may_let_off(earlier, now, crashLetOffCount_, crashLetOffDays_)) {
            earlier.push_back({now, lobbyId, gameFailed});
            save_crash_let_offs_locked();
            lobbyEndedByPlayer_[playerId] =
                LobbyEnded{now, match_start::let_off_words(gameFailed, crashLetOffDays_), false,
                           gameFailed == "crash" ? "crash_let_off" : "launch_let_off"};
            log("MM: " + playerName + " (" + playerId + ") did not get into lobby " + lobbyId + " because " +
                (gameFailed == "crash" ? "the game crashed" : "the game would not start") +
                " - let off, no ban and no rating lost.");
            return;
        }
    }
    NoShow noShow;
    noShow.lobbyId = lobbyId;
    noShow.mode = mode;
    noShow.ratingCost = ratingCost;
    if (const auto before = matchOffenses_.find(playerId); before != matchOffenses_.end()) {
        noShow.hadOffense = true;
        noShow.before = before->second;
    }
    record_match_offense_locked(playerId, playerName, OffenseKind::NotJoin);
    charge_leave_rating_locked(lobbyId, playerId, ratingCost, mode);
    noShow.at = matchOffenses_[playerId].lastOffenseAt;
    if (gameFailed.empty()) {
        const long long since = now_epoch_seconds() - match_start::kLateReportSeconds;
        for (auto it = lastNoShow_.begin(); it != lastNoShow_.end();) {
            it = it->second.at < since ? lastNoShow_.erase(it) : std::next(it);
        }
        lastNoShow_[playerId] = std::move(noShow);
    }
    if (!gameFailed.empty() && crashLetOffCount_ > 0) {
        if (const auto ended = lobbyEndedByPlayer_.find(playerId); ended != lobbyEndedByPlayer_.end()) {
            ended->second.reason += match_start::not_let_off_words(gameFailed, crashLetOffDays_);
        }
    }
}

// One line each: player, when, lobby, kind. Older than the rule looks back is
// dropped, so the file stays small.
void MatchmakingService::load_crash_let_offs_locked()
{
    crashLetOffs_.clear();
    if (stateDirectory_.empty()) {
        return;
    }
    std::ifstream file(stateDirectory_ / "csgo_project_crash_let_offs.tsv");
    std::string line;
    while (std::getline(file, line)) {
        std::istringstream stream(line);
        std::string id;
        std::string at;
        match_start::LetOff entry;
        std::getline(stream, id, '\t');
        std::getline(stream, at, '\t');
        std::getline(stream, entry.lobbyId, '\t');
        std::getline(stream, entry.kind, '\t');
        entry.kind = trim(entry.kind);
        entry.at = std::strtoll(at.c_str(), nullptr, 10);
        if (!id.empty() && entry.at > 0) {
            crashLetOffs_[id].push_back(std::move(entry));
        }
    }
}

// Saves who is let off because their game crashed.
void MatchmakingService::save_crash_let_offs_locked()
{
    const long long since = now_epoch_seconds() - static_cast<long long>(std::max(crashLetOffDays_, 31)) * 86400;
    for (auto it = crashLetOffs_.begin(); it != crashLetOffs_.end();) {
        auto& entries = it->second;
        entries.erase(std::remove_if(entries.begin(), entries.end(),
                                     [since](const match_start::LetOff& entry) { return entry.at <= since; }),
                      entries.end());
        it = entries.empty() ? crashLetOffs_.erase(it) : std::next(it);
    }
    if (stateDirectory_.empty()) {
        return;
    }
    // Written beside the real file and then moved over it, like the match bans.
    const std::filesystem::path finalPath = stateDirectory_ / "csgo_project_crash_let_offs.tsv";
    const std::filesystem::path tempPath = stateDirectory_ / "csgo_project_crash_let_offs.tsv.new";
    const auto write_to = [this](const std::filesystem::path& target) {
        std::ofstream file(target, std::ios::trunc);
        for (const auto& [id, entries] : crashLetOffs_) {
            for (const match_start::LetOff& entry : entries) {
                file << id << '\t' << entry.at << '\t' << entry.lobbyId << '\t' << entry.kind << '\n';
            }
        }
        file.flush();
        return file.is_open() && static_cast<bool>(file);
    };
    std::error_code moveError;
    if (write_to(tempPath)) {
        std::filesystem::rename(tempPath, finalPath, moveError);
        if (!moveError) {
            return;
        }
    }
    write_to(finalPath);
}

// ---- banned players -------------------------------------------------------------

void MatchmakingService::set_ban_lookup(BanLookup lookup)
{
    std::lock_guard<std::mutex> lock(callbackMutex_);
    banLookup_ = std::move(lookup);
}

void MatchmakingService::remove_banned_player_locked(const std::string& playerId, const std::string& message)
{
    pendingRequeues_.erase(playerId);
    dequeue_players_locked({playerId});
    Lobby* lobby = lobby_for_player_locked(playerId);
    // A match already on its server is the server's to sort out (the removal is
    // on its way there). The Weekly Cup and the Major keep their own line-ups.
    if (lobby == nullptr || !lobby_is_abandonable(*lobby) || lobby->cup || lobby->major) {
        return;
    }
    log("MM: " + playerId + " is banned - taken out of lobby " + lobby->lobbyId + " before the match started.");
    lobby->endReason = "banned_player";
    cancel_lobby_and_requeue_locked(*lobby, std::unordered_set<std::string>{playerId},
                                    "a player was removed before the match started");
    lobbyEndedByPlayer_[playerId] = LobbyEnded{now_epoch_seconds(), message, false};
}

// Checks that nobody in the match was banned meanwhile.
void MatchmakingService::check_lobby_bans_locked(const Lobby& lobby)
{
    BanLookup lookup;
    {
        std::lock_guard<std::mutex> callbackLock(callbackMutex_);
        lookup = banLookup_;
    }
    if (!lookup || lobby.cup || lobby.major) {
        return;
    }
    std::vector<std::string> ids;
    for (const Team& team : lobby.teams) {
        for (const Player& player : team.players) {
            ids.push_back(player.id);
        }
    }
    try {
        // Off the lock: the answer comes from the database.
        spawn_worker("mm-lobby-bans", [this, lookup, ids]() {
            for (const std::string& id : ids) {
                std::string message;
                if (!running_.load()) {
                    return;
                }
                if (lookup(id, message)) {
                    StateLock lock(*this);
                    remove_banned_player_locked(id, message);
                }
            }
        });
    } catch (const std::exception& exception) {
        log(std::string("MM: could not check a lobby for banned players: ") + exception.what());
    }
}

// ---- a party member whose game cannot start ---------------------------------------

void MatchmakingService::note_launch_problem_locked(const std::string& playerId,
                                                    const std::unordered_map<std::string, std::string>& values)
{
    const auto sent = values.find("cannotPlay");
    if (sent == values.end() || !match_start::known_launch_problem(sent->second)) {
        launchProblemAt_.erase(playerId);
        return;
    }
    launchProblemAt_[playerId] = now_epoch_seconds();
}

std::string MatchmakingService::party_launch_refusal_locked(const std::string& playerId)
{
    const Party* party = party_for_player_locked(playerId);
    if (party == nullptr) {
        return {};
    }
    for (const Player& member : party->members) {
        const auto problem = launchProblemAt_.find(member.id);
        if (member.id != playerId && problem != launchProblemAt_.end() &&
            now_epoch_seconds() - problem->second <= kLaunchProblemSeconds) {
            return member.name + "'s game can't start yet, so the party can't search. Their launcher shows them "
                                 "how to fix it.";
        }
    }
    return {};
}

}  // namespace cs
