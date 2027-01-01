// ---------------------------------------------------------------------------
// Creator codes, and handing out what a used code pays (referral_rewards.hpp).
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

#include "csgo_project/auction_repository.hpp"

namespace cs {

// What a player sees about inviting friends.
bool InventoryManager::referral_view(ReferralView& viewOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    viewOut = ReferralView{};
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.steamId64 == 0) {
        errorOut = "Sign in to see your friend code.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        pay_due_referrals_locked(status_.steamId64);
        if (!repository_->referral_view(status_.steamId64, viewOut)) {
            errorOut = "Your friend code could not be read: " + repository_->last_error();
            return false;
        }
        return true;
    }
    std::ostringstream request;
    request << own_request_header();
    std::vector<std::string> lines;
    if (!remote_call("referral", request.str(), lines, errorOut)) {
        return false;
    }
    viewOut.code = line_value(lines, "code");
    viewOut.referredBy = decode_field(line_value(lines, "referredBy"));
    viewOut.canEnterCode = line_value(lines, "canEnter") == "1";
    viewOut.joinedCase = decode_field(line_value(lines, "joinedCase"));
    viewOut.joinedCases = std::atoi(line_value(lines, "joinedCases").c_str());
    viewOut.matchesNeeded = std::atoi(line_value(lines, "matchesNeeded").c_str());
    viewOut.rewardCases = std::atoi(line_value(lines, "rewardCases").c_str());
    if (const std::string used = line_value(lines, "creatorUsed"); !used.empty()) {
        viewOut.creatorUsed = std::atoi(used.c_str());
        viewOut.creatorRewarded = std::atoi(line_value(lines, "creatorRewarded").c_str());
    }
    for (const std::string& line : lines) {
        if (line.rfind("FRIEND\t", 0) != 0) {
            continue;
        }
        const std::vector<std::string> parts = split_tabs(line);
        if (parts.size() < 5) {
            continue;
        }
        ReferralFriend friendRow;
        friendRow.steamId = std::strtoull(parts[1].c_str(), nullptr, 10);
        friendRow.name = decode_field(parts[2]);
        friendRow.matches = std::atoi(parts[3].c_str());
        friendRow.rewarded = parts[4] == "1";
        if (parts.size() >= 6) {
            friendRow.caseName = decode_field(parts[5]);
        }
        if (parts.size() >= 8) {
            friendRow.cases = std::atoi(parts[6].c_str());
            friendRow.refused = parts[7] == "1";
        }
        viewOut.friends.push_back(friendRow);
    }
    return true;
}

