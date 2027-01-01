#pragma once

// ---------------------------------------------------------------------------
// Missions.
//
// The catalog, the progress arithmetic and the completion rule, in one header
// with no Windows and no database in it, so the HOST and the launcher share
// them. They used to live in client_state.hpp and count a `wins` / `losses`
// pair that only the two "Simulate" buttons ever moved; a real match never
// reached them, and a claim added the reward to a wallet the host refuses to
// take from a client (see the balance note on the `save` action). Both halves
// now come from the host:
//
//   PROGRESS is counted from elo_history -- the same rows the profile page and
//   the leaderboard read, written by the game server plugin's map_elo_result.
//   A player who DISCONNECTED before the map ended counts as neither played
//   nor won, so joining and leaving cannot farm the PLAY track.
//
//   A CLAIM is a wallet_ledger row. Its ref_key is mission_claim_ref() below,
//   UNIQUE in the table, so the database is what makes "pay this mission once"
//   true -- the same guarantee the season rollover leans on -- and "has this
//   been claimed" is a read of the same ledger that moved the money.
//
//   THE REWARD is the catalog's figure unless an admin has set one. Overrides
//   live in mission_rewards, keyed by mission id; an absent row means the
//   default, so a fresh database pays exactly what the board always paid.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <ctime>
#include <string>
#include <vector>

