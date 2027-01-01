// What each rank is paid at a season's end. The rules. What other files may
// use from here is listed in season_rewards.hpp.

#include "csgo_project/season_rewards.hpp"

#include "csgo_project/json.hpp"

#include <algorithm>
#include <set>
#include <sstream>

namespace cs {

namespace {

// They also appear in sql/csgo_project_schema.sql, which is the copy a
// fresh database is built from. That is a duplication and it is the same
// duplication kSchemaStatements already carries: the file an operator runs by
// hand and the statements a host runs at startup have to agree, and the way
// they are kept agreeing here is that both are written down and neither is
// generated from the other. The suite checks this table against the sixteen
// tier names; nothing checks it against the SQL, which is stated here so the
// next person editing one remembers to edit the other.
const std::vector<SeasonRewardTier>& seeded_tiers()
{
    static const std::vector<SeasonRewardTier> kTiers = {
        {"Star", 2, 5, 10, 5000, 0, 0},
        {"A1",   1, 5,  8, 3000, 0, 0},
        {"A2",   1, 5,  8, 2000, 0, 0},
        {"A3",   1, 5,  8, 1500, 0, 0},
        {"B1",   1, 4,  8, 1500, 0, 0},
        {"B2",   0, 5,  8, 1500, 0, 0},
        {"B3",   0, 5,  6, 1000, 0, 0},
        {"C1",   0, 5,  5,  500, 0, 0},
        {"C2",   0, 5,  4,  500, 0, 0},
        {"C3",   0, 4,  4,  500, 0, 0},
        {"D1",   0, 3,  4,    0, 0, 0},
        {"D2",   0, 2,  4,    0, 0, 0},
        {"D3",   0, 1,  4,    0, 0, 0},
        {"E1",   0, 0,  4,    0, 0, 0},
        {"E2",   0, 0,  3,    0, 0, 0},
        {"E3",   0, 0,  2,    0, 0, 0},
    };
    return kTiers;
}

// How many of `band` one tier wants. Kept in one place so the roll and the
// pool warning cannot disagree about which column feeds which band.
int wanted_from_band(const SeasonRewardTier& tier, const std::string& band)
{
    if (band == "expensive") return tier.expensive;
    if (band == "medium") return tier.medium;
    if (band == "cheap") return tier.cheap;
    return 0;
}

// The three bands a tier row has columns for, cheapest first.
const std::vector<std::string>& tier_column_bands()
{
    static const std::vector<std::string> kBands = {"cheap", "medium", "expensive"};
    return kBands;
}

}  // namespace

const std::vector<std::string>& season_reward_tier_names()
{
    // Star down to E3 -- the order cs::rank_tier_for_rating walks, and the
    // order the panel and the Rewards tab list. Derived from the seed table so
    // there is exactly one list of tier names in this file.
    static const std::vector<std::string> kNames = [] {
        std::vector<std::string> names;
        names.reserve(seeded_tiers().size());
        for (const SeasonRewardTier& tier : seeded_tiers()) {
            names.push_back(tier.tier);
        }
        return names;
    }();
    return kNames;
}

const std::vector<SeasonRewardTier>& default_season_reward_tiers() { return seeded_tiers(); }

const std::vector<SeasonRewardBand>& default_season_reward_bands()
{
    static const std::vector<SeasonRewardBand> kBands = {
        {"cheap",     0,    0,  500, 0, 0},
        {"medium",    1,  500, 1000, 0, 0},
        {"expensive", 2, 1000, 2000, 0, 0},
    };
    return kBands;
}

const SeasonRewardTier* find_reward_tier(const std::vector<SeasonRewardTier>& tiers,
                                         const std::string& tier)
{
    for (const SeasonRewardTier& row : tiers) {
        if (row.tier == tier) {
            return &row;
        }
    }
    return nullptr;
}

std::string band_for_price(const std::vector<SeasonRewardBand>& bands, long long sheetCents)
{
    // A price of zero is "the sheet does not know", not "free". It is in no
    // band even when a band starts at 0, because the alternative is rewarding
    // players with whatever the sheet happens to have failed to price this
    // week -- which, at the moment, includes several knives.
    if (sheetCents <= 0) {
        return std::string();
    }
    for (const SeasonRewardBand& band : bands) {
        if (sheetCents >= band.minCents && sheetCents < band.maxCents) {
            return band.band;
        }
    }
    return std::string();
}

// Checks a proposed band set: at least one band, names non-empty and unique,
// each min < max, and -- in sortOrder -- contiguous and non-overlapping.
bool validate_reward_bands(const std::vector<SeasonRewardBand>& bands, std::string& errorOut)
{
    errorOut.clear();
    if (bands.empty()) {
        errorOut = "At least one price band is required.";
        return false;
    }
    std::vector<SeasonRewardBand> sorted = bands;
    std::sort(sorted.begin(), sorted.end(), [](const SeasonRewardBand& a, const SeasonRewardBand& b) {
        return a.sortOrder < b.sortOrder;
    });

    std::set<std::string> seen;
    for (const SeasonRewardBand& band : sorted) {
        if (band.band.empty()) {
            errorOut = "A price band needs a name.";
            return false;
        }
        if (!seen.insert(band.band).second) {
            errorOut = "Two price bands are both called \"" + band.band + "\".";
            return false;
        }
        if (band.minCents < 0 || band.maxCents < 0) {
            errorOut = "Price bands cannot be negative.";
            return false;
        }
        if (band.minCents >= band.maxCents) {
            errorOut = "Band \"" + band.band + "\" ends at or before it starts.";
            return false;
        }
    }

    // Contiguous and non-overlapping, in price order. A GAP is refused as
    // firmly as an overlap: a price range belonging to no band is a set of
    // cases that can never be rewarded, and nothing would ever say so.
    for (std::size_t index = 1; index < sorted.size(); ++index) {
        const SeasonRewardBand& previous = sorted[index - 1];
        const SeasonRewardBand& current = sorted[index];
        if (current.minCents < previous.maxCents) {
            errorOut = "Bands \"" + previous.band + "\" and \"" + current.band + "\" overlap.";
            return false;
        }
        if (current.minCents > previous.maxCents) {
            errorOut = "Nothing covers the prices between \"" + previous.band + "\" and \"" +
                       current.band + "\".";
            return false;
        }
    }
    return true;
}

// Checks one tier row's counts and money against the panel's stated bounds.
bool validate_reward_tier(const SeasonRewardTier& tier, std::string& errorOut)
{
    errorOut.clear();
    const std::vector<std::string>& names = season_reward_tier_names();
    if (std::find(names.begin(), names.end(), tier.tier) == names.end()) {
        errorOut = "\"" + tier.tier + "\" is not a rank tier.";
        return false;
    }
    const int counts[] = {tier.expensive, tier.medium, tier.cheap};
    for (const int count : counts) {
        if (count < 0 || count > kMaxRewardCasesPerBand) {
            errorOut = "Case counts must be between 0 and " +
                       std::to_string(kMaxRewardCasesPerBand) + ".";
            return false;
        }
    }
    if (tier.moneyCents < 0 || tier.moneyCents > kMaxRewardMoneyCents) {
        errorOut = "The reward must be between 0 and " + std::to_string(kMaxRewardMoneyCents) +
                   " cents.";
        return false;
    }
    return true;
}

namespace {

bool name_contains(std::string_view name, std::string_view needle)
{
    return name.find(needle) != std::string_view::npos;
}

bool name_ends_with(std::string_view name, std::string_view suffix)
{
    return name.size() > suffix.size() &&
           name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
}

}  // namespace

bool is_sticker_container_name(std::string_view name)
{
    // Containers that hold something else, whatever else that is. Checked
    // first, because several of them are named after the same tournaments the
    // sticker capsules are ("Katowice 2019 Nuke Souvenir Package", "Stockholm
    // 2021 Legends Patch Pack") and would otherwise match on the bracket.
    static const std::string_view kNotStickers[] = {
        "Souvenir Package", "Souvenir Highlight Package", "Patch Pack", "Patch Collection",
        "Pins Capsule", "Collectible Pins", "Graffiti Box", "Music Kit Box", "Radicals Box",
        "Storage Unit", "Terminal", "Parcel", "Pallet of", "Gift Package", "Collection Package",
    };
    for (const std::string_view token : kNotStickers) {
        if (name_contains(name, token)) {
            return false;
        }
    }
    if (name_ends_with(name, " Case")) {
        return false;  // a weapon case is the other half of the shelf
    }
    // What is left. "Capsule" covers the named capsules and every Autograph
    // Capsule; "Sticker Collection" the operation ones; and the four bracket
    // words are what the 2014-2020 tournament capsules are named after
    // instead of saying "Capsule" at all.
    return name_contains(name, "Capsule") || name_contains(name, "Sticker Collection") ||
           name_contains(name, "Legends") || name_contains(name, "Challengers") ||
           name_contains(name, "Contenders") || name_contains(name, "Champions");
}

bool is_weapon_case_name(std::string_view name)
{
    if (is_sticker_container_name(name)) {
        return false;
    }
    return name_ends_with(name, " Case") || name_contains(name, "Weapon Case");
}

// Checks one admin wallet top-up amount, in cents. THREE PLACES ASK THIS: the
// bridge command the panel calls, the manager method behind it, and the hosted
// service action a remote admin's launcher reaches.
bool validate_wallet_topup(long long cents, std::string& errorOut)
{
    errorOut.clear();
    if (cents <= 0) {
        errorOut = "Enter an amount to add. This is a top-up, not a deduction.";
        return false;
    }
    if (cents > kMaxRewardMoneyCents) {
        errorOut = "A single top-up is capped at " + std::to_string(kMaxRewardMoneyCents) +
                   " cents.";
        return false;
    }
    return true;
}

std::size_t SeasonRewardPool::count(const std::string& band) const
{
    const auto found = byBand.find(band);
    return found == byBand.end() ? 0 : found->second.size();
}

SeasonRewardPool build_case_pool(const std::vector<std::string>& candidates,
                                 const std::vector<SeasonRewardBand>& bands,
                                 const std::function<long long(const std::string&)>& sheetPrice,
                                 const std::function<bool(const std::string&)>& grantable)
{
    SeasonRewardPool pool;
    // Every band exists in the map even when nothing lands in it, so a caller
    // asking "how big is expensive?" gets 0 rather than a missing key -- and so
    // the admin panel can warn about an empty band it would otherwise not know
    // to look for.
    for (const SeasonRewardBand& band : bands) {
        pool.byBand[band.band];
    }

    for (const std::string& name : candidates) {
        const long long price = sheetPrice ? sheetPrice(name) : 0;
        if (price <= 0) {
            ++pool.unpriced;
            continue;
        }
        const std::string band = band_for_price(bands, price);
        if (band.empty()) {
            ++pool.unbanded;
            continue;
        }
        // The same guard the shop applies to its shelf: never offer -- or here,
        // never promise -- something the grant path cannot then create. Doing
        // it now costs one throw-away build per case; doing it at grant time
        // costs a half-finished payout.
        if (grantable && !grantable(name)) {
            ++pool.rejected;
            continue;
        }
        pool.byBand[band].push_back(name);
    }
    return pool;
}

// Rolls one tier's bundle: uniform, WITH REPLACEMENT, per band.
bool roll_reward_cases(const SeasonRewardTier& tier, const SeasonRewardPool& pool,
                       std::mt19937& rng, std::vector<std::string>& casesOut,
                       std::string& errorOut)
{
    casesOut.clear();
    errorOut.clear();
    for (const std::string& band : tier_column_bands()) {
        const int wanted = wanted_from_band(tier, band);
        if (wanted <= 0) {
            continue;
        }
        const auto found = pool.byBand.find(band);
        if (found == pool.byBand.end() || found->second.empty()) {
            // Refused rather than shortened. Handing out four cases where the
            // table says eight is the one failure nobody would ever notice,
            // and the admin panel exists partly to catch this before a season
            // ends rather than after.
            errorOut = "The " + band + " case pool is empty, so " + tier.tier +
                       " cannot be paid.";
            return false;
        }
        const std::vector<std::string>& names = found->second;
        // With replacement: the bands are small, a Star bundle asks for ten
        // cheap cases, and sampling without replacement would silently shrink
        // the reward the moment a band held fewer cases than a tier wanted.
        std::uniform_int_distribution<std::size_t> pick(0, names.size() - 1);
        for (int index = 0; index < wanted; ++index) {
            casesOut.push_back(names[pick(rng)]);
        }
    }
    return true;
}

std::string encode_reward_cases(const std::vector<std::string>& cases)
{
    json::Value array = json::Value::array();
    for (const std::string& name : cases) {
        array.push_back(json::Value(name));
    }
    return array.serialize();
}

// The inverse. False on anything that is not an array of strings.
bool decode_reward_cases(const std::string& text, std::vector<std::string>& casesOut)
{
    casesOut.clear();
    if (text.empty()) {
        return false;
    }
    std::string error;
    const json::Value parsed = json::parse(text, error);
    if (!parsed.is_array()) {
        return false;
    }
    for (const json::Value& item : parsed.items()) {
        if (!item.is_string()) {
            return false;
        }
        casesOut.push_back(item.as_string());
    }
    return true;
}

std::string season_reward_ref_key(int seasonNumber, unsigned long long steamId)
{
    // Deterministic BY DESIGN. This string is the whole of the once-only
    // guarantee for the money half: a retried rollover builds the same key,
    // collides with its own earlier credit in wallet_ledger's UNIQUE index,
    // and the second attempt is refused by the database. A key with a
    // timestamp or a random part in it would make every retry a fresh credit.
    std::ostringstream key;
    key << "season:" << seasonNumber << ':' << steamId;
    return key.str();
}

int season_reset_rating(int rating)
{
    // Below a rank is an absence, not a low rank (see load_participants), so it
    // is returned untouched rather than rounded to a real zero.
    if (rating <= 0) {
        return rating;
    }
    const int remainder = rating % 100;
    const int floor = rating - remainder;
    // A remainder of exactly 50 rounds DOWN: 1550 -> 1500, 1551 -> 1600. This
    // is why it is not std::lround(rating / 100.0), which would tie 1550 up.
    return remainder > 50 ? floor + 100 : floor;
}

namespace {

// "1 player" / "412 players". A run summary is read by a person.
std::string plural(int count, const char* singular, const char* pluralForm)
{
    return std::to_string(count) + ' ' + (count == 1 ? singular : pluralForm);
}

}  // namespace

// Pays one closed season, from the top. Order of operations, and every step is
// safe to repeat: 1. Claim the run row. Lost claim -> return, somebody else has
// it. 2.
SeasonRewardOutcome run_season_rewards(SeasonRewardStore& store, int seasonNumber,
                                       std::time_t startsAt, std::time_t endsAt,
                                       const SeasonRewardPool& pool, unsigned long long actor,
                                       std::time_t now, std::mt19937& rng)
{
    SeasonRewardOutcome outcome;

    // ------------------------------------------------------------------
    // 1. Claim the run.
    //
    // This is the only place a launcher decides it is the one doing the work,
    // and it decides by writing a row rather than by believing anything. The
    // three outcomes -- already finished, somebody else owns it, mine -- are
    // all normal, and only the last one continues.
    // ------------------------------------------------------------------
    SeasonRewardRun run;
    bool owned = false;
    std::string error;
    if (!store.claim_run(seasonNumber, actor, now, kSeasonRewardRunStaleSeconds, run, owned,
                         error)) {
        outcome.message = error.empty() ? "The reward run could not be claimed." : error;
        return outcome;
    }
    if (!owned) {
        outcome.players = run.playerCount;
        outcome.granted = run.grantedCount;
        outcome.failed = run.failedCount;
        outcome.skipped = run.skippedCount;
        outcome.message = run.finishedAt != 0
            ? ("Season " + std::to_string(seasonNumber) + " rewards were already paid: " +
               plural(run.grantedCount, "player", "players") + " granted.")
            : ("Season " + std::to_string(seasonNumber) +
               " rewards are already being paid by another launcher.");
        return outcome;
    }
    outcome.started = true;

    // The counts describe THIS pass, and a pass walks every eligible player --
    // including the ones a previous attempt already completed, which it
    // recognises from their ledger rows and counts as granted. So they start
    // from zero rather than continuing an interrupted run's tally: adding to
    // the old numbers would report a resumed run as having paid the finished
    // players twice, which is precisely the thing this whole design exists to
    // prove it does not do.
    run.playerCount = 0;
    run.grantedCount = 0;
    run.failedCount = 0;
    run.skippedCount = 0;
    run.error.clear();

    // ------------------------------------------------------------------
    // 2. The policy, and who it applies to.
    // ------------------------------------------------------------------
    std::vector<SeasonRewardTier> tiers;
    std::vector<SeasonParticipant> players;
    if (!store.load_tiers(tiers, error) || tiers.empty()) {
        run.error = error.empty() ? "The reward table could not be read." : error;
        run.finishedAt = now;
        std::string ignored;
        store.finish_run(run, ignored);
        outcome.message = run.error;
        return outcome;
    }
    if (!store.load_participants(startsAt, endsAt, players, error)) {
        run.error = error.empty() ? "The season's players could not be read." : error;
        run.finishedAt = now;
        std::string ignored;
        store.finish_run(run, ignored);
        outcome.message = run.error;
        return outcome;
    }

    run.playerCount = static_cast<int>(players.size());

    // ------------------------------------------------------------------
    // 3-4. One player at a time. Every failure is recorded and stepped over:
    //      a run that paid 411 of 412 is worth far more than one that refused
    //      to pay any because the 412th account is broken.
    // ------------------------------------------------------------------
    for (const SeasonParticipant& player : players) {
        SeasonRewardGrant row;
        row.seasonNumber = seasonNumber;
        row.steamId = player.steamId;
        row.ratingAtClose = player.rating;
        row.createdAt = now;

        // Skips are LEDGERED, not omitted. "Why did I not get paid?" is a
        // support question, and a row that says "still in placements" answers
        // it without anybody reading code.
        std::string skipReason;
        if (player.banned) {
            skipReason = "Banned at rollover.";
        } else if (player.seasonGames < kSeasonRewardMinGames) {
            skipReason = "Played " + std::to_string(player.seasonGames) + " of the " +
                         std::to_string(kSeasonRewardMinGames) + " games needed this season.";
        } else if (player.placementMatches < kSeasonRewardPlacementMatches) {
            skipReason = "Still in placements (" + std::to_string(player.placementMatches) +
                         " of " + std::to_string(kSeasonRewardPlacementMatches) + ").";
        }

        if (!skipReason.empty()) {
            row.status = SeasonRewardStatus::Skipped;
            row.error = skipReason;
            row.completedAt = now;
            row.casesJson = encode_reward_cases({});
            bool inserted = false;
            std::string claimError;
            // A skip that loses the INSERT to an existing row is still a skip
            // as far as the counts go: either way, this player is not paid for
            // this season and the ledger says so.
            static_cast<void>(store.claim_grant(row, inserted, claimError));
            ++run.skippedCount;
            continue;
        }

        // The tier is decided by the CALLER's ladder, handed over on the
        // participant row -- see the adapter in inventory_manager.cpp. It is
        // read at rollover and written down, never recomputed later: a rating
        // that moves in the new season must not change what the old one paid.
        const SeasonRewardTier* tier = find_reward_tier(tiers, player.tierName);
        if (tier == nullptr) {
            row.status = SeasonRewardStatus::Failed;
            row.error = "No reward row for tier \"" + player.tierName + "\".";
            row.completedAt = now;
            bool inserted = false;
            std::string claimError;
            store.claim_grant(row, inserted, claimError);
            ++run.failedCount;
            continue;
        }

        row.tier = tier->tier;
        row.moneyCents = tier->moneyCents;

        std::vector<std::string> cases;
        std::string rollError;
        if (!roll_reward_cases(*tier, pool, rng, cases, rollError)) {
            // An empty band is a RUN failure, not a per-player one: it will
            // fail identically for everybody, and grinding through four
            // hundred identical failures would bury the one line that matters.
            run.error = rollError;
            break;
        }
        row.casesJson = encode_reward_cases(cases);

        // 3. THE LEDGER ROW GOES FIRST, with the roll already in it. A crash
        //    from here on leaves a row that says exactly what is owed and what
        //    has already been handed over.
        bool inserted = false;
        if (!store.claim_grant(row, inserted, error)) {
            ++run.failedCount;
            continue;
        }
        if (!inserted) {
            // Somebody -- an earlier run, or another launcher a millisecond
            // ago -- already has this row. `row` is now THEIRS, and that is
            // the point: the retry below re-grants the stored roll rather than
            // the one just rolled.
            if (row.status == SeasonRewardStatus::Complete) {
                ++run.grantedCount;
                continue;
            }
            if (row.status == SeasonRewardStatus::Skipped) {
                ++run.skippedCount;
                continue;
            }
            if (!decode_reward_cases(row.casesJson, cases)) {
                row.status = SeasonRewardStatus::Failed;
                row.error = "The stored reward roll could not be read.";
                row.completedAt = now;
                std::string ignored;
                store.update_grant(row, ignored);
                ++run.failedCount;
                continue;
            }
        }

        // 4a. The cases. Skipped outright when the row already says they
        //     landed, which is what makes the retry safe rather than generous.
        bool stepFailed = false;
        if (!row.itemsGranted) {
            if (store.grant_cases(player.steamId, cases, error)) {
                row.itemsGranted = true;
            } else {
                row.status = SeasonRewardStatus::Failed;
                row.error = error.empty() ? "The reward cases could not be granted." : error;
                stepFailed = true;
            }
        }

        // 4b. The money, keyed so it can only ever apply once. An
        //     already-applied credit is a SUCCESS: the money is where it was
        //     meant to end up, which is the only thing the flag is claiming.
        if (!stepFailed && !row.moneyCredited) {
            if (row.moneyCents <= 0) {
                row.moneyCredited = true;  // nothing owed is trivially paid
            } else {
                long long balanceAfter = 0;
                bool alreadyApplied = false;
                if (store.credit_wallet(player.steamId, row.moneyCents,
                                        kSeasonRewardWalletReason,
                                        season_reward_ref_key(seasonNumber, player.steamId),
                                        actor, "Season " + std::to_string(seasonNumber) +
                                        " rank reward", balanceAfter, alreadyApplied, error)) {
                    row.moneyCredited = true;
                } else {
                    row.status = SeasonRewardStatus::Failed;
                    row.error = error.empty() ? "The reward money could not be credited." : error;
                    stepFailed = true;
                }
            }
        }

        if (!stepFailed && row.itemsGranted && row.moneyCredited) {
            row.status = SeasonRewardStatus::Complete;
            row.error.clear();
            row.completedAt = now;
        }

        std::string updateError;
        if (!store.update_grant(row, updateError)) {
            // The payout happened and the bookkeeping did not, which is the
            // one direction that is recoverable: the row is still at status 0
            // with its flags as they were, and the credit's ref key means a
            // retry cannot pay the money a second time.
            ++run.failedCount;
            continue;
        }
        if (row.status == SeasonRewardStatus::Complete) {
            ++run.grantedCount;
        } else {
            ++run.failedCount;
        }
    }

    // ------------------------------------------------------------------
    // 4c. The season reset.
    //
    // Everyone who played carries a rounded rating into the next season and
    // begins its placements again -- see season_reset_rating. It sits AFTER the
    // payout because the rewards were tiered on the rating the season CLOSED
    // at, and clearing placements first would make the payout loop read every
    // player as still placing.
    //
    // Skipped when the payout broke on an empty band (run.error is set): a
    // season that did not finish paying does not reset. Left UNFINISHED on a
    // store failure rather than pressed through -- the reset is one transaction
    // and season_reset_rating is stable under repetition, so a retried rollover
    // reaches the same ratings, and a database that cannot take this write is
    // one the payout could not have used either.
    // ------------------------------------------------------------------
    if (run.error.empty()) {
        std::vector<SeasonRatingReset> resets;
        resets.reserve(players.size() * 2);
        for (const SeasonParticipant& player : players) {
            // A zero rating is an absence, not a rank (see load_participants);
            // rounding it would write a real 0 over a row that has none.
            if (player.rating > 0) {
                resets.push_back({player.steamId, season_reset_rating(player.rating), false});
            }
            // The Wingman rating carries over by the same rounding, and its
            // placements start again too.
            if (player.wingmanRating > 0) {
                resets.push_back({player.steamId, season_reset_rating(player.wingmanRating), true});
            }
        }
        // 4 Dec 2026: everyone else with a rank is reset too -- players who
        // sat this season out keep no rank into the next one. Their rating is
        // the one they have now (they played no games this season, so it is
        // also the one they closed on). A failed read stops the reset the same
        // way a failed write does, so the run is retried rather than half done.
        std::vector<SeasonRatingReset> rated;
        std::string ratedError;
        if (!store.load_rated_players(rated, ratedError)) {
            outcome.players = run.playerCount;
            outcome.granted = run.grantedCount;
            outcome.failed = run.failedCount;
            outcome.skipped = run.skippedCount;
            outcome.message = ratedError.empty()
                ? "The players to reset could not be read." : ratedError;
            return outcome;
        }
        std::set<unsigned long long> competitiveDone;
        std::set<unsigned long long> wingmanDone;
        for (const SeasonRatingReset& reset : resets) {
            (reset.wingman ? wingmanDone : competitiveDone).insert(reset.steamId);
        }
        for (const SeasonRatingReset& other : rated) {
            if (other.rating <= 0) {
                continue;
            }
            std::set<unsigned long long>& done = other.wingman ? wingmanDone : competitiveDone;
            if (!done.insert(other.steamId).second) {
                continue;  // a player of this season, already listed above
            }
            resets.push_back({other.steamId, season_reset_rating(other.rating), other.wingman});
        }
        if (!resets.empty()) {
            std::string resetError;
            if (!store.reset_ratings(resets, resetError)) {
                outcome.players = run.playerCount;
                outcome.granted = run.grantedCount;
                outcome.failed = run.failedCount;
                outcome.skipped = run.skippedCount;
                outcome.message = resetError.empty() ? "The season ratings could not be reset."
                                                     : resetError;
                return outcome;
            }
        }
    }

    // ------------------------------------------------------------------
    // 5. Finish the run.
    //
    // A run that broke on an empty band is finished too, with the reason on
    // the row -- an unfinished run row would be taken over and re-attempted
    // every fifteen minutes forever, failing identically each time.
    // ------------------------------------------------------------------
    run.finishedAt = now;
    run.runBy = actor;
    std::string finishError;
    if (!store.finish_run(run, finishError)) {
        outcome.message = finishError.empty() ? "The reward run could not be closed."
                                              : finishError;
        outcome.players = run.playerCount;
        outcome.granted = run.grantedCount;
        outcome.failed = run.failedCount;
        outcome.skipped = run.skippedCount;
        return outcome;
    }

    outcome.finished = true;
    outcome.players = run.playerCount;
    outcome.granted = run.grantedCount;
    outcome.failed = run.failedCount;
    outcome.skipped = run.skippedCount;
    if (!run.error.empty()) {
        outcome.message = "Season " + std::to_string(seasonNumber) + " rewards stopped: " +
                          run.error;
    } else {
        outcome.message = "Season " + std::to_string(seasonNumber) + " rewards: " +
                          plural(run.grantedCount, "player", "players") + " granted, " +
                          std::to_string(run.skippedCount) + " skipped, " +
                          std::to_string(run.failedCount) + " failed.";
    }
    return outcome;
}

}  // namespace cs
