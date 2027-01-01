// TeamService, part four: the League's rewards (8 Oct 2026).
//
// Two placement tables, both edited from the admin panel's Major tab: the
// season leaderboard's (cheap / medium / expensive cases + money, the Solo
// league's shape) and the Major's (the same plus named items). Both pay per
// rostered member of the placed team. The leaderboard pays itself when the
// season finishes (on_season_finished_locked -> pay_league_rewards_locked);
// the Major pays when an admin hands over the placements, until the bracket
// exists to do it itself.
//
// Nothing here touches an inventory directly: the service owns no catalog,
// no price sheet and no item tables. TeamRewardGranter (team_rewards.hpp),
// installed by host_runtime.cpp over InventoryManager, rolls the cases,
// spawns the rows and credits the wallet; the ledger (team_reward_grants)
// stays here, so a payout that dies halfway is RESUMED by the next run --
// the roll is written before it is paid, the two halves are flagged apart.

#include "csgo_project/team_service.hpp"

#include "csgo_project/team_config.hpp"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <set>

namespace cs {

namespace {

unsigned long long reward_id_of(const json::Value& value)
{
    if (value.is_string()) {
        return std::strtoull(value.as_string().c_str(), nullptr, 10);
    }
    if (value.is_number()) {
        return static_cast<unsigned long long>(value.as_integer(0));
    }
    return 0;
}

// A step of the rewards as the page gets it.
json::Value reward_tier_json(const TeamRewardTier& tier)
{
    json::Value entry = json::Value::object();
    entry.set("placement", tier.placement);
    entry.set("cheap", tier.cheap);
    entry.set("medium", tier.medium);
    entry.set("expensive", tier.expensive);
    entry.set("moneyCents", tier.moneyCents);
    entry.set("poolPercent", tier.poolPercent);
    json::Value items = json::Value::array();
    for (const TeamRewardItem& item : tier.items) {
        json::Value row = json::Value::object();
        row.set("name", item.name);
        row.set("quantity", item.quantity);
        row.set("statTrak", item.statTrak);
        items.push_back(std::move(row));
    }
    entry.set("items", std::move(items));
    entry.set("updatedBy", std::to_string(tier.updatedBy));
    entry.set("updatedAt", tier.updatedAt);
    return entry;
}

// A paid reward as the page gets it.
json::Value reward_grant_json(const TeamRewardGrantRow& row)
{
    json::Value entry = json::Value::object();
    entry.set("seasonId", std::to_string(row.seasonId));
    entry.set("kind", row.kind);
    entry.set("teamId", std::to_string(row.teamId));
    entry.set("steamId", std::to_string(row.steamId));
    entry.set("placement", row.placement);
    entry.set("moneyCents", row.moneyCents);
    json::Value cases = json::Value::array();
    for (const std::string& name : decode_team_reward_cases(row.casesJson)) {
        cases.push_back(name);
    }
    entry.set("cases", std::move(cases));
    json::Value items = json::Value::array();
    for (const TeamRewardItem& item : decode_team_reward_items(row.itemsJson)) {
        json::Value one = json::Value::object();
        one.set("name", item.name);
        one.set("quantity", item.quantity);
        one.set("statTrak", item.statTrak);
        items.push_back(std::move(one));
    }
    entry.set("items", std::move(items));
    entry.set("itemsGranted", row.itemsGranted);
    entry.set("needsAdmin", row.needsAdmin);
    entry.set("moneyCredited", row.moneyCredited);
    entry.set("complete", row.complete());
    entry.set("error", row.error);
    entry.set("createdAt", row.createdAt);
    entry.set("completedAt", row.completedAt);
    return entry;
}

std::string ordinal(int placement)
{
    const int rem100 = placement % 100;
    const int rem10 = placement % 10;
    const char* suffix = "th";
    if (rem100 < 11 || rem100 > 13) {
        if (rem10 == 1) suffix = "st";
        else if (rem10 == 2) suffix = "nd";
        else if (rem10 == 3) suffix = "rd";
    }
    return std::to_string(placement) + suffix;
}

}  // namespace

void TeamService::set_reward_granter(std::shared_ptr<TeamRewardGranter> granter)
{
    std::lock_guard<std::mutex> lock(providerMutex_);
    rewardGranter_ = std::move(granter);
}

json::Value TeamService::reward_tiers_json_locked(const std::string& kind)
{
    std::vector<TeamRewardTier> tiers;
    repository_.list_reward_tiers(kind, tiers);
    json::Value list = json::Value::array();
    for (const TeamRewardTier& tier : tiers) {
        list.push_back(reward_tier_json(tier));
    }
    return list;
}

// ---------------------------------------------------------------------------
// rewards: both tables, as the Leaderboard's and the Major's Rewards tabs
// and the admin editor read them.
// ---------------------------------------------------------------------------

// League rewards, 8 Oct 2026 (src/team_service_rewards.cpp).
TeamHttpReply TeamService::act_rewards(const Caller& caller)
{
    json::Value result = json::Value::object();
    result.set("league", reward_tiers_json_locked(kTeamRewardKindLeague));
    result.set("major", reward_tiers_json_locked(kTeamRewardKindMajor));
    result.set("minMatches", caller.config.i("team_reward_min_matches"));
    result.set("maxPlacements", kTeamRewardMaxPlacements);
    result.set("maxCases", kTeamRewardMaxCasesPerBand);
    // 24 Nov 2026: the Major has its own, higher limit per band.
    result.set("maxMajorCases", kTeamRewardMaxMajorCasesPerBand);
    result.set("maxItems", kTeamRewardMaxItems);
    result.set("maxItemQuantity", kTeamRewardMaxItemQuantity);
    result.set("maxMoneyCents", kTeamRewardMaxMoneyCents);
    std::shared_ptr<TeamRewardGranter> granter;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        granter = rewardGranter_;
    }
    result.set("granterReady", granter != nullptr);
    // The Major prize pool (10 Oct 2026): fed by the auction house, paid out
    // by placement percentage. -1 when this host cannot read it.
    long long pool = -1;
    std::string poolError;
    if (granter && !granter->pool_balance(pool, poolError)) {
        pool = -1;
    }
    result.set("poolCents", pool);
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// admin_rewards_set: {kind, tiers: [{placement, cheap, medium, expensive,
// moneyCents, items: [{name, quantity, statTrak}]}]} -- the whole table at
// once. Placements are renumbered 1..n in the order given, so the editor's
// "remove a row" never leaves a hole.
// ---------------------------------------------------------------------------

// Staff request: change the rewards.
TeamHttpReply TeamService::act_admin_rewards_set(const Caller& caller)
{
    const std::string kind = caller.params["kind"].as_string();
    if (kind != kTeamRewardKindLeague && kind != kTeamRewardKindMajor) {
        return fail(400, "kind must be league or major.");
    }
    const json::Value& rows = caller.params["tiers"];
    if (!rows.is_array()) {
        return fail(400, "tiers must be a list.");
    }
    if (rows.size() > static_cast<std::size_t>(kTeamRewardMaxPlacements)) {
        return fail(400, "At most " + std::to_string(kTeamRewardMaxPlacements) + " placements.");
    }
    std::shared_ptr<TeamRewardGranter> granter;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        granter = rewardGranter_;
    }
    std::vector<TeamRewardTier> tiers;
    int placement = 0;
    for (const json::Value& row : rows.items()) {
        TeamRewardTier tier;
        tier.kind = kind;
        tier.placement = ++placement;
        tier.cheap = static_cast<int>(row["cheap"].as_integer(0));
        tier.medium = static_cast<int>(row["medium"].as_integer(0));
        tier.expensive = static_cast<int>(row["expensive"].as_integer(0));
        tier.moneyCents = kind == kTeamRewardKindMajor ? 0 : row["moneyCents"].as_integer(0);
        tier.poolPercent = kind == kTeamRewardKindMajor ? static_cast<int>(row["poolPercent"].as_integer(0)) : 0;
        const std::string where = ordinal(tier.placement) + " place: ";
        if (tier.poolPercent < 0 || tier.poolPercent > 100) {
            return fail(400, where + "the pool share is 0 to 100 percent.");
        }
        if (!tiers.empty() && tier.poolPercent > tiers.back().poolPercent) {
            return fail(400, where + "a lower placement cannot take a bigger share of the pool than the one above it.");
        }
        const int maxCases =
            kind == kTeamRewardKindMajor ? kTeamRewardMaxMajorCasesPerBand : kTeamRewardMaxCasesPerBand;
        for (int count : {tier.cheap, tier.medium, tier.expensive}) {
            if (count < 0 || count > maxCases) {
                return fail(400, where + "cases are 0 to " + std::to_string(maxCases) + " per band.");
            }
        }
        if (tier.moneyCents < 0 || tier.moneyCents > kTeamRewardMaxMoneyCents) {
            return fail(400, where + "money is 0 to " + std::to_string(kTeamRewardMaxMoneyCents) + " cents.");
        }
        const json::Value& items = row["items"];
        if (kind == kTeamRewardKindLeague && items.size() > 0) {
            return fail(400, "The season leaderboard pays cases and money only; items are the Major's.");
        }
        if (items.size() > static_cast<std::size_t>(kTeamRewardMaxItems)) {
            return fail(400, where + "at most " + std::to_string(kTeamRewardMaxItems) + " items.");
        }
        for (const json::Value& one : items.items()) {
            TeamRewardItem item;
            item.name = one["name"].as_string();
            item.quantity = static_cast<int>(one["quantity"].as_integer(1));
            item.statTrak = one["statTrak"].as_bool(false);
            if (item.name.empty() || item.name.size() > 128) {
                return fail(400, where + "an item needs a catalog name.");
            }
            if (item.quantity < 1 || item.quantity > kTeamRewardMaxItemQuantity) {
                return fail(400, where + "item quantity is 1 to " + std::to_string(kTeamRewardMaxItemQuantity) + ".");
            }
            // The same test the grant path applies when it pays: a name the
            // catalog does not know, or a key, is refused at save time rather
            // than at 3am on season end.
            if (!granter) {
                return fail(503, "The host cannot check item names right now (no inventory on this host).");
            }
            std::string itemError;
            if (!granter->check_item(item.name, itemError)) {
                return fail(400, where + (itemError.empty() ? "\"" + item.name + "\" is not a catalog item." : itemError));
            }
            tier.items.push_back(std::move(item));
        }
        tiers.push_back(std::move(tier));
    }
    int percentSum = 0;
    for (const TeamRewardTier& tier : tiers) {
        percentSum += tier.poolPercent;
    }
    if (percentSum > 100) {
        return fail(400, "The pool shares add up to " + std::to_string(percentSum) + "%; 100% is the most.");
    }
    std::string error;
    if (!repository_.replace_reward_tiers(kind, tiers, caller.steamId, caller.now, error)) {
        return fail(503, "The table could not be saved: " + error);
    }
    repository_.audit_admin_action(caller.steamId, "team_rewards_set", 0,
                                   "kind=" + kind + " placements=" + std::to_string(tiers.size()));
    broadcast_locked("rewards", json::Value::object());
    json::Value result = json::Value::object();
    result.set("kind", kind);
    result.set("tiers", reward_tiers_json_locked(kind));
    result.set("message", std::string(kind == kTeamRewardKindLeague ? "Leaderboard" : "Major") + " rewards saved: " +
                              std::to_string(tiers.size()) + " placement(s).");
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// The payout
// ---------------------------------------------------------------------------

// Pays `kind`'s table to every rostered member of every team in `placements`
// (team id -> placement), through the granter, with the ledger making it safe to
// call again. `summaryOut` counts paid / already / skipped / failed and carries
// the per-team lines.
bool TeamService::pay_rewards_locked(const std::string& kind, const TeamSeasonRow& season,
                                     const std::map<unsigned long long, int>& placements,
                                     const std::map<unsigned long long, int>& matchesPlayed,
                                     unsigned long long actor, long long now, json::Value& summaryOut,
                                     std::string& errorOut)
{
    errorOut.clear();
    summaryOut = json::Value::object();
    std::shared_ptr<TeamRewardGranter> granter;
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        granter = rewardGranter_;
    }
    if (!granter) {
        errorOut = "No inventory on this host to pay from.";
        return false;
    }
    std::vector<TeamRewardTier> tiers;
    if (!repository_.list_reward_tiers(kind, tiers)) {
        errorOut = "The reward table could not be read: " + repository_.last_error();
        return false;
    }
    Config config;
    load_config_locked(config);
    const long long minMatches = kind == kTeamRewardKindLeague ? config.i("team_reward_min_matches") : 0;
    // The Major's money is the prize pool, read ONCE here: every team's share
    // is a percentage of what the pool held when the payout began, so the
    // order the teams are paid in cannot change what any of them gets.
    long long poolAtStart = 0;
    if (kind == kTeamRewardKindMajor) {
        std::string poolError;
        if (!granter->pool_balance(poolAtStart, poolError)) {
            errorOut = "The prize pool could not be read: " + poolError;
            return false;
        }
    }

