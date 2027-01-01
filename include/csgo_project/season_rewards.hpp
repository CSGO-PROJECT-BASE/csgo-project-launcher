#pragma once

// ---------------------------------------------------------------------------
// End-of-season rank rewards.
//
// A season ends and every player who played it is paid: cases drawn from price
// bands, plus money, decided by the rank tier they finished at. This header is
// the RULES half of that. It owns the tier table's defaults, what a price band
// means, how a bundle is rolled, and the state machine that pays one out
// exactly once. It owns no SQL, no HTTP, no catalog and no clock.
//
// WHY IT IS SHAPED LIKE THIS
//
// The rollover has three properties that are difficult to get right and
// impossible to test through a live database:
//
//   * it is LAZY. There is no scheduler anywhere in this launcher and there
//     must not be one -- season boundaries are OBSERVED, not scheduled (see
//     season.hpp). The run is kicked by whichever launcher first notices the
//     season number has moved, which may be a week after the boundary.
//   * it is IDEMPOTENT. Ten launchers may notice at the same instant, and the
//     same run may be started, crashed, and resumed any number of times.
//   * it is CRASH-SAFE ACROSS TWO SIDE EFFECTS. Granting cases and crediting
//     money are separate writes with no shared commit, so the interesting
//     failure is the one BETWEEN them.
//
// None of that can be exercised against MariaDB in a test that runs anywhere.
// So everything the database does is behind SeasonRewardStore, which the
// repository implements for real and tools/season_rewards_tests.cpp implements
// as an in-memory fake that can be told to fail on any specific step. The
// engine below is then pure, and the awkward cases -- second run grants
// nothing, retry re-uses the stored roll, a crash between grant and credit
// never double-credits -- are ordinary unit tests.
//
// The same shape is why the catalog and the price sheet arrive as a prebuilt
// CasePool rather than being reached for here: build_case_pool takes two
// callbacks and the caller supplies the item catalog, so the pool builder is
// testable against a handful of made-up cases instead of eleven thousand real
// ones.
// ---------------------------------------------------------------------------

#include <ctime>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace cs {

// ---------------------------------------------------------------------------
// The policy
// ---------------------------------------------------------------------------

/**
 * What one rank tier is paid.
 *
 * Keyed by the tier NAME, which is the string cs::rank_tier_for_rating
 * produces. Tiers are display-only and derived on read -- there is no tier id
 * and there must never be one, because a stored tier is a rating snapshot that
 * stops agreeing with the rating.
 *
 * Money is US cents, the unit players.wallet_balance_cents and
 * assets/price_sheet.tsv are both in. Nothing here has ever seen a pound sign;
 * the display currency is applied on the wire by set_money.
 */
struct SeasonRewardTier {
    std::string tier;
    int expensive = 0;
    int medium = 0;
    int cheap = 0;
    long long moneyCents = 0;
    unsigned long long updatedBy = 0;  // 0 = seeded, never edited
    std::time_t updatedAt = 0;
};

/**
 * One price band, half-open [minCents, maxCents).
 *
 * Half-open because a boundary belongs to exactly one band on exactly one
 * side: a case priced at exactly 500 is medium, not cheap and not both. The
 * edges are the whole of what there is to get wrong here, which is why the
 * suite tests 499/500/999/1000/1999/2000 by name.
 */
struct SeasonRewardBand {
    std::string band;
    int sortOrder = 0;  // cheapest first
    long long minCents = 0;
    long long maxCents = 0;
    unsigned long long updatedBy = 0;
    std::time_t updatedAt = 0;
};

/** Ledger status. Mirrors season_reward_grants.status. */
enum class SeasonRewardStatus {
    Claimed = 0,  // the row exists; the work has not finished
    Complete = 1,
    Failed = 2,
    Skipped = 3,  // banned, too few games this season, or still in placements -- `error` says which
};