namespace cs {

// How often a mission can be done again.
//   Lifetime  once per SEASON (the original thirty). Until 25 Oct 2026 this
//             meant once ever; now the board starts again when a new season
//             begins: progress counts only this season's matches, and a claim
//             carries the season number in its ledger key (":s<number>").
//   Daily     every UK day, from midnight UK time
//   Weekly    every UK week, from Monday midnight UK time
// A repeating mission counts only the matches inside the current period and
// can be claimed once per period: its ledger key carries the period.
enum class MissionPeriod { Lifetime = 0, Daily = 1, Weekly = 2 };

struct MissionDef {
    int id;
    std::string title;
    std::string description;
    bool winsMetric;  // true = counts wins, false = counts matches played
    int target;
    // Paid into the wallet, in US cents, when the player claims it -- unless
    // an admin has set a different figure for this mission (mission_rewards).
    // The numbers below did not move in the credits-to-money conversion: the
    // rate was 1 credit = 1 cent, so a mission that paid 8 now pays $0.08.
    int rewardCents;
    MissionPeriod period = MissionPeriod::Lifetime;
    // Weekly "win on different maps": counts the distinct maps won on.
    bool distinctMaps = false;
    // 6 Nov 2026 (PASS_LINK_SPEC.md section 1): Season Pass Stars paid with
    // the money, to "earned" AND the spendable balance -- unless an admin has
    // set a different figure (mission_rewards.reward_stars). the owner's numbers:
    // First Win Of The Day +2, the three weeklies +4 each, everything else 0.
    int rewardStars = 0;
};

/**
 * The mission board, and the credit economy it feeds.
 *
 * REWARD BANDS. Every default reward is one of five values, and which band a
 * mission sits in is decided by the EFFORT it asks for, never by where it
 * happens to appear in the list:
 *
 *     1   small     the first few of a track; minutes of play
 *     3   short     a session
 *     5   medium    a few sessions
 *     8   long      a week or two of regular play
 *     10  major     a serious commitment
 *     15  capstone  the end of a track
 *
 * The bands are monotone with the target within each track -- a mission that
 * asks for more never pays less than one that asks for less -- which is the
 * property that stops the board from being farmable by cherry-picking. An
 * admin editing a reward can break that property; the panel says so but does
 * not stop them, because a promotion ("this week Warm Up pays a dollar") is
 * exactly the kind of thing the override exists for.
 *
 * TOTAL DEFAULT PAYOUT. Clearing the entire board (75 matches played AND 50
 * won) pays 186 cents, i.e. $1.86 -- against a shop priced from the real
 * sheet, that is around a dozen cheap cases. If the board should buy more,
 * raise the rewards (here, or per mission in the admin panel); do not discount
 * the shop away from the sheet, because the sheet is what makes a price mean
 * something.
 *
 * IDS ARE PERMANENT. A mission's id is the key its claims hang off in
 * wallet_ledger and its override hangs off in mission_rewards. Renumbering one
 * would re-pay it to everybody who already claimed it; add new ids at the end.
 */
inline const std::vector<MissionDef>& mission_catalog()
{
    static const std::vector<MissionDef> missions = {
        // PLAY track: shows up and keeps showing up.
        {1,  "Warm Up",           "Play 1 match.",       false, 1,   1},
        {2,  "Back To Back",      "Play 2 matches.",     false, 2,   1},
        {3,  "Getting Started",   "Play 3 matches.",     false, 3,   1},
        {4,  "Five Alive",        "Play 5 matches.",     false, 5,   1},
        {5,  "Lucky Seven",       "Play 7 matches.",     false, 7,   3},
        {6,  "Perfect Ten",       "Play 10 matches.",    false, 10,  3},
        {7,  "Grinder",           "Play 15 matches.",    false, 15,  5},
        {8,  "Regular",           "Play 20 matches.",    false, 20,  5},
        {9,  "Committed",         "Play 25 matches.",    false, 25,  5},
        {10, "Dedicated",         "Play 30 matches.",    false, 30,  8},
        {11, "Marathoner",        "Play 40 matches.",    false, 40,  8},
        {12, "Half Century",      "Play 50 matches.",    false, 50,  8},
        {13, "Seasoned",          "Play 60 matches.",    false, 60,  10},
        {14, "Relentless",        "Play 70 matches.",    false, 70,  10},
        {15, "Iron Will",         "Play 75 matches.",    false, 75,  15},
        // WIN track: pays a little better at every step, because winning is
        // strictly harder than playing and the board should say so.
        {16, "First Blood",       "Win 1 match.",        true,  1,   1},
        {17, "Double Up",         "Win 2 matches.",      true,  2,   1},
        {18, "Hat Trick",         "Win 3 matches.",      true,  3,   3},
        {19, "High Five",         "Win 5 matches.",      true,  5,   3},
        {20, "Streaker",          "Win 7 matches.",      true,  7,   5},
        {21, "Ten Down",          "Win 10 matches.",     true,  10,  5},
        {22, "On A Roll",         "Win 12 matches.",     true,  12,  5},
        {23, "Sharp Shooter",     "Win 15 matches.",     true,  15,  8},
        {24, "Clutch King",       "Win 20 matches.",     true,  20,  8},
        {25, "Ace Collector",     "Win 25 matches.",     true,  25,  8},
        {26, "Dominator",         "Win 30 matches.",     true,  30,  10},
        {27, "Warmonger",         "Win 35 matches.",     true,  35,  10},
        {28, "Unstoppable",       "Win 40 matches.",     true,  40,  10},
        {29, "Conqueror",         "Win 45 matches.",     true,  45,  10},
        {30, "Grand Champion",    "Win 50 matches.",     true,  50,  15},
        // Repeating missions: a reason to play today, not only one day. Light
        // by design -- nothing to buy, nothing lost by missing a week.
        // The trailing number is the Stars (6 Nov 2026).
        {31, "First Win Of The Day", "Win 1 match today.",        true,  1, 2, MissionPeriod::Daily, false, 2},
        {32, "Weekly Regular",       "Play 5 matches this week.", false, 5, 3, MissionPeriod::Weekly, false, 4},
        {33, "Weekly Winner",        "Win 3 matches this week.",  true,  3, 5, MissionPeriod::Weekly, false, 4},
        {34, "Map Tourist",          "Win on 2 different maps this week.", true, 2, 3, MissionPeriod::Weekly, true, 4},
    };
    return missions;
}

/** The catalog entry for an id, or nullptr for an id the board never issued. */
inline const MissionDef* find_mission(int missionId)
{
    for (const MissionDef& mission : mission_catalog()) {
        if (mission.id == missionId) {
            return &mission;
        }
    }
    return nullptr;
}

/**
 * What the host has counted for one player.
 *
 * Both figures come from elo_history WHERE disconnected = 0: `played` is every
 * map result the plugin reported for a player who stayed to the end, `won` the
 * subset where their side took more rounds. A tie is played and not won.
 */
struct MissionProgress {
    int played = 0;
    int won = 0;
    // The same counts inside the current UK day and UK week, for the
    // repeating missions. weekWinMaps = distinct maps won on this week.
    int dayPlayed = 0;
    int dayWon = 0;
    int weekPlayed = 0;
    int weekWon = 0;
    int weekWinMaps = 0;
    // The season the lifetime ("season") missions are counted in (25 Oct
    // 2026). played / won above are this season's matches only. 0 = not
    // known (an older host), which keeps the old once-ever behaviour.
    int seasonNumber = 0;
    long long seasonStartsAt = 0;
    long long seasonEndsAt = 0;
};

inline int mission_stat(const MissionDef& mission, const MissionProgress& progress)
{
    switch (mission.period) {
    case MissionPeriod::Daily:
        return mission.winsMetric ? progress.dayWon : progress.dayPlayed;
    case MissionPeriod::Weekly:
        if (mission.distinctMaps) {
            return progress.weekWinMaps;
        }
        return mission.winsMetric ? progress.weekWon : progress.weekPlayed;
    case MissionPeriod::Lifetime:
    default:
        return mission.winsMetric ? progress.won : progress.played;
    }
}

// ---- UK periods --------------------------------------------------------------
//
// Days and weeks start at midnight UK time, the community's clock. British
// Summer Time runs from 01:00 UTC on the last Sunday of March to 01:00 UTC on
// the last Sunday of October.

inline long long mission_days_from_civil(long long y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<long long>(doe) - 719468;
}

inline long long mission_last_sunday(long long year, unsigned month)
{
    const long long d = mission_days_from_civil(year, month, 31);
    return (d - (((d % 7) + 11) % 7)) * 86400;
}

/**
 * 25 Oct 2026: the season missions start again each season, but only from
 * the first season that STARTS after this change went in. The season running
 * when it went in keeps the old rule (every match so far counts, and each
 * mission is claimed once), so nobody's board is wiped half way through a
 * season. 1792972800 is 26 Oct 2026, 00:00 UTC.
 */
constexpr long long kMissionSeasonsFrom = 1792972800;

/** Whether the season that starts at `seasonStartsAt` counts its missions on its own. */
inline bool mission_seasons_apply(long long seasonStartsAt)
{
    return seasonStartsAt >= kMissionSeasonsFrom;
}

inline long long mission_uk_offset(long long utc)
{
    const long long z = utc / 86400 + 719468;
    const long long era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned month = mp < 10 ? mp + 3 : mp - 9;
    const long long year = static_cast<long long>(yoe) + era * 400 + (month <= 2 ? 1 : 0);
    const long long start = mission_last_sunday(year, 3) + 3600;
    const long long end = mission_last_sunday(year, 10) + 3600;
    return (utc >= start && utc < end) ? 3600 : 0;
}

/** Unix time the current period began (0 for a lifetime mission). */
inline long long mission_period_start(MissionPeriod period, long long now)
{
    if (period == MissionPeriod::Lifetime) {
        return 0;
    }
    const long long offset = mission_uk_offset(now);
    const long long localDay = (now + offset) / 86400;
    long long startDay = localDay;
    if (period == MissionPeriod::Weekly) {
        startDay = localDay - ((localDay + 3) % 7);  // 1970-01-01 was a Thursday; 0 = Monday
    }
    const long long startLocal = startDay * 86400;
    // Local midnight back to UTC, using the offset in force at that midnight.
    return startLocal - mission_uk_offset(startLocal - 3600);
}

/** Unix time the current period ends (0 for a lifetime mission). */
inline long long mission_period_end(MissionPeriod period, long long now)
{
    if (period == MissionPeriod::Lifetime) {
        return 0;
    }
    const long long start = mission_period_start(period, now);
    // Step past the period and ask again, so a clock change inside it counts.
    const long long probe = start + (period == MissionPeriod::Daily ? 86400 + 7200 : 7 * 86400 + 7200);
    return mission_period_start(period, probe);
}

/** The key a repeating claim carries: the UK day number the period began on. */
inline long long mission_period_key(MissionPeriod period, long long now)
{
    if (period == MissionPeriod::Lifetime) {
        return 0;
    }
    const long long start = mission_period_start(period, now);
    return (start + mission_uk_offset(start)) / 86400;
}

inline bool mission_is_complete(const MissionDef& mission, const MissionProgress& progress)
{
    return mission_stat(mission, progress) >= mission.target;
}

/** Clamped to the target, so a bar never overflows and 80/75 reads as done. */
inline int mission_progress_value(const MissionDef& mission, const MissionProgress& progress)
{
    return std::min(mission_stat(mission, progress), mission.target);
}

/** One admin-set reward (mission_rewards). An absent row means the default. */
struct MissionRewardRow {
    int missionId = 0;
    // 0 = the catalog's money. A row can exist for its Stars alone (6 Nov
    // 2026), and effective_mission_reward has always ignored a figure <= 0.
    long long rewardCents = 0;
    // The Stars override (mission_rewards.reward_stars): -1 = NULL = the
    // catalog's figure; 0 and up = what the admin set, 0 meaning "no Stars".
    int rewardStars = -1;
    unsigned long long updatedBy = 0;
    std::time_t updatedAt = 0;
};

/** What a mission pays right now: the override where there is one, else the catalog. */
inline long long effective_mission_reward(const MissionDef& mission,
                                          const std::vector<MissionRewardRow>& overrides)
{
    for (const MissionRewardRow& row : overrides) {
        if (row.missionId == mission.id && row.rewardCents > 0) {
            return row.rewardCents;
        }
    }
    return mission.rewardCents;
}

/**
 * The catalog's Stars for a mission under the new rules (the owner, 20 Dec 2026:
 * "make all missions also pay out stars too based on how hard they are to
 * achieve"; "4 - Armoury, Season Pass and mission Stars"). Every mission
 * pays, wins more than playing; Weekly Winner goes from 4 to 5. Used from the
 * season host_settings.new_pass_from_season names; before it, rewardStars.
 */
inline int new_rule_mission_stars(const MissionDef& mission)
{
    switch (mission.id) {
    case 1: case 2: case 3: case 4: return 1;     // play 1, 2, 3, 5
    case 5: case 6: return 2;                     // play 7, 10
    case 7: case 8: case 9: return 3;             // play 15, 20, 25
    case 10: case 11: case 12: return 4;          // play 30, 40, 50
    case 13: case 14: return 5;                   // play 60, 70
    case 15: return 8;                            // play 75
    case 16: case 17: return 2;                   // win 1, 2
    case 18: case 19: return 3;                   // win 3, 5
    case 20: case 21: case 22: return 4;          // win 7, 10, 12
    case 23: case 24: case 25: return 5;          // win 15, 20, 25
    case 26: case 27: case 28: case 29: return 6; // win 30, 35, 40, 45
    case 30: return 10;                           // win 50
    case 31: return 2;                            // first win of the day, same
    case 32: return 4;                            // weekly: play 5, same
    case 33: return 5;                            // weekly: win 3, was 4
    case 34: return 4;                            // weekly: win on 2 maps, same
    default: return mission.rewardStars;
    }
}

/** The catalog's Stars for a mission, under the old rules or the new. */
inline int catalog_mission_stars(const MissionDef& mission, bool newRules)
{
    return newRules ? new_rule_mission_stars(mission) : mission.rewardStars;
}

/**
 * The Stars a mission pays: the override where an admin set one (even 0),
 * else the catalog's under the old rules or, from the season the host setting
 * names, the new ones.
 */
inline int effective_mission_stars(const MissionDef& mission, const std::vector<MissionRewardRow>& overrides,
                                   bool newRules = false)
{
    for (const MissionRewardRow& row : overrides) {
        if (row.missionId == mission.id && row.rewardStars >= 0) {
            return row.rewardStars;
        }
    }
    return catalog_mission_stars(mission, newRules);
}

/**
 * The star_ledger ref_key of a mission claim's Stars: "star:" + the
 * wallet_ledger ref_key of that same claim (PASS_LINK_SPEC.md section 1).
 * UNIQUE in star_ledger, so the Stars land once per claim, like the money.
 */
inline std::string mission_star_ref(const std::string& walletRefKey)
{
    return "star:" + walletRefKey;
}

/**
 * The wallet_ledger ref_key for one player's claim of one mission.
 *
 * This string IS the claim record. It is UNIQUE in the ledger, so the second
 * claim of the same mission is refused by the database rather than by a flag,
 * and "which missions has this player claimed" is a prefix scan of the same
 * table that paid them. 'mission:' + 17 digits + ':' + 2 digits fits the
 * 64-character column with room to spare.
 */
inline std::string mission_claim_ref(unsigned long long steamId64, int missionId)
{
    return "mission:" + std::to_string(steamId64) + ":" + std::to_string(missionId);
}

/**
 * The ref_key for a claim at time `now`: the lifetime form above for a
 * lifetime mission, and "mission:<steam>:<id>:<period key>" for a repeating
 * one, so each day or week has its own once-only claim.
 */
inline std::string mission_claim_ref_at(unsigned long long steamId64, const MissionDef& mission, long long now,
                                        int seasonNumber = 0)
{
    if (mission.period == MissionPeriod::Lifetime) {
        // 25 Oct 2026: once per season, so the key names the season.
        if (seasonNumber > 0) {
            return mission_claim_ref(steamId64, mission.id) + ":s" + std::to_string(seasonNumber);
        }
        return mission_claim_ref(steamId64, mission.id);
    }
    return mission_claim_ref(steamId64, mission.id) + ":" +
           std::to_string(mission_period_key(mission.period, now));
}

/**
 * Whether a ledger ref_key is a claim that counts NOW: the mission id, or 0
 * when the key is not a mission claim, or is a repeating mission's claim from
 * an earlier day or week.
 *
 * Season missions (25 Oct 2026): a key ending ":s<number>" counts only in
 * that season. A key from before the change has no season on it; it counts
 * when it was written inside the current season (createdAt), so nobody can
 * claim the same mission twice in the season the change went live, and it
 * stops counting when the next season starts. seasonNumber 0 = not known,
 * which keeps the old once-ever rule.
 */
inline int mission_claim_counts_now(const std::string& refKey, long long now, int seasonNumber = 0,
                                    long long createdAt = 0, long long seasonStartsAt = 0)
{
    if (refKey.rfind("mission:", 0) != 0) {
        return 0;
    }
    const std::size_t idStart = refKey.find(':', 8);
    if (idStart == std::string::npos) {
        return 0;
    }
    const std::size_t periodStart = refKey.find(':', idStart + 1);
    const std::string idText = refKey.substr(idStart + 1, periodStart == std::string::npos
                                                               ? std::string::npos
                                                               : periodStart - idStart - 1);
    int id = 0;
    for (const char c : idText) {
        if (c < '0' || c > '9') {
            return 0;
        }
        id = id * 10 + (c - '0');
        if (id > 100000) {
            return 0;
        }
    }
    const MissionDef* mission = find_mission(id);
    if (mission == nullptr) {
        return 0;
    }
    if (mission->period == MissionPeriod::Lifetime) {
        if (seasonNumber <= 0) {
            return periodStart == std::string::npos ? id : 0;
        }
        if (periodStart == std::string::npos) {
            return createdAt >= seasonStartsAt ? id : 0;
        }
        return refKey.substr(periodStart + 1) == "s" + std::to_string(seasonNumber) ? id : 0;
    }
    if (periodStart == std::string::npos) {
        return 0;
    }
    return refKey.substr(periodStart + 1) == std::to_string(mission_period_key(mission->period, now)) ? id : 0;
}

/** The reason column of the ledger row a claim writes. */
inline const char* mission_claim_reason() { return "mission"; }

/**
 * Every ref_key mission_claim_counts_now() could accept for this player now
 * (19 Dec 2026): what a claim made this minute would be called, and for a
 * season mission also its key from before seasons. There are about as many as
 * there are missions, so the host asks the ledger for exactly these instead of
 * reading every money record the player has ever had.
 */
inline std::vector<std::string> mission_claim_keys_now(unsigned long long steamId64, long long now, int seasonNumber)
{
    std::vector<std::string> keys;
    for (const MissionDef& mission : mission_catalog()) {
        keys.push_back(mission_claim_ref_at(steamId64, mission, now, seasonNumber));
        if (mission.period == MissionPeriod::Lifetime && seasonNumber > 0) {
            keys.push_back(mission_claim_ref(steamId64, mission.id));
        }
    }
    return keys;
}

/** The mission id inside a ref_key from mission_claim_ref, or 0 for any other key. */
// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
inline int mission_id_from_claim_ref(const std::string& refKey)
{
    if (refKey.rfind("mission:", 0) != 0) {
        return 0;
    }
    const std::size_t colon = refKey.find(':', 8);
    if (colon == std::string::npos || colon + 1 >= refKey.size()) {
        return 0;
    }
    int id = 0;
    for (std::size_t index = colon + 1; index < refKey.size(); ++index) {
        const char c = refKey[index];
        if (c < '0' || c > '9') {
            return 0;
        }
        id = id * 10 + (c - '0');
        if (id > 100000) {
            return 0;
        }
    }
    return id;
}

// Guard rails for an admin-set reward, not policy. A reward of 0 would be a
// claim that credits nothing, which credit_wallet_cents refuses -- so a mission
// nobody should be paid for is one an admin sets to a cent, not to zero. The
// ceiling is a thousand dollars per mission: high enough that no reward an
// operator would actually want to offer hits it, low enough that a cents
// field typed with two extra zeros cannot mint a fortune. Raise it here if the
// economy ever calls for more; the panel reads it rather than repeating it.
constexpr long long kMinMissionRewardCents = 1;
constexpr long long kMaxMissionRewardCents = 100000;

// A mission's Stars: 0 (pays none) up to a lap's worth. More than 100 from one
// mission would be a whole pass lap for one claim, which is a typo, not a
// promotion.
constexpr int kMaxMissionStars = 100;

inline bool validate_mission_stars(long long stars, std::string& errorOut)
{
    errorOut.clear();
    if (stars < 0 || stars > kMaxMissionStars) {
        errorOut = "A mission pays between 0 and " + std::to_string(kMaxMissionStars) + " Stars.";
        return false;
    }
    return true;
}

inline bool validate_mission_reward(long long cents, std::string& errorOut)
{
    errorOut.clear();
    if (cents < kMinMissionRewardCents) {
        errorOut = "A mission has to pay at least a cent.";
        return false;
    }
    if (cents > kMaxMissionRewardCents) {
        errorOut = "A single mission cannot pay more than $1,000.00 (100000 cents).";
        return false;
    }
    return true;
}

/** One row of the board as the host answers it, with every rule already applied. */
struct MissionBoardRow {
    int id = 0;
    MissionPeriod period = MissionPeriod::Lifetime;
    long long resetsAt = 0;  // unix time the period ends (season missions: the season's end); 0 = not known
    bool winsMetric = false;
    int target = 0;
    long long rewardCents = 0;  // effective: the override where there is one
    int rewardStars = 0;        // effective Stars (6 Nov 2026), 0 = none
    int progress = 0;           // clamped to target
    bool complete = false;
    bool claimed = false;
};

/** The whole board for one player. */
struct MissionBoard {
    MissionProgress progress;
    long long walletCents = -1;  // -1 = the backend did not say
    std::vector<MissionBoardRow> rows;
};

/**
 * Builds the board from its three inputs. Pure, so the host and a test can
 * both run it; the repository supplies the counts, the claims and the
 * overrides and this decides what each card is.
 */
inline MissionBoard build_mission_board(const MissionProgress& progress,
                                        const std::vector<int>& claimedIds,
                                        const std::vector<MissionRewardRow>& overrides,
                                        long long now = static_cast<long long>(std::time(nullptr)))
{
    MissionBoard board;
    board.progress = progress;
    board.rows.reserve(mission_catalog().size());
    for (const MissionDef& mission : mission_catalog()) {
        MissionBoardRow row;
        row.id = mission.id;
        row.period = mission.period;
        row.resetsAt = mission.period == MissionPeriod::Lifetime ? progress.seasonEndsAt
                                                                 : mission_period_end(mission.period, now);
        row.winsMetric = mission.winsMetric;
        row.target = mission.target;
        row.rewardCents = effective_mission_reward(mission, overrides);
        row.rewardStars = effective_mission_stars(mission, overrides);
        row.progress = mission_progress_value(mission, progress);
        row.complete = mission_is_complete(mission, progress);
        row.claimed = std::find(claimedIds.begin(), claimedIds.end(), mission.id) != claimedIds.end();
        board.rows.push_back(row);
    }
    return board;
}

}  // namespace cs