    int paid = 0, already = 0, skipped = 0, failed = 0, resumed = 0, held = 0;
    json::Value teamsJson = json::Value::array();
    for (const auto& placed : placements) {
        const unsigned long long teamId = placed.first;
        const int placement = placed.second;
        const TeamRewardTier* tier = nullptr;
        for (const TeamRewardTier& candidate : tiers) {
            if (candidate.placement == placement) {
                tier = &candidate;
            }
        }
        if (tier == nullptr) {
            continue;  // a placement the table does not pay
        }
        TeamRow team;
        bool found = false;
        repository_.get_team(teamId, team, found);
        json::Value teamJson = json::Value::object();
        teamJson.set("teamId", std::to_string(teamId));
        teamJson.set("name", found ? team.name : std::string("?"));
        teamJson.set("placement", placement);
        const auto playedIt = matchesPlayed.find(teamId);
        const int played = playedIt == matchesPlayed.end() ? 0 : playedIt->second;
        if (played < minMatches) {
            teamJson.set("status", "skipped");
            teamJson.set("detail", std::to_string(played) + " of " + std::to_string(minMatches) + " matches");
            teamsJson.push_back(std::move(teamJson));
            ++skipped;
            continue;
        }
        const bool nothingToPay = tier->cheap + tier->medium + tier->expensive == 0 && tier->moneyCents == 0 &&
                                  tier->poolPercent == 0 && tier->items.empty();
        if (nothingToPay) {
            teamJson.set("status", "skipped");
            teamJson.set("detail", "the placement pays nothing");
            teamsJson.push_back(std::move(teamJson));
            ++skipped;
            continue;
        }
        std::vector<TeamMemberRow> members;
        if (!repository_.list_members(teamId, members)) {
            teamJson.set("status", "failed");
            teamJson.set("detail", "roster read failed");
            teamsJson.push_back(std::move(teamJson));
            ++failed;
            continue;
        }
        // The Major: this placement's slice of the pool, split floor-equally
        // across the roster; the cent remainders stay in the pool.
        long long perMemberCents = tier->moneyCents;
        if (kind == kTeamRewardKindMajor) {
            const long long teamShare = poolAtStart * tier->poolPercent / 100;
            perMemberCents = members.empty() ? 0 : teamShare / static_cast<long long>(members.size());
        }
        int teamPaid = 0, teamAlready = 0, teamFailed = 0, teamHeld = 0;
        std::string lastError;
        for (const TeamMemberRow& member : members) {
            TeamRewardGrantRow row;
            row.seasonId = season.seasonId;
            row.kind = kind;
            row.teamId = teamId;
            row.steamId = member.steamId;
            row.placement = placement;
            row.moneyCents = perMemberCents;
            row.itemsJson = encode_team_reward_items(tier->items);
            row.createdAt = now;
            bool inserted = false;
            if (!repository_.claim_reward_grant(row, inserted)) {
                lastError = repository_.last_error();
                ++teamFailed;
                continue;
            }
            // 24 Dec 2026: given earlier in this host's run, but "given" could
            // not be saved then. Only the save is tried again.
            const std::string grantKey = kind + ":" + std::to_string(season.seasonId) + ":" +
                                         std::to_string(member.steamId);
            if (!row.itemsGranted && givenNotSaved_.count(grantKey) != 0) {
                row.itemsGranted = true;
                row.needsAdmin = false;
                row.error.clear();
                if (!repository_.update_reward_grant(row)) {
                    lastError = repository_.last_error();
                    ++teamFailed;
                    continue;
                }
                givenNotSaved_.erase(grantKey);
            }
            if (row.complete()) {
                ++teamAlready;
                continue;
            }
            // 24 Dec 2026: on the admin's list. Never paid from here until an
            // admin says what happened (admin_reward_grant_check).
            if (row.needsAdmin) {
                lastError = row.error;
                ++teamHeld;
                continue;
            }
            if (!inserted) {
                ++resumed;
            }
            // The roll, WRITTEN BEFORE IT IS PAID. A retry re-grants exactly
            // these names rather than rolling again.
            std::vector<std::string> cases = decode_team_reward_cases(row.casesJson);
            const int wanted = tier->cheap + tier->medium + tier->expensive;
            if (cases.empty() && wanted > 0 && !row.itemsGranted) {
                std::string rollError;
                if (!granter->roll_cases(tier->cheap, tier->medium, tier->expensive, cases, rollError)) {
                    // Nothing was given, and it may only be for a moment (the
                    // price sheet not read yet): tried again later.
                    row.error = "The cases could not be picked: " + rollError;
                    repository_.update_reward_grant(row);
                    lastError = row.error;
                    ++teamFailed;
                    continue;
                }
                row.casesJson = encode_team_reward_cases(cases);
                if (!repository_.update_reward_grant(row)) {
                    lastError = repository_.last_error();
                    ++teamFailed;
                    continue;
                }
            }
            if (!row.itemsGranted) {
                const std::vector<TeamRewardItem> items = decode_team_reward_items(row.itemsJson);
                if (cases.empty() && items.empty()) {
                    row.itemsGranted = true;
                } else if (row.itemsTriedAt != 0) {
                    // 24 Dec 2026: a run started giving these and stopped
                    // before it saved the answer. They may be in the
                    // inventory already: never given again by itself.
                    row.needsAdmin = true;
                    row.error = "Not sure the items were given: a payout stopped while giving them. Check the "
                                "player's inventory, then say whether they arrived.";
                    repository_.update_reward_grant(row);
                    lastError = row.error;
                    ++teamHeld;
                    continue;
                } else {
                    // Saved BEFORE giving: if the host stops in between, the
                    // next run sees it and asks an admin instead of giving again.
                    row.itemsTriedAt = now;
                    if (!repository_.update_reward_grant(row)) {
                        row.itemsTriedAt = 0;
                        lastError = repository_.last_error();
                        ++teamFailed;  // nothing given; tried again later
                        continue;
                    }
                    std::string grantError;
                    if (!granter->grant_items(member.steamId, cases, items, grantError)) {
                        // The inventory said no, so nothing was given. On the
                        // admin's list with the reason: it holds up nobody.
                        row.itemsTriedAt = 0;
                        row.needsAdmin = true;
                        row.error = "The inventory said the items could not be given (" + grantError +
                                    "). Check the player's inventory first: rarely the items arrive anyway.";
                        repository_.update_reward_grant(row);  // if this fails, the mark above asks an admin
                        lastError = row.error;
                        ++teamHeld;
                        continue;
                    }
                    row.itemsGranted = true;
                    row.error.clear();
                    if (!repository_.update_reward_grant(row)) {
                        // Given, but not saved: only the save is tried again,
                        // and never the items in this run. After a restart
                        // the mark sends it to an admin.
                        givenNotSaved_.insert(grantKey);
                        lastError = repository_.last_error();
                        ++teamFailed;
                        continue;
                    }
                }
            }
            if (!row.moneyCredited) {
                if (row.moneyCents <= 0) {
                    row.moneyCredited = true;
                } else {
                    std::string creditError;
                    const std::string note = season.name + ": " + ordinal(placement) + " place, " +
                                             (kind == kTeamRewardKindLeague ? "League" : "Major") +
                                             (found ? " (" + team.name + ")" : "");
                    // The Major's money leaves the pool first, once per
                    // member (the ledger's ref key), then lands in the wallet
                    // (its own idempotent key). A crash between the two is
                    // resumed by the flags, never paid twice.
                    if (kind == kTeamRewardKindMajor) {
                        bool poolAlready = false;
                        if (!granter->pool_add(-row.moneyCents,
                                               "team_reward_pool:" + std::to_string(season.seasonId) + ":" +
                                                   std::to_string(member.steamId),
                                               actor, note, poolAlready, creditError)) {
                            row.error = creditError;
                            repository_.update_reward_grant(row);
                            lastError = creditError;
                            ++teamFailed;
                            continue;
                        }
                    }
                    if (!granter->credit(member.steamId, row.moneyCents,
                                         team_reward_ref_key(kind, season.seasonId, member.steamId), note,
                                         creditError)) {
                        row.error = creditError;
                        repository_.update_reward_grant(row);
                        lastError = creditError;
                        ++teamFailed;
                        continue;
                    }
                    row.moneyCredited = true;
                }
            }
            row.error.clear();
            row.completedAt = now;
            if (!repository_.update_reward_grant(row)) {
                // Both halves were given (money has its own once-only keys);
                // the next run only saves this.
                lastError = repository_.last_error();
                ++teamFailed;
                continue;
            }
            ++teamPaid;
            notify_locked(member.steamId, "reward",
                          std::string(kind == kTeamRewardKindLeague ? "Season rewards" : "Major rewards"),
                          (found ? team.name + " finished " : "Your team finished ") + ordinal(placement) +
                              " in " + season.name + ". Your prize is in your inventory" +
                              (row.moneyCents > 0 ? " and wallet." : "."),
                          "{\"seasonId\":\"" + std::to_string(season.seasonId) + "\",\"kind\":\"" + kind + "\"}", now);
        }
        paid += teamPaid;
        already += teamAlready;
        failed += teamFailed;
        held += teamHeld;
        teamJson.set("status", teamFailed > 0 ? "failed" : teamHeld > 0 ? "check" : teamPaid > 0 ? "paid" : "already");
        teamJson.set("detail", std::to_string(teamPaid) + " paid, " + std::to_string(teamAlready) + " already, " +
                                   std::to_string(teamFailed) + " failed, " + std::to_string(teamHeld) +
                                   " for an admin to check" +
                                   (lastError.empty() ? std::string() : ": " + lastError));
        teamsJson.push_back(std::move(teamJson));
    }
    summaryOut.set("kind", kind);
    summaryOut.set("seasonId", std::to_string(season.seasonId));
    summaryOut.set("seasonName", season.name);
    summaryOut.set("paid", paid);
    summaryOut.set("already", already);
    summaryOut.set("resumed", resumed);
    summaryOut.set("skipped", skipped);
    summaryOut.set("failed", failed);
    summaryOut.set("held", held);
    summaryOut.set("teams", std::move(teamsJson));
    repository_.audit_admin_action(actor, "team_rewards_pay", 0,
                                   "kind=" + kind + " season=" + std::to_string(season.seasonId) + " paid=" +
                                       std::to_string(paid) + " already=" + std::to_string(already) + " skipped=" +
                                       std::to_string(skipped) + " failed=" + std::to_string(failed) +
                                       " held=" + std::to_string(held));
    return true;
}

