// ---------------------------------------------------------------------------
// End-of-season rank rewards.
//
// The interesting half of this feature is not "does A1 get eight cheap cases".
// It is the three properties that make a LAZY, OBSERVED rollover safe:
//
//   * ten launchers may notice the same season boundary at the same instant,
//     and exactly one payout must happen;
//   * a run may crash and be resumed by a different launcher, and the resumed
//     run must pay the SAME bundle rather than roll a new one;
//   * granting cases and crediting money are two writes with no shared commit,
//     so the failure that matters is the one BETWEEN them -- and a retry must
//     finish the payout without paying either half twice.
//
// None of that can be exercised against MariaDB in a suite that runs anywhere,
// which is exactly why SeasonRewardStore exists. FakeStore below is a store
// that can be told to fail on any specific step, so every one of those cases
// is an ordinary unit test with an ordinary assertion.
//
// Build and run:  tools/run_season_rewards_tests.sh
// ---------------------------------------------------------------------------

#include "csgo_project/season_rewards.hpp"

#include <algorithm>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const std::string& what)
{
    if (condition) {
        std::printf("  ok   %s\n", what.c_str());
        return;
    }
    std::printf("  FAIL %s\n", what.c_str());
    ++failures;
}

void check_equal(long long actual, long long expected, const std::string& what)
{
    check(actual == expected,
          what + " (expected " + std::to_string(expected) + ", got " + std::to_string(actual) + ")");
}

// ---------------------------------------------------------------------------
// A store that lives in memory and can be made to fail on cue.
//
// It is deliberately faithful about the two things the real one guarantees and
// nothing else: claim_grant is an INSERT IGNORE that hands back the STORED row
// when it loses, and credit_wallet is keyed so the same key can only ever
// apply once. Everything a test needs to arrange -- a crash, a refusal, a
// second launcher already holding the run -- is a flag.
// ---------------------------------------------------------------------------
class FakeStore : public cs::SeasonRewardStore {
public:
    std::vector<cs::SeasonRewardTier> tiers = cs::default_season_reward_tiers();
    std::vector<cs::SeasonRewardBand> bands = cs::default_season_reward_bands();
    std::vector<cs::SeasonParticipant> participants;

    std::map<std::pair<int, unsigned long long>, cs::SeasonRewardGrant> grants;
    std::map<int, cs::SeasonRewardRun> runs;
    std::map<unsigned long long, long long> wallets;
    std::set<std::string> walletKeys;

    // What actually happened, so a test can assert on the side effects rather
    // than only on the ledger's opinion of them.
    std::vector<std::pair<unsigned long long, std::vector<std::string>>> grantCalls;
    std::vector<std::pair<unsigned long long, long long>> creditCalls;

    // The rating each player was reset to, and a switch to refuse the reset.
    std::map<unsigned long long, int> resetCalls;
    // The same for the Wingman rating, which resets in its own table.
    std::map<unsigned long long, int> wingmanResetCalls;
    bool failReset = false;

    // Failure switches.
    bool failGrantFor = false;
    unsigned long long failGrantSteamId = 0;
    unsigned long long stopAfterGrantSteamId = 0;  // simulates a crash mid-payout

    struct Stopped {};

    bool load_tiers(std::vector<cs::SeasonRewardTier>& out, std::string&) override
    {
        out = tiers;
        return true;
    }
    bool load_bands(std::vector<cs::SeasonRewardBand>& out, std::string&) override
    {
        out = bands;
        return true;
    }
    bool load_participants(std::time_t, std::time_t, std::vector<cs::SeasonParticipant>& out,
                           std::string&) override
    {
        out = participants;
        return true;
    }

    bool claim_run(int seasonNumber, unsigned long long actor, std::time_t now,
                   std::time_t staleAfter, cs::SeasonRewardRun& runOut, bool& ownedOut,
                   std::string&) override
    {
        ownedOut = false;
        const auto found = runs.find(seasonNumber);
        if (found == runs.end()) {
            cs::SeasonRewardRun run;
            run.seasonNumber = seasonNumber;
            run.startedAt = now;
            run.runBy = actor;
            runs[seasonNumber] = run;
            runOut = run;
            ownedOut = true;
            return true;
        }
        runOut = found->second;
        if (runOut.finishedAt != 0) {
            return true;
        }
        if (runOut.startedAt > now - staleAfter) {
            return true;  // somebody is working on it
        }
        found->second.startedAt = now;
        found->second.runBy = actor;
        runOut = found->second;
        ownedOut = true;
        return true;
    }

    bool finish_run(const cs::SeasonRewardRun& run, std::string&) override
    {
        runs[run.seasonNumber] = run;
        return true;
    }

    bool claim_grant(cs::SeasonRewardGrant& rowInOut, bool& insertedOut, std::string&) override
    {
        const auto key = std::make_pair(rowInOut.seasonNumber, rowInOut.steamId);
        const auto found = grants.find(key);
        if (found == grants.end()) {
            grants[key] = rowInOut;
            insertedOut = true;
            return true;
        }
        insertedOut = false;
        rowInOut = found->second;  // the STORED row wins, roll and all
        return true;
    }

    bool update_grant(const cs::SeasonRewardGrant& row, std::string&) override
    {
        const auto key = std::make_pair(row.seasonNumber, row.steamId);
        // cases_json is never rewritten by the real UPDATE either: the roll is
        // decided once, when the row is created.
        const std::string storedRoll = grants[key].casesJson;
        grants[key] = row;
        grants[key].casesJson = storedRoll;
        return true;
    }