/**
 * One ledger row: what a player was paid for one season.
 *
 * `casesJson` is THE ROLL, WRITTEN DOWN BEFORE IT IS PAID. A retry re-grants
 * exactly these names rather than rolling again, so a player whose payout
 * crashed halfway does not end up with a different bundle from the one already
 * recorded against their name.
 *
 * `itemsGranted` and `moneyCredited` are separate flags rather than one
 * status, because "the cases arrived and the money did not" is a real state
 * that a crash produces routinely. A status enum that cannot express it is
 * precisely how a retry double-credits.
 */
struct SeasonRewardGrant {
    int seasonNumber = 0;
    unsigned long long steamId = 0;
    std::string tier;
    int ratingAtClose = 0;
    long long moneyCents = 0;
    std::string casesJson;
    SeasonRewardStatus status = SeasonRewardStatus::Claimed;
    bool itemsGranted = false;
    bool moneyCredited = false;
    std::string error;
    std::time_t createdAt = 0;
    std::time_t completedAt = 0;
};

/** One run over one closed season (season_reward_runs). */
struct SeasonRewardRun {
    int seasonNumber = 0;
    std::time_t startedAt = 0;
    std::time_t finishedAt = 0;  // 0 = running, or crashed
    int playerCount = 0;
    int grantedCount = 0;
    int failedCount = 0;
    int skippedCount = 0;
    unsigned long long runBy = 0;  // 0 = kicked automatically
    std::string error;
};

/**
 * One candidate for a payout, as the database can answer it.
 *
 * `banned` and `placementMatches` are carried rather than filtered out by the
 * query, because a player who is skipped gets a ledger row saying WHY. "I did
 * not get paid" is a support question, and a row that says "skipped: still in
 * placements" answers it without anybody reading code.
 */
struct SeasonParticipant {
    unsigned long long steamId = 0;
    int rating = 0;
    /**
     * The tier that rating finished the season at.
     *
     * Filled by the CALLER, from cs::rank_tier_for_rating, and carried here
     * rather than derived below so this translation unit never has to know how
     * the ladder is shaped. It is read once, at rollover, and then written
     * into the ledger row -- a rating that moves in the new season must not
     * change what the old one paid.
     */
    std::string tierName;
    int placementMatches = 0;
    /**
     * The Wingman rating (0 when the player has none). Not used for the
     * rewards, which go by the competitive rating; only for the season reset,
     * which rounds the Wingman rating and restarts its placements too.
     */
    int wingmanRating = 0;
    bool banned = false;
    /**
     * Games this player played inside the season window, counted from
     * elo_history the same way the missions count a match: every map result
     * they stayed to the end of (leavers do not
     * count). Fewer than kSeasonRewardMinGames and the player is skipped
     * with a ledger row saying how many they had -- the rule exists to keep
     * people playing all season, not to pay anyone who played once.
     */
    int seasonGames = 0;
};

/**
 * One player's season-reset target: the rating they carry into the new season.
 *
 * Carried as data rather than recomputed inside the store so the rounding rule
 * (season_reset_rating) lives in exactly one place.
 */
struct SeasonRatingReset {
    unsigned long long steamId = 0;
    int rating = 0;
    /** True for the Wingman rating (player_elo_wingman), false for competitive. */
    bool wingman = false;
};

/**
 * The rating a player carries into the next season: their close rating rounded
 * to the nearest 100, with a remainder of exactly 50 rounding DOWN. So 1551
 * becomes 1600 and 1550 becomes 1500; 1500 stays 1500.
 *
 * NOT std::lround(rating / 100.0) -- nearest-with-ties-UP would send 1550 to
 * 1600, and the community was told 1550 rounds down. A zero or negative rating
 * is returned unchanged: below a rank is an absence, not a low rank, and
 * rounding it would write a real 0 over a row that has none.
 *
 * Idempotent: the result is already a multiple of 100, so re-applying it to a
 * reset rating changes nothing -- which is what makes a retried rollover safe.
 */
int season_reset_rating(int rating);