// The season leaderboard paid: on_season_finished_locked and admin_rewards_pay.
bool TeamService::pay_league_rewards_locked(const TeamSeasonRow& season, unsigned long long actor, long long now,
                                            json::Value& summaryOut, std::string& errorOut)
{
    Config config;
    load_config_locked(config);
    std::vector<TeamSeasonPointsRow> rows;
    std::map<unsigned long long, int> ranks;
    if (!leaderboard_locked(config, season.seasonId, rows, ranks)) {
        errorOut = "The leaderboard could not be read: " + repository_.last_error();
        return false;
    }
    std::map<unsigned long long, int> placements;
    std::map<unsigned long long, int> played;
    for (const TeamSeasonPointsRow& row : rows) {
        placements[row.teamId] = ranks[row.teamId];
        played[row.teamId] = row.matchesPlayed;
    }
    return pay_rewards_locked(kTeamRewardKindLeague, season, placements, played, actor, now, summaryOut, errorOut);
}

// ---------------------------------------------------------------------------
// admin_rewards_pay: {kind, seasonId, placements?: [{teamId, placement}]}
//
// league: the finished season's leaderboard, again -- safe to repeat, the
// ledger pays only what is still unpaid. major: the placements come from the
// admin (the bracket is not here yet); each team listed is paid its row.
// ---------------------------------------------------------------------------

