#pragma once
// ---------------------------------------------------------------------------
// League points (24 Dec 2026, step 3 of the new League).
//
// Scores the normal 5v5 matches LeagueRecord saved: one row per match, map
// and team, worked out ONCE from what was saved when the lobby formed (the
// team, the five, the opponent) and how the map ended. Nothing here reads
// the database or the clock: TeamService feeds it the saved records in the
// order the lobbies formed, so a match scored the moment it ends and the
// same match scored weeks later in a catch-up give the same row.
//
// The rules are the ones players are told in the League rules post
// (the owner's decisions, page 1b of "Meeting jobs 20 Dec 2026"):
//   * against a mixed side a win is 3 and a loss 0; against a five 4 and 1;
//   * the side that gave up gets 0, the other side its normal win;
//   * a draw is 1 against a mixed side and 2 against a five;
//   * under 10 rounds without anybody giving up does not count;
//   * one team on four places of both sides does not count for anyone;
//   * "home and away": against the same five (three or more of the same
//     players) only 2 matches a season count. A weekly limit exists as a
//     setting but is off (0): the post does not have one;
//   * score = (points + 5 x 2) / (matches + 5), shown with two decimals;
//   * ties: round difference (at most 10 a match), then the score from the
//     matches against fives only, then more matches played, then the team
//     that got there first (its last counted match formed earlier).
//
// Header-only and free of the host, so the tests can include it alone.
// ---------------------------------------------------------------------------
#include "csgo_project/league_record.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace cs {
namespace league_points {

// Why a saved match did not count. Stored in league_scores.reason and shown
// to players in their language (lg.reason.<code>). Never empty when a row
// is not scored.
inline constexpr const char* kReasonUnfinished = "unfinished";  // under 10 rounds, nobody gave up
inline constexpr const char* kReasonSameTeam = "same_team";     // one team on four places of both sides
inline constexpr const char* kReasonSameFive = "same_five";     // home and away against this five used up
inline constexpr const char* kReasonNoSeason = "no_season";     // played in a gap between two league seasons
inline constexpr const char* kReasonLate = "late";              // its result came after the season's table closed

inline constexpr const char* kResultWin = "win";
inline constexpr const char* kResultLoss = "loss";
inline constexpr const char* kResultDraw = "draw";
inline constexpr const char* kResultGaveUp = "gave_up";

/** The numbers, from team_config so the admin panel can change them. */
struct Rules {
    int winMixed = 3;
    int lossMixed = 0;
    int winFive = 4;
    int lossFive = 1;
    int drawMixed = 1;
    int drawFive = 2;
    int minRounds = 10;
    int sameFivePerSeason = 2;  // 0 = no limit
    int sameFivePerWeek = 0;    // 0 = no limit (the owner decided only the season limit)
    int sameFivePlayers = 3;    // this many of the same players make it "the same five"
    int startMatches = 5;       // every team starts with 5 matches of 2 points
    int startAverage = 2;
    int roundDiffCap = 10;
};

/** One row of league_scores. */
struct ScoreRow {
    std::string lobbyId;
    int mapNumber = 0;
    unsigned long long teamId = 0;
    unsigned long long seasonId = 0;
    int side = 0;
    long long formedAt = 0;
    long long playedAt = 0;
    std::string map;
    unsigned long long opponentTeamId = 0;  // the team the other side played for; 0 = none
    bool opponentFive = false;
    std::vector<unsigned long long> opponentPlayers;
    std::string result;  // kResultWin, kResultLoss, kResultDraw or kResultGaveUp
    int points = 0;      // 0 when not scored
    int roundsFor = 0;
    int roundsAgainst = 0;
    int roundDiff = 0;   // capped at Rules::roundDiffCap either way
    bool scored = false;
    std::string reason;  // empty when scored
    long long scoredAt = 0;
    // For the Fair play check (step 9): an admin took the match out. Not set
    // by anything yet; a removed row counts for nothing.
    long long removedAt = 0;

