// TeamService: the new League's points (24 Dec 2026, step 3).
//
// LeagueRecord saves every normal 5v5 lobby's sides when it forms and its
// result when it ends (step 1). This file turns those
// saved records into league_scores rows, once each, reads the table back
// for the leaderboard, and closes a finished season: its prizes and its
// Major wait until its last matches are counted.
//
// HOW NOTHING COUNTS TWICE OR CHANGES LATER
//   * league_scores has one row per (lobby, map, team), and a stored row is
//     never written again (league_record.cpp store_scores).
//   * The scorer only reads what was saved when the lobby formed: the team,
//     the five, the opponent. A match scored weeks late gives the same row.
//   * Lobbies are scored in the order they FORMED (then by lobby id). Only
//     "home and away" depends on that order, so a lobby waits only while an
//     earlier lobby of its team against the same five has no result yet, for
//     at most 4 hours, and while anything is still only in memory. A lobby
//     that ended unplayed (nobody accepted, no server) holds nothing.
//     Within those 4 hours the live order and a catch-up give the same rows;
//     a result that comes more than 4 hours after its lobby formed is scored
//     when it comes, after later matches of its team.
//   * A read or write that fails stops the round. Nothing is ever stored as
//     "not counted" because something could not be read; the next round, a
//     minute later, tries again.
//   * The table is summed from the rows when it is read: no running total.
//   * Nothing here touches team_lobbies or team_season_points, so normal
//     rank and the old league are left exactly as they were.
//
// CLOSING A SEASON (prizes and the Major)
//   When a season of the new league finishes (by its date, or an admin
//   ending it by hand), team_config league_season_close_<id> = "counting".
//   It stays so until every saved match of it is counted (always, however
//   late) and no match of it is still being played (waited for until 4
//   hours after the end: that limit is only for results that never come).
//   Points switched off, or counting that keeps failing, keep it waiting,
//   and the admin page says why. Then: "paying" (from here on a late result
//   is stored as not counted, so the table cannot move), the prizes through
//   the ledger and the Major (one per season), each on its own, then
//   "done". The mark is saved, so a restart carries on with only what is not
//   done: the ledger and the Major's key refuse a second payment or Major.
//   A prize that cannot be given, or might already have been, goes on the
//   admin's list (team_service_rewards.cpp) and holds up nobody.
//   A season an admin makes already over is never marked: it pays nothing by
//   itself, as before (Pay again on the Rewards page).
#include "csgo_project/league_points.hpp"
#include "csgo_project/team_config.hpp"
#include "csgo_project/team_service.hpp"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <set>
#include <utility>