/** The sixteen tier names, Star first, in the order the panel lists them. */
const std::vector<std::string>& season_reward_tier_names();

/** The seeded reward table -- the same numbers the schema INSERT IGNOREs. */
const std::vector<SeasonRewardTier>& default_season_reward_tiers();

/** The seeded bands: cheap 0-500, medium 500-1000, expensive 1000-2000. */
const std::vector<SeasonRewardBand>& default_season_reward_bands();

/** The row for `tier`, or null. Never invents a row for an unknown name. */
const SeasonRewardTier* find_reward_tier(const std::vector<SeasonRewardTier>& tiers,
                                         const std::string& tier);

/**
 * The band `sheetCents` falls in, or "" for none.
 *
 * "" is a real and expected answer: a case dearer than the top band, and a
 * case the price sheet cannot value at all (0), are both in no band and simply
 * never roll. Granting an unpriced container because it happened to sort into
 * `cheap` is how a reward table hands out something nobody meant it to.
 */
std::string band_for_price(const std::vector<SeasonRewardBand>& bands, long long sheetCents);

/**
 * Checks a proposed band set: at least one band, names non-empty and unique,
 * each min < max, and -- in sortOrder -- contiguous and non-overlapping.
 *
 * Contiguity is required rather than merely preferred: a gap between bands is
 * a price range that silently belongs to nothing, and the only way anybody
 * would find out is a case that never appears in a reward.
 */
bool validate_reward_bands(const std::vector<SeasonRewardBand>& bands, std::string& errorOut);

/** Checks one tier row's counts and money against the panel's stated bounds. */
bool validate_reward_tier(const SeasonRewardTier& tier, std::string& errorOut);

/** Upper bounds the admin panel and the bridge both enforce. */
// 4 Nov 2026: was 50. The owner tried Star at 80 / 100 / 150 and the panel
// refused it ("Case counts must be between 0 and 50"). Rewards are now much
// bigger, so the ceiling is 500 a band. Both the admin launcher and the HOST
// check this, so both need the new build before a bigger number saves.
constexpr int kMaxRewardCasesPerBand = 500;
constexpr long long kMaxRewardMoneyCents = 1000000;  // $10,000.00

/**
 * Checks one admin wallet top-up amount, in cents.
 *
 * THREE PLACES ASK THIS: the bridge command the panel calls, the manager
 * method behind it, and the hosted service action a remote admin's launcher
 * reaches. They are three because each is a boundary somebody could arrive at
 * without passing the others -- but the RULE is one, and it lives here so the
 * three cannot drift into disagreeing about what a legal top-up is.
 *
 * Zero and negative are refused rather than clamped. This is a top-up; taking
 * money away needs its own rule about what happens when there is not enough of
 * it, and quietly accepting a minus sign here would hand that unwritten rule
 * to whoever mistyped it.
 */
bool validate_wallet_topup(long long cents, std::string& errorOut);

// ---------------------------------------------------------------------------
// The pool
// ---------------------------------------------------------------------------

/**
 * Every case that may be rolled, bucketed by band.
 *
 * Built once per run. `unpriced` and `unbanded` are counted rather than
 * discarded quietly, because the admin panel shows them: a band that is about
 * to come up empty is something to find out BEFORE the season ends, not from
 * a failed run afterwards.
 */
struct SeasonRewardPool {
    std::map<std::string, std::vector<std::string>> byBand;  // band -> catalog names
    int unpriced = 0;   // the sheet has no value for it at all
    int unbanded = 0;   // priced, but outside every band
    int rejected = 0;   // the grant path could not build a row for it

    std::size_t count(const std::string& band) const;
    bool empty(const std::string& band) const { return count(band) == 0; }
};

