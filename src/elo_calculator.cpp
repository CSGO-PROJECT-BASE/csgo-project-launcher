// The rating sums for one map, and the list of rank tiers. No database. What
// other files may use from here is listed in elo_calculator.hpp.

#include "csgo_project/elo_calculator.hpp"

#include <algorithm>
#include <cmath>

namespace cs {

double elo_expected_result(double teamAverage, double otherAverage, double scale)
{
    return 1.0 / (1.0 + std::pow(10.0, (otherAverage - teamAverage) / std::max(1.0, scale)));
}

// Computes every player's rating change for one map. Results are returned in the
// same order as input.players.
std::vector<EloPlayerResult> compute_elo_deltas(const EloMatchInput& match, const EloConfig& config)
{
    double sum[2] = {0.0, 0.0};
    int count[2] = {0, 0};
    for (const EloPlayerInput& player : match.players) {
        if (player.team == 0 || player.team == 1) {
            sum[player.team] += player.ratingBefore;
            ++count[player.team];
        }
    }
    double expected[2] = {0.5, 0.5};
    if (count[0] > 0 && count[1] > 0) {
        expected[0] = elo_expected_result(sum[0] / count[0], sum[1] / count[1], config.expectScale);
        expected[1] = 1.0 - expected[0];
    }

    std::vector<EloPlayerResult> results;
    results.reserve(match.players.size());
    for (const EloPlayerInput& player : match.players) {
        EloPlayerResult result;
        result.steamId = player.steamId;
        result.ratingBefore = player.ratingBefore;
        result.disconnected = player.disconnected;
        result.wasPlacementMatch = player.placementMatchesPlayed < config.placementMatchCount;

        double delta = 0.0;
        if (player.disconnected) {
            delta = config.disconnectPenalty;
        } else if (player.team == 0 || player.team == 1) {
            result.expectedResult = expected[player.team];
            const double score = match.winnerTeam < 0 ? 0.5 : match.winnerTeam == player.team ? 1.0 : 0.0;
            delta = config.kFactor * (score - result.expectedResult);
        }
        result.ratingAfter =
            std::max(config.minimumRating, player.ratingBefore + static_cast<int>(std::llround(delta)));
        result.delta = result.ratingAfter - result.ratingBefore;
        results.push_back(result);
    }
    return results;
}

// Display-only rank tier derived from a rating — computed on read, never stored.
// "Star" 3000+, then A1..E3 in 200-point bands down to 0.
std::string rank_tier_for_rating(int rating)
{
    if (rating >= 3000) return "Star";
    static const char* kTiers[] = {
        // 2800+ down to 0-199, one tier per 200 points.
        "A1", "A2", "A3", "B1", "B2", "B3", "C1", "C2", "C3",
        "D1", "D2", "D3", "E1", "E2", "E3",
    };
    const int clamped = std::max(rating, 0);
    const int band = std::min(2800 / 200, (2999 - std::min(clamped, 2999)) / 200);
    return kTiers[band];
}

const std::vector<RankStep>& rank_ladder()
{
    // Walked once, a point at a time, writing down every rating where the
    // name changes. 10000 is far past the top rank, so the last step is the
    // top whatever the bands become.
    static const std::vector<RankStep> ladder = [] {
        std::vector<RankStep> steps;
        for (int rating = 0; rating <= 10000; ++rating) {
            std::string tier = rank_tier_for_rating(rating);
            if (steps.empty() || steps.back().tier != tier) {
                steps.push_back({std::move(tier), rating});
            }
        }
        return steps;
    }();
    return ladder;
}

}  // namespace cs