namespace cs {

namespace {

constexpr long long kLeagueScoreSeconds = 60;            // a round of scoring at most once a minute
constexpr int kLeagueScoreBatch = 200;                   // results looked at in one round
constexpr long long kLeagueOpenLobbySeconds = 4 * 3600;  // a lobby with no result holds later ones this long
constexpr long long kLeagueCloseAfterSeconds = 4 * 3600; // matches still being played are waited for this long after the end
constexpr long long kLeagueCloseRetrySeconds = 600;      // prizes or a Major that failed: tried again this often
constexpr int kLeagueCloseTriesPerRun = 6;               // ... this many times in one host run, then left to Pay again
constexpr int kLeagueMatchesShown = 100;                 // newest rows the team page lists
const char* const kCloseKeyPrefix = "league_season_close_";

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

int int_of(long long value)
{
    return static_cast<int>(std::max<long long>(-1000000, std::min<long long>(1000000, value)));
}

/** The new league season a lobby formed in: the latest one whose window holds that moment. */
const TeamSeasonRow* season_for(const std::vector<TeamSeasonRow>& seasons, long long formedAt)
{
    const TeamSeasonRow* found = nullptr;
    for (const TeamSeasonRow& season : seasons) {
        if (season.startsAt <= formedAt && formedAt < season.endsAt &&
            (found == nullptr || season.startsAt > found->startsAt)) {
            found = &season;
        }
    }
    return found;
}

/** The first new league season that starts after a moment, or null. */
const TeamSeasonRow* season_after(const std::vector<TeamSeasonRow>& seasons, long long formedAt)
{
    const TeamSeasonRow* found = nullptr;
    for (const TeamSeasonRow& season : seasons) {
        if (season.startsAt > formedAt && (found == nullptr || season.startsAt < found->startsAt)) {
            found = &season;
        }
    }
    return found;
}

/** (formed_at, lobby id): the order lobbies are scored in. */
bool formed_before(long long atA, const std::string& idA, long long atB, const std::string& idB)
{
    return atA != atB ? atA < atB : idA < idB;
}

/** A lobby of one team that later lobbies of the same team may have to wait for. */
struct Waiting {
    unsigned long long teamId = 0;
    long long formedAt = 0;
    std::string lobbyId;
    bool opponentFive = false;
    std::vector<unsigned long long> opponentPlayers;
};

}  // namespace

std::string TeamService::league_close_key(unsigned long long seasonId)
{
    return kCloseKeyPrefix + std::to_string(seasonId);
}

league_points::Rules TeamService::league_rules(const Config& config) const
{
    league_points::Rules rules;
    rules.winMixed = int_of(config.i("league_points_win"));
    rules.lossMixed = int_of(config.i("league_points_loss"));
    rules.winFive = int_of(config.i("league_points_win_five"));
    rules.lossFive = int_of(config.i("league_points_loss_five"));
    rules.drawMixed = int_of(config.i("league_points_draw"));
    rules.drawFive = int_of(config.i("league_points_draw_five"));
    rules.minRounds = int_of(config.i("league_min_rounds"));
    rules.sameFivePerSeason = int_of(config.i("team_same_five_per_season"));
    rules.sameFivePerWeek = int_of(config.i("team_same_five_per_week"));
    rules.startMatches = int_of(config.i("league_start_matches"));
    rules.startAverage = int_of(config.i("league_start_average"));
    return rules;
}

json::Value TeamService::league_rules_json(const Config& config) const
{
    const league_points::Rules rules = league_rules(config);
    json::Value out = json::Value::object();
    out.set("minRounds", rules.minRounds);
    out.set("sameFivePerSeason", rules.sameFivePerSeason);
    out.set("startMatches", rules.startMatches);
    out.set("startAverage", rules.startAverage);
    return out;
}

bool TeamService::new_league_season_locked(const Config& config, const TeamSeasonRow& season) const
{
    return !old_league_season_locked(config, season);
}

void TeamService::league_score_failed_locked(const std::string& what)
{
    // Once a round at most (a round a minute).
    log("league points: " + what + " (nothing was stored for it; tried again in a minute)");
    leagueScoreFailing_ = true;
}

// Scores saved matches with no score row yet, in the order their lobbies formed.
// Once a minute.
void TeamService::score_league_locked(const Config& config, long long now)
{
    if (!config.b("league_points_on") || now < newLeagueStart_) {
        return;
    }
    if (lastLeagueScoreAt_ != 0 && now - lastLeagueScoreAt_ < kLeagueScoreSeconds) {
        return;
    }
    lastLeagueScoreAt_ = now;
    // Something still only in memory (the database was away) formed before
    // what is stored after it: score nothing until it is stored too.
    if (league_.waiting() > 0) {
        return;
    }
    std::vector<TeamSeasonRow> all;
    if (!repository_.list_seasons(all)) {
        league_score_failed_locked("the team seasons could not be read: " + repository_.last_error());
        return;
    }
    std::vector<TeamSeasonRow> seasons;
    for (const TeamSeasonRow& season : all) {
        if (new_league_season_locked(config, season)) {
            seasons.push_back(season);
        }
    }
    if (seasons.empty()) {
        return;  // the first new season is made by rollover_locked
    }
    // The lobbies still being played are read FIRST: a result saved between
    // the two reads is then in the second, never in neither.
    std::vector<LeagueOpenLobby> open;
    if (!league_.unfinished(std::max(newLeagueStart_, now - kLeagueOpenLobbySeconds), open)) {
        league_score_failed_locked("the matches still being played could not be read");
        return;
    }
    std::vector<LeagueUnscored> todo;
    if (!league_.unscored(newLeagueStart_, kLeagueScoreBatch, todo)) {
        league_score_failed_locked("the saved matches could not be read");
        return;
    }
    if (todo.empty()) {
        if (leagueScoreFailing_) {
            log("league points: reading and storing work again");
            leagueScoreFailing_ = false;
        }
        return;
    }

    const league_points::Rules rules = league_rules(config);
    std::vector<Waiting> waiting;
    for (const LeagueOpenLobby& lobby : open) {
        waiting.push_back(Waiting{lobby.teamId, lobby.formedAt, lobby.lobbyId, lobby.opponentFive, lobby.opponentPlayers});
    }
    std::map<std::pair<unsigned long long, unsigned long long>, std::vector<league_points::ScoreRow>> earlier;
    int stored = 0;
    bool failed = false;
    bool held = false;
    for (const LeagueUnscored& item : todo) {
        LeagueLobbyRecord record;
        const LeagueRead read = league_.find(item.result.lobbyId, item.result.mapNumber, record);
        if (read == LeagueRead::CouldNotRead) {
            league_score_failed_locked("lobby " + item.result.lobbyId + " could not be read");
            failed = true;
            break;
        }
        if (read == LeagueRead::NeverSaved) {
            continue;  // its sides were found beside the result a moment ago; next round
        }
        // One row per team: when one team was a five on BOTH sides (a team
        // of eight or more split up), its row is the first side's, and it does not count.
        std::vector<int> sides;
        for (int side = 0; side < 2; ++side) {
            const unsigned long long team = record.sides[static_cast<std::size_t>(side)].teamId;
            if (team != 0 && (side == 0 || team != record.sides[0].teamId)) {
                sides.push_back(side);
            }
        }
        if (sides.empty()) {
            continue;
        }

        // Which season: the one it formed in. In a gap between two seasons it
        // never counts, once a later season exists; before that it waits.
        const TeamSeasonRow* season = season_for(seasons, record.formedAt);
        const TeamSeasonRow* listedIn = season;
        const char* forcedReason = nullptr;
        if (season == nullptr) {
            listedIn = season_after(seasons, record.formedAt);
            if (listedIn == nullptr) {
                continue;  // no season yet: nothing later can be scored for it either
            }
            forcedReason = league_points::kReasonNoSeason;
        } else {
            const auto mark = config.values.find(league_close_key(season->seasonId));
            if (mark != config.values.end() && mark->second != "counting") {
                forcedReason = league_points::kReasonLate;  // the season's table is closed
            }
        }

        // Only "home and away" depends on the order: wait only for an earlier
        // lobby of the same team against the same five.
        bool wait = false;
        if (forcedReason == nullptr) {
            for (const int side : sides) {
                const LeagueSide& mine = record.sides[static_cast<std::size_t>(side)];
                const LeagueSide& other = record.sides[static_cast<std::size_t>(1 - side)];
                const bool otherFive = other.oneParty && other.players.size() == 5;
                if (!otherFive) {
                    continue;
                }
                std::vector<unsigned long long> otherPlayers;
                for (const LeagueSeat& seat : other.players) otherPlayers.push_back(seat.steamId);
                for (const Waiting& before : waiting) {
                    if (before.teamId == mine.teamId && before.opponentFive &&
                        formed_before(before.formedAt, before.lobbyId, record.formedAt, record.lobbyId) &&
                        league_points::same_five(before.opponentPlayers, otherPlayers, rules)) {
                        wait = true;
                    }
                }
            }
        }
        if (wait) {
            // Later lobbies of its teams against the same five wait behind it.
            for (const int side : sides) {
                const LeagueSide& other = record.sides[static_cast<std::size_t>(1 - side)];
                Waiting entry{record.sides[static_cast<std::size_t>(side)].teamId, record.formedAt, record.lobbyId,
                              other.oneParty && other.players.size() == 5, {}};
                for (const LeagueSeat& seat : other.players) entry.opponentPlayers.push_back(seat.steamId);
                waiting.push_back(std::move(entry));
            }
            held = true;
            continue;
        }

        std::vector<league_points::ScoreRow> rows;
        for (const int side : sides) {
            const unsigned long long team = record.sides[static_cast<std::size_t>(side)].teamId;
            const auto key = std::make_pair(team, listedIn->seasonId);
            auto found = earlier.find(key);
            if (found == earlier.end()) {
                std::vector<league_points::ScoreRow> before;
                if (!league_.scores(listedIn->seasonId, team, before)) {
                    failed = true;
                    break;
                }
                found = earlier.emplace(key, std::move(before)).first;
            }
            const bool already = std::any_of(found->second.begin(), found->second.end(),
                                             [&](const league_points::ScoreRow& row) {
                                                 return row.lobbyId == record.lobbyId &&
                                                        row.mapNumber == record.mapNumber;
                                             });
            if (already) {
                continue;
            }
            rows.push_back(forcedReason != nullptr
                               ? league_points::unscored_side(record, item.result, side, listedIn->seasonId,
                                                              forcedReason, now)
                               : league_points::score_side(record, item.result, side, listedIn->seasonId,
                                                           found->second, rules, now));
        }
        if (failed) {
            league_score_failed_locked("the scores of a team could not be read");
            break;
        }
        if (!league_.store_scores(rows)) {
            league_score_failed_locked("the scores of lobby " + record.lobbyId + " could not be stored");
            failed = true;
            break;
        }
        for (league_points::ScoreRow& row : rows) {
            ++stored;
            log("league points: " + record.lobbyId + " team " + std::to_string(row.teamId) + " " + row.result +
                (row.scored ? ", " + std::to_string(row.points) + " point(s)" : ", does not count (" + row.reason + ")"));
            earlier[std::make_pair(row.teamId, row.seasonId)].push_back(std::move(row));
        }
    }
    if (!failed && leagueScoreFailing_) {
        log("league points: reading and storing work again");
        leagueScoreFailing_ = false;
    }
    if (stored > 0) {
        json::Value payload = json::Value::object();
        payload.set("league", true);
        broadcast_locked("match", payload);
    }
    // A full batch with nothing held back: carry on next tick, not in a minute.
    if (!failed && !held && static_cast<int>(todo.size()) == kLeagueScoreBatch) {
        lastLeagueScoreAt_ = 0;
    }
}

// Closes finished new league seasons once their last matches are counted (at
// most 4 hours after the end): then the prizes and the Major. See the top of
// team_service_league_points.cpp.
void TeamService::close_league_seasons_locked(const Config& config, long long now)
{
    std::vector<TeamSeasonRow> seasons;
    if (!repository_.list_seasons(seasons)) {
        return;  // decided on the next tick; what the pages show stays as it was
    }
    std::set<unsigned long long> counting;
    std::map<unsigned long long, std::string> notes;
    for (const TeamSeasonRow& season : seasons) {
        if (season.status != "finished" || !new_league_season_locked(config, season)) {
            continue;
        }
        const unsigned long long id = season.seasonId;
        const std::string key = league_close_key(id);
        const auto mark = config.values.find(key);
        const std::string state = mark == config.values.end() ? std::string() : mark->second;
        // Marked when it finished; a mark that could not be saved is kept in
        // memory (countingSeasons_) until it can.
        if (state == "done" || (state.empty() && countingSeasons_.count(id) == 0)) {
            continue;
        }
        // "Being counted" for players and the refusals: until the table is
        // closed. While it pays, only the admin note says what is left.
        if (state != "paying") {
            counting.insert(id);
        }
        if (state.empty() && !repository_.set_config(key, "counting", 0)) {
            notes[id] = "Its end could not be saved yet; tried again in a moment.";
            continue;
        }

        if (state != "paying") {
            // 1. Every saved match is counted first: never pay from a table
            //    that still has matches waiting to be counted. After a restart
            //    the scorer has run in this same tick before this.
            if (!config.b("league_points_on")) {
                notes[id] = "League points are switched off, so its last matches cannot be counted. The prizes and "
                            "the Major wait until they are switched on again.";
                continue;
            }
            if (league_.waiting() > 0) {
                notes[id] = "Matches are still being saved. The prizes and the Major wait for them.";
                continue;
            }
            if (leagueScoreFailing_) {
                notes[id] = "Counting its last matches keeps failing (the host log says why). The prizes and the "
                            "Major wait rather than pay from an unfinished table.";
                continue;
            }
            int unscored = 0;
            // From where the scorer starts, so nothing it never looks at can hold the season.
            if (!league_.unscored_count(std::max(season.startsAt, newLeagueStart_), season.endsAt, unscored)) {
                notes[id] = "Its saved matches could not be read. The prizes and the Major wait.";
                continue;
            }
            if (unscored > 0) {
                notes[id] = std::to_string(unscored) + " finished match(es) of it are still being counted.";
                continue;
            }
            // 2. Matches still being played when it ended: waited for, but
            //    only until 4 hours after the end. This is the only thing the
            //    4 hours is for: a result that never comes.
            if (now < season.endsAt + kLeagueCloseAfterSeconds) {
                std::vector<LeagueOpenLobby> open;
                if (!league_.unfinished(std::max(season.startsAt, now - kLeagueOpenLobbySeconds), open)) {
                    notes[id] = "The matches still being played could not be read. The prizes and the Major wait.";
                    continue;
                }
                const bool stillOpen = std::any_of(open.begin(), open.end(), [&](const LeagueOpenLobby& lobby) {
                    return lobby.formedAt >= season.startsAt && lobby.formedAt < season.endsAt;
                });
                if (stillOpen) {
                    notes[id] = "Waiting for matches that were still being played when it ended, at the latest 4 "
                                "hours after the end.";
                    continue;
                }
            }
            // From here the table cannot move: a later result is stored as late.
            if (!repository_.set_config(key, "paying", 0)) {
                notes[id] = "Its table could not be closed yet; tried again in a moment.";
                continue;
            }
            closeTries_.erase(id);
            counting.erase(id);
            log("season '" + season.name + "': every match is counted, the table is closed; prizes and the Major follow");
        }

        // 3. The prizes and the Major, each on its own: one cannot hold up the
        //    other. A prize that cannot be given is on the admin's list (the
        //    ledger) and holds up nobody. What failed for another reason is
        //    tried again every 10 minutes, at most 6 times in this host's run;
        //    after that the rest is left to Pay again.
        std::pair<long long, int>& tries = closeTries_[id];
        if (tries.second > 0 && now - tries.first < kLeagueCloseRetrySeconds) {
            const auto previous = closeNotes_.find(id);
            if (previous != closeNotes_.end()) {
                notes[id] = previous->second;
            }
            continue;
        }
        tries.first = now;
        ++tries.second;
        bool prizesDone = false;
        std::string prizeProblem;
        json::Value summary;
        std::string error;
        if (pay_league_rewards_locked(season, 0, now, summary, error)) {
            log("season '" + season.name + "' rewards: " + summary.serialize());
            const long long failed = summary["failed"].as_integer(0);
            prizesDone = failed == 0;
            if (!prizesDone) {
                prizeProblem = std::to_string(failed) + " prize(s) could not be paid yet";
            }
        } else {
            prizeProblem = "the prizes could not be paid yet: " + error;
            log("season '" + season.name + "' rewards NOT paid yet: " + error);
        }
        bool majorDone = false;
        {
            Major existing;
            bool found = false;
            if (load_major_locked(id, existing, found) && found) {
                majorDone = true;
            } else {
                Major major;
                std::string majorError;
                if (create_major_locked(season, now, major, majorError)) {
                    majorDone = true;
                } else if (load_major_locked(id, existing, found) && found) {
                    majorDone = true;  // "already has a Major"
                } else {
                    log("season '" + season.name + "': the Major was not made yet: " + majorError);
                }
            }
        }
        const bool lastTry = tries.second >= kLeagueCloseTriesPerRun;
        if (majorDone && (prizesDone || lastTry)) {
            if (repository_.set_config(key, "done", 0)) {
                counting.erase(id);
                closeTries_.erase(id);
                log("season '" + season.name + "' is closed: the Major is made" +
                    (prizesDone ? std::string(" and the prizes are paid")
                                : "; " + prizeProblem + ", left to Pay again on the Rewards page"));
                continue;
            }
        }
        std::string note = "The table is closed.";
        if (!majorDone) {
            note += " The Major could not be made yet; tried again every 10 minutes.";
        }
        if (!prizeProblem.empty()) {
            note += " Prizes: " + prizeProblem + "; tried again every 10 minutes.";
        }
        notes[id] = note;
    }
    countingSeasons_ = std::move(counting);
    closeNotes_ = std::move(notes);
}

// The new league's table: rows summed from league_scores, sorted by the league's
// rules.
bool TeamService::league_leaderboard_locked(const Config& config, const TeamSeasonRow& season,
                                            std::vector<TeamSeasonPointsRow>& rowsOut,
                                            std::map<unsigned long long, int>& rankOut)
{
    rowsOut.clear();
    rankOut.clear();
    std::vector<league_points::ScoreRow> scores;
    if (!league_.scores(season.seasonId, 0, scores)) {
        return false;
    }
    if (!repository_.list_season_points(season.seasonId, rowsOut)) {
        return false;
    }
    const std::map<unsigned long long, league_points::Standing> lines = league_points::standings(scores);
    std::set<unsigned long long> listed;
    for (TeamSeasonPointsRow& row : rowsOut) {
        listed.insert(row.teamId);
    }
    // A team that played and was disbanded since keeps its place.
    for (const auto& entry : lines) {
        if (listed.count(entry.first) != 0) {
            continue;
        }
        TeamRow team;
        bool found = false;
        if (!repository_.get_team(entry.first, team, found)) {
            return false;
        }
        if (!found) {
            continue;
        }
        TeamSeasonPointsRow row;
        row.teamId = team.teamId;
        row.name = team.name;
        row.tag = team.tag;
        row.createdAt = team.createdAt;
        row.disbandedAt = team.disbandedAt;
        row.memberCount = team.memberCount;
        rowsOut.push_back(std::move(row));
    }
    for (TeamSeasonPointsRow& row : rowsOut) {
        // Only league_scores counts in a new season; the old table stays as it was.
        row.seasonId = season.seasonId;
        row.points = 0;
        row.wins = 0;
        row.losses = 0;
        row.roundDiff = 0;
        row.matchesPlayed = 0;
        const auto line = lines.find(row.teamId);
        if (line != lines.end()) {
            row.points = line->second.points;
            row.wins = line->second.wins;
            row.losses = line->second.losses;
            row.roundDiff = line->second.roundDiff;
            row.matchesPlayed = line->second.matches;
        }
    }
    const league_points::Rules rules = league_rules(config);
    std::stable_sort(rowsOut.begin(), rowsOut.end(), [&](const TeamSeasonPointsRow& l, const TeamSeasonPointsRow& r) {
        const auto lp = lines.find(l.teamId);
        const auto rp = lines.find(r.teamId);
        // Teams that have not played sit below every team that has, oldest team first.
        if ((lp == lines.end()) != (rp == lines.end())) return lp != lines.end();
        if (lp == lines.end()) return l.createdAt != r.createdAt ? l.createdAt < r.createdAt : l.teamId < r.teamId;
        return league_points::ranks_above(lp->second, rp->second, rules);
    });
    int rank = 0;
    for (const TeamSeasonPointsRow& row : rowsOut) {
        rankOut[row.teamId] = ++rank;
    }
    return true;
}

/**
 * league_matches {teamId, seasonId?}: a team's matches in a new league
 * season, newest first, each with its points or why it did not count, and
 * the sum behind the team's score. Public, like a scoreboard.
 */
TeamHttpReply TeamService::act_league_matches(const Caller& caller)
{
    const unsigned long long teamId = id_of(caller.params["teamId"]);
    if (teamId == 0) {
        return fail(400, "Which team?");
    }
    unsigned long long seasonId = id_of(caller.params["seasonId"]);
    TeamSeasonRow season;
    bool hasSeason = false;
    if (seasonId == 0) {
        default_season_locked(caller.now, season, hasSeason);
    } else if (!repository_.get_season(seasonId, season, hasSeason)) {
        return fail(503, "The season could not be read: " + repository_.last_error());
    }
    json::Value result = json::Value::object();
    result.set("league", hasSeason && new_league_season_locked(caller.config, season));
    result.set("seasonId", hasSeason ? std::to_string(season.seasonId) : std::string());
    result.set("seasonName", hasSeason ? season.name : std::string());
    result.set("minMatches", caller.config.i("team_reward_min_matches"));
    result.set("pointsOn", caller.config.b("league_points_on"));
    result.set("rules", league_rules_json(caller.config));
    result.set("counting", hasSeason && countingSeasons_.count(season.seasonId) != 0);
    json::Value list = json::Value::array();
    if (!hasSeason || !new_league_season_locked(caller.config, season)) {
        result.set("matches", std::move(list));
        result.set("total", 0);
        return ok(std::move(result));
    }
    std::vector<league_points::ScoreRow> rows;
    if (!league_.scores(season.seasonId, teamId, rows)) {
        return fail(503, "The league matches could not be read. Try again in a moment.");
    }
    const league_points::Rules rules = league_rules(caller.config);
    const std::map<unsigned long long, league_points::Standing> lines = league_points::standings(rows);
    const auto line = lines.find(teamId);
    const league_points::Standing mine = line != lines.end() ? line->second : league_points::Standing{};
    result.set("points", mine.points);
    result.set("counted", mine.matches);
    result.set("score", league_points::score_text(mine.points, mine.matches, rules));
    result.set("scoreSum", league_points::score_sum(mine.points, mine.matches, rules));
    result.set("total", static_cast<long long>(rows.size()));

    std::map<unsigned long long, TeamRow> teams;
    int shown = 0;
    for (auto it = rows.rbegin(); it != rows.rend() && shown < kLeagueMatchesShown; ++it, ++shown) {
        const league_points::ScoreRow& row = *it;
        json::Value entry = json::Value::object();
        entry.set("lobbyId", row.lobbyId);
        entry.set("mapNumber", row.mapNumber);
        entry.set("map", row.map);
        entry.set("formedAt", row.formedAt);
        entry.set("playedAt", row.playedAt);
        entry.set("result", row.result);
        entry.set("roundsFor", row.roundsFor);
        entry.set("roundsAgainst", row.roundsAgainst);
        entry.set("opponentFive", row.opponentFive);
        entry.set("counted", row.counts());
        entry.set("points", row.counts() ? row.points : 0);
        entry.set("reason", row.removedAt != 0 ? std::string("removed") : row.reason);
        entry.set("opponentId", row.opponentTeamId != 0 ? std::to_string(row.opponentTeamId) : std::string());
        std::string opponentName;
        std::string opponentTag;
        if (row.opponentTeamId != 0) {
            auto known = teams.find(row.opponentTeamId);
            if (known == teams.end()) {
                TeamRow team;
                bool found = false;
                if (repository_.get_team(row.opponentTeamId, team, found) && found) {
                    known = teams.emplace(row.opponentTeamId, team).first;
                }
            }
            if (known != teams.end()) {
                opponentName = known->second.name;
                opponentTag = known->second.tag;
            }
        }
        entry.set("opponentName", opponentName);
        entry.set("opponentTag", opponentTag);
        list.push_back(std::move(entry));
    }
    result.set("matches", std::move(list));
    return ok(std::move(result));
}

}  // namespace cs