    bool load_grants(int seasonNumber, std::vector<cs::SeasonRewardGrant>& out,
                     std::string&) override
    {
        out.clear();
        for (const auto& entry : grants) {
            if (entry.first.first == seasonNumber) {
                out.push_back(entry.second);
            }
        }
        return true;
    }

    bool load_runs(int, std::vector<cs::SeasonRewardRun>& out, std::string&) override
    {
        out.clear();
        for (const auto& entry : runs) {
            out.push_back(entry.second);
        }
        return true;
    }

    bool grant_cases(unsigned long long steamId, const std::vector<std::string>& names,
                     std::string& errorOut) override
    {
        if (failGrantFor && steamId == failGrantSteamId) {
            errorOut = "grant refused by the test";
            return false;
        }
        grantCalls.emplace_back(steamId, names);
        if (stopAfterGrantSteamId != 0 && steamId == stopAfterGrantSteamId) {
            // The crash. Thrown rather than returned, because a return would
            // let the engine tidy up -- and the whole point of this case is
            // that nothing got to tidy up.
            throw Stopped{};
        }
        return true;
    }

    bool credit_wallet(unsigned long long steamId, long long cents, const std::string&,
                       const std::string& refKey, unsigned long long, const std::string&,
                       long long& balanceAfterOut, bool& alreadyAppliedOut,
                       std::string&) override
    {
        alreadyAppliedOut = false;
        if (!walletKeys.insert(refKey).second) {
            alreadyAppliedOut = true;
            balanceAfterOut = wallets[steamId];
            return true;
        }
        creditCalls.emplace_back(steamId, cents);
        wallets[steamId] += cents;
        balanceAfterOut = wallets[steamId];
        return true;
    }

    bool reset_ratings(const std::vector<cs::SeasonRatingReset>& resets, std::string& errorOut) override
    {
        if (failReset) {
            errorOut = "reset refused by the test";
            return false;
        }
        for (const cs::SeasonRatingReset& reset : resets) {
            (reset.wingman ? wingmanResetCalls : resetCalls)[reset.steamId] = reset.rating;
        }
        return true;
    }

    // Everyone with a rank, for the reset-everyone rule (4 Dec 2026).
    std::vector<cs::SeasonRatingReset> rated;
    bool failRated = false;
    bool load_rated_players(std::vector<cs::SeasonRatingReset>& out, std::string& errorOut) override
    {
        if (failRated) {
            errorOut = "rated players refused by the test";
            return false;
        }
        out = rated;
        return true;
    }
};

cs::SeasonParticipant player(unsigned long long steamId, int rating, const char* tier,
                             int placements = 10, bool banned = false,
                             int seasonGames = cs::kSeasonRewardMinGames)
{
    cs::SeasonParticipant entry;
    entry.steamId = steamId;
    entry.rating = rating;
    entry.tierName = tier;
    entry.placementMatches = placements;
    entry.banned = banned;
    entry.seasonGames = seasonGames;
    return entry;
}

// A pool with enough in every band that nothing fails for want of a case.
cs::SeasonRewardPool full_pool()
{
    cs::SeasonRewardPool pool;
    pool.byBand["cheap"] = {"Cheap A", "Cheap B", "Cheap C"};
    pool.byBand["medium"] = {"Medium A", "Medium B"};
    pool.byBand["expensive"] = {"Expensive A"};
    return pool;
}

// -- the bands ---------------------------------------------------------------

void test_band_edges()
{
    std::printf("band bucketing\n");
    const std::vector<cs::SeasonRewardBand>& bands = cs::default_season_reward_bands();

    // Half-open [lo, hi): every one of these is a boundary somebody could get
    // wrong by one, and the whole feature's fairness rests on them.
    check(cs::band_for_price(bands, 1) == "cheap", "1 cent is cheap");
    check(cs::band_for_price(bands, 499) == "cheap", "499 is cheap");
    check(cs::band_for_price(bands, 500) == "medium", "500 is medium, not cheap");
    check(cs::band_for_price(bands, 999) == "medium", "999 is medium");
    check(cs::band_for_price(bands, 1000) == "expensive", "1000 is expensive, not medium");
    check(cs::band_for_price(bands, 1999) == "expensive", "1999 is expensive");
    check(cs::band_for_price(bands, 2000).empty(), "2000 is above every band");
    check(cs::band_for_price(bands, 999999).empty(), "a knife-priced container is in no band");

    // Zero is "the sheet does not know", not "free". A band starting at 0 must
    // not swallow every unpriced container in the catalog.
    check(cs::band_for_price(bands, 0).empty(), "unpriced is in no band, even though cheap starts at 0");
    check(cs::band_for_price(bands, -5).empty(), "a negative price is in no band");
}

