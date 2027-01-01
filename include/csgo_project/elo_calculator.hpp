// The rating sums for one map, and the list of rank tiers. No database.

#pragma once

#include <string>
#include <vector>

namespace cs {

// The rating change for one completed map. No database, no network, no globals,
// so it can be tested by itself. EloService loads the players, calls
// compute_elo_deltas() and saves the results.
//
// THIS IS THE PLAIN TEXTBOOK SUM, on purpose: a team that was expected to win
// gains little, a team that was not gains a lot, and everybody on a team moves
// by the same amount. The one our own servers used is not part of this
// release. Put your own in compute_elo_deltas().
struct EloConfig {
    double kFactor = 32.0;      // the most one map can move a player
    double expectScale = 400.0; // rating apart for 10 to 1 odds

    int placementMatchCount = 10;
    double disconnectPenalty = -30.0;  // for leaving, whoever won

    // Everyone starts at startingRating; ratings never drop below minimumRating.
    int startingRating = 1000;
    int minimumRating = 0;
};

// One player's inputs for the map being scored.
struct EloPlayerInput {
    unsigned long long steamId = 0;
    int team = 0;  // 0 or 1, matching EloMatchInput::teamRounds
    int kills = 0;
    int deaths = 0;
    // Kills that were headshots. Recorded, never scored.
    int headshots = 0;
    // Rounds this player was the round MVP. Recorded, never scored.
    int mvps = 0;
    int damage = 0;
    bool disconnected = false;  // left and did not return before match end
    // Current persisted state, loaded by the caller.
    int ratingBefore = 1000;
    int placementMatchesPlayed = 0;
};

struct EloMatchInput {
    int teamRounds[2] = {0, 0};
    // Winning team index (0/1), or -1 for no winner (tie / abandoned).
    int winnerTeam = -1;
    bool wingman = false;
    std::vector<EloPlayerInput> players;
};

struct EloPlayerResult {
    unsigned long long steamId = 0;
    int ratingBefore = 0;
    int ratingAfter = 0;
    int delta = 0;  // ratingAfter - ratingBefore (after the floor is applied)
    bool wasPlacementMatch = false;
    bool disconnected = false;
    double expectedResult = 0.5;  // the player's team's chance of winning
};

// Computes every player's rating change for one map. Results are returned in
// the same order as input.players.
std::vector<EloPlayerResult> compute_elo_deltas(const EloMatchInput& match,
                                                const EloConfig& config = EloConfig());

// The team's chance of winning, from the two teams' average ratings.
double elo_expected_result(double teamAverage, double otherAverage, double scale);

// Display-only rank tier derived from a rating — computed on read, never
// stored. "Star" 3000+, then A1..E3 in 200-point bands down to 0.
std::string rank_tier_for_rating(int rating);

// One rank and the lowest rating that holds it.
struct RankStep {
    std::string tier;
    int from = 0;
};

// Every rank, lowest first, with the rating each one starts at (23 Dec 2026,
// for the next rank bar). Read off rank_tier_for_rating itself, so there is
// still only one ladder: change that function and this follows.
const std::vector<RankStep>& rank_ladder();

}  // namespace cs
