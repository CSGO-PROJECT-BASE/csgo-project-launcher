#pragma once
// ---------------------------------------------------------------------------
// League rewards (8 Oct 2026): what a placement pays, and the seam
// through which the team service -- which owns no inventory -- pays it.
//
// Two tables of placements, both edited from the admin panel's Major tab:
//
//   league  the season leaderboard. The Solo league's shape: cheap / medium /
//           expensive cases rolled from the season-reward pool, plus money.
//   major   the Major bracket. The same, plus named catalog items (a knife,
//           a skin, a sticker) given as they are.
//
// Both pay PER ROSTERED MEMBER of the placed team. The league pays itself
// when a season finishes (TeamService::on_season_finished_locked); a team
// below `team_reward_min_matches` placed but is skipped. The Major pays when
// an admin passes the placements (admin_rewards_pay), until the bracket
// exists to do it itself.
//
// The team service has no catalog, no price sheet and no inventory tables, so
// everything that touches an item goes through TeamRewardGranter, which the
// host runtime implements over InventoryManager. The ledger (team_reward_grants)
// stays in the team database: THE ROLL IS WRITTEN DOWN BEFORE IT IS PAID, and
// a retry re-grants exactly those names, as season_rewards.hpp does.
// ---------------------------------------------------------------------------

#include "csgo_project/json.hpp"

#include <memory>
#include <string>
#include <vector>

