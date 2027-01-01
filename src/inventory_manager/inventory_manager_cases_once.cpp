// ---------------------------------------------------------------------------
// Cases given once, even across a crash (25 Dec 2026, for the cup's Supporter
// extra cases).
//
// team_reward_grant_items gives fresh items every time it is called, so a host
// that stopped after the give but before the cup was saved would give the same
// cases again on the next try. Here every case carries a fixed uid made from
// `uidStem` and its place in the list (item_instances.client_uid is UNIQUE),
// and before giving we look whether any of them is already stored. One stored
// means all of it was done: spawn_or_pay_once_locked pays for what does not fit
// first, under a fixed key ("full:<player>:<first paid uid>"), and stores every
// item together last. A payment with no item stored can mean it stopped
// halfway, so the once version is simply called again: it pays nothing twice
// and gives the rest (review round 2, 25 Dec 2026). The look and the give are
// under the same backend lock.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

// The same cases given once, even across a crash
// (inventory_manager_cases_once.cpp, 25 Dec 2026).
bool InventoryManager::team_reward_grant_cases_once(unsigned long long steamId, const std::vector<std::string>& cases,
                                                    const std::string& uidStem, bool& alreadyOut,
                                                    std::string& errorOut)
{
    alreadyOut = false;
    errorOut.clear();
    if (steamId == 0 || uidStem.empty() || uidStem.size() > 26) {
        errorOut = "No player or no reference to grant with.";
        return false;
    }
    std::vector<InventoryItem> rows;
    for (std::size_t at = 0; at < cases.size(); ++at) {
        GrantSpec spec;
        spec.catalogName = cases[at];
        spec.quantity = 1;
        std::vector<InventoryItem> built;
        if (!build_grant_items(spec, built, errorOut) || built.size() != 1) {
            if (errorOut.empty()) errorOut = "\"" + cases[at] + "\" could not be created.";
            return false;
        }
        built.front().origin = kSeasonRewardOriginCode;
        built.front().clientUid = uidStem + "-" + std::to_string(at);
        rows.push_back(std::move(built.front()));
    }
    if (rows.empty()) {
        return true;
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        errorOut = "Only the database host can pay team rewards.";
        return false;
    }
    for (const InventoryItem& item : rows) {
        bool there = false;
        if (!repository_->client_uid_exists(item.clientUid, there)) {
            errorOut = repository_->last_error();
            if (errorOut.empty()) errorOut = "The inventory could not be read.";
            return false;
        }
        if (there) {
            alreadyOut = true;
            return true;
        }
    }
    int version = 0;
    if (!repository_->upsert_player(steamId, std::string(), version)) {
        errorOut = repository_->last_error();
        return false;
    }
    if (!spawn_or_pay_once_locked(steamId, rows, version, nullptr)) {
        errorOut = repository_->last_error();
        if (errorOut.empty()) errorOut = "The cases could not be saved.";
        return false;
    }
    if (eventBroadcaster_) {
        eventBroadcaster_("inv.update", "{\"steamId\":\"" + std::to_string(steamId) + "\"}");
    }
    return true;
}

}  // namespace cs