/**
 * Buckets `candidates` into bands.
 *
 * `sheetPrice` values one name in US cents (0 = unknown), and `grantable`
 * answers whether the grant path can actually build a row for it. The second
 * callback is not optional politeness: the shop already refuses to offer
 * anything `build_grant_items` cannot create ("the shelf never offers
 * something the grant path cannot then create"), and a reward pool without the
 * same check is the same bug with a slower fuse -- it fails at 3am, mid-run,
 * for one player, after the ledger row is already written.
 */
SeasonRewardPool build_case_pool(const std::vector<std::string>& candidates,
                                 const std::vector<SeasonRewardBand>& bands,
                                 const std::function<long long(const std::string&)>& sheetPrice,
                                 const std::function<bool(const std::string&)>& grantable);

// ---------------------------------------------------------------------------
// Telling one container from another
//
// THE ITEM CATALOG CANNOT DO THIS. Every container in the game -- weapon
// cases, sticker capsules, autograph capsules, souvenir packages, music kit
// boxes, pin capsules, graffiti boxes, patch packs, gift parcels -- sits in
// one flat "Cases" collection with no field separating them.
//
// These two predicates were the shop randomiser's, in an anonymous namespace
// in admin_shop_commands.cpp. The reward pool needs exactly the same question
// answered, and the answer is subtle enough (see the exclusion rule below)
// that a second copy of it would have drifted within a month. They live here
// now and the shop calls them.
// ---------------------------------------------------------------------------

/**
 * True when this container holds STICKERS -- of any kind, from any era.
 *
 * The rule is EXCLUSION, not a search for the word "Capsule". Looking for that
 * word is the obvious approach and it is wrong: the tournament capsules from
 * 2014 to 2020 do not contain it anywhere. "EMS Katowice 2014 Legends" and
 * "Boston 2018 Minor Challengers" are sticker capsules, and a rule built on
 * the word silently drops thirty-six of the most recognisable containers in
 * the game.
 */
bool is_sticker_container_name(std::string_view name);

/**
 * True when this container holds a WEAPON SKIN -- and what a reward pays in.
 *
 * "Weapon Case" as well as the " Case" suffix, because the three oldest cases
 * are "CS:GO Weapon Case", "CS:GO Weapon Case 2" and "3" -- and a suffix rule
 * quietly loses the last two.
 *
 * The reward table's three columns say CASES, and this is what that word
 * means: a season reward pays in weapon cases, not in souvenir packages or
 * autograph capsules that happen to sit in the same collection.
 */
bool is_weapon_case_name(std::string_view name);

/**
 * The last CS:GO-era container def index: anything above it shipped with
 * Counter-Strike 2 (Kilowatt Case 4904 is the first CS2 case; Gallery 7003,
 * Fever 7007, the Copenhagen 2024 and later souvenir packages follow). The
 * full ladder is written out above the shop randomiser in
 * admin_shop_commands.cpp, which is where this constant used to live.
 *
 * 5 Oct 2026: the flash-round randomiser and the end-of-season reward pool
 * both stop at this line -- a CS2 case is not what either should hand out
 * on a 2023 build of the game. The shelf randomiser deliberately still
 * applies it to capsules only (cases from any era, as it says there), and
 * an admin can still schedule a flash round for a CS2 case by hand.
 */
inline constexpr int kLastCsgoDefIndex = 4900;

/** True when this container's def index is from the CS:GO era (see above). */
inline bool is_csgo_era_container(int defIndex)
{
    return defIndex > 0 && defIndex <= kLastCsgoDefIndex;
}

/**
 * Rolls one tier's bundle: uniform, WITH REPLACEMENT, per band.
 *
 * With replacement because the bands are small and a Star bundle asks for ten
 * cheap cases: sampling without replacement would either fail or quietly
 * shrink the reward the moment a band held fewer cases than a tier wanted.
 * Two of the same case is a normal outcome of a random drop and reads as one.
 *
 * Fails -- rather than granting fewer -- when a band a tier needs is empty.
 * Silently paying short is the one failure mode nobody would notice.
 */