namespace cs {

inline constexpr const char* kTeamRewardKindLeague = "league";
inline constexpr const char* kTeamRewardKindMajor = "major";
inline constexpr int kTeamRewardMaxPlacements = 32;
inline constexpr int kTeamRewardMaxCasesPerBand = 50;
// 24 Nov 2026: the Major's own, higher limit (the league keeps 50). The
// ledger's cases_json is MEDIUMTEXT from today, so a big roll fits.
inline constexpr int kTeamRewardMaxMajorCasesPerBand = 500;
inline constexpr int kTeamRewardMaxItems = 8;
inline constexpr int kTeamRewardMaxItemQuantity = 10;
inline constexpr long long kTeamRewardMaxMoneyCents = 100000000LL;  // $1,000,000

/** One named catalog item a Major placement gives (quantity copies). */
struct TeamRewardItem {
    std::string name;       // exact catalog entry name, as admin/grant takes it
    int quantity = 1;
    bool statTrak = false;  // ignored for items that cannot carry it
};

/** One placement's prize. Money is US cents, the wallet's unit. */
struct TeamRewardTier {
    std::string kind;       // kTeamRewardKindLeague | kTeamRewardKindMajor
    int placement = 0;      // 1 = winner
    int cheap = 0;
    int medium = 0;
    int expensive = 0;
    long long moneyCents = 0;            // league only (10 Oct 2026: the Major pays money from the pool)
    int poolPercent = 0;                 // major only: this placement's share of the prize pool
    std::vector<TeamRewardItem> items;   // major only; the league's is empty
    unsigned long long updatedBy = 0;
    long long updatedAt = 0;
};

/** One ledger row: what one member of one placed team was paid. */
struct TeamRewardGrantRow {
    unsigned long long seasonId = 0;
    std::string kind;
    unsigned long long teamId = 0;
    unsigned long long steamId = 0;
    int placement = 0;
    long long moneyCents = 0;
    std::string casesJson;          // the roll, as a JSON array of names
    std::string itemsJson;          // the named items, encode_team_reward_items
    bool itemsGranted = false;
    bool moneyCredited = false;
    std::string error;
    long long createdAt = 0;
    long long completedAt = 0;
    // 24 Dec 2026: saved BEFORE the items are given. Set while itemsGranted
    // is not means a run stopped mid-way: it is never given again by itself.
    long long itemsTriedAt = 0;
    // 24 Dec 2026: on the admin's list (error says why); paying skips it.
    bool needsAdmin = false;
    bool complete() const { return itemsGranted && moneyCredited; }
};

/**
 * What the team service needs from the inventory side. Implemented in
 * host_runtime.cpp over InventoryManager; every method is host-only and
 * takes the inventory's own lock per call, never the team service's.
 */
class TeamRewardGranter {
public:
    virtual ~TeamRewardGranter() = default;
    /** True when `name` is a catalog entry the grant path can build (not a key). */
    virtual bool check_item(const std::string& name, std::string& errorOut) = 0;
    /** Rolls cases from the season-reward pool; fails rather than paying short. */
    virtual bool roll_cases(int cheap, int medium, int expensive, std::vector<std::string>& casesOut,
                            std::string& errorOut) = 0;
    /** Spawns the rolled cases and the named items into `steamId`'s inventory. */
    virtual bool grant_items(unsigned long long steamId, const std::vector<std::string>& cases,
                             const std::vector<TeamRewardItem>& items, std::string& errorOut) = 0;
    /** Credits `cents` once per `refKey` (a repeat with the same key is a no-op success). */
    virtual bool credit(unsigned long long steamId, long long cents, const std::string& refKey,
                        const std::string& note, std::string& errorOut) = 0;
    /** The Major prize pool's balance (10 Oct 2026; fed by the auction house). */
    virtual bool pool_balance(long long& centsOut, std::string& errorOut) = 0;
    /** Moves `deltaCents` (negative = a payout) in the pool ledger, once per `ref`. */
    virtual bool pool_add(long long deltaCents, const std::string& ref, unsigned long long actor,
                          const std::string& note, bool& alreadyOut, std::string& errorOut) = 0;
    /**
     * 24 Nov 2026: gives `stars` Season Pass Stars (earned, so they move
     * the pass track and can be spent) once per `refKey`; a repeat with the
     * same key succeeds without giving them again. The Weekly Cup pays its
     * Stars through this.
     */
    virtual bool credit_stars(unsigned long long steamId, long long stars, const std::string& refKey,
                              const std::string& note, std::string& errorOut)
    {
        (void)steamId;
        (void)stars;
        (void)refKey;
        (void)note;
        errorOut = "This host cannot give Stars.";
        return false;
    }
    /**
     * 25 Dec 2026: gives the rolled cases once, even across a crash: each
     * carries a uid from `uidStem`, and when any is already given (or was paid
     * for, inventory full) `alreadyOut` is true and nothing more is given.
     * See src/inventory_manager/inventory_manager_cases_once.cpp.
     */
    virtual bool grant_cases_once(unsigned long long steamId, const std::vector<std::string>& cases,
                                  const std::string& uidStem, bool& alreadyOut, std::string& errorOut)
    {
        (void)steamId;
        (void)cases;
        (void)uidStem;
        alreadyOut = false;
        errorOut = "This host cannot give cases once.";
        return false;
    }
};

/** [{"name":..,"quantity":..,"statTrak":..}] */
inline std::string encode_team_reward_items(const std::vector<TeamRewardItem>& items)
{
    json::Value list = json::Value::array();
    for (const TeamRewardItem& item : items) {
        json::Value entry = json::Value::object();
        entry.set("name", item.name);
        entry.set("quantity", item.quantity);
        entry.set("statTrak", item.statTrak);
        list.push_back(std::move(entry));
    }
    return list.serialize();
}

/** The inverse; an empty or malformed text decodes to no items. */
inline std::vector<TeamRewardItem> decode_team_reward_items(const std::string& text)
{
    std::vector<TeamRewardItem> items;
    if (text.empty()) {
        return items;
    }
    std::string error;
    const json::Value list = json::parse(text, error);
    for (const json::Value& entry : list.items()) {
        TeamRewardItem item;
        item.name = entry["name"].as_string();
        item.quantity = static_cast<int>(entry["quantity"].as_integer(1));
        item.statTrak = entry["statTrak"].as_bool(false);
        if (!item.name.empty() && item.quantity > 0) {
            items.push_back(std::move(item));
        }
    }
    return items;
}

/** ["Chroma Case","Prisma Case"] */
inline std::string encode_team_reward_cases(const std::vector<std::string>& cases)
{
    json::Value list = json::Value::array();
    for (const std::string& name : cases) {
        list.push_back(name);
    }
    return list.serialize();
}

inline std::vector<std::string> decode_team_reward_cases(const std::string& text)
{
    std::vector<std::string> cases;
    if (text.empty()) {
        return cases;
    }
    std::string error;
    const json::Value list = json::parse(text, error);
    for (const json::Value& entry : list.items()) {
        if (entry.is_string() && !entry.as_string().empty()) {
            cases.push_back(entry.as_string());
        }
    }
    return cases;
}

/** The wallet ledger key: one credit per member per season per table. */
inline std::string team_reward_ref_key(const std::string& kind, unsigned long long seasonId,
                                       unsigned long long steamId)
{
    return "team_reward:" + kind + ":" + std::to_string(seasonId) + ":" + std::to_string(steamId);
}

inline const char* kTeamRewardWalletReason = "team_reward";

}  // namespace cs