void test_band_validation()
{
    std::printf("band validation\n");
    std::string error;

    check(cs::validate_reward_bands(cs::default_season_reward_bands(), error),
          "the seeded bands are valid");

    check(!cs::validate_reward_bands({}, error), "an empty band set is refused");

    std::vector<cs::SeasonRewardBand> overlapping = {
        {"cheap", 0, 0, 600, 0, 0},
        {"medium", 1, 500, 1000, 0, 0},
    };
    check(!cs::validate_reward_bands(overlapping, error), "overlapping bands are refused");
    check(error.find("overlap") != std::string::npos, "...and the message says so");

    // A GAP is refused as firmly as an overlap: a price range belonging to no
    // band is a set of cases that can never be rewarded, and nothing anywhere
    // would ever say so out loud.
    std::vector<cs::SeasonRewardBand> gapped = {
        {"cheap", 0, 0, 400, 0, 0},
        {"medium", 1, 500, 1000, 0, 0},
    };
    check(!cs::validate_reward_bands(gapped, error), "a gap between bands is refused");

    std::vector<cs::SeasonRewardBand> inverted = {{"cheap", 0, 500, 500, 0, 0}};
    check(!cs::validate_reward_bands(inverted, error), "a band that ends where it starts is refused");

    std::vector<cs::SeasonRewardBand> duplicated = {
        {"cheap", 0, 0, 500, 0, 0},
        {"cheap", 1, 500, 1000, 0, 0},
    };
    check(!cs::validate_reward_bands(duplicated, error), "two bands with one name are refused");

    std::vector<cs::SeasonRewardBand> unnamed = {{"", 0, 0, 500, 0, 0}};
    check(!cs::validate_reward_bands(unnamed, error), "a nameless band is refused");
}

// -- the table ---------------------------------------------------------------

void test_tier_table()
{
    std::printf("the reward table\n");
    const std::vector<cs::SeasonRewardTier>& tiers = cs::default_season_reward_tiers();
    check_equal(static_cast<long long>(tiers.size()), 16, "sixteen tiers are seeded");
    check_equal(static_cast<long long>(cs::season_reward_tier_names().size()), 16,
                "sixteen tier names");

    // Every name the ladder can produce has a row. A tier with no row is a
    // player who plays a whole season and is paid nothing, with no error
    // anywhere -- which is why this is checked by name rather than by count.
    for (const std::string& name : cs::season_reward_tier_names()) {
        check(cs::find_reward_tier(tiers, name) != nullptr, "tier " + name + " has a row");
    }
    check(cs::find_reward_tier(tiers, "A0") == nullptr, "an invented tier has no row");
    check(cs::find_reward_tier(tiers, "") == nullptr, "the empty tier has no row");

    // The image the table was specified from, in the wallet's own unit.
    const cs::SeasonRewardTier* star = cs::find_reward_tier(tiers, "Star");
    check_equal(star->expensive, 2, "Star: expensive");
    check_equal(star->medium, 5, "Star: medium");
    check_equal(star->cheap, 10, "Star: cheap");
    check_equal(star->moneyCents, 5000, "Star: money in cents");

    const cs::SeasonRewardTier* b1 = cs::find_reward_tier(tiers, "B1");
    check_equal(b1->expensive, 1, "B1: expensive");
    check_equal(b1->medium, 4, "B1: medium -- the one row that is 4, not 5");
    check_equal(b1->cheap, 8, "B1: cheap");

    const cs::SeasonRewardTier* e3 = cs::find_reward_tier(tiers, "E3");
    check_equal(e3->expensive, 0, "E3: no expensive cases");
    check_equal(e3->cheap, 2, "E3: two cheap cases");
    check_equal(e3->moneyCents, 0, "E3: no money");
}

void test_tier_validation()
{
    std::printf("tier validation\n");
    std::string error;
    cs::SeasonRewardTier tier = *cs::find_reward_tier(cs::default_season_reward_tiers(), "C1");

    check(cs::validate_reward_tier(tier, error), "a seeded row validates");

    tier.tier = "Bronze";
    check(!cs::validate_reward_tier(tier, error), "an unknown tier name is refused");

    tier = *cs::find_reward_tier(cs::default_season_reward_tiers(), "C1");
    tier.cheap = -1;
    check(!cs::validate_reward_tier(tier, error), "a negative case count is refused");

    tier.cheap = cs::kMaxRewardCasesPerBand + 1;
    check(!cs::validate_reward_tier(tier, error), "more than the cap is refused");

    tier.cheap = cs::kMaxRewardCasesPerBand;
    check(cs::validate_reward_tier(tier, error), "exactly the cap is allowed");

    tier.moneyCents = -1;
    check(!cs::validate_reward_tier(tier, error), "negative money is refused");

    tier.moneyCents = cs::kMaxRewardMoneyCents + 1;
    check(!cs::validate_reward_tier(tier, error), "money over the cap is refused");

    tier.moneyCents = cs::kMaxRewardMoneyCents;
    check(cs::validate_reward_tier(tier, error), "exactly the money cap is allowed");
}

void test_wallet_topup_validation()
{
    std::printf("wallet top-up validation\n");
    std::string error;
    check(!cs::validate_wallet_topup(0, error), "zero is refused");
    check(!cs::validate_wallet_topup(-1, error), "a negative top-up is refused");
    check(error.find("deduction") != std::string::npos,
          "...and says it is a top-up, not a deduction");
    check(cs::validate_wallet_topup(1, error), "one cent is allowed");
    check(cs::validate_wallet_topup(cs::kMaxRewardMoneyCents, error), "exactly the cap is allowed");
    check(!cs::validate_wallet_topup(cs::kMaxRewardMoneyCents + 1, error), "over the cap is refused");
}

// -- the pool ----------------------------------------------------------------