// Staff request: pay the rewards of a season.
TeamHttpReply TeamService::act_admin_rewards_pay(const Caller& caller)
{
    const std::string kind = caller.params["kind"].as_string_or(kTeamRewardKindLeague);
    if (kind != kTeamRewardKindLeague && kind != kTeamRewardKindMajor) {
        return fail(400, "kind must be league or major.");
    }
    const unsigned long long seasonId = reward_id_of(caller.params["seasonId"]);
    TeamSeasonRow season;
    bool found = false;
    if (seasonId == 0 || !repository_.get_season(seasonId, season, found) || !found) {
        return fail(404, "That team season does not exist.");
    }
    json::Value summary;
    std::string error;
    if (kind == kTeamRewardKindLeague) {
        if (season.status != "finished") {
            return fail(409, season.name + " has not finished; the leaderboard pays when it does.");
        }
        // 24 Dec 2026: not while its last league matches are still counted
        // (it pays itself then, at the latest 4 hours after the end).
        const auto mark = caller.config.values.find(league_close_key(season.seasonId));
        if (countingSeasons_.count(season.seasonId) != 0 ||
            (mark != caller.config.values.end() && mark->second == "counting")) {
            return fail(409, season.name + "'s last matches are still being counted; it pays itself when they are, "
                             "at the latest 4 hours after it ended.");
        }
        if (!pay_league_rewards_locked(season, caller.steamId, caller.now, summary, error)) {
            return fail(503, error);
        }
    } else {
        const json::Value& list = caller.params["placements"];
        if (!list.is_array() || list.size() == 0) {
            return fail(400, "Give the Major's placements: a list of {teamId, placement}.");
        }
        std::map<unsigned long long, int> placements;
        std::set<int> seen;
        for (const json::Value& entry : list.items()) {
            const unsigned long long teamId = reward_id_of(entry["teamId"]);
            const int placement = static_cast<int>(entry["placement"].as_integer(0));
            if (teamId == 0 || placement < 1 || placement > kTeamRewardMaxPlacements) {
                return fail(400, "Each placement needs a team and a place from 1 to " +
                                     std::to_string(kTeamRewardMaxPlacements) + ".");
            }
            if (placements.count(teamId) || !seen.insert(placement).second) {
                return fail(400, "A team or a place is listed twice.");
            }
            TeamRow team;
            bool teamFound = false;
            if (!repository_.get_team(teamId, team, teamFound) || !teamFound) {
                return fail(404, "Team " + std::to_string(teamId) + " does not exist.");
            }
            placements[teamId] = placement;
        }
        if (!pay_rewards_locked(kTeamRewardKindMajor, season, placements, {}, caller.steamId, caller.now, summary,
                                error)) {
            return fail(503, error);
        }
    }
    broadcast_locked("rewards", json::Value::object());
    json::Value result = json::Value::object();
    result.set("summary", summary);
    result.set("message", season.name + " " + (kind == kTeamRewardKindLeague ? "leaderboard" : "Major") +
                              " rewards: " + std::to_string(summary["paid"].as_integer(0)) + " paid, " +
                              std::to_string(summary["already"].as_integer(0)) + " already paid, " +
                              std::to_string(summary["skipped"].as_integer(0)) + " skipped, " +
                              std::to_string(summary["failed"].as_integer(0)) + " failed.");
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// admin_reward_grants: {seasonId, kind?} -> the ledger, with team names.
// ---------------------------------------------------------------------------

// Staff request: the list of paid rewards.
TeamHttpReply TeamService::act_admin_reward_grants(const Caller& caller)
{
    unsigned long long seasonId = reward_id_of(caller.params["seasonId"]);
    if (seasonId == 0) {
        TeamSeasonRow season;
        bool found = false;
        default_season_locked(caller.now, season, found);
        if (!found) {
            return fail(404, "No team season.");
        }
        seasonId = season.seasonId;
    }
    const std::string kind = caller.params["kind"].as_string();
    if (!kind.empty() && kind != kTeamRewardKindLeague && kind != kTeamRewardKindMajor) {
        return fail(400, "kind must be league, major or empty.");
    }
    std::vector<TeamRewardGrantRow> rows;
    if (!repository_.list_reward_grants(seasonId, kind, rows)) {
        return fail(503, "The ledger could not be read: " + repository_.last_error());
    }
    std::vector<unsigned long long> steamIds;
    std::map<unsigned long long, std::string> teamNames;
    for (const TeamRewardGrantRow& row : rows) {
        steamIds.push_back(row.steamId);
        if (!teamNames.count(row.teamId)) {
            TeamRow team;
            bool found = false;
            repository_.get_team(row.teamId, team, found);
            teamNames[row.teamId] = found ? team.name : std::string();
        }
    }
    std::map<unsigned long long, std::string> names;
    repository_.get_shown_names(steamIds, names);
    json::Value list = json::Value::array();
    for (const TeamRewardGrantRow& row : rows) {
        json::Value entry = reward_grant_json(row);
        entry.set("teamName", teamNames[row.teamId]);
        entry.set("name", names.count(row.steamId) ? names[row.steamId] : std::string());
        list.push_back(std::move(entry));
    }
    json::Value result = json::Value::object();
    result.set("seasonId", std::to_string(seasonId));
    result.set("grants", std::move(list));
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// admin_reward_grant_check: {seasonId, kind, steamId, arrived: bool}
//
// 24 Dec 2026: a prize on the admin's list. "arrived" marks its items given
// (its money, if any, is paid on the next Pay again); otherwise it is cleared
// to be given on the next Pay again. Nothing is given here.
// ---------------------------------------------------------------------------

// 24 Dec 2026: an admin answers for a prize on the list: it arrived, or give it
// again.
TeamHttpReply TeamService::act_admin_reward_grant_check(const Caller& caller)
{
    const unsigned long long seasonId = reward_id_of(caller.params["seasonId"]);
    const unsigned long long steamId = reward_id_of(caller.params["steamId"]);
    const std::string kind = caller.params["kind"].as_string();
    if (seasonId == 0 || steamId == 0 || (kind != kTeamRewardKindLeague && kind != kTeamRewardKindMajor)) {
        return fail(400, "Give seasonId, steamId and kind (league or major).");
    }
    std::vector<TeamRewardGrantRow> rows;
    if (!repository_.list_reward_grants(seasonId, kind, rows)) {
        return fail(503, "The ledger could not be read: " + repository_.last_error());
    }
    const auto row = std::find_if(rows.begin(), rows.end(),
                                  [&](const TeamRewardGrantRow& r) { return r.steamId == steamId; });
    if (row == rows.end() || !row->needsAdmin) {
        return fail(409, "That prize is not waiting for an admin.");
    }
    const bool arrived = caller.params["arrived"].as_bool(false);
    TeamRewardGrantRow changed = *row;
    changed.needsAdmin = false;
    changed.error.clear();
    if (arrived) {
        changed.itemsGranted = true;
    } else {
        changed.itemsTriedAt = 0;  // given on the next Pay again
    }
    if (!repository_.update_reward_grant(changed)) {
        return fail(503, "It could not be saved: " + repository_.last_error());
    }
    givenNotSaved_.erase(kind + ":" + std::to_string(seasonId) + ":" + std::to_string(steamId));
    repository_.audit_admin_action(caller.steamId, "team_reward_grant_check", 0,
                                   "kind=" + kind + " season=" + std::to_string(seasonId) +
                                       " steam=" + std::to_string(steamId) + (arrived ? " arrived" : " give_again"));
    json::Value result = json::Value::object();
    result.set("message", std::string(arrived ? "Marked as given. Any money is paid on the next Pay again."
                                              : "It will be given on the next Pay again."));
    return ok(std::move(result));
}

}  // namespace cs
