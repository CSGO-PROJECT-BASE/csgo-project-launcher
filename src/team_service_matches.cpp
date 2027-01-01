// TeamService, part three: the team queue's host half, scoring, the
// leaderboard, the stats page's figures, availability. (Direct challenges
// and matches booked for a set time were here until 24 Dec 2026.)
//
// The matchmaking service owns the queue and the lobby; this file owns what
// makes a lobby a TEAM match: validating the party before it queues
// (validate_team_queue, called from host_runtime's search wrapper),
// remembering which teams a lobby holds (on_team_lobby), and turning the
// Elo map result for that lobby into points (on_match_result). Everything
// else here is reads over team_matches / team_season_points.

#include "csgo_project/match_due.hpp"
#include "csgo_project/team_service.hpp"

#include "csgo_project/team_config.hpp"
#include "csgo_project/missions.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>

namespace cs {

namespace {

unsigned long long id_of(const json::Value& value)
{
    if (value.is_string()) {
        return std::strtoull(value.as_string().c_str(), nullptr, 10);
    }
    if (value.is_number()) {
        return static_cast<unsigned long long>(value.as_integer(0));
    }
    return 0;
}

std::string id_text(unsigned long long id)
{
    return std::to_string(id);
}

constexpr long long kRecentMatchSeconds = 30 * 60;        // the post-match line on the Play page
constexpr long long kHeatmapDays = 60;
}  // namespace

// ---------------------------------------------------------------------------
// Providers
// ---------------------------------------------------------------------------

void TeamService::set_map_pool_provider(MapPoolProvider provider)
{
    std::lock_guard<std::mutex> lock(providerMutex_);
    mapPoolProvider_ = std::move(provider);
}

void TeamService::set_teams_searching_provider(TeamsSearchingProvider provider)
{
    std::lock_guard<std::mutex> lock(providerMutex_);
    teamsSearchingProvider_ = std::move(provider);
}

void TeamService::set_major_live_provider(MajorLiveProvider provider)
{
    std::lock_guard<std::mutex> lock(providerMutex_);
    majorLiveProvider_ = std::move(provider);
}

void TeamService::set_major_retag_handler(MajorRetagHandler handler)
{
    std::lock_guard<std::mutex> lock(providerMutex_);
    majorRetagHandler_ = std::move(handler);
}

// ---------------------------------------------------------------------------
// Shared helpers
// ---------------------------------------------------------------------------

long long TeamService::shown_points(const Config& config, long long raw) const
{
    return config.b("team_points_floor_zero") && raw < 0 ? 0 : raw;
}

bool TeamService::default_season_locked(long long now, TeamSeasonRow& seasonOut, bool& foundOut)
{
    foundOut = false;
    if (!repository_.current_season(now, seasonOut, foundOut)) {
        return false;
    }
    if (foundOut) {
        return true;
    }
    return repository_.latest_season(seasonOut, foundOut);
}

// Sorted leaderboard rows for a season; `rankOut` per team id (0 = unranked).
bool TeamService::leaderboard_locked(const Config& config, unsigned long long seasonId,
                                     std::vector<TeamSeasonPointsRow>& rowsOut,
                                     std::map<unsigned long long, int>& rankOut)
{
    rowsOut.clear();
    rankOut.clear();
    // 24 Dec 2026: a season of the new league is scored from league_scores.
    TeamSeasonRow season;
    bool seasonFound = false;
    if (!repository_.get_season(seasonId, season, seasonFound)) {
        return false;
    }
    if (seasonFound && new_league_season_locked(config, season)) {
        return league_leaderboard_locked(config, season, rowsOut, rankOut);
    }
    if (!repository_.list_season_points(seasonId, rowsOut)) {
        return false;
    }
    // Ordering per the work order: points, wins, round difference, FEWER
    // matches (earlier to the same points), creation date. 8 Oct 2026: every
    // team is ranked from its first day -- the old placement split (too few
    // matches = below the line, rank 0) is gone; team_reward_min_matches now
    // only decides whether a placement is PAID.
    std::sort(rowsOut.begin(), rowsOut.end(), [&](const TeamSeasonPointsRow& l, const TeamSeasonPointsRow& r) {
        const long long lp = shown_points(config, l.points);
        const long long rp = shown_points(config, r.points);
        if (lp != rp) return lp > rp;
        if (l.wins != r.wins) return l.wins > r.wins;
        if (l.roundDiff != r.roundDiff) return l.roundDiff > r.roundDiff;
        if (l.matchesPlayed != r.matchesPlayed) return l.matchesPlayed < r.matchesPlayed;
        return l.createdAt < r.createdAt;
    });
    int rank = 0;
    for (const TeamSeasonPointsRow& row : rowsOut) {
        rankOut[row.teamId] = ++rank;
    }
    return true;
}

// A team match as the page gets it.
json::Value TeamService::match_json(const TeamMatchRow& match, unsigned long long perspectiveTeamId) const
{
    const bool mineIsA = perspectiveTeamId == 0 || match.teamAId == perspectiveTeamId;
    json::Value entry = json::Value::object();
    entry.set("matchId", id_text(match.matchId));
    entry.set("seasonId", id_text(match.seasonId));
    entry.set("map", match.map);
    entry.set("playedAt", match.playedAt);
    entry.set("source", match.source);
    entry.set("farmed", match.farmed);
    entry.set("voided", match.voidedAt != 0);
    entry.set("voidReason", match.voidReason);
    entry.set("teamId", id_text(mineIsA ? match.teamAId : match.teamBId));
    entry.set("teamName", mineIsA ? match.teamAName : match.teamBName);
    entry.set("teamTag", mineIsA ? match.teamATag : match.teamBTag);
    entry.set("opponentId", id_text(mineIsA ? match.teamBId : match.teamAId));
    entry.set("opponentName", mineIsA ? match.teamBName : match.teamAName);
    entry.set("opponentTag", mineIsA ? match.teamBTag : match.teamATag);
    entry.set("roundsFor", mineIsA ? match.roundsA : match.roundsB);
    entry.set("roundsAgainst", mineIsA ? match.roundsB : match.roundsA);
    entry.set("pointsDelta", mineIsA ? match.pointsDeltaA : match.pointsDeltaB);
    const unsigned long long mine = mineIsA ? match.teamAId : match.teamBId;
    entry.set("result", match.winnerTeamId == 0 ? "T" : match.winnerTeamId == mine ? "W" : "L");
    entry.set("lobbyId", match.lobbyId);
    return entry;
}

// ---------------------------------------------------------------------------
// The queue's host half
// ---------------------------------------------------------------------------

// Checks whether this party may search as a team.
bool TeamService::validate_team_queue(unsigned long long steamId, const std::vector<std::string>& partyIds,
                                      TeamQueueInfo& infoOut, std::string& errorOut)
{
    BroadcastLock lock(*this);  // 7 Oct 2026: broadcasts go out after unlocking
    infoOut = TeamQueueInfo{};
    errorOut.clear();
    const long long now = static_cast<long long>(std::time(nullptr));
    std::string connectError;
    if (!repository_.ensure_connected(connectError)) {
        errorOut = "Team mode is not available.";
        return false;
    }
    Config config;
    TeamAdminFlags admin;
    if (!load_config_locked(config) || !repository_.get_admin_flags(steamId, admin) || !gate_passes(config, admin)) {
        errorOut = "Team mode is not available.";
        return false;
    }
    TeamMemberRow me;
    bool onTeam = false;
    if (!repository_.membership_of(steamId, me, onTeam) || !onTeam) {
        errorOut = "You are not on a team.";
        return false;
    }
    TeamRow team;
    bool found = false;
    if (!repository_.get_team(me.teamId, team, found) || !found || team.disbanded()) {
        errorOut = "Your team no longer exists.";
        return false;
    }
    // Exactly five, every one an active member of THIS team. Substitutes are
    // fine (any five of the roster); a friend who is not on the team is not.
    if (partyIds.size() != 5) {
        errorOut = "A Major match needs a party of exactly 5 from " + team.name + " (you have " + std::to_string(partyIds.size()) + ").";
        return false;
    }
    std::set<std::string> seen;
    for (const std::string& idText : partyIds) {
        const unsigned long long id = std::strtoull(idText.c_str(), nullptr, 10);
        if (!seen.insert(idText).second) {
            errorOut = "A player is in the party twice.";
            return false;
        }
        TeamMemberRow member;
        bool memberFound = false;
        if (!repository_.membership_of(id, member, memberFound) || !memberFound || member.teamId != me.teamId) {
            std::string name;
            repository_.get_shown_name(id, name);
            errorOut = (name.empty() ? "A party member" : name) + " is not on " + team.name + ". All five must be from the same team.";
            return false;
        }
    }
    std::string lockReason;
    if (roster_locked(team.teamId, lockReason)) {
        errorOut = lockReason;
        return false;
    }
    // 20 Dec 2026: the old league's queue is closed. Only an open Major match
    // still goes through here, also between two seasons.
    const bool majorMatchOpen = major_match_open_locked(team.teamId, now);
    std::string closed;
    if (!majorMatchOpen && old_league_closed_locked(config, now, closed)) {
        errorOut = closed;
        return false;
    }
    TeamSeasonRow season;
    bool hasSeason = false;
    repository_.current_season(now, season, hasSeason);
    if (!hasSeason && !majorMatchOpen) {
        errorOut = "No team season is running right now.";
        return false;
    }
    TeamSeasonPointsRow points;
    bool hasPoints = false;
    repository_.get_season_points(team.teamId, season.seasonId, points, hasPoints);

    infoOut.teamId = team.teamId;
    infoOut.name = team.name;
    infoOut.tag = team.tag;
    infoOut.hasLogo = team.logoUpdatedAt != 0 && !team.logoPath.empty();
    infoOut.points = hasPoints ? shown_points(config, points.points) : 0;
    infoOut.windowStart = config.i("team_queue_window_start");
    infoOut.windowStep = config.i("team_queue_window_step");
    infoOut.windowInterval = config.i("team_queue_window_interval_s");
    // 10 Nov 2026: an open Major match pairs the two teams at once and makes
    // the lobby a Major match. (Direct challenges and booked matches paired
    // teams the same way until 24 Dec 2026.)
    major_queue_info_locked(team.teamId, now, infoOut);
    return true;
}

// MatchmakingService formed a team lobby: remember which teams are in it.
void TeamService::on_team_lobby(const std::string& lobbyId, const std::string& teamA, const std::string& teamB,
                                const std::vector<std::string>& playersA, const std::vector<std::string>& playersB)
{
    BroadcastLock lock(*this);  // 7 Oct 2026: broadcasts go out after unlocking
    std::string error;
    if (!repository_.ensure_connected(error)) {
        log("lobby " + lobbyId + " formed but the database is unavailable: " + error);
        return;
    }
    TeamLobbyRow lobby;
    lobby.lobbyId = lobbyId;
    lobby.teamAId = std::strtoull(teamA.c_str(), nullptr, 10);
    lobby.teamBId = std::strtoull(teamB.c_str(), nullptr, 10);
    lobby.formedAt = static_cast<long long>(std::time(nullptr));
    lobby.source = "queue";
    // 10 Nov 2026: a Major match ("major-<season>-<match>-..."): never scores
    // the leaderboard (on_match_result skips source "major"), and its Major
    // match is now live.
    unsigned long long majorSeason = 0;
    int majorMatchNo = 0;
    const bool majorLobby =
        std::sscanf(lobbyId.c_str(), "major-%llu-%d-", &majorSeason, &majorMatchNo) == 2;
    if (majorLobby) {
        lobby.source = "major";
        lobby.majorMatchId = static_cast<unsigned long long>(majorMatchNo);
        Major major;
        bool found = false;
        if (load_major_locked(majorSeason, major, found) && found) {
            for (MajorMatch& match : major.matches) {
                if (match.matchNo != majorMatchNo || (match.status != "scheduled" && match.status != "live")) continue;
                match.status = "live";
                match.lobbyId = lobbyId;
                match.lobbyEndedAt = 0;
                match.note = "Playing now.";
                save_major_locked(major, lobby.formedAt);
                json::Value majorPayload = json::Value::object();
                majorPayload.set("seasonId", std::to_string(majorSeason));
                broadcast_locked("major", majorPayload);
                log("Major '" + major.seasonName + "' match " + std::to_string(majorMatchNo) + " is live (" + lobbyId + ")");
            }
        }
    }
    for (const std::string& id : playersA) lobby.playersA.push_back(std::strtoull(id.c_str(), nullptr, 10));
    for (const std::string& id : playersB) lobby.playersB.push_back(std::strtoull(id.c_str(), nullptr, 10));
    if (!repository_.insert_lobby(lobby)) {
        log("lobby " + lobbyId + " could not be recorded: " + repository_.last_error());
        return;
    }
    log("team lobby " + lobbyId + ": " + teamA + " vs " + teamB + " (" + lobby.source + ")");
    json::Value payload = json::Value::object();
    payload.set("lobbyId", lobbyId);
    broadcast_locked("queue", payload);
}

bool TeamService::note_league_result(const EloMatchReport& report)
{
    // Only lobbies of the normal queue ("mm-..."), and only as 5v5. The old
    // team queue's maps arrive as "league", Wingman as "wingman".
    if (report.mode != "competitive" || report.matchId.rfind("mm-", 0) != 0) {
        return true;
    }
    LeagueResult result;
    result.lobbyId = report.matchId;
    result.mapNumber = report.mapNumber;
    result.map = report.map;
    result.rounds[0] = report.teamRounds[0];
    result.rounds[1] = report.teamRounds[1];
    result.winnerSide = report.winnerTeam;
    result.forfeit = report.forfeit;
    result.playedAt = report.timestamp > 0 ? report.timestamp : static_cast<long long>(std::time(nullptr));
    for (const EloMatchReport::PlayerLine& line : report.players) {
        if (line.disconnected) {
            result.left.push_back(line.steamId);
        }
    }
    return league_.note_result(std::move(result));
}

// EloService applied a map result: score it as a team match if the lobby was
// one.
bool TeamService::on_match_result(const EloMatchReport& report)
{
    BroadcastLock lock(*this);  // 7 Oct 2026: broadcasts go out after unlocking
    std::string error;
    if (!repository_.ensure_connected(error)) {
        log("match result for " + report.matchId + " could not be scored: " + error
            + " (the game server is asked to send it again)");
        return false;
    }
    TeamLobbyRow lobby;
    bool found = false;
    if (!repository_.get_lobby(report.matchId, lobby, found)) {
        // 26 Oct 2026: a failed read used to be taken as "an ordinary match",
        // so a league map could lose its points. Now the game server sends
        // the result again.
        log("match result for " + report.matchId + " could not be checked for league points: "
            + repository_.last_error() + " (the game server is asked to send it again)");
        return false;
    }
    if (!found) {
        return true;  // an ordinary match
    }
    const std::string serverMatchId = report.matchId + "#m" + std::to_string(report.mapNumber);
    bool exists = false;
    if (!repository_.match_exists(serverMatchId, exists)) {
        log("team match " + serverMatchId + " could not be checked: " + repository_.last_error()
            + " (the game server is asked to send it again)");
        return false;
    }
    if (exists) {
        return true;  // already scored: a repeat of a result we have
    }
    Config config;
    load_config_locked(config);
    const long long now = static_cast<long long>(std::time(nullptr));
    const long long playedAt = report.timestamp > 0 ? report.timestamp : now;

    TeamMatchRow match;
    match.teamAId = lobby.teamAId;
    match.teamBId = lobby.teamBId;
    match.map = report.map;
    match.roundsA = report.teamRounds[0];
    match.roundsB = report.teamRounds[1];
    match.winnerTeamId = report.winnerTeam == 0 ? lobby.teamAId : report.winnerTeam == 1 ? lobby.teamBId : 0;
    match.playedAt = playedAt;
    match.source = lobby.source;
    match.serverMatchId = serverMatchId;
    match.lobbyId = report.matchId;

    // Only queue/challenge BO1s score the leaderboard; a Major map never does
    // (its season is already closed) -- step 5 advances the bracket from the
    // same report.
    TeamSeasonRow season;
    bool hasSeason = false;
    // 20 Dec 2026: the season the lobby FORMED in. An old match that ends after
    // the new league has started must not land in the new season, and the old
    // points are never given there.
    repository_.current_season(lobby.formedAt > 0 ? lobby.formedAt : playedAt, season, hasSeason);
    if (hasSeason && lobby.source != "major" && !old_league_season_locked(config, season)) {
        hasSeason = false;
    }
    match.seasonId = hasSeason ? season.seasonId : 0;
    if (lobby.source != "major" && hasSeason) {
        const long long cap = config.i("team_farm_cap_per_week");
        int recent = 0;
        repository_.count_pair_matches_since(lobby.teamAId, lobby.teamBId, playedAt - 7 * 86400LL, recent);
        match.farmed = cap > 0 && recent >= cap;
        if (!match.farmed && match.winnerTeamId != 0) {
            const int margin = static_cast<int>(config.i("team_points_margin"));
            const int diff = match.roundsA > match.roundsB ? match.roundsA - match.roundsB : match.roundsB - match.roundsA;
            const int win = static_cast<int>(config.i("team_points_win") + (diff >= margin ? config.i("team_points_win_bonus") : 0));
            const int loss = -static_cast<int>(config.i("team_points_loss") + (diff >= margin ? config.i("team_points_loss_extra") : 0));
            match.pointsDeltaA = match.winnerTeamId == lobby.teamAId ? win : loss;
            match.pointsDeltaB = match.winnerTeamId == lobby.teamBId ? win : loss;
        }
    }

    std::vector<TeamMatchPlayerRow> players;
    for (const EloMatchReport::PlayerLine& line : report.players) {
        if (line.team != 0 && line.team != 1) {
            continue;
        }
        TeamMatchPlayerRow player;
        player.teamId = line.team == 0 ? lobby.teamAId : lobby.teamBId;
        player.steamId = line.steamId;
        player.kills = line.kills;
        player.deaths = line.deaths;
        player.headshots = line.headshots;
        player.damage = line.damage;
        player.roundsWon = report.teamRounds[line.team];
        player.roundsLost = report.teamRounds[1 - line.team];
        player.disconnected = line.disconnected;
        players.push_back(player);
    }
    if (!repository_.record_match(match, players, error)) {
        log("team match " + serverMatchId + " could not be recorded: " + error
            + " (the game server is asked to send it again)");
        return false;
    }
    log("team match " + serverMatchId + " recorded: " + std::to_string(lobby.teamAId) + " " +
        std::to_string(match.roundsA) + "-" + std::to_string(match.roundsB) + " " + std::to_string(lobby.teamBId) +
        " on " + match.map + " (" + std::to_string(match.pointsDeltaA) + " / " + std::to_string(match.pointsDeltaB) +
        (match.farmed ? ", farm cap" : "") + (hasSeason ? "" : ", no season") + ")");

    // Everyone on both rosters hears the result (the Play page's post-match
    // line reads team/home; the bell keeps the row).
    for (int side = 0; side < 2; ++side) {
        const unsigned long long teamId = side == 0 ? lobby.teamAId : lobby.teamBId;
        const int delta = side == 0 ? match.pointsDeltaA : match.pointsDeltaB;
        const int roundsFor = side == 0 ? match.roundsA : match.roundsB;
        const int roundsAgainst = side == 0 ? match.roundsB : match.roundsA;
        TeamRow team;
        TeamRow opponent;
        bool teamFound = false;
        bool opponentFound = false;
        repository_.get_team(teamId, team, teamFound);
        repository_.get_team(side == 0 ? lobby.teamBId : lobby.teamAId, opponent, opponentFound);
        const std::string outcome = match.winnerTeamId == 0 ? "Tie" : match.winnerTeamId == teamId ? "Win" : "Loss";
        const std::string title = "League: " + outcome + " " + std::to_string(roundsFor) + "-" +
                                  std::to_string(roundsAgainst) + " vs " + (opponentFound ? opponent.name : "?");
        const std::string detail = match.farmed
            ? "No points: your teams have met " + std::to_string(config.i("team_farm_cap_per_week")) + " times this week already."
            : !hasSeason ? "No team season was running, so no points were scored."
                         : std::string(delta >= 0 ? "+" : "") + std::to_string(delta) + " team points on " + match.map + ".";
        std::vector<TeamMemberRow> members;
        repository_.list_members(teamId, members);
        for (const TeamMemberRow& member : members) {
            notify_locked(member.steamId, "match", title, detail,
                          "{\"matchId\":\"" + id_text(match.matchId) + "\",\"teamId\":\"" + id_text(teamId) + "\"}", now);
        }
    }
    json::Value payload = json::Value::object();
    payload.set("matchId", id_text(match.matchId));
    payload.set("teamId", id_text(lobby.teamAId));
    payload.set("opponentId", id_text(lobby.teamBId));
    broadcast_locked("match", payload);
    return true;
}

// ---------------------------------------------------------------------------
// Leaderboard
// ---------------------------------------------------------------------------

// Step 3 -- matches, leaderboard, stats, availability
// (src/team_service_matches.cpp).
TeamHttpReply TeamService::act_leaderboard(const Caller& caller)
{
    unsigned long long seasonId = id_of(caller.params["seasonId"]);
    TeamSeasonRow season;
    bool hasSeason = false;
    if (seasonId == 0) {
        default_season_locked(caller.now, season, hasSeason);
        seasonId = hasSeason ? season.seasonId : 0;
    } else {
        repository_.get_season(seasonId, season, hasSeason);
    }
    json::Value result = json::Value::object();
    result.set("season", hasSeason ? season_json(season) : json::Value());
    std::vector<TeamSeasonRow> seasons;
    repository_.list_seasons(seasons);
    json::Value seasonList = json::Value::array();
    for (const TeamSeasonRow& row : seasons) {
        json::Value entry = json::Value::object();
        entry.set("seasonId", id_text(row.seasonId));
        entry.set("name", row.name);
        entry.set("status", row.status);
        seasonList.push_back(std::move(entry));
    }
    result.set("seasons", std::move(seasonList));

    std::vector<TeamSeasonPointsRow> rows;
    std::map<unsigned long long, int> ranks;
    if (seasonId != 0 && !leaderboard_locked(caller.config, seasonId, rows, ranks)) {
        return fail(503, "Leaderboard read failed: " + repository_.last_error());
    }
    std::vector<unsigned long long> ids;
    for (const TeamSeasonPointsRow& row : rows) ids.push_back(row.teamId);
    std::map<unsigned long long, std::string> thumbs;
    repository_.get_logo_thumbs(ids, thumbs);

    const long long rewardMinMatches = caller.config.i("team_reward_min_matches");
    // 24 Dec 2026: a new league season shows each team's score and the sum
    // behind it, and its form comes from the league's own matches.
    const bool league = hasSeason && new_league_season_locked(caller.config, season);
    const league_points::Rules leagueRules = league_rules(caller.config);
    std::map<unsigned long long, league_points::Standing> leagueLines;
    std::map<unsigned long long, std::string> leagueForm;
    if (league) {
        std::vector<league_points::ScoreRow> scores;
        if (!league_.scores(seasonId, 0, scores)) {
            return fail(503, "Leaderboard read failed: the league matches could not be read.");
        }
        leagueLines = league_points::standings(scores);
        for (const league_points::ScoreRow& score : scores) {
            if (!score.counts()) continue;
            std::string& form = leagueForm[score.teamId];
            form.push_back(score.result == league_points::kResultWin ? 'W'
                           : score.result == league_points::kResultDraw ? 'T'
                                                                        : 'L');
            if (form.size() > 5) form.erase(form.begin());
        }
    }
    json::Value ranked = json::Value::array();
    for (const TeamSeasonPointsRow& row : rows) {
        json::Value entry = json::Value::object();
        entry.set("teamId", id_text(row.teamId));
        entry.set("name", row.name);
        entry.set("tag", row.tag);
        entry.set("logo64", thumbs.count(row.teamId) ? thumbs[row.teamId] : std::string());
        entry.set("rank", ranks[row.teamId]);
        entry.set("points", shown_points(caller.config, row.points));
        entry.set("rawPoints", row.points);
        entry.set("wins", row.wins);
        entry.set("losses", row.losses);
        entry.set("roundDiff", row.roundDiff);
        entry.set("matchesPlayed", row.matchesPlayed);
        // Whether this placement would be paid at season end (8 Oct 2026).
        entry.set("rewardEligible", row.matchesPlayed >= rewardMinMatches);
        entry.set("disbanded", row.disbandedAt != 0);
        entry.set("memberCount", row.memberCount);
        if (league) {
            const auto line = leagueLines.find(row.teamId);
            const league_points::Standing mine = line != leagueLines.end() ? line->second : league_points::Standing{};
            entry.set("score", league_points::score_text(mine.points, mine.matches, leagueRules));
            entry.set("scoreSum", league_points::score_sum(mine.points, mine.matches, leagueRules));
            entry.set("draws", mine.draws);
            entry.set("form", leagueForm.count(row.teamId) ? leagueForm[row.teamId] : std::string());
            ranked.push_back(std::move(entry));
            continue;
        }
        std::vector<TeamMatchRow> recent;
        int total = 0;
        repository_.list_matches(row.teamId, seasonId, 0, 5, recent, total);
        std::string form;
        for (auto it = recent.rbegin(); it != recent.rend(); ++it) {
            if (it->voidedAt != 0) continue;
            form.push_back(it->winnerTeamId == 0 ? 'T' : it->winnerTeamId == row.teamId ? 'W' : 'L');
        }
        entry.set("form", form);
        ranked.push_back(std::move(entry));
    }
    result.set("ranked", std::move(ranked));
    result.set("league", league);
    if (league) {
        result.set("rules", league_rules_json(caller.config));
    }
    result.set("minMatches", rewardMinMatches);
    result.set("pointsFloor", caller.config.b("team_points_floor_zero"));
    result.set("teamsSearching", caller.teamsSearching);
    result.set("now", caller.now);
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// Stats page
// ---------------------------------------------------------------------------

// Request: a team's stats.
TeamHttpReply TeamService::act_team_stats(const Caller& caller)
{
    const unsigned long long teamId = id_of(caller.params["teamId"]);
    TeamRow team;
    bool found = false;
    if (!repository_.get_team(teamId, team, found)) {
        return fail(503, "Team read failed: " + repository_.last_error());
    }
    if (!found) {
        return fail(404, "That team does not exist.");
    }
    unsigned long long seasonId = id_of(caller.params["seasonId"]);
    TeamSeasonRow season;
    bool hasSeason = false;
    if (seasonId == 0) {
        default_season_locked(caller.now, season, hasSeason);
        seasonId = hasSeason ? season.seasonId : 0;
    } else {
        repository_.get_season(seasonId, season, hasSeason);
    }

    json::Value result = json::Value::object();
    result.set("teamId", id_text(teamId));
    result.set("season", hasSeason ? season_json(season) : json::Value());
    std::vector<TeamSeasonRow> seasons;
    repository_.list_seasons(seasons);
    json::Value seasonList = json::Value::array();
    for (const TeamSeasonRow& row : seasons) {
        json::Value entry = json::Value::object();
        entry.set("seasonId", id_text(row.seasonId));
        entry.set("name", row.name);
        entry.set("status", row.status);
        seasonList.push_back(std::move(entry));
    }
    result.set("seasons", std::move(seasonList));

    // Header figures: rank and the season row.
    TeamSeasonPointsRow points;
    bool hasPoints = false;
    int rank = 0;
    int teamsRanked = 0;
    if (seasonId != 0) {
        repository_.get_season_points(teamId, seasonId, points, hasPoints);
        std::vector<TeamSeasonPointsRow> rows;
        std::map<unsigned long long, int> ranks;
        if (leaderboard_locked(caller.config, seasonId, rows, ranks)) {
            // 24 Dec 2026: in a new league season the row comes from its own table.
            TeamSeasonRow shown;
            bool shownFound = false;
            if (repository_.get_season(seasonId, shown, shownFound) && shownFound &&
                new_league_season_locked(caller.config, shown)) {
                hasPoints = false;
                for (const TeamSeasonPointsRow& row : rows) {
                    if (row.teamId == teamId) {
                        points = row;
                        hasPoints = true;
                    }
                }
            }
            rank = ranks.count(teamId) ? ranks[teamId] : 0;
            for (const auto& entry : ranks) {
                if (entry.second > 0) ++teamsRanked;
            }
        }
    }
    json::Value header = json::Value::object();
    header.set("rank", rank);
    header.set("teamsRanked", teamsRanked);
    header.set("points", hasPoints ? shown_points(caller.config, points.points) : 0);
    header.set("rawPoints", hasPoints ? points.points : 0);
    header.set("wins", hasPoints ? points.wins : 0);
    header.set("losses", hasPoints ? points.losses : 0);
    header.set("roundDiff", hasPoints ? points.roundDiff : 0);
    header.set("matchesPlayed", hasPoints ? points.matchesPlayed : 0);
    header.set("minMatches", caller.config.i("team_reward_min_matches"));
    result.set("header", std::move(header));

    // Form: the last ten, oldest first so the newest is on the right.
    std::vector<TeamMatchRow> recent;
    int total = 0;
    repository_.list_matches(teamId, seasonId, 0, 10, recent, total);
    json::Value form = json::Value::array();
    for (auto it = recent.rbegin(); it != recent.rend(); ++it) {
        if (it->voidedAt == 0) form.push_back(match_json(*it, teamId));
    }
    result.set("form", std::move(form));

    // Map radar: one axis per map in the active pool, plus any map the team
    // played that is not in the pool any more (so history is not hidden).
    std::vector<TeamMapStat> mapStats;
    repository_.map_stats(teamId, seasonId, mapStats);
    const std::vector<std::pair<std::string, std::string>>& pool = caller.mapPool;
    json::Value maps = json::Value::array();
    std::set<std::string> covered;
    for (const auto& entry : pool) {
        json::Value axis = json::Value::object();
        axis.set("map", entry.first);
        axis.set("engine", entry.second);
        int games = 0;
        int wins = 0;
        for (const TeamMapStat& stat : mapStats) {
            if (stat.map == entry.second) {
                games = stat.games;
                wins = stat.wins;
            }
        }
        axis.set("games", games);
        axis.set("wins", wins);
        axis.set("inPool", true);
        covered.insert(entry.second);
        maps.push_back(std::move(axis));
    }
    for (const TeamMapStat& stat : mapStats) {
        if (covered.count(stat.map)) continue;
        json::Value axis = json::Value::object();
        axis.set("map", stat.map);
        axis.set("engine", stat.map);
        axis.set("games", stat.games);
        axis.set("wins", stat.wins);
        axis.set("inPool", false);
        maps.push_back(std::move(axis));
    }
    result.set("maps", std::move(maps));

    // Player stats: the current roster joined with what each summed in
    // this team's matches (a member with none yet shows zeros; a former
    // member with figures is listed as former).
    std::vector<TeamMemberRow> members;
    repository_.list_members(teamId, members);
    std::vector<TeamPlayerStat> playerStats;
    repository_.player_stats(teamId, seasonId, playerStats);
    json::Value playerList = json::Value::array();
    std::set<unsigned long long> listed;
    const auto statFor = [&](unsigned long long steamId) -> const TeamPlayerStat* {
        for (const TeamPlayerStat& stat : playerStats) {
            if (stat.steamId == steamId) return &stat;
        }
        return nullptr;
    };
    const auto pushPlayer = [&](unsigned long long steamId, const std::string& name, const std::string& role,
                                long long joinedAt, int skillRating, bool placing, bool current) {
        const TeamPlayerStat* stat = statFor(steamId);
        json::Value entry = json::Value::object();
        entry.set("steamId", id_text(steamId));
        entry.set("name", name);
        entry.set("role", role);
        entry.set("joinedAt", joinedAt);
        entry.set("current", current);
        entry.set("skillRating", placing ? 0 : skillRating);
        entry.set("placing", placing);
        entry.set("matches", stat ? stat->matches : 0);
        entry.set("kills", stat ? stat->kills : 0);
        entry.set("deaths", stat ? stat->deaths : 0);
        entry.set("headshots", stat ? stat->headshots : 0);
        entry.set("damage", stat ? stat->damage : 0);
        entry.set("rounds", stat ? stat->rounds : 0);
        playerList.push_back(std::move(entry));
        listed.insert(steamId);
    };
    for (const TeamMemberRow& member : members) {
        pushPlayer(member.steamId, member.shownName, member.role, member.joinedAt, member.skillRating,
                   member.placementMatches < 10, true);
    }
    // Former players' names in one read, not one read each.
    std::vector<unsigned long long> formerIds;
    for (const TeamPlayerStat& stat : playerStats) {
        if (!listed.count(stat.steamId)) formerIds.push_back(stat.steamId);
    }
    std::map<unsigned long long, std::string> formerNames;
    repository_.get_shown_names(formerIds, formerNames);
    for (const TeamPlayerStat& stat : playerStats) {
        if (listed.count(stat.steamId)) continue;
        pushPlayer(stat.steamId, formerNames[stat.steamId], "former", 0, 0, true, false);
    }
    result.set("players", std::move(playerList));

    // Activity: raw played_at stamps for the last 60 days; the page bins
    // them into 7x24 in the viewer's local time.
    std::vector<long long> times;
    repository_.played_at_since(teamId, caller.now - kHeatmapDays * 86400LL, times);
    json::Value activity = json::Value::array();
    for (long long at : times) activity.push_back(at);
    result.set("activity", std::move(activity));
    result.set("activityDays", kHeatmapDays);

    // Availability, and the nudge for a top-8 team without any.
    std::vector<TeamAvailabilityRow> blocks;
    repository_.get_availability(teamId, blocks);
    json::Value blockList = json::Value::array();
    for (const TeamAvailabilityRow& block : blocks) {
        json::Value entry = json::Value::object();
        entry.set("day", block.dayOfWeek);
        entry.set("start", block.startMinute);
        entry.set("end", block.endMinute);
        blockList.push_back(std::move(entry));
    }
    result.set("availability", std::move(blockList));
    result.set("availabilityNudge", blocks.empty() && rank > 0 && rank <= 8);

    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    result.set("canEditAvailability", onTeam && me.teamId == teamId && (me.role == "owner" || me.role == "manager"));
    result.set("matchesTotal", total);
    result.set("now", caller.now);
    return ok(std::move(result));
}

// Request: a team's matches.
TeamHttpReply TeamService::act_team_matches(const Caller& caller)
{
    const unsigned long long teamId = id_of(caller.params["teamId"]);
    const unsigned long long seasonId = id_of(caller.params["seasonId"]);
    long long page = caller.params["page"].as_integer(0);
    long long pageSize = caller.params["pageSize"].as_integer(20);
    if (page < 0) page = 0;
    if (pageSize < 1) pageSize = 20;
    if (pageSize > 100) pageSize = 100;
    std::vector<TeamMatchRow> rows;
    int total = 0;
    if (!repository_.list_matches(teamId, seasonId, static_cast<int>(page * pageSize), static_cast<int>(pageSize), rows, total)) {
        return fail(503, "Match history read failed: " + repository_.last_error());
    }
    json::Value list = json::Value::array();
    for (const TeamMatchRow& row : rows) {
        list.push_back(match_json(row, teamId));
    }
    json::Value result = json::Value::object();
    result.set("matches", std::move(list));
    result.set("total", total);
    result.set("page", page);
    result.set("pageSize", pageSize);
    return ok(std::move(result));
}

/**
 * One match in full: the result from the viewer's side, both teams with
 * their standing in that season (as it is NOW -- the table is recomputed,
 * not snapshotted) and every player's line from the map, with what the
 * same map did to their Elo. Anyone the gate admits may read any match;
 * a scoreboard is public the moment it is played.
 */
TeamHttpReply TeamService::act_match_get(const Caller& caller)
{
    const unsigned long long matchId = id_of(caller.params["matchId"]);
    TeamMatchRow match;
    bool found = false;
    if (!repository_.get_match(matchId, match, found)) {
        return fail(503, "Match read failed: " + repository_.last_error());
    }
    if (!found) {
        return fail(404, "That match does not exist.");
    }

    // The perspective: the viewer's own team when they were in it, else A.
    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    const unsigned long long perspective =
        onTeam && (me.teamId == match.teamAId || me.teamId == match.teamBId) ? me.teamId : match.teamAId;
    json::Value result = json::Value::object();
    result.set("match", match_json(match, perspective));

    TeamSeasonRow season;
    bool hasSeason = false;
    if (match.seasonId != 0) {
        repository_.get_season(match.seasonId, season, hasSeason);
    }
    result.set("season", hasSeason ? season_json(season) : json::Value());

    // Standing in that season, for both.
    std::vector<TeamSeasonPointsRow> rows;
    std::map<unsigned long long, int> ranks;
    int teamsRanked = 0;
    if (match.seasonId != 0 && leaderboard_locked(caller.config, match.seasonId, rows, ranks)) {
        for (const auto& entry : ranks) {
            if (entry.second > 0) ++teamsRanked;
        }
    }
    const auto pointsRowFor = [&rows](unsigned long long teamId) -> const TeamSeasonPointsRow* {
        for (const TeamSeasonPointsRow& row : rows) {
            if (row.teamId == teamId) return &row;
        }
        return nullptr;
    };

    std::vector<TeamMatchPlayerRow> players;
    if (!repository_.list_match_players(matchId, players)) {
        return fail(503, "Match read failed: " + repository_.last_error());
    }
    std::vector<unsigned long long> steamIds;
    for (const TeamMatchPlayerRow& player : players) steamIds.push_back(player.steamId);
    std::map<unsigned long long, std::string> names;
    repository_.get_shown_names(steamIds, names);
    std::map<unsigned long long, TeamRepository::EloChange> elo;
    repository_.elo_changes_for_match(match.serverMatchId, elo);
    std::map<unsigned long long, std::string> thumbs;
    repository_.get_logo_thumbs({match.teamAId, match.teamBId}, thumbs);

    json::Value teams = json::Value::array();
    for (int side = 0; side < 2; ++side) {
        const bool isA = side == 0;
        const unsigned long long teamId = isA ? match.teamAId : match.teamBId;
        json::Value team = json::Value::object();
        team.set("teamId", id_text(teamId));
        team.set("name", isA ? match.teamAName : match.teamBName);
        team.set("tag", isA ? match.teamATag : match.teamBTag);
        team.set("logo64", thumbs.count(teamId) ? thumbs[teamId] : std::string());
        team.set("rounds", isA ? match.roundsA : match.roundsB);
        team.set("pointsDelta", (match.farmed || match.voidedAt != 0) ? 0 : (isA ? match.pointsDeltaA : match.pointsDeltaB));
        team.set("winner", match.winnerTeamId != 0 && match.winnerTeamId == teamId);
        team.set("mine", teamId == perspective);
        const TeamSeasonPointsRow* standing = pointsRowFor(teamId);
        json::Value standingJson = json::Value::object();
        standingJson.set("rank", ranks.count(teamId) ? ranks[teamId] : 0);
        standingJson.set("teamsRanked", teamsRanked);
        standingJson.set("points", standing ? shown_points(caller.config, standing->points) : 0);
        standingJson.set("wins", standing ? standing->wins : 0);
        standingJson.set("losses", standing ? standing->losses : 0);
        standingJson.set("roundDiff", standing ? standing->roundDiff : 0);
        standingJson.set("matchesPlayed", standing ? standing->matchesPlayed : 0);
        standingJson.set("minMatches", caller.config.i("team_reward_min_matches"));
        team.set("standing", std::move(standingJson));
        json::Value lines = json::Value::array();
        int kills = 0, deaths = 0, headshots = 0, damage = 0;
        for (const TeamMatchPlayerRow& player : players) {
            if (player.teamId != teamId) continue;
            json::Value line = json::Value::object();
            line.set("steamId", id_text(player.steamId));
            line.set("name", names.count(player.steamId) ? names[player.steamId] : std::string());
            line.set("kills", player.kills);
            line.set("deaths", player.deaths);
            line.set("headshots", player.headshots);
            line.set("damage", player.damage);
            line.set("rounds", player.roundsWon + player.roundsLost);
            line.set("disconnected", player.disconnected);
            const auto change = elo.find(player.steamId);
            line.set("eloKnown", change != elo.end());
            line.set("eloBefore", change != elo.end() ? change->second.before : 0);
            line.set("eloAfter", change != elo.end() ? change->second.after : 0);
            line.set("eloDelta", change != elo.end() ? change->second.delta : 0);
            line.set("placement", change != elo.end() && change->second.placement);
            kills += player.kills;
            deaths += player.deaths;
            headshots += player.headshots;
            damage += player.damage;
            lines.push_back(std::move(line));
        }
        team.set("players", std::move(lines));
        json::Value totals = json::Value::object();
        totals.set("kills", kills);
        totals.set("deaths", deaths);
        totals.set("headshots", headshots);
        totals.set("damage", damage);
        team.set("totals", std::move(totals));
        teams.push_back(std::move(team));
    }
    result.set("teams", std::move(teams));
    result.set("rounds", match.roundsA + match.roundsB);
    result.set("now", caller.now);
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// Availability
// ---------------------------------------------------------------------------

// Request: the times a team can play.
TeamHttpReply TeamService::act_availability_get(const Caller& caller)
{
    const unsigned long long teamId = id_of(caller.params["teamId"]);
    std::vector<TeamAvailabilityRow> blocks;
    if (!repository_.get_availability(teamId, blocks)) {
        return fail(503, "Availability read failed: " + repository_.last_error());
    }
    json::Value list = json::Value::array();
    for (const TeamAvailabilityRow& block : blocks) {
        json::Value entry = json::Value::object();
        entry.set("day", block.dayOfWeek);
        entry.set("start", block.startMinute);
        entry.set("end", block.endMinute);
        list.push_back(std::move(entry));
    }
    json::Value result = json::Value::object();
    result.set("teamId", id_text(teamId));
    result.set("availability", std::move(list));
    return ok(std::move(result));
}

// Request: save those times.
TeamHttpReply TeamService::act_availability_set(const Caller& caller)
{
    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    if (!onTeam || (me.role != "owner" && me.role != "manager")) {
        return fail(403, "Only the owner or a manager can set the team's availability.");
    }
    // Blocks arrive as {day, start, end} in UTC minutes. Merged per day so
    // painting two touching hours stores one block.
    std::map<int, std::vector<std::pair<int, int>>> perDay;
    const json::Value& blocks = caller.params["blocks"];
    if (!blocks.is_array() || blocks.size() > 7 * 48) {
        return fail(400, "Send the availability as a list of blocks.");
    }
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        const json::Value& block = blocks[i];
        const int day = static_cast<int>(block["day"].as_integer(-1));
        const int start = static_cast<int>(block["start"].as_integer(-1));
        const int end = static_cast<int>(block["end"].as_integer(-1));
        if (day < 0 || day > 6 || start < 0 || end > 1440 || start >= end) {
            return fail(400, "A block is a day 0-6 with start < end inside 0-1440 minutes.");
        }
        perDay[day].emplace_back(start, end);
    }
    std::vector<TeamAvailabilityRow> merged;
    for (auto& entry : perDay) {
        std::sort(entry.second.begin(), entry.second.end());
        int currentStart = -1;
        int currentEnd = -1;
        for (const auto& block : entry.second) {
            if (currentStart < 0) {
                currentStart = block.first;
                currentEnd = block.second;
            } else if (block.first <= currentEnd) {
                currentEnd = std::max(currentEnd, block.second);
            } else {
                TeamAvailabilityRow row;
                row.dayOfWeek = entry.first;
                row.startMinute = currentStart;
                row.endMinute = currentEnd;
                merged.push_back(row);
                currentStart = block.first;
                currentEnd = block.second;
            }
        }
        if (currentStart >= 0) {
            TeamAvailabilityRow row;
            row.dayOfWeek = entry.first;
            row.startMinute = currentStart;
            row.endMinute = currentEnd;
            merged.push_back(row);
        }
    }
    if (!repository_.replace_availability(me.teamId, merged, caller.steamId, caller.now)) {
        return fail(503, "Availability could not be saved: " + repository_.last_error());
    }
    json::Value payload = json::Value::object();
    payload.set("teamId", id_text(me.teamId));
    broadcast_locked("availability", payload);
    json::Value result = json::Value::object();
    result.set("blocks", static_cast<long long>(merged.size()));
    result.set("message", merged.empty() ? "Availability cleared." : "Availability saved.");
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// Admin: void a match, adjust points
// ---------------------------------------------------------------------------

TeamHttpReply TeamService::act_admin_match_void(const Caller& caller)
{
    const unsigned long long matchId = id_of(caller.params["matchId"]);
    const std::string reason = caller.params["reason"].as_string();
    std::string error;
    if (!repository_.void_match(matchId, caller.steamId, reason, caller.now, error)) {
        return fail(409, error);
    }
    repository_.audit_admin_action(caller.steamId, "team_match_void", 0,
                                   "match=" + std::to_string(matchId) + " reason=" + reason);
    log("admin " + std::to_string(caller.steamId) + " voided team match " + std::to_string(matchId));
    broadcast_locked("match", json::Value::object());
    json::Value result = json::Value::object();
    result.set("message", "Match voided; both teams' points were recomputed.");
    return ok(std::move(result));
}

// Staff request: give or take points.
TeamHttpReply TeamService::act_admin_points_adjust(const Caller& caller)
{
    const unsigned long long teamId = id_of(caller.params["teamId"]);
    unsigned long long seasonId = id_of(caller.params["seasonId"]);
    const long long delta = caller.params["delta"].as_integer(0);
    const std::string reason = caller.params["reason"].as_string();
    if (delta == 0 || delta < -1000 || delta > 1000) {
        return fail(400, "A points adjustment is a non-zero number up to 1000 either way.");
    }
    if (reason.size() < 3) {
        return fail(400, "Give a reason.");
    }
    if (seasonId == 0) {
        TeamSeasonRow season;
        bool found = false;
        default_season_locked(caller.now, season, found);
        if (!found) {
            return fail(409, "No team season to adjust.");
        }
        seasonId = season.seasonId;
    }
    TeamRow team;
    bool found = false;
    if (!repository_.get_team(teamId, team, found) || !found) {
        return fail(404, "That team does not exist.");
    }
    if (!repository_.add_points_adjustment(teamId, seasonId, delta, reason, caller.steamId, caller.now)) {
        return fail(503, "The adjustment could not be saved: " + repository_.last_error());
    }
    repository_.audit_admin_action(caller.steamId, "team_points_adjust", 0,
                                   "team=" + std::to_string(teamId) + " season=" + std::to_string(seasonId) +
                                       " delta=" + std::to_string(delta) + " reason=" + reason);
    std::vector<TeamMemberRow> members;
    repository_.list_members(teamId, members);
    for (const TeamMemberRow& member : members) {
        notify_locked(member.steamId, "points", "Team points adjusted",
                      std::string(delta > 0 ? "+" : "") + std::to_string(delta) + " points: " + reason, "{}", caller.now);
    }
    broadcast_locked("match", json::Value::object());
    json::Value result = json::Value::object();
    result.set("message", team.name + ": " + (delta > 0 ? "+" : "") + std::to_string(delta) + " points.");
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// Team notifications (the Major uses them). Matches booked for a set time
// were here until 24 Dec 2026; their old rows stay in
// team_scheduled_challenges, untouched.
// ---------------------------------------------------------------------------

// Team challenges and matches booked for a set time were here until 24 Dec 2026
// (the owner: "Gone"); the dispatcher answers an older launcher.
void TeamService::notify_team_locked(unsigned long long teamId, bool managersOnly, const std::string& kind,
                                     const std::string& title, const std::string& detail,
                                     const std::string& payload, long long now)
{
    std::vector<TeamMemberRow> members;
    repository_.list_members(teamId, members);
    for (const TeamMemberRow& member : members) {
        if (!managersOnly || member.role == "owner" || member.role == "manager") {
            notify_locked(member.steamId, kind, title, detail, payload, now);
        }
    }
}

}  // namespace cs