bool roll_reward_cases(const SeasonRewardTier& tier, const SeasonRewardPool& pool,
                       std::mt19937& rng, std::vector<std::string>& casesOut,
                       std::string& errorOut);

/** The rolled names as a JSON array, for season_reward_grants.cases_json. */
std::string encode_reward_cases(const std::vector<std::string>& cases);

/** The inverse. False on anything that is not an array of strings. */
bool decode_reward_cases(const std::string& text, std::vector<std::string>& casesOut);

// ---------------------------------------------------------------------------
// The store
// ---------------------------------------------------------------------------

/**
 * Everything the rollover needs from the outside world.
 *
 * Implemented by InventoryRepository (through an adapter in
 * inventory_manager.cpp) and by the test fake. Every method returns false and
 * fills errorOut on failure; none of them may throw.
 *
 * NOTHING HERE TOUCHES ClientState. The run is a Thread::Background job on the
 * host and ClientState belongs to the window thread; the local player finding
 * out about their own reward is the existing inventory-changed path's job, not
 * this one's.
 */
class SeasonRewardStore {
public:
    virtual ~SeasonRewardStore() = default;

    virtual bool load_tiers(std::vector<SeasonRewardTier>& tiersOut, std::string& errorOut) = 0;
    virtual bool load_bands(std::vector<SeasonRewardBand>& bandsOut, std::string& errorOut) = 0;

    /** Who played in [startsAt, endsAt), with the rating to tier them by. */
    virtual bool load_participants(std::time_t startsAt, std::time_t endsAt,
                                   std::vector<SeasonParticipant>& playersOut,
                                   std::string& errorOut) = 0;

    /**
     * Claims the run for one season.
     *
     * `ownedOut` true means this caller owns it and must proceed; false means
     * either it is finished or another launcher owns it, and `runOut` says
     * which. Takes over a run whose startedAt is older than `staleAfter`
     * seconds with no finishedAt -- that is a crashed run, not a live one, and
     * taking it over is safe precisely because the grant ledger makes
     * repeating the work free.
     */
    virtual bool claim_run(int seasonNumber, unsigned long long actor, std::time_t now,
                           std::time_t staleAfter, SeasonRewardRun& runOut, bool& ownedOut,
                           std::string& errorOut) = 0;

    virtual bool finish_run(const SeasonRewardRun& run, std::string& errorOut) = 0;

    /**
     * INSERT IGNORE of one ledger row, then read back.
     *
     * `insertedOut` false means the row already existed and `rowInOut` has
     * been REPLACED with the stored one -- including its `casesJson`, which is
     * the roll a retry must re-use rather than re-rolling.
     */
    virtual bool claim_grant(SeasonRewardGrant& rowInOut, bool& insertedOut,
                             std::string& errorOut) = 0;

    virtual bool update_grant(const SeasonRewardGrant& row, std::string& errorOut) = 0;

    /** Every ledger row for one season, for the admin panel's counts. */
    virtual bool load_grants(int seasonNumber, std::vector<SeasonRewardGrant>& rowsOut,
                             std::string& errorOut) = 0;

    /** Runs, newest season first. */
    virtual bool load_runs(int limit, std::vector<SeasonRewardRun>& runsOut,
                           std::string& errorOut) = 0;

    /** Creates the named cases in the player's inventory, origin season_reward. */
    virtual bool grant_cases(unsigned long long steamId, const std::vector<std::string>& names,
                             std::string& errorOut) = 0;

    /**
     * Credits a wallet once, keyed by `refKey`.
     *
     * The key is the guarantee, not a label: the implementation writes it into
     * a UNIQUE column in the same transaction as the balance change, so a
     * second call with the same key is refused by the database rather than by
     * a flag somebody remembered to check. Returns true with
     * `alreadyAppliedOut` set when that happens -- an already-applied credit is
     * a success, because the money is where it was meant to end up.
     */
    virtual bool credit_wallet(unsigned long long steamId, long long cents,
                               const std::string& reason, const std::string& refKey,
                               unsigned long long actor, const std::string& note,
                               long long& balanceAfterOut, bool& alreadyAppliedOut,
                               std::string& errorOut) = 0;