void test_case_names()
{
    std::printf("what counts as a case\n");
    check(cs::is_weapon_case_name("Kilowatt Case"), "Kilowatt Case is a case");
    check(cs::is_weapon_case_name("CS:GO Weapon Case 2"), "the CS:GO weapon cases are cases");
    check(!cs::is_weapon_case_name("Ambush Sticker Capsule"), "a sticker capsule is not a case");
    // The exclusion rule, which is the subtle half: these carry no "Capsule"
    // anywhere and are still sticker containers.
    check(!cs::is_weapon_case_name("EMS Katowice 2014 Legends"), "a 2014 tournament capsule is not a case");
    check(!cs::is_weapon_case_name("Boston 2018 Minor Challengers"), "...nor a Minor one");
    check(!cs::is_weapon_case_name("Antwerp 2022 Nuke Souvenir Package"),
          "a souvenir package is not a case");
    check(!cs::is_weapon_case_name("Stockholm 2021 Legends Patch Pack"), "a patch pack is not a case");
    check(!cs::is_weapon_case_name("AK-47 | Case Hardened"), "a skin named Case Hardened is not a case");
}

void test_pool_building()
{
    std::printf("building the pool\n");
    const std::vector<std::string> candidates = {
        "Cheap Case", "Medium Case", "Expensive Case", "Priceless Case", "Golden Case",
        "Broken Case",
    };
    const std::map<std::string, long long> prices = {
        {"Cheap Case", 100},
        {"Medium Case", 700},
        {"Expensive Case", 1500},
        {"Priceless Case", 0},        // the sheet has no row
        {"Golden Case", 50000},       // above every band
        {"Broken Case", 200},         // priced, banded, but the grant path refuses it
    };

    const cs::SeasonRewardPool pool = cs::build_case_pool(
        candidates, cs::default_season_reward_bands(),
        [&prices](const std::string& name) {
            const auto found = prices.find(name);
            return found == prices.end() ? 0 : found->second;
        },
        [](const std::string& name) { return name != "Broken Case"; });

    check_equal(static_cast<long long>(pool.count("cheap")), 1, "one cheap case");
    check_equal(static_cast<long long>(pool.count("medium")), 1, "one medium case");
    check_equal(static_cast<long long>(pool.count("expensive")), 1, "one expensive case");
    check_equal(pool.unpriced, 1, "the unpriced case is counted, not silently dropped");
    check_equal(pool.unbanded, 1, "the over-priced case is counted separately");
    check_equal(pool.rejected, 1, "the ungrantable case is refused BEFORE anybody is promised it");

    // Every band exists as a key even when empty, so "how big is expensive?"
    // is answerable rather than a missing lookup -- which is what the admin
    // card's empty-band warning reads.
    const cs::SeasonRewardPool empty = cs::build_case_pool(
        {}, cs::default_season_reward_bands(), [](const std::string&) { return 0LL; },
        [](const std::string&) { return true; });
    check(empty.byBand.count("expensive") == 1, "an empty band is still a key");
    check(empty.empty("expensive"), "...and reports itself empty");
}

// -- the roll ----------------------------------------------------------------

void test_roll()
{
    std::printf("rolling a bundle\n");
    const cs::SeasonRewardPool pool = full_pool();
    const cs::SeasonRewardTier* star = cs::find_reward_tier(cs::default_season_reward_tiers(), "Star");

    std::vector<std::string> first;
    std::vector<std::string> second;
    std::string error;
    std::mt19937 rngA{12345};
    std::mt19937 rngB{12345};
    check(cs::roll_reward_cases(*star, pool, rngA, first, error), "Star rolls");
    check(cs::roll_reward_cases(*star, pool, rngB, second, error), "...twice");
    check(first == second, "the same seed rolls the same bundle");
    check_equal(static_cast<long long>(first.size()), 17, "Star gets 10 + 5 + 2 cases");

    // With replacement, which is not a shortcut: a Star bundle asks for ten
    // cheap cases and the cheap band here holds three. Sampling without
    // replacement would either fail or quietly shrink the reward.
    std::size_t expensiveCount = 0;
    for (const std::string& name : first) {
        if (name == "Expensive A") ++expensiveCount;
    }
    check_equal(static_cast<long long>(expensiveCount), 2,
                "both expensive cases come from a band of one -- with replacement");

    // A different seed should not produce an identical seventeen. (It could,
    // with probability about 3^-10; a fixed seed makes that deterministic
    // rather than flaky.)
    std::mt19937 rngC{999};
    std::vector<std::string> third;
    check(cs::roll_reward_cases(*star, pool, rngC, third, error), "another seed rolls");
    check(third != first, "a different seed rolls a different bundle");

    // A tier that wants nothing from a band never looks at it, so an empty
    // band only fails the tiers that actually need it.
    cs::SeasonRewardPool noExpensive = pool;
    noExpensive.byBand["expensive"].clear();
    std::vector<std::string> cases;
    const cs::SeasonRewardTier* e3 = cs::find_reward_tier(cs::default_season_reward_tiers(), "E3");
    check(cs::roll_reward_cases(*e3, noExpensive, rngC, cases, error),
          "E3 rolls fine with no expensive cases in the pool");
    check(!cs::roll_reward_cases(*star, noExpensive, rngC, cases, error),
          "Star REFUSES rather than paying short");
    check(error.find("expensive") != std::string::npos, "...and names the empty band");
}

