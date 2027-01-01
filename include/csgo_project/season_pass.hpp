#pragma once

// ---------------------------------------------------------------------------
// THE SEASON PASS (6 Nov 2026). The rules, and nothing else.
//
// THE OWNER'S RULES. The pass is the custom operation's reward track, for
// every player, with no pass item and no premium gate. Progress is STARS
// EARNED this season -- the Stars the launcher's missions pay -- and spending
// Stars in the Armory never moves a player back. Every kStarsPerTier Stars
// unlocks the next of kTiers drops; kStarsPerLap Stars completes a LAP, and the
// track then starts again at tier 1 with the same shape and freshly rolled
// cases (laps are 0-based here and shown 1-based).
//
// NOTHING IS GIVEN ON UNLOCK: an unlocked tier shows Claim, a claimed one a
// tick. When a lap ends, every drop of it still unclaimed is claimed for the
// player (the host does this, once per (account, season, lap, tier)).
//
// THE TRACK (tier = Stars / 5 within the lap):
//
//   Tier  1  4  7 11 14 17   a case stack: x5, x10, x15, x20, x25, x30. WHICH
//                            case is rolled per player per lap from six price
//                            bands of the stock weapon cases, cheapest band for
//                            the x5, dearest for the x30 -- so later tiers stay
//                            dearer and no two players' laps look alike.
//   Tier  2  5  8 12 15 18   +5 Stars, to the spendable balance only -- never
//                            to "earned", so the pass cannot feed itself.
//   Tier  3  6  9 13 16 19   a Collection Drop: one skin from a random
//                            collection, rolled like the Armory rolls one.
//   Tier 10                  a Classified Collection Drop (milestone).
//   Tier 20                  a Covert Collection Drop (milestone).
//
// THE ROLL. One seed per (account, season, lap); slot k of the six case drops
// is band k's entry at splitmix64(seed + k + 1) mod band size. The bands are
// the priced CS:GO-era weapon cases sorted by price and cut into six groups
// of (as near as possible) equal count. Any two sides holding the same list
// and the same seed roll the same six cases; the host is the one that
// decides and SENDS the names, so the launcher only ever rolls to preview.
//
// THE NEW TRACK (the owner, 20 Dec 2026; "4 - Armoury, Season Pass and
// mission Stars"): from the normal season the host setting names
// (host_settings.new_pass_from_season), the +5 Stars tiers go:
//
//   Tier  2  8 15            10 of one CS2 case (Kilowatt, Fever, Genesis or
//                            Dead Hand), rolled per lap from the lap's seed
//                            into case slots 6, 7 and 8.
//   Tier  5 12 18            two Collection Drops instead of one.
//
// and the six case stacks also roll from those CS2 cases. Seasons before
// that keep the old track, +5 Stars and all: a claim always uses the rule of
// its own season, so nothing already given changes and nothing is paid twice.
//
// No database, Windows or host code in here, so tools/season_pass_tests.cpp
// can run it anywhere.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace cs {
namespace season_pass {

constexpr int kStarsPerTier = 5;
constexpr int kTiers = 20;
constexpr int kStarsPerLap = kStarsPerTier * kTiers;  // 100
constexpr int kCaseSlots = 6;
constexpr int kBonusStars = 5;
// The new track's extra case slots: tiers 2, 8 and 15, one CS2 case each.
constexpr int kCs2CaseSlots = 3;
constexpr int kLapCaseSlots = kCaseSlots + kCs2CaseSlots;  // 9 as stored
constexpr int kCs2CaseCount = 10;
constexpr int kDoubleDropCount = 2;
// Stars per game played (6 Nov 2026: "about 2 stars per game";
// SEASON_PASS_STARS.md). The host COUNTS these -- every elo_history row of
// the player in the season with disconnected = 0 -- and never writes them, so
// a re-sent match result cannot pay twice: elo_history's own key (match_id,
// steam_id) already says "once". PASS_LINK_SPEC.md section 1.
constexpr int kStarsPerMatch = 2;

enum class Kind {
    Cases,       // a stack of one rolled case
    Stars,       // +kBonusStars Stars to the balance
    Collection,  // one skin from a random collection
    Classified,  // a Classified skin from a random collection (milestone)
    Covert,      // a Covert skin from a random collection (milestone)
};

struct TierRule {
    int tier = 0;       // 1..kTiers
    int stars = 0;      // Stars into the lap that unlock it: tier * kStarsPerTier
    Kind kind = Kind::Cases;
    int caseSlot = -1;  // 0..5 for Kind::Cases: which band, and the count below
    int caseCount = 0;  // 5, 10, ... 30 for Kind::Cases
    bool milestone = false;
    int drops = 1;      // skins of a Collection Drop: 2 on the new track's tiers 5, 12, 18
};

// UNFINISHED: the Gallery case. It is kept out of the pass, and the line that
// would add it is commented out below, until its skins and case are in the
// game (items_game.txt has no item 7003 yet, so it could not be made). To let
// the pass roll it: take the comment marks off that line and build the host
// again. Laps already stored keep their cases; new laps can then roll it. The
// game's pass page already knows it (Cs2CaseIndex 3 in the GC).
constexpr int kGalleryCaseDef = 7003;

/**
 * The CS2 cases of the new track, by ITEM NUMBER (catalog def index), in
 * slot-roll order: Kilowatt 4904, Fever 7007, Gallery 7003 (only with
 * is UNFINISHED, see there), Genesis 5176, Dead Hand 5181. By number, never by
 * name: catalog names change (Sealed Genesis Terminal became Genesis Case,
 * which left two of these unclaimable). The host turns the numbers into the
 * catalog's own names (cs2_case_names_from_defs) before it rolls or stores.
 */
inline const std::vector<int>& new_track_cs2_case_defs()
{
    static const std::vector<int> defs = [] {
        std::vector<int> list = {4904, 7007};
        // UNFINISHED: item 7003 has to be in items_game.txt before this can go in.
        // list.push_back(kGalleryCaseDef);
        list.push_back(5176);
        list.push_back(5181);
        return list;
    }();
    return defs;
}

inline bool is_new_track_cs2_def(int defIndex)
{
    const std::vector<int>& defs = new_track_cs2_case_defs();
    return std::find(defs.begin(), defs.end(), defIndex) != defs.end();
}

/**
 * Whether a season runs the new track. fromSeason is the host setting; 0 or
 * less means it has not been set, which is the old track.
 */
inline bool new_track_for(int season, int fromSeason)
{
    return fromSeason > 0 && season >= fromSeason;
}

/** The rule for one tier (1..kTiers). Out of range answers tier 0. */
inline TierRule tier_rule(int tier, bool newTrack = false)
{
    TierRule rule;
    if (tier < 1 || tier > kTiers) {
        return rule;
    }
    rule.tier = tier;
    rule.stars = tier * kStarsPerTier;
    if (tier == 10) {
        rule.kind = Kind::Classified;
        rule.milestone = true;
        return rule;
    }
    if (tier == 20) {
        rule.kind = Kind::Covert;
        rule.milestone = true;
        return rule;
    }
    // Tiers 1-9 and 11-19 cycle cases / Stars / collection, with the
    // milestone at 10 taking what would have been a case's place: the case
    // slots are 1, 4, 7 and then 11, 14, 17.
    const int within = tier <= 9 ? tier : tier - 10;  // 1..9
    switch (within % 3) {
    case 1: {
        rule.kind = Kind::Cases;
        rule.caseSlot = (tier <= 9 ? 0 : 3) + (within - 1) / 3;  // 0,1,2 then 3,4,5
        rule.caseCount = (rule.caseSlot + 1) * 5;
        break;
    }
    case 2:
        if (!newTrack) {
            rule.kind = Kind::Stars;
        } else if (tier == 2 || tier == 8 || tier == 15) {
            rule.kind = Kind::Cases;
            rule.caseSlot = kCaseSlots + (tier == 2 ? 0 : tier == 8 ? 1 : 2);  // 6, 7, 8
            rule.caseCount = kCs2CaseCount;
        } else {  // 5, 12, 18
            rule.kind = Kind::Collection;
            rule.drops = kDoubleDropCount;
        }
        break;
    default:
        rule.kind = Kind::Collection;
        break;
    }
    return rule;
}

/** 0-based lap of a Stars-earned total. */
inline int lap_of(long long earned)
{
    return earned < 0 ? 0 : static_cast<int>(earned / kStarsPerLap);
}

/** Stars earned within the current lap, 0..kStarsPerLap-1. */
inline int lap_earned(long long earned)
{
    return earned < 0 ? 0 : static_cast<int>(earned % kStarsPerLap);
}

/** How many tiers Stars-in-lap unlock, 0..kTiers. */
inline int tiers_unlocked(int lapEarned)
{
    const int tiers = lapEarned < 0 ? 0 : lapEarned / kStarsPerTier;
    return tiers > kTiers ? kTiers : tiers;
}

/** The next tier not yet unlocked (1..kTiers), or 0 when the lap's last tier is unlocked. */
inline int next_tier(int lapEarned)
{
    const int unlocked = tiers_unlocked(lapEarned);
    return unlocked >= kTiers ? 0 : unlocked + 1;
}

/** Stars still to earn for `tier` (0 when it is unlocked). */
inline int stars_to_tier(int lapEarned, int tier)
{
    const int need = tier * kStarsPerTier - (lapEarned < 0 ? 0 : lapEarned);
    return need < 0 ? 0 : need;
}

/** The claimed mask's bit for a tier (1..kTiers). */
inline std::uint32_t claimed_bit(int tier)
{
    return tier < 1 || tier > kTiers ? 0u : (1u << (tier - 1));
}

inline bool is_claimed(std::uint32_t claimedMask, int tier)
{
    return (claimedMask & claimed_bit(tier)) != 0;
}

// ---- the roll -------------------------------------------------------------

/** FNV-1a 64 over the three numbers: one seed per (account, season, lap). */
inline std::uint64_t lap_seed(std::uint64_t steamId64, int season, int lap)
{
    std::uint64_t hash = 1469598103934665603ULL;
    const auto mix = [&hash](std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            hash ^= (value >> (i * 8)) & 0xffU;
            hash *= 1099511628211ULL;
        }
    };
    mix(steamId64);
    mix(static_cast<std::uint64_t>(static_cast<std::int64_t>(season)));
    mix(static_cast<std::uint64_t>(static_cast<std::int64_t>(lap)));
    return hash;
}

