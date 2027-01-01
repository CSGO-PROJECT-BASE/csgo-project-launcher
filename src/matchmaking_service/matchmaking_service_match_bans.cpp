// ---------------------------------------------------------------------------
// Bans for missing or leaving matches: how long, for what, and saving them.
//
// Split out of matchmaking_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "matchmaking_service_internal.hpp"

namespace cs {

namespace {

// 18 Nov 2026: a map change still going after this long is the server's
// fault, so a player who gives up and leaves then is not blamed for it.
constexpr long long kMapChangeNoBlameSeconds = 3 * 60;

// The "did not accept" penalty ladder. `level` is 1-based: level 1 is the first
// offence (a warning, no ban), each level after that a longer ban, and any
// level past the month (>= 10) is a permanent ban. One table so the message,
// the enforcement and the decay all agree on the lengths.
struct AcceptPenalty {
    long long durationSeconds = 0;  // 0 with permanent=false => warning only
    bool permanent = false;
    const char* label = "a warning";
};

AcceptPenalty accept_penalty_for_level(int level)
{
    switch (level) {
        case 1:  return {0, false, "a warning"};
        case 2:  return {5LL * 60, false, "5 minutes"};
        case 3:  return {10LL * 60, false, "10 minutes"};
        case 4:  return {30LL * 60, false, "30 minutes"};
        case 5:  return {3LL * 60 * 60, false, "3 hours"};
        case 6:  return {12LL * 60 * 60, false, "12 hours"};
        case 7:  return {24LL * 60 * 60, false, "1 day"};
        case 8:  return {7LL * 24 * 60 * 60, false, "1 week"};
        case 9:  return {30LL * 24 * 60 * 60, false, "1 month"};
        default: return {0, true, "permanent"};  // level >= 10
    }
}

// The ladder for the offence being recorded. Leaving the map veto has its own:
// a warning, then 30 minutes, 2 hours and 6 hours (2026-09-12). The ready
// check's 5- and 10-minute rungs were sized for a missed prompt, and a veto
// walkout -- nine other people already matched and banning maps -- was
// costing the same five minutes. Past the 6-hour rung it rejoins the shared
// tail (12 hours, a day, a week, a month, permanent), which a player only
// reaches by re-offending within six hours of a ban ending.
AcceptPenalty penalty_for_level(int level, OffenseKind kind)
{
    if (kind == OffenseKind::LeaveVeto) {
        switch (level) {
            case 1:  return {0, false, "a warning"};
            case 2:  return {30LL * 60, false, "30 minutes"};
            case 3:  return {2LL * 60 * 60, false, "2 hours"};
            case 4:  return {6LL * 60 * 60, false, "6 hours"};
            default: return accept_penalty_for_level(level + 2);  // 5 -> 12 hours, 6 -> 1 day, ...
        }
    }
    // 19 Nov 2026: not joining the game skips the warning. In the 28 days to
    // 18 Nov about 1 lobby in 11 fell apart because someone never joined,
    // after nine other people had already sat through the map ban. So it
    // starts at 30 minutes, then 2 hours, 6 hours and a day, and past that
    // rejoins the shared tail (a week, a month, permanent). Missing the
    // accept pop-up keeps the gentle ladder above.
    // 16 Dec 2026: leaving a live match and not coming back uses the same
    // ladder, asked for "starting from 30 minutes": 30 minutes, 2 hours,
    // 6 hours, a day, then a week, a month and permanent.
    if (kind == OffenseKind::NotJoin || kind == OffenseKind::LeaveMatch) {
        switch (level) {
            case 1:  return {30LL * 60, false, "30 minutes"};
            case 2:  return {2LL * 60 * 60, false, "2 hours"};
            case 3:  return {6LL * 60 * 60, false, "6 hours"};
            default: return accept_penalty_for_level(level + 3);  // 4 -> 1 day, 5 -> 1 week, ...
        }
    }
    return accept_penalty_for_level(level);
}

}  // namespace

// How often a player left before. It goes down by itself after good behaviour.
int MatchmakingService::decayed_offense_level_locked(const MatchOffense& offense, long long now) const
{
    int level = offense.level;
    if (level <= 0 || offense.permanent) {
        return level;
    }
    long long elapsed = now - offense.lastOffenseAt;
    if (elapsed < 0) {
        elapsed = 0;
    }
    // Reset rules, applied a rung at a time from the current level, and
    // keyed on the LENGTH of the rung's ban (the ladder now differs by
    // offence, so a level number alone does not say how long a rung is):
    //   * a ban shorter than a day wipes the whole ladder after 6 hours of
    //     good behaviour -- counted from the END of the ban, not from the
    //     offence. Counted from the offence, every rung of 6 hours or more
    //     reset before it had even expired, because a banned player cannot
    //     re-offend: the ladder's top rungs were unreachable and a repeat
    //     leaver started again from a warning every time;
    //   * a day or a week drops one rung every 24 hours;
    //   * anything longer (the month) drops one rung per week.
    // A step down re-uses whatever time is left over, so a month decays to a
    // week, then a day, and clears once it reaches the sub-day rungs.
    while (level > 0) {
        const AcceptPenalty rung = penalty_for_level(level, offense.lastKind);
        long long window = 0;
        bool fullReset = false;
        if (rung.durationSeconds < 24LL * 60 * 60) {
            window = rung.durationSeconds + 6LL * 60 * 60;
            fullReset = true;
        } else if (rung.durationSeconds <= 7LL * 24 * 60 * 60) {
            window = 24LL * 60 * 60;
        } else {
            window = 7LL * 24 * 60 * 60;
        }
        if (elapsed < window) {
            break;
        }
        if (fullReset) {
            level = 0;
            break;
        }
        --level;
        elapsed -= window;
    }
    return level;
}

// Shared "bailed on a match" penalty ladder, tracked per player id. Not
// accepting a ready check, leaving during the map ban phase, and never joining
// the game are each one offence.
void MatchmakingService::record_match_offense_locked(const std::string& playerId,
                                                     const std::string& playerName, OffenseKind kind)
{
    if (playerId.empty()) {
        return;
    }
    const long long now = now_epoch_seconds();
    MatchOffense& offense = matchOffenses_[playerId];
    if (offense.permanent) {
        return;  // nothing harsher left to hand out
    }
    const int level = decayed_offense_level_locked(offense, now) + 1;
    const AcceptPenalty penalty = penalty_for_level(level, kind);
    const OffenseWords words = offense_words(kind);
    offense.level = level;
    offense.lastOffenseAt = now;
    offense.lastKind = kind;
    offense.permanent = penalty.permanent;
    offense.banUntil = (!penalty.permanent && penalty.durationSeconds > 0) ? now + penalty.durationSeconds : 0;

    std::string message;
    if (penalty.permanent) {
        message = std::string("You have been permanently banned from matchmaking for repeatedly ") +
                  words.keepDoing + ".";
    } else if (penalty.durationSeconds > 0) {
        message = std::string("You ") + words.actionPast + ", so you are banned from matchmaking for " +
                  penalty.label + ". If you keep " + words.keepDoing + ", the next ban is longer.";
    } else {
        message = std::string("You ") + words.actionPast + ". This is a warning: if you keep " +
                  words.keepDoing + " you will be banned from matchmaking.";
    }
    // Overwrite whatever the cancel wrote for this player: the innocent players
    // keep the neutral line, the offender gets this reason.
    lobbyEndedByPlayer_[playerId] = LobbyEnded{now, message, false};

    const std::string who = playerName.empty() ? playerId : (playerName + " (" + playerId + ")");
    std::string outcome;
    if (penalty.permanent) {
        outcome = "permanent ban";
    } else if (penalty.durationSeconds > 0) {
        outcome = std::string(penalty.label) + " ban";
    } else {
        outcome = "warning";
    }
    log("MM: " + who + " " + words.actionPast + " - offence #" + std::to_string(level) + " (" + outcome + ").");
    save_match_bans_locked();
}

// True when a player can't search because they left a match, with the words to
// show.
bool MatchmakingService::is_match_banned_locked(const std::string& playerId, std::string& outMessage) const
{
    const auto found = matchOffenses_.find(playerId);
    if (found == matchOffenses_.end()) {
        return false;
    }
    const MatchOffense& offense = found->second;
    const OffenseWords words = offense_words(offense.lastKind);
    if (offense.permanent) {
        outMessage = std::string("You are permanently banned from matchmaking for repeatedly ") +
                     words.keepDoing + ".";
        return true;
    }
    const long long now = now_epoch_seconds();
    if (offense.banUntil > now) {
        outMessage = std::string("You are banned from matchmaking for ") + words.reasonNoun +
                     ". Time remaining: " + format_remaining(offense.banUntil - now) + ".";
        return true;
    }
    return false;
}

// 18 Nov 2026: whether walking away from this lobby now counts as not joining
// the game: during the map change (unless it has taken over
// kMapChangeNoBlameSeconds), or on the CONNECT screen inside the connect window
// without ever having reached the server.
bool MatchmakingService::leaving_is_no_show_locked(const Lobby& lobby, const std::string& playerId) const
{
    const long long now = now_epoch_seconds();
    if (lobby.phase == "changing_map") {
        return lobby.mapChangeStartedAt == 0 || now - lobby.mapChangeStartedAt < kMapChangeNoBlameSeconds;
    }
    if (lobby.phase == "complete") {
        // Inside the connect window, never seen on the server, and not
        // already penalised for this match.
        return lobby.completedAt != 0 && now - lobby.completedAt <= kCompleteConnectWindowSeconds &&
               lobby.connectedPlayers.count(playerId) == 0 && lobby.noShowPenalised.count(playerId) == 0 &&
               !rconPassword_.empty();
    }
    return false;
}

// Reads those bans from disk.
void MatchmakingService::load_match_bans_locked()
{
    matchOffenses_.clear();
    if (stateDirectory_.empty()) {
        return;
    }
    std::ifstream file(stateDirectory_ / "csgo_project_match_bans.tsv");
    if (!file.is_open()) {
        return;
    }
    std::string line;
    while (std::getline(file, line)) {
        std::istringstream stream(line);
        std::string id;
        std::string levelText;
        std::string lastText;
        std::string banText;
        std::string permText;
        std::string kindText;
        if (!std::getline(stream, id, '\t') || id.empty()) {
            continue;
        }
        std::getline(stream, levelText, '\t');
        std::getline(stream, lastText, '\t');
        std::getline(stream, banText, '\t');
        std::getline(stream, permText, '\t');
        std::getline(stream, kindText, '\t');
        MatchOffense offense;
        try { offense.level = std::stoi(levelText); } catch (...) {}
        try { offense.lastOffenseAt = std::stoll(lastText); } catch (...) {}
        try { offense.banUntil = std::stoll(banText); } catch (...) {}
        offense.permanent = trim(permText) == "1";
        int kind = 0;
        try { kind = std::stoi(kindText); } catch (...) {}
        offense.lastKind = static_cast<OffenseKind>(kind);
        matchOffenses_[id] = offense;
    }
}

// Saves those bans.
void MatchmakingService::save_match_bans_locked() const
{
    if (stateDirectory_.empty()) {
        return;
    }
    // 7 Oct 2026: written to a file beside the real one first and then moved
    // over it. The real file used to be emptied and rewritten in place, so a
    // crash or a power cut part-way through lost every matchmaking ban.
    const std::filesystem::path finalPath = stateDirectory_ / "csgo_project_match_bans.tsv";
    const std::filesystem::path tempPath = stateDirectory_ / "csgo_project_match_bans.tsv.new";
    const auto write_to = [this](const std::filesystem::path& target) {
        std::ofstream file(target, std::ios::trunc);
        if (!file.is_open()) {
            return false;
        }
        for (const auto& entry : matchOffenses_) {
            const MatchOffense& offense = entry.second;
            file << entry.first << '\t' << offense.level << '\t' << offense.lastOffenseAt << '\t'
                 << offense.banUntil << '\t' << (offense.permanent ? 1 : 0) << '\t'
                 << static_cast<int>(offense.lastKind) << '\n';
        }
        file.flush();
        return static_cast<bool>(file);
    };
    std::error_code moveError;
    if (write_to(tempPath)) {
        std::filesystem::rename(tempPath, finalPath, moveError);
        if (!moveError) {
            return;
        }
    }
    // The move (or the temporary file) failed: write the real file directly,
    // as before, rather than not saving at all.
    write_to(finalPath);
}

// 17 Dec 2026: the leave bans already given, one line each:
//   <lobbyId>#<playerId>  at  undone  hadBefore  level  lastOffenseAt  banUntil  permanent  lastKind
// The last five are the player's standing before the ban, for an unban.
// Lines older than a day are dropped, like the copy in memory.
void MatchmakingService::load_leave_bans_locked()
{
    leaveBansGiven_.clear();
    if (stateDirectory_.empty()) {
        return;
    }
    std::ifstream file(stateDirectory_ / "csgo_project_leave_bans_given.tsv");
    if (!file.is_open()) {
        return;
    }
    const long long now = now_epoch_seconds();
    const auto number = [](const std::string& text) -> long long {
        try {
            return std::stoll(text);
        } catch (...) {
            return 0;
        }
    };
    std::string line;
    while (std::getline(file, line)) {
        std::vector<std::string> fields;
        std::istringstream stream(line);
        std::string field;
        while (std::getline(stream, field, '\t')) {
            fields.push_back(trim(field));
        }
        if (fields.size() < 9 || fields[0].empty() || fields[0].find('#') == std::string::npos) {
            continue;
        }
        LeaveBanGiven record;
        record.at = number(fields[1]);
        if (record.at <= 0 || now - record.at > 24 * 60 * 60) {
            continue;
        }
        record.undone = fields[2] == "1";
        record.hadBefore = fields[3] == "1";
        record.before.level = static_cast<int>(number(fields[4]));
        record.before.lastOffenseAt = number(fields[5]);
        record.before.banUntil = number(fields[6]);
        record.before.permanent = fields[7] == "1";
        record.before.lastKind = static_cast<OffenseKind>(number(fields[8]));
        leaveBansGiven_[fields[0]] = record;
    }
}

// Saves the bans for leaving.
void MatchmakingService::save_leave_bans_locked() const
{
    if (stateDirectory_.empty()) {
        return;
    }
    // Written beside the real file and then moved over it, like the match bans.
    const std::filesystem::path finalPath = stateDirectory_ / "csgo_project_leave_bans_given.tsv";
    const std::filesystem::path tempPath = stateDirectory_ / "csgo_project_leave_bans_given.tsv.new";
    const auto write_to = [this](const std::filesystem::path& target) {
        std::ofstream file(target, std::ios::trunc);
        if (!file.is_open()) {
            return false;
        }
        for (const auto& entry : leaveBansGiven_) {
            const LeaveBanGiven& record = entry.second;
            file << entry.first << '\t' << record.at << '\t' << (record.undone ? 1 : 0) << '\t'
                 << (record.hadBefore ? 1 : 0) << '\t' << record.before.level << '\t'
                 << record.before.lastOffenseAt << '\t' << record.before.banUntil << '\t'
                 << (record.before.permanent ? 1 : 0) << '\t' << static_cast<int>(record.before.lastKind)
                 << '\n';
        }
        file.flush();
        return static_cast<bool>(file);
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

void MatchmakingService::apply_ban_locked(Lobby& lobby, int mapIndex, bool byTimeout)
{
    // A Major best of 3 (10 Nov 2026): this step may be a pick, not a ban.
    const std::size_t step = lobby.banOrder.size();
    const bool pick = step < lobby.vetoPlan.size() && lobby.vetoPlan[step] == 'p';
    lobby.banOrder.push_back(mapIndex);
    if (pick) {
        lobby.seriesOrder.push_back(mapIndex);
    }
    const int banNumber = static_cast<int>(lobby.banOrder.size());
    log("MM: lobby " + lobby.lobbyId + " team " + std::to_string((banNumber - 1) % 2) +
        (byTimeout ? (pick ? " auto-picked (timeout) " : " auto-banned (timeout) ") : (pick ? " picked " : " banned ")) +
        lobby.maps[static_cast<std::size_t>(mapIndex)] + " (step " + std::to_string(banNumber) + " of " +
        std::to_string(ban_slots(lobby)) + ").");

    if (bans_complete(lobby) && !lobby.vetoPlan.empty()) {
        // The map nobody banned or picked is the third map.
        for (int left : available_maps_locked(lobby)) {
            lobby.seriesOrder.push_back(left);
            break;
        }
        std::string series;
        for (int index : lobby.seriesOrder) {
            series += (series.empty() ? "" : ", ") + lobby.maps[static_cast<std::size_t>(index)];
        }
        log("MM: lobby " + lobby.lobbyId + " best of 3 maps: " + series + ".");
    }
    if (bans_complete(lobby)) {
        // No side pick: the knife round on the game server decides starting
        // sides. Move straight to switching to the decider map.
        lobby.phase = "changing_map";
        lobby.mapChangeStartedAt = now_epoch_seconds();
        lobby.turnEndsAt = 0;
        const int decider = decider_index(lobby);
        log("MM: lobby " + lobby.lobbyId + " veto complete. Decider: " +
            (decider >= 0 ? lobby.maps[static_cast<std::size_t>(decider)] : std::string("?")) +
            ". Starting sides will be decided by the knife round. Switching the game server to the decider map.");
        push_map_to_game_server_locked(lobby);
    } else {
        lobby.turnEndsAt = now_epoch_seconds() + turnSeconds_;
    }
    emit_state_nudge(lobby.lobbyId, lobby.phase);
}

}  // namespace cs