void test_roll_encoding()
{
    std::printf("recording the roll\n");
    const std::vector<std::string> cases = {"Chroma 3 Case", "AK-47 | Redline", "A \"quoted\" one"};
    std::vector<std::string> decoded;
    check(cs::decode_reward_cases(cs::encode_reward_cases(cases), decoded), "a roll round-trips");
    check(decoded == cases, "...byte for byte, quotes and pipes included");

    check(!cs::decode_reward_cases("", decoded), "an empty string is not a roll");
    check(!cs::decode_reward_cases("not json", decoded), "nonsense is not a roll");
    check(!cs::decode_reward_cases("{\"a\":1}", decoded), "an object is not a roll");
    check(!cs::decode_reward_cases("[1,2]", decoded), "an array of numbers is not a roll");
    check(cs::decode_reward_cases("[]", decoded) && decoded.empty(), "an empty roll is a roll");
}

void test_ref_key()
{
    std::printf("the wallet idempotency key\n");
    // Deterministic BY DESIGN: this string is the whole of the once-only
    // guarantee for the money half. A key with a timestamp in it would make
    // every retry a fresh credit.
    check(cs::season_reward_ref_key(7, 76561197960287930ULL) ==
              cs::season_reward_ref_key(7, 76561197960287930ULL),
          "the same season and player make the same key");
    check(cs::season_reward_ref_key(7, 1) != cs::season_reward_ref_key(8, 1),
          "different seasons make different keys");
    check(cs::season_reward_ref_key(7, 1) != cs::season_reward_ref_key(7, 2),
          "different players make different keys");
}

void test_reset_rounding()
{
    std::printf("the season reset rounding\n");
    // The rule the community was told: nearest 100, a remainder of exactly 50
    // rounds DOWN. 1551 -> 1600, 1550 -> 1500.
    check_equal(cs::season_reset_rating(1551), 1600, "1551 rounds up to 1600");
    check_equal(cs::season_reset_rating(1550), 1500, "1550 rounds DOWN to 1500");
    check_equal(cs::season_reset_rating(1549), 1500, "1549 rounds down to 1500");
    check_equal(cs::season_reset_rating(1500), 1500, "a round rating is unchanged");
    check_equal(cs::season_reset_rating(1600), 1600, "...at any hundred");
    check_equal(cs::season_reset_rating(1649), 1600, "1649 rounds down");
    check_equal(cs::season_reset_rating(1650), 1600, "1650 rounds DOWN, not up");
    check_equal(cs::season_reset_rating(1651), 1700, "1651 rounds up");
    // Stable under repetition -- the whole reason a retried rollover is safe.
    check_equal(cs::season_reset_rating(cs::season_reset_rating(1551)), 1600,
                "rounding a reset rating changes nothing");
    // A zero rating is an absence, not a rank, and is left alone.
    check_equal(cs::season_reset_rating(0), 0, "zero is left untouched");
}

// -- the run -----------------------------------------------------------------

/**
 * One pass of the payout.
 *
 * `seed` is a parameter for one specific reason: a retry that RE-ROLLED
 * instead of re-using the stored bundle would be invisible if every pass used
 * the same generator -- it would roll the identical seventeen cases and the
 * test would pass while the guarantee was broken. Giving the retry a different
 * seed is what makes "it used the stored roll" an assertion rather than a
 * coincidence, and deliberately breaking that branch does now fail the suite.
 */
cs::SeasonRewardOutcome run(FakeStore& store, int season = 7, unsigned long long actor = 0,
                            std::time_t now = 1000000, unsigned int seed = 4242)
{
    std::mt19937 rng{seed};
    return cs::run_season_rewards(store, season, 0, 1, full_pool(), actor, now, rng);
}

void test_pays_once()
{
    std::printf("paying a season\n");
    FakeStore store;
    store.participants = {player(1, 3200, "Star"), player(2, 1500, "C1")};

    const cs::SeasonRewardOutcome first = run(store);
    check(first.started, "the first run claims it");
    check(first.finished, "...and finishes it");
    check_equal(first.players, 2, "two players considered");
    check_equal(first.granted, 2, "two players paid");
    check_equal(first.failed, 0, "nothing failed");
    check_equal(store.wallets[1], 5000, "Star was paid 5000 cents");
    check_equal(store.wallets[2], 500, "C1 was paid 500 cents");
    check_equal(static_cast<long long>(store.grantCalls.size()), 2, "two grants happened");

    // THE WHOLE POINT. A second run over a finished season must be a no-op:
    // no grant, no credit, no second ledger row.
    const std::size_t grantsBefore = store.grantCalls.size();
    const std::size_t creditsBefore = store.creditCalls.size();
    const cs::SeasonRewardOutcome second = run(store);
    check(!second.started, "a second run does not claim a finished season");
    check_equal(static_cast<long long>(store.grantCalls.size()),
                static_cast<long long>(grantsBefore), "no second grant");
    check_equal(static_cast<long long>(store.creditCalls.size()),
                static_cast<long long>(creditsBefore), "no second credit");
    check_equal(store.wallets[1], 5000, "the Star wallet did not move again");
    check(second.message.find("already") != std::string::npos,
          "...and it says the season was already paid");
}