// Staff: everything about inviting friends, in one place.
bool InventoryManager::referral_desk_locked(unsigned long long adminSteamId, const std::string& op,
                                            const std::string& code, unsigned long long ownerSteamId,
                                            const std::string& label, const std::string& settingsText,
                                            ReferralDesk& deskOut, std::string& errorOut)
{
    AdminPermissions perms;
    bool isAdmin = false;
    if (!repository_->get_listed_admin_permissions(adminSteamId, perms, isAdmin) || !isAdmin || !perms.manageInvites) {
        errorOut = "Admin access denied.";
        return false;
    }
    // The amounts decide how many items and how much money the host hands out,
    // so changing them needs both of those rights as well.
    deskOut.mayChange = perms.spawnItems && perms.creditWallet;
    if (op == "add" && !repository_->add_creator_code(code, ownerSteamId, label, adminSteamId, errorOut)) {
        return false;
    }
    if (op == "remove" && !repository_->remove_creator_code(code, errorOut)) {
        return false;
    }
    if (op == "add" || op == "remove") {
        repository_->audit_admin_action(adminSteamId, "creator_code_" + op, ownerSteamId, "code=" + code);
    }
    if (op == "settings") {
        if (!deskOut.mayChange) {
            errorOut = "You need the right to give items and the right to credit wallets to change the amounts.";
            return false;
        }
        referral::Settings now;
        if (!repository_->referral_settings(now) ||
            !repository_->set_referral_settings(referral::settings_from_text(settingsText, now), adminSteamId,
                                                errorOut)) {
            if (errorOut.empty()) {
                errorOut = repository_->last_error();
            }
            return false;
        }
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    if (!repository_->list_creator_codes(deskOut.codes) || !repository_->referral_settings(deskOut.settings) ||
        !repository_->referral_alerts(now - 60LL * 86400, deskOut.alerts)) {
        errorOut = "Creator code list failed: " + repository_->last_error();
        return false;
    }
    deskOut.settingsKnown = true;
    return true;
}

// Creator codes (needs the invites permission). op: "list", "add" or "remove";
// answers the list. `op` is list, add, remove or settings (then `settingsText`
// has the new amounts, see referral_rewards.hpp).
bool InventoryManager::creator_codes(const std::string& op, const std::string& code, unsigned long long ownerSteamId,
                                     const std::string& label, const std::string& settingsText,
                                     ReferralDesk& deskOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    deskOut = ReferralDesk{};
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return referral_desk_locked(status_.steamId64, op, code, ownerSteamId, label, settingsText, deskOut, errorOut);
    }
    std::ostringstream request;
    request << own_request_header() << "op=" << op << '\n' << "code=" << encode_field(code) << '\n'
            << "owner=" << ownerSteamId << '\n' << "label=" << encode_field(label) << '\n'
            << "settings=" << encode_field(settingsText) << '\n';
    std::vector<std::string> lines;
    if (!remote_call("acreator", request.str(), lines, errorOut)) {
        return false;
    }
    const std::string settings = decode_field(line_value(lines, "settings"));
    deskOut.settingsKnown = !settings.empty();
    deskOut.settings = referral::settings_from_text(settings);
    deskOut.mayChange = line_value(lines, "mayChange") == "1";
    for (const std::string& line : lines) {
        const std::vector<std::string> parts = split_tabs(line);
        if (parts.front() == "CREATOR" && parts.size() >= 8) {
            CreatorCodeRow row;
            row.code = decode_field(parts[1]);
            row.steamId = std::strtoull(parts[2].c_str(), nullptr, 10);
            row.ownerName = decode_field(parts[3]);
            row.label = decode_field(parts[4]);
            row.createdAt = std::strtoll(parts[5].c_str(), nullptr, 10);
            row.joined = std::strtoll(parts[6].c_str(), nullptr, 10);
            row.finished = std::strtoll(parts[7].c_str(), nullptr, 10);
            deskOut.codes.push_back(std::move(row));
        } else if (parts.front() == "ALERT" && parts.size() >= 10) {
            ReferralAlert alert;
            alert.id = std::strtoull(parts[1].c_str(), nullptr, 10);
            alert.kind = decode_field(parts[2]);
            alert.inviterSteamId = std::strtoull(parts[3].c_str(), nullptr, 10);
            alert.inviterName = decode_field(parts[4]);
            alert.newSteamId = std::strtoull(parts[5].c_str(), nullptr, 10);
            alert.newName = decode_field(parts[6]);
            alert.creator = parts[7] == "1";
            alert.paidCount = std::atoi(parts[8].c_str());
            alert.createdAt = std::strtoll(parts[9].c_str(), nullptr, 10);
            deskOut.alerts.push_back(std::move(alert));
        }
    }
    return true;
}

// Enter a friend's code (new accounts only). The host checks every rule.
bool InventoryManager::set_referrer(const std::string& code, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.steamId64 == 0) {
        errorOut = "Sign in first.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->set_referrer(status_.steamId64, code, errorOut);
    }
    std::ostringstream request;
    request << own_request_header() << "code=" << encode_field(code) << '\n';
    std::vector<std::string> lines;
    return remote_call("referral_set", request.str(), lines, errorOut);
}

namespace {

// item_instances.origin for a case given as the friend-code reward. Its own
// value for the same reason as 26: "where did this case come from?".
constexpr int kReferralRewardOriginCode = 27;
constexpr long long kReferralCasePoolSeconds = 60LL * 60;

}  // namespace

// What referral_rewards.hpp needs done, on the real database and inventory.
// backendMutex_ is held for as long as one of these exists.
struct InventoryManager::ReferralRewardStore final : referral::Store {
    explicit ReferralRewardStore(InventoryManager& manager) : m(manager), repo(*manager.repository_) {}