    bool counts() const { return scored && removedAt == 0; }
};

/** How many of `a` are also in `b`. */
inline int shared_players(const std::vector<unsigned long long>& a, const std::vector<unsigned long long>& b)
{
    int shared = 0;
    for (const unsigned long long id : a) {
        if (id != 0 && std::find(b.begin(), b.end(), id) != b.end()) {
            ++shared;
        }
    }
    return shared;
}

namespace detail {

// Days since 1970-01-01 for a civil date (Howard Hinnant's algorithm).
inline long long days_from_civil(long long y, unsigned m, unsigned d)
{
    y -= m <= 2 ? 1 : 0;
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097LL + static_cast<long long>(doe) - 719468LL;
}

inline long long floor_div(long long a, long long b)
{
    return a / b - ((a % b != 0) && ((a < 0) != (b < 0)) ? 1 : 0);
}

// The year of a UTC moment.
inline long long year_of(long long seconds)
{
    long long z = floor_div(seconds, 86400) + 719468;
    const long long era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned m = mp < 10 ? mp + 3 : mp - 9;
    return static_cast<long long>(yoe) + era * 400 + (m <= 2 ? 1 : 0);
}

// 01:00 UTC on the last Sunday of a month: when UK summer time starts
// (March) or ends (October).
inline long long last_sunday_one_am(long long year, unsigned month)
{
    const long long firstOfNext = month == 12 ? days_from_civil(year + 1, 1, 1) : days_from_civil(year, month + 1, 1);
    const long long last = firstOfNext - 1;
    // 1970-01-01 was a Thursday: (days + 4) % 7 is 0 on a Sunday.
    const long long back = ((last + 4) % 7 + 7) % 7;
    return (last - back) * 86400 + 3600;
}

}  // namespace detail

/** Seconds UK clocks are ahead of UTC at this moment: 3600 in summer time, else 0. */
inline long long uk_offset(long long utc)
{
    const long long year = detail::year_of(utc);
    return utc >= detail::last_sunday_one_am(year, 3) && utc < detail::last_sunday_one_am(year, 10) ? 3600 : 0;
}

/** The UK week (Monday 00:00 to Sunday 24:00, UK clock) a moment falls in, as the day number of its Monday. */
inline long long uk_week(long long utc)
{
    const long long day = detail::floor_div(utc + uk_offset(utc), 86400);
    // 1970-01-01 was a Thursday: (day + 3) % 7 is 0 on a Monday.
    return day - (((day + 3) % 7) + 7) % 7;
}

/**
 * Scores one side of a saved match. `earlier` holds this team's rows of the
 * same season that were stored before, oldest first; only the counted ones
 * matter, for "home and away". Only call it for a side with a team.
 */
inline ScoreRow score_side(const LeagueLobbyRecord& record, const LeagueResult& result, int side,
                           unsigned long long seasonId, const std::vector<ScoreRow>& earlier, const Rules& rules,
                           long long now)
{
    const std::size_t me = side == 0 ? 0 : 1;
    const std::size_t them = 1 - me;
    const LeagueSide& mine = record.sides[me];
    const LeagueSide& other = record.sides[them];

    ScoreRow row;
    row.lobbyId = record.lobbyId;
    row.mapNumber = record.mapNumber;
    row.teamId = mine.teamId;
    row.seasonId = seasonId;
    row.side = static_cast<int>(me);
    row.formedAt = record.formedAt;
    row.playedAt = result.playedAt;
    row.map = result.map;
    row.opponentTeamId = other.teamId;
    row.opponentFive = other.oneParty && other.players.size() == 5;
    for (const LeagueSeat& seat : other.players) {
        row.opponentPlayers.push_back(seat.steamId);
    }
    row.roundsFor = result.rounds[me];
    row.roundsAgainst = result.rounds[them];
    row.roundDiff = std::max(-rules.roundDiffCap, std::min(rules.roundDiffCap, row.roundsFor - row.roundsAgainst));
    row.scoredAt = now;
    if (result.winnerSide == static_cast<int>(me)) {
        row.result = kResultWin;
    } else if (result.winnerSide == static_cast<int>(them)) {
        row.result = result.forfeit ? kResultGaveUp : kResultLoss;
    } else {
        row.result = kResultDraw;
    }

    if (record.sameTeam) {
        row.reason = kReasonSameTeam;
        return row;
    }
    // Given up: counts at any round, but only with a winner. Otherwise 10 rounds.
    const bool finished = result.forfeit ? result.winnerSide == 0 || result.winnerSide == 1
                                         : result.rounds[0] + result.rounds[1] >= rules.minRounds;
    if (!finished) {
        row.reason = kReasonUnfinished;
        return row;
    }
    if (row.opponentFive && (rules.sameFivePerSeason > 0 || rules.sameFivePerWeek > 0)) {
        int season = 0;
        int week = 0;
        const long long thisWeek = uk_week(row.formedAt);
        for (const ScoreRow& before : earlier) {
            if (!before.counts() || !before.opponentFive || before.seasonId != seasonId ||
                shared_players(row.opponentPlayers, before.opponentPlayers) < rules.sameFivePlayers) {
                continue;
            }
            ++season;
            if (uk_week(before.formedAt) == thisWeek) {
                ++week;
            }
        }
        if ((rules.sameFivePerSeason > 0 && season >= rules.sameFivePerSeason) ||
            (rules.sameFivePerWeek > 0 && week >= rules.sameFivePerWeek)) {
            row.reason = kReasonSameFive;
            return row;
        }
    }
    if (row.result == kResultWin) {
        row.points = row.opponentFive ? rules.winFive : rules.winMixed;
    } else if (row.result == kResultLoss) {
        row.points = row.opponentFive ? rules.lossFive : rules.lossMixed;
    } else if (row.result == kResultDraw) {
        row.points = row.opponentFive ? rules.drawFive : rules.drawMixed;
    } else {
        row.points = 0;  // gave up
    }
    row.scored = true;
    return row;
}

/**
 * A not-counted row for a match that is never scored on its points: played
 * between two seasons, or its result came after the season closed. Kept so
 * the team page can say why.
 */
inline ScoreRow unscored_side(const LeagueLobbyRecord& record, const LeagueResult& result, int side,
                              unsigned long long seasonId, const char* reason, long long now)
{
    Rules any;
    // Scored as an unfinished match first, so the figures are filled in the same way.
    LeagueResult stopped = result;
    stopped.forfeit = false;
    stopped.rounds[0] = 0;
    stopped.rounds[1] = 0;
    ScoreRow row = score_side(record, stopped, side, seasonId, {}, any, now);
    row.roundsFor = result.rounds[side == 0 ? 0 : 1];
    row.roundsAgainst = result.rounds[side == 0 ? 1 : 0];
    row.roundDiff = std::max(-any.roundDiffCap, std::min(any.roundDiffCap, row.roundsFor - row.roundsAgainst));
    if (result.winnerSide == side) {
        row.result = kResultWin;
    } else if (result.winnerSide == 1 - side) {
        row.result = result.forfeit ? kResultGaveUp : kResultLoss;
    } else {
        row.result = kResultDraw;
    }
    row.points = 0;
    row.scored = false;
    row.reason = reason;
    return row;
}

/** True when two fives count as "the same five": this many of the same players. */
inline bool same_five(const std::vector<unsigned long long>& a, const std::vector<unsigned long long>& b,
                      const Rules& rules)
{
    return shared_players(a, b) >= rules.sameFivePlayers;
}

/** One team's line in the table, summed from its counted rows. */
struct Standing {
    unsigned long long teamId = 0;
    long long points = 0;
    int matches = 0;
    int wins = 0;
    int losses = 0;  // given up included
    int draws = 0;
    int roundDiff = 0;
    long long fivePoints = 0;
    int fiveMatches = 0;
    long long lastFormedAt = 0;  // its latest counted match: "who got there first"
};

/** Sums the counted rows, team by team. Rows that do not count add nothing. */
inline std::map<unsigned long long, Standing> standings(const std::vector<ScoreRow>& rows)
{
    std::map<unsigned long long, Standing> out;
    for (const ScoreRow& row : rows) {
        if (!row.counts()) {
            continue;
        }
        Standing& line = out[row.teamId];
        line.teamId = row.teamId;
        line.points += row.points;
        ++line.matches;
        if (row.result == kResultWin) {
            ++line.wins;
        } else if (row.result == kResultDraw) {
            ++line.draws;
        } else {
            ++line.losses;
        }
        line.roundDiff += row.roundDiff;
        if (row.opponentFive) {
            line.fivePoints += row.points;
            ++line.fiveMatches;
        }
        line.lastFormedAt = std::max(line.lastFormedAt, row.formedAt);
    }
    return out;
}

/** a/b against c/d without rounding: -1, 0 or 1. Denominators are positive. */
inline int compare_fractions(long long a, long long b, long long c, long long d)
{
    const long long left = a * d;
    const long long right = c * b;
    return left < right ? -1 : left > right ? 1 : 0;
}

/** True when `l` is placed above `r`. */
inline bool ranks_above(const Standing& l, const Standing& r, const Rules& rules)
{
    const long long start = static_cast<long long>(rules.startMatches) * rules.startAverage;
    const int score = compare_fractions(l.points + start, l.matches + rules.startMatches, r.points + start,
                                        r.matches + rules.startMatches);
    if (score != 0) return score > 0;
    if (l.roundDiff != r.roundDiff) return l.roundDiff > r.roundDiff;
    const int fives = compare_fractions(l.fivePoints + start, l.fiveMatches + rules.startMatches, r.fivePoints + start,
                                        r.fiveMatches + rules.startMatches);
    if (fives != 0) return fives > 0;
    if (l.matches != r.matches) return l.matches > r.matches;
    if (l.lastFormedAt != r.lastFormedAt) return l.lastFormedAt < r.lastFormedAt;
    return l.teamId < r.teamId;
}

/** The score with two decimals, rounded half up: "2.00". */
inline std::string score_text(long long points, int matches, const Rules& rules)
{
    const long long top = points + static_cast<long long>(rules.startMatches) * rules.startAverage;
    const long long bottom = static_cast<long long>(matches) + rules.startMatches;
    if (bottom <= 0) {
        return "0.00";
    }
    const long long hundredths = (top * 200 + bottom) / (2 * bottom);
    std::string cents = std::to_string(hundredths % 100);
    if (cents.size() < 2) {
        cents.insert(cents.begin(), '0');
    }
    return std::to_string(hundredths / 100) + "." + cents;
}

/** The sum behind the score, for players to check: "(19 + 10) / (7 + 5)". */
inline std::string score_sum(long long points, int matches, const Rules& rules)
{
    return "(" + std::to_string(points) + " + " +
           std::to_string(static_cast<long long>(rules.startMatches) * rules.startAverage) + ") / (" +
           std::to_string(matches) + " + " + std::to_string(rules.startMatches) + ")";
}

}  // namespace league_points
}  // namespace cs