void test_competing_launcher()
{
    std::printf("two launchers, one boundary\n");
    FakeStore store;
    store.participants = {player(1, 3200, "Star")};

    // Launcher A claims and is still working (the run row exists, unfinished
    // and recent). Launcher B must find nothing to do rather than pay again.
    cs::SeasonRewardRun inFlight;
    inFlight.seasonNumber = 7;
    inFlight.startedAt = 1000000;
    inFlight.runBy = 111;
    store.runs[7] = inFlight;

    const cs::SeasonRewardOutcome outcome = run(store, 7, 222, 1000030);
    check(!outcome.started, "the second launcher backs off");
    check(store.grantCalls.empty(), "...and grants nothing");
    check(outcome.message.find("another launcher") != std::string::npos,
          "...and says who has it");

    // The same run, gone quiet for longer than the stale window, is a CRASHED
    // run. Taking it over is safe precisely because the ledger makes repeating
    // the work free.
    const cs::SeasonRewardOutcome takeover =
        run(store, 7, 222, 1000000 + cs::kSeasonRewardRunStaleSeconds + 1);
    check(takeover.started, "a stale run is taken over");
    check_equal(takeover.granted, 1, "...and finished");
}

void test_crash_between_grant_and_credit()
{
    std::printf("a crash between the cases and the money\n");
    FakeStore store;
    store.participants = {player(1, 3200, "Star")};
    store.stopAfterGrantSteamId = 1;

    bool threw = false;
    try {
        run(store);
    } catch (const FakeStore::Stopped&) {
        threw = true;
    }
    check(threw, "the run died after granting the cases");
    check_equal(static_cast<long long>(store.grantCalls.size()), 1, "the cases were granted");
    check(store.creditCalls.empty(), "the money was NOT credited");

    const cs::SeasonRewardGrant& row = store.grants[{7, 1}];
    check(row.status == cs::SeasonRewardStatus::Claimed, "the ledger row is still claimed");
    check(!row.itemsGranted, "the flag never got written -- the crash was before the update");
    check(!row.casesJson.empty(), "but the ROLL is on the row, written before anything was paid");
    const std::string rolled = row.casesJson;

    // The retry. It must re-use the stored roll -- a different bundle would
    // mean the player's cases and their ledger row disagree -- and it must not
    // credit the money twice.
    store.stopAfterGrantSteamId = 0;
    const cs::SeasonRewardOutcome retry =
        run(store, 7, 0, 1000000 + cs::kSeasonRewardRunStaleSeconds + 1, /*seed=*/98765);
    check(retry.started, "the retry takes the crashed run over");
    check_equal(retry.granted, 1, "...and completes the payout");
    check(store.grants[{7, 1}].casesJson == rolled, "the retry re-used the STORED roll");
    check_equal(static_cast<long long>(store.grantCalls.size()), 2,
                "the cases were granted again -- the row never said they landed");
    check(store.grantCalls[0].second == store.grantCalls[1].second,
          "...and it granted exactly the same cases, not a fresh roll");
    check_equal(static_cast<long long>(store.creditCalls.size()), 1, "the money was credited once");
    check_equal(store.wallets[1], 5000, "the wallet holds one reward, not two");
}

void test_credit_key_stops_a_double_pay()
{
    std::printf("the ref key stops a double credit\n");
    FakeStore store;
    store.participants = {player(1, 3200, "Star")};
    run(store);
    check_equal(store.wallets[1], 5000, "paid once");

    // Now pretend the ledger row was lost but the credit was not -- the worst
    // case, and the one the UNIQUE key exists for. Re-running must move no
    // money, because the key collides.
    store.grants.clear();
    store.runs.clear();
    run(store, 7, 0, 2000000);
    check_equal(store.wallets[1], 5000, "the wallet did not move a second time");
    check_equal(static_cast<long long>(store.creditCalls.size()), 1,
                "the second credit never reached the wallet");
}

void test_skips_are_ledgered()
{
    std::printf("who is skipped, and why\n");
    FakeStore store;
    store.participants = {
        player(1, 3200, "Star"),
        player(2, 1500, "C1", 10, /*banned=*/true),
        player(3, 1500, "C1", 3),  // still in placements
    };

    const cs::SeasonRewardOutcome outcome = run(store);
    check_equal(outcome.granted, 1, "one player paid");
    check_equal(outcome.skipped, 2, "two players skipped");
    check_equal(static_cast<long long>(store.grantCalls.size()), 1, "only one grant happened");

    // Skipped, not omitted: "why did I not get paid?" is a support question,
    // and a row that answers it is the difference between a minute and an hour.
    check(store.grants[{7, 2}].status == cs::SeasonRewardStatus::Skipped, "the banned player has a row");
    check(store.grants[{7, 2}].error.find("Banned") != std::string::npos, "...saying they were banned");
    check(store.grants[{7, 3}].status == cs::SeasonRewardStatus::Skipped, "the placement player has a row");
    check(store.grants[{7, 3}].error.find("placements") != std::string::npos,
          "...saying they were still in placements");
    check(store.wallets.count(2) == 0, "no money moved for the banned player");
}