    /**
     * Resets each listed player to their new rating and clears their
     * placements, so the new season opens in placements from the rounded seed.
     *
     * ONE TRANSACTION, all or nothing: a season half-reset is a ladder where
     * some players carried their rating over and some did not, which is worse
     * than one that did not reset at all. Idempotent, because
     * season_reset_rating is stable under repetition -- a retried rollover
     * re-rounds the same close ratings and reaches the same numbers.
     */
    virtual bool reset_ratings(const std::vector<SeasonRatingReset>& resets,
                               std::string& errorOut) = 0;

    /**
     * Every player who has a rating above zero, competitive and Wingman, with
     * the rating they have now (4 Dec 2026). The season reset covers EVERYONE
     * with a rank, not only the players who played that season: someone who
     * sat a season out still starts the next one in placements.
     */
    virtual bool load_rated_players(std::vector<SeasonRatingReset>& playersOut,
                                    std::string& errorOut) = 0;
};

// ---------------------------------------------------------------------------
// The run
// ---------------------------------------------------------------------------

/** What one call to run_season_rewards did. */
struct SeasonRewardOutcome {
    bool started = false;   // false = somebody else owns it, or it was already done
    bool finished = false;  // this call carried it to a finished run row
    int players = 0;
    int granted = 0;
    int failed = 0;
    int skipped = 0;
    std::string message;  // a sentence an admin reads
};

/**
 * Pays one closed season, from the top.
 *
 * Order of operations, and every step is safe to repeat:
 *
 *   1. Claim the run row. Lost claim -> return, somebody else has it.
 *   2. Read the policy and build the roll for each eligible player.
 *   3. Write the LEDGER ROW FIRST, with the roll in it.
 *   4. Grant the cases, then credit the money, marking each as it lands.
 *   5. Finish the run row with the counts.
 *
 * Ledger-before-payout is deliberate. A crash after step 3 leaves a row that
 * says exactly what is owed and what has already been handed over, so the
 * retry finishes it rather than guessing. The reverse order -- pay, then
 * record -- leaves nothing to reconcile against and is how a player is paid
 * twice.
 *
 * One bad account never stops the run: a failure is written into that row as
 * status 2 with the reason, and the loop moves on. A run that granted 411 of
 * 412 is worth far more than one that refused to grant any.
 *
 * `pool` is prebuilt by the caller (it needs the item catalog and the price
 * sheet, neither of which belongs in here). An empty band that a tier needs is
 * a RUN failure, recorded on the run row -- not a quietly smaller reward.
 */
SeasonRewardOutcome run_season_rewards(SeasonRewardStore& store, int seasonNumber,
                                       std::time_t startsAt, std::time_t endsAt,
                                       const SeasonRewardPool& pool, unsigned long long actor,
                                       std::time_t now, std::mt19937& rng);

/** How long a started-but-unfinished run is believed before it is taken over. */
constexpr std::time_t kSeasonRewardRunStaleSeconds = 15 * 60;

/** Placement matches a player must have before a rating is theirs to be paid on. */
constexpr int kSeasonRewardPlacementMatches = 10;

/**
 * Matches a player must play inside the season window to be paid for it.
 * Added 24 Sep 2026: season rewards are for people who kept playing, so one
 * or two games in a month no longer earns the end-of-season bundle. The
 * Rewards tab shows each player their count against this number.
 */
constexpr int kSeasonRewardMinGames = 25;

/** wallet_ledger.reason for a season payout, and the ref key that keys it. */
inline const char* kSeasonRewardWalletReason = "season_reward";
std::string season_reward_ref_key(int seasonNumber, unsigned long long steamId);

/** item_instances.origin for a case that arrived as a season reward. */
inline const char* kSeasonRewardOrigin = "season_reward";

}  // namespace cs