    bool due(unsigned long long steamId, std::vector<referral::Due>& out) override
    {
        return repo.due_referrals(steamId, out);
    }
    bool pc_match(const referral::Due& due, referral::PcMatch& out) override
    {
        return repo.referral_pc_match(due, out);
    }
    bool band_cases(const std::string& band, std::vector<std::string>& out) override
    {
        const long long now = static_cast<long long>(std::time(nullptr));
        // Rebuilt on time only, so an empty band is remembered for the hour too
        // instead of walking the whole catalog again on every match result.
        if (m.referralCasesAt_ == 0 || now - m.referralCasesAt_ > kReferralCasePoolSeconds) {
            if (!m.sheetPriceLookup_) {
                return false;  // early start-up: the next look tries again
            }
            std::vector<SeasonRewardBand> bands;
            if (!repo.get_season_reward_bands(bands) || bands.empty()) {
                log_error("referral", "Friend-code rewards are waiting: no season reward price bands are set.");
                return false;
            }
            m.referralCases_.clear();
            for (const auto& [name, cases] : m.build_reward_pool(bands).byBand) {
                m.referralCases_[name] = cases;
            }
            m.referralCasesAt_ = now;
        }
        const auto found = m.referralCases_.find(band);
        if (found == m.referralCases_.end() || found->second.empty()) {
            log_error("referral", "Friend-code rewards are waiting: the season rewards' " + band +
                                      " case band is empty.");
            return false;
        }
        out = found->second;
        return true;
    }
    std::size_t random_below(std::size_t count) override
    {
        return std::uniform_int_distribution<std::size_t>(0, count - 1)(rng);
    }
    std::string new_uid() override
    {
        // 128 random bits: it goes to the launcher with the item, so it must
        // say nothing about whose reward it was.
        std::random_device device;
        char text[33];
        std::snprintf(text, sizeof(text), "%08x%08x%08x%08x", device(), device(), device(), device());
        return text;
    }
    bool decide(const referral::Reward& reward, const std::string& refusedWhy, long long now, bool& firstOut) override
    {
        const bool ok = repo.decide_referral(reward, refusedWhy, now, firstOut);
        if (!ok) {
            failed(reward.newSteamId, "could not be written down");
        } else if (firstOut && !refusedWhy.empty()) {
            log_info("referral", "No reward for new player " + std::to_string(reward.newSteamId) + " and " +
                                     std::to_string(reward.inviterSteamId) + ": " + refusedWhy + ".");
        }
        return ok;
    }
    bool open_rewards(unsigned long long steamId, std::vector<referral::Reward>& out) override
    {
        return repo.open_referral_rewards(steamId, out);
    }
    bool give_cases(unsigned long long newSteamId, std::vector<referral::CaseLine>& waiting) override
    {
        const unsigned long long receiver = waiting.front().receiver;
        // Made already, by a host that stopped before it could write that down?
        if (!repo.find_referral_cases(waiting)) {
            return failed(newSteamId, "could not be looked up");
        }
        std::vector<referral::CaseLine*> making;
        std::vector<referral::CaseLine*> asMoney;
        for (referral::CaseLine& line : waiting) {
            if (line.itemId > 0) {
                line.state = referral::kGiven;
                if (!repo.mark_referral_case(newSteamId, line)) {
                    return failed(newSteamId, "could not be marked");
                }
            } else {
                (line.state == referral::kAsMoney ? asMoney : making).push_back(&line);
            }
        }
        int version = 0;
        long long held = 0;
        if (!repo.upsert_player(receiver, std::string(), version) ||
            !repo.count_main_inventory(receiver, kMainInventoryLimit + 1, held)) {
            return failed(newSteamId, "could not be counted");
        }
        // What does not fit is paid as money, like every other full inventory.
        // Which ones is written down before the first is paid.
        const std::size_t room = static_cast<std::size_t>(std::max(0LL, kMainInventoryLimit - held));
        while (making.size() > room) {
            making.back()->state = referral::kAsMoney;
            if (!repo.mark_referral_case(newSteamId, *making.back())) {
                return failed(newSteamId, "could not be marked");
            }
            asMoney.push_back(making.back());
            making.pop_back();
        }
        if (!making.empty()) {
            std::vector<InventoryItem> items;
            for (const referral::CaseLine* line : making) {
                InventoryItem item;
                if (!build(*line, item)) {
                    return failed(newSteamId, "has a case that can not be made: " + line->name);
                }
                items.push_back(std::move(item));
            }
            if (!repo.spawn_items(receiver, items, version)) {
                return failed(newSteamId, "could not be given");
            }
            for (std::size_t at = 0; at < making.size(); ++at) {
                making[at]->state = referral::kGiven;
                making[at]->itemId = items[at].dbItemId;
                if (!repo.mark_referral_case(newSteamId, *making[at])) {
                    return failed(newSteamId, "could not be marked");
                }
            }
            log_info("referral", "Gave " + std::to_string(receiver) + " " + std::to_string(making.size()) +
                                     " cases for a code (new player " + std::to_string(newSteamId) + ").");
        }
        for (const referral::CaseLine* line : asMoney) {
            InventoryItem item;
            long long cents = 0;
            if (!build(*line, item) ||
                !m.pay_for_items_that_do_not_fit_locked(receiver, {item}, "ref:" + line->uid, cents)) {
                return failed(newSteamId, "could not be paid as money");
            }
        }
        tell_launcher(receiver);
        return true;
    }
    bool pay_money(const referral::Reward& reward) override
    {
        long long balance = 0;
        bool already = false;
        std::string error;
        // The player sees this note: it never says who the new player was.
        if (!repo.credit_wallet_cents(reward.inviterSteamId, reward.creatorCents, "creator_reward",
                                      "creator:" + reward.moneyRef, 0,
                                      "Creator code: a new player finished 5 matches", balance, already, error)) {
            log_error("referral", "The creator's money for new player " + std::to_string(reward.newSteamId) +
                                      " could not be paid (it will be tried again): " + error);
            return false;
        }
        if (!repo.mark_referral_money(reward.newSteamId)) {
            return failed(reward.newSteamId, "could not be marked");
        }
        tell_launcher(reward.inviterSteamId);
        return true;
    }
    bool finish(const referral::Reward& reward, long long now) override { return repo.finish_referral(reward, now); }
    bool others_paid_in_30_days(const referral::Reward& reward, long long now, int& out) override
    {
        return repo.referral_others_paid(reward, now - 30LL * 86400, out);
    }
    bool tell_staff(const std::string& ref, const std::string& kind, const referral::Due& due, int count,
                    long long now) override
    {
        return repo.add_referral_alert(ref, kind, due, count, now);
    }
    bool to_take_back(long long now, int days, std::vector<referral::Reward>& out) override
    {
        return repo.referrals_to_take_back(now, days, out);
    }
    bool take_case(const referral::Reward& reward, const referral::CaseLine& line, int& stateOut) override
    {
        unsigned long long owner = 0;
        if (!repo.item_owner(line.itemId, owner)) {
            return false;
        }
        if (owner == kAuctionEscrowSteamId) {
            return true;  // listed and not sold: looked at again in two minutes
        }
        referral::CaseLine after = line;
        after.state = referral::kGone;
        if (owner == line.receiver) {
            int removed = 0;
            int version = 0;
            std::string error;
            if (!repo.delete_items(owner, {line.itemId}, "referral_take_back", removed, version, error)) {
                return true;  // most likely in a trade right now
            }
            after.state = removed > 0 ? referral::kTaken : referral::kGone;
        }
        if (!repo.mark_referral_case(reward.newSteamId, after)) {
            return false;
        }
        if (after.state == referral::kTaken) {
            repo.audit_admin_action(0, "referral_take_back", owner,
                                    line.name + " taken back: new player " + std::to_string(reward.newSteamId) +
                                        " was banned for cheating");
            tell_launcher(owner);
        }
        stateOut = after.state;
        return true;
    }
    bool take_back_done(unsigned long long newSteamId, long long now) override
    {
        return repo.referral_taken_back(newSteamId, now);
    }
    bool restore_after_lifted_bans() override { return repo.restore_referrals_after_lifted_bans(); }

private:
    bool failed(unsigned long long newSteamId, const std::string& what)
    {
        log_error("referral", "The friend-code reward of new player " + std::to_string(newSteamId) + " " + what +
                                  " (it will be tried again): " + repo.last_error());
        return false;
    }
    bool build(const referral::CaseLine& line, InventoryItem& out)
    {
        GrantSpec spec;
        spec.catalogName = line.name;
        spec.quantity = 1;
        std::vector<InventoryItem> items;
        std::string error;
        if (!build_grant_items(spec, items, error) || items.size() != 1) {
            log_error("referral", line.name + ": " + error);
            return false;
        }
        out = std::move(items.front());
        out.origin = kReferralRewardOriginCode;
        out.clientUid = line.uid;
        return true;
    }
    void tell_launcher(unsigned long long steamId)
    {
        if (m.eventBroadcaster_) {
            m.eventBroadcaster_("inv.update", "{\"steamId\":\"" + std::to_string(steamId) + "\"}");
        }
    }

