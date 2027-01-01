// ---------------------------------------------------------------------------
// Rewards for League, the Major and the Cup: cases, items, money and Stars.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

// --- League rewards (8 Oct 2026) ----------------------------------
//
// The team service's granter (team_rewards.hpp) lands here. Same builder,
// same pool, same origin code and the same idempotent wallet write as the
// Solo league's payout above, so a team prize is byte-for-byte what a Solo
// prize is -- only who is paid, and why, is decided elsewhere.

// True when `name` is a catalog entry build_grant_items can create (never a
// key).
bool InventoryManager::team_reward_check_item(const std::string& name, std::string& errorOut) const
{
    errorOut.clear();
    GrantSpec spec;
    spec.catalogName = name;
    spec.quantity = 1;
    std::vector<InventoryItem> built;
    if (!build_grant_items(spec, built, errorOut) || built.empty()) {
        if (errorOut.empty()) {
            errorOut = "\"" + name + "\" is not a catalog item.";
        }
        return false;
    }
    return true;
}

// Rolls cases from the season-reward pool (the Solo league's bands). Fails
// rather than paying short.
bool InventoryManager::team_reward_roll_cases(int cheap, int medium, int expensive,
                                              std::vector<std::string>& casesOut, std::string& errorOut)
{
    casesOut.clear();
    errorOut.clear();
    SeasonRewardPool pool;
    {
        std::lock_guard<std::mutex> lock(backendMutex_);
        if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
            errorOut = "Only the database host can pay team rewards.";
            return false;
        }
        if (!sheetPriceLookup_) {
            errorOut = "The price sheet is not loaded, so cases cannot be banded.";
            return false;
        }
        std::vector<SeasonRewardBand> bands;
        if (!repository_->get_season_reward_bands(bands)) {
            errorOut = repository_->last_error();
            return false;
        }
        if (bands.empty()) {
            errorOut = "No price bands are configured (Admin -> Seasons).";
            return false;
        }
        pool = build_reward_pool(bands);
    }
    SeasonRewardTier tier;
    tier.tier = "team";
    tier.cheap = cheap;
    tier.medium = medium;
    tier.expensive = expensive;
    std::mt19937 rng{std::random_device{}()};
    return roll_reward_cases(tier, pool, rng, casesOut, errorOut);
}

// Spawns `cases` (one each) and `items` into `steamId`'s inventory, origin =
// season reward.
bool InventoryManager::team_reward_grant_items(unsigned long long steamId, const std::vector<std::string>& cases,
                                               const std::vector<TeamRewardItem>& items, std::string& errorOut)
{
    errorOut.clear();
    if (steamId == 0) {
        errorOut = "No player to grant to.";
        return false;
    }
    // Built outside the lock: pure catalog work, and the slowest part.
    std::vector<InventoryItem> rows;
    const auto build = [&](const std::string& name, int quantity, bool statTrak) -> bool {
        GrantSpec spec;
        spec.catalogName = name;
        spec.quantity = quantity;
        spec.statTrak = statTrak;
        std::vector<InventoryItem> built;
        if (!build_grant_items(spec, built, errorOut) || built.empty()) {
            if (errorOut.empty()) {
                errorOut = "\"" + name + "\" could not be created.";
            }
            return false;
        }
        for (InventoryItem& item : built) {
            item.origin = kSeasonRewardOriginCode;
            rows.push_back(std::move(item));
        }
        return true;
    };
    for (const std::string& name : cases) {
        if (!build(name, 1, false)) {
            return false;
        }
    }
    for (const TeamRewardItem& item : items) {
        if (!build(item.name, item.quantity < 1 ? 1 : item.quantity, item.statTrak)) {
            return false;
        }
    }
    if (rows.empty()) {
        return true;
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        errorOut = "Only the database host can pay team rewards.";
        return false;
    }
    int version = 0;
    if (!repository_->upsert_player(steamId, std::string(), version)) {
        errorOut = repository_->last_error();
        return false;
    }
    if (!spawn_or_pay_locked(steamId, rows, version)) {
        errorOut = repository_->last_error();
        return false;
    }
    if (eventBroadcaster_) {
        eventBroadcaster_("inv.update", "{\"steamId\":\"" + std::to_string(steamId) + "\"}");
    }
    return true;
}

// Credits `cents` once per `refKey`; a repeat with the same key succeeds without
// paying again.
bool InventoryManager::team_reward_credit(unsigned long long steamId, long long cents, const std::string& refKey,
                                          const std::string& note, std::string& errorOut)
{
    errorOut.clear();
    if (steamId == 0 || cents <= 0) {
        errorOut = "Nothing to credit.";
        return false;
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        errorOut = "Only the database host can pay team rewards.";
        return false;
    }
    int version = 0;
    if (!repository_->upsert_player(steamId, std::string(), version)) {
        errorOut = repository_->last_error();
        return false;
    }
    long long balanceAfter = 0;
    bool alreadyApplied = false;
    return repository_->credit_wallet_cents(steamId, cents, kTeamRewardWalletReason, refKey, 0, note,
                                            balanceAfter, alreadyApplied, errorOut);
}

bool InventoryManager::team_reward_stars(unsigned long long steamId, long long stars, const std::string& refKey,
                                         const std::string& note, std::string& errorOut)
{
    errorOut.clear();
    // star_ledger.earned_delta is an INT: one row holds up to about two
    // billion. There is no other limit (24 Nov 2026: staff choose freely).
    constexpr long long kMaxStarsInOneRow = 2000000000LL;
    if (steamId == 0 || stars <= 0) {
        errorOut = "No Stars to give.";
        return false;
    }
    if (stars > kMaxStarsInOneRow) {
        stars = kMaxStarsInOneRow;
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        errorOut = "Only the database host can give Stars.";
        return false;
    }
    int version = 0;
    if (!repository_->upsert_player(steamId, std::string(), version)) {
        errorOut = repository_->last_error();
        return false;
    }
    const InventoryRepository::StarSeason season =
        repository_->star_season_at(static_cast<long long>(std::time(nullptr)));
    bool alreadyApplied = false;
    if (!repository_->credit_stars(steamId, season.number, stars, 0, "cup_prize", refKey, 0, note, alreadyApplied,
                                   errorOut)) {
        return false;
    }
    if (eventBroadcaster_) {
        eventBroadcaster_("inv.update", "{\"steamId\":\"" + std::to_string(steamId) + "\"}");
    }
    return true;
}

}  // namespace cs