void test_needs_25_games_in_the_season()
{
    std::printf("the 25-game rule\n");
    check_equal(cs::kSeasonRewardMinGames, 25, "the rule is 25 games");
    FakeStore store;
    store.participants = {
        player(1, 3200, "Star", 10, false, 25),  // exactly enough
        player(2, 3200, "Star", 10, false, 24),  // one short
        player(3, 1500, "C1", 10, false, 0),     // only left matches
        player(4, 1500, "C1", 10, false, 90),    // plenty
    };

    const cs::SeasonRewardOutcome outcome = run(store);
    check_equal(outcome.granted, 2, "the two players with 25 or more are paid");
    check_equal(outcome.skipped, 2, "the two with fewer are skipped");
    check_equal(static_cast<long long>(store.grantCalls.size()), 2, "only two grants happened");
    check(store.grants[{7, 1}].status == cs::SeasonRewardStatus::Complete, "25 games is enough");
    check(store.grants[{7, 2}].status == cs::SeasonRewardStatus::Skipped, "24 games is not");
    check(store.grants[{7, 2}].error == "Played 24 of the 25 games needed this season.",
          "...and the row says how many they played");
    check(store.wallets.count(2) == 0, "no money moved for the player one game short");
    check(store.grants[{7, 3}].error.find("Played 0 of the 25") != std::string::npos,
          "a player with no finished games is told they played none");

    // Being short on games is reported before placements: it is the reason
    // a player can do something about this season.
    FakeStore both;
    both.participants = {player(5, 1500, "C1", 3, false, 4)};
    run(both);
    check(both.grants[{7, 5}].error.find("games needed") != std::string::npos,
          "short on games AND placements reads as short on games");

    // A player skipped for games still has their rating rounded for the next
    // season, like everyone else who played in it.
    check(store.resetCalls.count(2) == 1, "the skipped player is still reset");
}

void test_one_bad_account_does_not_stop_the_run()
{
    std::printf("one bad account\n");
    FakeStore store;
    store.participants = {player(1, 3200, "Star"), player(2, 1500, "C1"), player(3, 900, "D1")};
    store.failGrantFor = true;
    store.failGrantSteamId = 2;

    const cs::SeasonRewardOutcome outcome = run(store);
    check(outcome.finished, "the run still finishes");
    check_equal(outcome.granted, 2, "the other two are paid");
    check_equal(outcome.failed, 1, "the broken one is recorded as failed");
    check(store.grants[{7, 2}].status == cs::SeasonRewardStatus::Failed, "...on its own ledger row");
    check(store.grants[{7, 2}].error.find("test") != std::string::npos, "...with the reason on it");
    check_equal(store.wallets[3], 0, "D1 pays no money, and that is not a failure");
    check(store.grants[{7, 3}].status == cs::SeasonRewardStatus::Complete,
          "...a zero-money tier still completes");

    // And the retry finishes the one that failed, without re-paying the two
    // that did not.
    store.failGrantFor = false;
    store.runs[7].finishedAt = 0;
    store.runs[7].startedAt = 0;
    const std::size_t creditsBefore = store.creditCalls.size();
    const cs::SeasonRewardOutcome retry = run(store, 7, 0, 9000000);
    check_equal(retry.granted, 3, "the retry has all three complete");
    check_equal(static_cast<long long>(store.creditCalls.size()),
                static_cast<long long>(creditsBefore) + 1, "exactly one more credit was made");
}

void test_empty_band_fails_the_run()
{
    std::printf("an empty band\n");
    FakeStore store;
    store.participants = {player(1, 3200, "Star")};

    cs::SeasonRewardPool broken = full_pool();
    broken.byBand["expensive"].clear();
    std::mt19937 rng{1};
    const cs::SeasonRewardOutcome outcome =
        cs::run_season_rewards(store, 7, 0, 1, broken, 0, 1000000, rng);

    check(outcome.started, "the run starts");
    check_equal(outcome.granted, 0, "nobody is paid short");
    check(store.grantCalls.empty(), "nothing is granted");
    check(store.runs[7].finishedAt != 0,
          "the run is CLOSED rather than left to be retried forever every 15 minutes");
    check(store.runs[7].error.find("expensive") != std::string::npos,
          "...with the empty band named on the row");
}

void test_unknown_tier_is_a_row_not_a_crash()
{
    std::printf("a tier with no row\n");
    FakeStore store;
    store.participants = {player(1, 3200, "Platinum"), player(2, 1500, "C1")};

    const cs::SeasonRewardOutcome outcome = run(store);
    check_equal(outcome.failed, 1, "the unknown tier fails");
    check_equal(outcome.granted, 1, "...and the run carries on to the next player");
    check(store.grants[{7, 1}].error.find("Platinum") != std::string::npos,
          "...naming the tier nobody has a row for");
}

void test_reset_seeds_the_next_season()
{
    std::printf("the reset seeds the next season\n");
    FakeStore store;
    store.participants = {
        player(1, 3200, "Star"),
        player(2, 1551, "B1"),
        player(3, 1550, "B1"),
        player(4, 1500, "B2", 3),           // still in placements -- reset anyway
        player(5, 1500, "B2", 10, true),    // banned -- reset anyway
    };

    const cs::SeasonRewardOutcome outcome = run(store);
    check(outcome.finished, "the run finishes");
    // Everyone who played is reset, including the skipped players: the reset is
    // about the ladder, not about who got paid.
    check_equal(store.resetCalls[1], 3200, "a round rating is carried over unchanged");
    check_equal(store.resetCalls[2], 1600, "1551 is seeded at 1600");
    check_equal(store.resetCalls[3], 1500, "1550 is seeded at 1500");
    check_equal(store.resetCalls[4], 1500, "a placement player is reset too");
    check_equal(store.resetCalls[5], 1500, "a banned player is reset too");
    check_equal(static_cast<long long>(store.resetCalls.size()), 5, "and nobody else");
}