    InventoryManager& m;
    InventoryRepository& repo;
    std::mt19937 rng{std::random_device{}()};
};

void InventoryManager::pay_due_referrals(unsigned long long steamId64)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (steamId64 != 0) {
        pay_due_referrals_locked(steamId64);
    }
}

// The same for everybody, plus taking unopened cases back after a cheating ban.
// The host calls it every two minutes, so a reward that a stopped host left half
// done, or that had to wait, is finished by itself.
void InventoryManager::referral_upkeep()
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    referral::Settings settings;
    if (status_.backendMode != BackendMode::HostDatabase || !repository_ ||
        !repository_->referral_settings(settings)) {
        return;
    }
    ReferralRewardStore store(*this);
    const long long now = static_cast<long long>(std::time(nullptr));
    referral::take_back(store, settings, now);
    referral::pay_due(store, settings, 0, now);
}

void InventoryManager::pay_due_referrals_locked(unsigned long long steamId64)
{
    referral::Settings settings;
    if (status_.backendMode != BackendMode::HostDatabase || !repository_ || steamId64 == 0 ||
        !repository_->referral_settings(settings)) {
        return;
    }
    ReferralRewardStore store(*this);
    referral::pay_due(store, settings, steamId64, static_cast<long long>(std::time(nullptr)));
}

}  // namespace cs