/** splitmix64's output function: a well spread number from a seed. */
inline std::uint64_t splitmix64(std::uint64_t x)
{
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

/** A case the bands are built from: its catalog name and sheet price in US cents. */
struct PricedCase {
    std::string name;
    long long cents = 0;
};

/**
 * Six price bands from the priced cases: sorted by price (name breaks a tie,
 * so the order is the same everywhere), then cut into kCaseSlots groups of
 * as near as possible equal count, cheapest group first. Fewer than
 * kCaseSlots cases: every band gets the whole list (so a roll still works).
 */
inline std::vector<std::vector<std::string>> price_bands(std::vector<PricedCase> cases)
{
    std::sort(cases.begin(), cases.end(), [](const PricedCase& a, const PricedCase& b) {
        return a.cents != b.cents ? a.cents < b.cents : a.name < b.name;
    });
    std::vector<std::vector<std::string>> bands(kCaseSlots);
    const std::size_t n = cases.size();
    if (n == 0) {
        return bands;
    }
    if (n < static_cast<std::size_t>(kCaseSlots)) {
        for (auto& band : bands) {
            for (const PricedCase& entry : cases) {
                band.push_back(entry.name);
            }
        }
        return bands;
    }
    for (std::size_t slot = 0; slot < static_cast<std::size_t>(kCaseSlots); ++slot) {
        const std::size_t from = slot * n / kCaseSlots;
        const std::size_t to = (slot + 1) * n / kCaseSlots;
        for (std::size_t i = from; i < to; ++i) {
            bands[slot].push_back(cases[i].name);
        }
    }
    return bands;
}

/**
 * The six cases of one lap: slot k is band k's entry at
 * splitmix64(seed + k + 1) mod the band's size. An empty band gives an empty
 * name for that slot.
 */
inline std::vector<std::string> roll_lap_cases(std::uint64_t seed,
                                               const std::vector<std::vector<std::string>>& bands)
{
    std::vector<std::string> rolled(kCaseSlots);
    for (int slot = 0; slot < kCaseSlots; ++slot) {
        if (static_cast<std::size_t>(slot) >= bands.size() || bands[slot].empty()) {
            continue;
        }
        const std::uint64_t pick = splitmix64(seed + static_cast<std::uint64_t>(slot) + 1);
        rolled[slot] = bands[slot][static_cast<std::size_t>(pick % bands[slot].size())];
    }
    return rolled;
}

// ---- the host's grants (6 Nov 2026, PASS_LINK_SPEC.md section 2) ----------
//
// Pure, so tools/pass_link_host_tests.cpp can pin them. The host's grant code
// (src/inventory_pass.cpp) is the only caller; the launcher page and csgo_gc
// never derive any of this, they are told.

/** pass_claims.kind for a tier's rule: cases | stars | collection | classified | covert. */
inline const char* kind_name(Kind kind)
{
    switch (kind) {
    case Kind::Cases: return "cases";
    case Kind::Stars: return "stars";
    case Kind::Collection: return "collection";
    case Kind::Classified: return "classified";
    case Kind::Covert: return "covert";
    }
    return "cases";
}

/**
 * The shown rarity a collection drop asks csgo_gc's roll for
 * (GcMint::Engine::PassCollectionDrop): 0 = any (the collection's own rarity
 * weights, the Collection tiers), 5 = Classified, 6 = Covert -- the numbers
 * LootListItem::CaseRarity() answers. Not a drop: 0 as well, never asked.
 */
inline std::uint32_t drop_rarity(Kind kind)
{
    return kind == Kind::Classified ? 5u : kind == Kind::Covert ? 6u : 0u;
}

/** How many items a tier mints: the stack's count, the drops of a collection tier, one skin for a milestone, none for Stars. */
inline int grant_item_count(const TierRule& rule)
{
    switch (rule.kind) {
    case Kind::Cases: return rule.caseCount;
    case Kind::Stars: return 0;
    case Kind::Collection: return rule.drops < 1 ? 1 : rule.drops;
    case Kind::Classified:
    case Kind::Covert: return 1;
    }
    return 0;
}

/**
 * "pass:<steam>:<season>:<lap>:<tier>" -- one grant's name. It is the
 * star_ledger ref_key of a +5 Stars tier (UNIQUE there, so the bonus lands
 * once) and the stem every item uid of the grant is hashed from.
 */
inline std::string grant_key(std::uint64_t steamId64, int season, int lap, int tier)
{
    return "pass:" + std::to_string(steamId64) + ":" + std::to_string(season) + ":" + std::to_string(lap) + ":" +
           std::to_string(tier);
}

/**
 * Item `index` (0-based) of one grant: 32 lower-case hex characters, two
 * FNV-1a 64 hashes of "<grant_key>:<index>" -- the first from FNV's own
 * offset basis, the second from that basis XOR the golden-ratio constant --
 * printed one after the other. DERIVED, NOT RANDOM: item_instances.client_uid
 * is UNIQUE, so a grant that is run again names the very rows the first run
 * inserted instead of minting a second set beside them.
 */
inline std::string grant_item_uid(std::uint64_t steamId64, int season, int lap, int tier, int index)
{
    const std::string text = grant_key(steamId64, season, lap, tier) + ":" + std::to_string(index);
    std::uint64_t first = 1469598103934665603ULL;
    std::uint64_t second = 1469598103934665603ULL ^ 0x9e3779b97f4a7c15ULL;
    for (const unsigned char c : text) {
        first = (first ^ c) * 1099511628211ULL;
        second = (second ^ c) * 1099511628211ULL;
    }
    char buffer[33];
    std::snprintf(buffer, sizeof(buffer), "%016llx%016llx", static_cast<unsigned long long>(first),
                  static_cast<unsigned long long>(second));
    return std::string(buffer, 32);
}

/**
 * The tiers of one lap still to claim, in tier order: every tier among the
 * first `unlocked` whose bit is clear in `claimedMask`. For a lap that is
 * over, `unlocked` is kTiers -- the whole track -- which is what the
 * auto-claim gives (a lap only ends at kStarsPerLap Stars, so all twenty were
 * unlocked).
 */
inline std::vector<int> unclaimed_tiers(std::uint32_t claimedMask, int unlocked = kTiers)
{
    std::vector<int> tiers;
    const int last = unlocked < 0 ? 0 : unlocked > kTiers ? kTiers : unlocked;
    for (int tier = 1; tier <= last; ++tier) {
        if (!is_claimed(claimedMask, tier)) {
            tiers.push_back(tier);
        }
    }
    return tiers;
}

/** One tier of one lap (0-based lap, tier 1..kTiers). */
struct LapTier {
    int lap = 0;
    int tier = 0;
};

/**
 * THE AUTO-CLAIM: what is still owed from the laps that have ended, in the
 * order the host gives it -- lap by lap, tier by tier -- and at most `limit`
 * of it (the host gives the rest on its next request). Every lap before
 * lap_of(earned) is over and was unlocked in full; `claimedMasks` is lap ->
 * claimed bits (pass_claims), and a lap missing from it has nothing claimed.
 * The current lap is never in the plan: its tiers wait for the player.
 */
inline std::vector<LapTier> auto_claim_plan(long long earned, const std::map<int, std::uint32_t>& claimedMasks,
                                            int limit)
{
    std::vector<LapTier> plan;
    const int currentLap = lap_of(earned);
    for (int lap = 0; lap < currentLap && static_cast<int>(plan.size()) < limit; ++lap) {
        const auto found = claimedMasks.find(lap);
        const std::uint32_t mask = found == claimedMasks.end() ? 0u : found->second;
        for (const int tier : unclaimed_tiers(mask)) {
            if (static_cast<int>(plan.size()) >= limit) {
                break;
            }
            plan.push_back({lap, tier});
        }
    }
    return plan;
}

/**
 * The new track's three CS2 case slots of a lap (slots 6, 7, 8): slot k is
 * `names`' entry at splitmix64(seed + k + 1) mod their count, the same
 * formula as the six bands, so any side with the seed rolls the same.
 */
inline std::vector<std::string> roll_cs2_slots(std::uint64_t seed, const std::vector<std::string>& names)
{
    std::vector<std::string> rolled(kCs2CaseSlots);
    if (names.empty()) {
        return rolled;
    }
    for (int slot = kCaseSlots; slot < kLapCaseSlots; ++slot) {
        const std::uint64_t pick = splitmix64(seed + static_cast<std::uint64_t>(slot) + 1);
        rolled[static_cast<std::size_t>(slot - kCaseSlots)] = names[static_cast<std::size_t>(pick % names.size())];
    }
    return rolled;
}

/**
 * The catalog names of new_track_cs2_case_defs(), in order, from a lookup
 * def -> name (empty when the catalog has no case with that number). A
 * number the catalog does not know is left out, so it is never rolled.
 */
template <typename NameOfDef>
inline std::vector<std::string> cs2_case_names_from_defs(NameOfDef&& nameOfDef)
{
    std::vector<std::string> names;
    for (const int def : new_track_cs2_case_defs()) {
        std::string name = nameOfDef(def);
        if (!name.empty()) {
            names.push_back(std::move(name));
        }
    }
    return names;
}

/**
 * A new-track lap's cases with its CS2 slots filled: the six as given, then
 * slots 6 to 8 kept where present and rolled where empty. A lap stored before
 * the new track (six names) gets the three added once; the host stores them.
 */
inline std::vector<std::string> with_cs2_slots(std::vector<std::string> cases, std::uint64_t seed,
                                               const std::vector<std::string>& names)
{
    cases.resize(kLapCaseSlots);
    const std::vector<std::string> rolled = roll_cs2_slots(seed, names);
    for (int i = 0; i < kCs2CaseSlots; ++i) {
        std::string& slot = cases[static_cast<std::size_t>(kCaseSlots + i)];
        if (slot.empty()) {
            slot = rolled[static_cast<std::size_t>(i)];
        }
    }
    return cases;
}

/**
 * A lap's case names as pass_laps.cases stores them: tab-separated, slot
 * order. Six for the old track; nine when the CS2 slots are filled.
 */
inline std::string join_lap_cases(const std::vector<std::string>& cases)
{
    std::string joined;
    int last = kCaseSlots;
    for (int slot = kCaseSlots; slot < kLapCaseSlots; ++slot) {
        if (static_cast<std::size_t>(slot) < cases.size() && !cases[static_cast<std::size_t>(slot)].empty()) {
            last = kLapCaseSlots;
        }
    }
    for (int slot = 0; slot < last; ++slot) {
        if (slot > 0) {
            joined += '\t';
        }
        if (static_cast<std::size_t>(slot) < cases.size()) {
            for (const char c : cases[static_cast<std::size_t>(slot)]) {
                joined += (c == '\t' || c == '\n' || c == '\r') ? ' ' : c;
            }
        }
    }
    return joined;
}

/** The reverse of join_lap_cases: always kLapCaseSlots names (missing ones empty). */
inline std::vector<std::string> split_lap_cases(const std::string& joined)
{
    std::vector<std::string> cases(kLapCaseSlots);
    std::size_t slot = 0;
    for (const char c : joined) {
        if (c == '\t') {
            if (++slot >= static_cast<std::size_t>(kLapCaseSlots)) {
                break;
            }
            continue;
        }
        cases[slot] += c;
    }
    return cases;
}

}  // namespace season_pass
}  // namespace cs