void test_wingman_rating_resets_too()
{
    std::printf("the Wingman rating resets by the same rule\n");
    FakeStore store;
    cs::SeasonParticipant both = player(1, 1551, "B1");
    both.wingmanRating = 1850;
    cs::SeasonParticipant wingmanOnly = player(2, 0, "", 0);  // never played competitive
    wingmanOnly.wingmanRating = 1449;
    store.participants = {both, wingmanOnly, player(3, 1200, "C2")};

    const cs::SeasonRewardOutcome outcome = run(store);
    check(outcome.finished, "the run finishes");
    check_equal(store.resetCalls[1], 1600, "the competitive rating resets as before");
    check_equal(store.wingmanResetCalls[1], 1800, "1850 Wingman is seeded at 1800");
    check_equal(store.wingmanResetCalls[2], 1400, "a Wingman-only player's Wingman rating resets");
    check(store.resetCalls.count(2) == 0, "...and no competitive rating is written for them");
    check(store.wingmanResetCalls.count(3) == 0, "no Wingman rating is written for a player without one");
    check_equal(static_cast<long long>(store.wingmanResetCalls.size()), 2, "two Wingman resets, no more");
}

void test_reset_runs_after_payout_only()
{
    std::printf("the reset waits for the payout\n");
    // An empty band stops the payout; the reset must NOT run, because a season
    // that did not finish paying does not reset its ladder.
    FakeStore store;
    store.participants = {player(1, 3200, "Star")};
    cs::SeasonRewardPool broken = full_pool();
    broken.byBand["expensive"].clear();
    std::mt19937 rng{1};
    const cs::SeasonRewardOutcome outcome =
        cs::run_season_rewards(store, 7, 0, 1, broken, 0, 1000000, rng);
    check(outcome.started, "the run starts");
    check(store.resetCalls.empty(), "no ratings were reset -- the payout broke first");
}

void test_reset_failure_leaves_the_run_open()
{
    std::printf("a reset that fails is retried\n");
    FakeStore store;
    store.participants = {player(1, 3200, "Star")};
    store.failReset = true;

    const cs::SeasonRewardOutcome outcome = run(store);
    check(!outcome.finished, "the run is NOT finished when the reset fails");
    check(store.runs[7].finishedAt == 0, "...so a retry can take it over");
    check(outcome.message.find("reset") != std::string::npos, "...and says the reset failed");

    // The retry: reset now succeeds, the payout is not re-paid (ledger), and
    // the run finishes.
    store.failReset = false;
    const std::size_t creditsBefore = store.creditCalls.size();
    const cs::SeasonRewardOutcome retry =
        run(store, 7, 0, 1000000 + cs::kSeasonRewardRunStaleSeconds + 1);
    check(retry.finished, "the retry finishes the run");
    check_equal(store.resetCalls[1], 3200, "...and the reset lands");
    check_equal(static_cast<long long>(store.creditCalls.size()),
                static_cast<long long>(creditsBefore), "no money moved a second time");
}

void test_players_who_sat_out_are_reset_too()
{
    std::printf("players who sat the season out are reset too\n");
    FakeStore store;
    store.participants = {player(1, 1551, "B1")};
    store.rated = {
        {1, 1700, false},   // a player of this season: their close rating wins
        {2, 1449, false},   // sat the season out
        {3, 2051, false},   // sat it out, rounds up
        {3, 1551, true},    // and their Wingman rating
        {4, 0, false},      // no rank at all: left alone
    };

    const cs::SeasonRewardOutcome outcome = run(store);
    check(outcome.finished, "the run finishes");
    check_equal(store.resetCalls[1], 1600, "the season player is reset from their close rating");
    check_equal(store.resetCalls[2], 1400, "a player who sat out is reset");
    check_equal(store.resetCalls[3], 2100, "...by the same rounding");
    check_equal(store.wingmanResetCalls[3], 1600, "...Wingman too");
    check(store.resetCalls.count(4) == 0, "a player with no rank is left alone");
    check_equal(static_cast<long long>(store.resetCalls.size()), 3, "three competitive resets");
}

void test_rated_read_failure_leaves_the_run_open()
{
    std::printf("a failed read of the rated players is retried\n");
    FakeStore store;
    store.participants = {player(1, 3200, "Star")};
    store.failRated = true;
    const cs::SeasonRewardOutcome outcome = run(store);
    check(!outcome.finished, "the run is NOT finished");
    check(store.resetCalls.empty(), "...and nobody was reset");
}

}  // namespace

int main()
{
    std::printf("season rewards tests\n\n");
    test_band_edges();
    test_band_validation();
    test_tier_table();
    test_tier_validation();
    test_wallet_topup_validation();
    test_case_names();
    test_pool_building();
    test_roll();
    test_roll_encoding();
    test_ref_key();
    test_reset_rounding();
    test_pays_once();
    test_competing_launcher();
    test_crash_between_grant_and_credit();
    test_credit_key_stops_a_double_pay();
    test_skips_are_ledgered();
    test_needs_25_games_in_the_season();
    test_one_bad_account_does_not_stop_the_run();
    test_empty_band_fails_the_run();
    test_unknown_tier_is_a_row_not_a_crash();
    test_reset_seeds_the_next_season();
    test_wingman_rating_resets_too();
    test_reset_runs_after_payout_only();
    test_reset_failure_leaves_the_run_open();
    test_players_who_sat_out_are_reset_too();
    test_rated_read_failure_leaves_the_run_open();

    std::printf("\n%s (%d failure%s)\n", failures == 0 ? "PASS" : "FAIL", failures,
                failures == 1 ? "" : "s");
    return failures == 0 ? 0 : 1;
}
