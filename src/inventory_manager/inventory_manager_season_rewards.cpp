// ---------------------------------------------------------------------------
// End of season rewards: the ladder, the pool, paying them out.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

namespace {

bool parse_run_line(const std::string& line, SeasonRewardRun& runOut)
{
    const std::vector<std::string> parts = split_tabs(line);
    if (parts.size() < 10) {
        return false;
    }
    runOut.seasonNumber = std::atoi(parts[1].c_str());
    runOut.startedAt = static_cast<std::time_t>(std::strtoll(parts[2].c_str(), nullptr, 10));
    runOut.finishedAt = static_cast<std::time_t>(std::strtoll(parts[3].c_str(), nullptr, 10));
    runOut.playerCount = std::atoi(parts[4].c_str());
    runOut.grantedCount = std::atoi(parts[5].c_str());
    runOut.failedCount = std::atoi(parts[6].c_str());
    runOut.skippedCount = std::atoi(parts[7].c_str());
    runOut.runBy = std::strtoull(parts[8].c_str(), nullptr, 10);
    runOut.error = decode_field(parts[9]);
    return true;
}

/**
 * SeasonRewardStore over a live InventoryRepository.
 *
 * LOCKS PER CALL, not for the run. The repository is one database connection
 * shared with every other request this host serves, and a payout for four
 * hundred players holding that connection for its whole duration would stall
 * every launcher on the backend. Holding it per operation is safe because the
 * run is built to be interrupted: the ledger row is the state, and any step
 * can be repeated.
 */
class RepositoryRewardStore : public SeasonRewardStore {
public:
    // `spawn` gives items the way every server-side grant does (6 Dec 2026):
    // InventoryManager::spawn_or_pay_locked, which pays for what does not fit
    // in a full inventory. Called with `mutex` held.
    using SpawnFn = std::function<bool(unsigned long long, std::vector<InventoryItem>&, int&)>;
    RepositoryRewardStore(InventoryRepository& repository, std::mutex& mutex,
                          const InventoryManager::EventBroadcaster& broadcaster, SpawnFn spawn)
        : repository_(repository), mutex_(mutex), broadcaster_(broadcaster), spawn_(std::move(spawn))
    {
    }

    bool load_tiers(std::vector<SeasonRewardTier>& tiersOut, std::string& errorOut) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!repository_.get_season_reward_tiers(tiersOut)) {
            errorOut = repository_.last_error();
            return false;
        }
        return true;
    }

    bool load_bands(std::vector<SeasonRewardBand>& bandsOut, std::string& errorOut) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!repository_.get_season_reward_bands(bandsOut)) {
            errorOut = repository_.last_error();
            return false;
        }
        return true;
    }

    bool load_participants(std::time_t startsAt, std::time_t endsAt,
                           std::vector<SeasonParticipant>& playersOut,
                           std::string& errorOut) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!repository_.get_season_participants(startsAt, endsAt, playersOut)) {
            errorOut = repository_.last_error();
            return false;
        }
        // The tier is stamped HERE, once, from the ladder the rest of the
        // launcher uses. Doing it at the boundary rather than inside the
        // engine keeps rank_tier_for_rating in one place -- there is no second
        // ladder in this feature, in C++ or in TypeScript.
        for (SeasonParticipant& player : playersOut) {
            player.tierName = rank_tier_for_rating(player.rating);
        }
        return true;
    }

    bool claim_run(int seasonNumber, unsigned long long actor, std::time_t now,
                   std::time_t staleAfter, SeasonRewardRun& runOut, bool& ownedOut,
                   std::string& errorOut) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return repository_.claim_season_reward_run(seasonNumber, actor, now, staleAfter, runOut,
                                                   ownedOut, errorOut);
    }

    bool finish_run(const SeasonRewardRun& run, std::string& errorOut) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return repository_.finish_season_reward_run(run, errorOut);
    }

    bool claim_grant(SeasonRewardGrant& rowInOut, bool& insertedOut, std::string& errorOut) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return repository_.claim_season_reward_grant(rowInOut, insertedOut, errorOut);
    }

    bool update_grant(const SeasonRewardGrant& row, std::string& errorOut) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return repository_.update_season_reward_grant(row, errorOut);
    }

    bool load_grants(int seasonNumber, std::vector<SeasonRewardGrant>& rowsOut,
                     std::string& errorOut) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!repository_.list_season_reward_grants(seasonNumber, rowsOut)) {
            errorOut = repository_.last_error();
            return false;
        }
        return true;
    }

    bool load_runs(int limit, std::vector<SeasonRewardRun>& runsOut, std::string& errorOut) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!repository_.list_season_reward_runs(limit, runsOut)) {
            errorOut = repository_.last_error();
            return false;
        }
        return true;
    }

    bool grant_cases(unsigned long long steamId, const std::vector<std::string>& names,
                     std::string& errorOut) override
    {
        errorOut.clear();
        if (names.empty()) {
            return true;
        }
        // Built through the SAME builder the shop and the admin panel use, so
        // a rewarded case is byte-for-byte the row a purchased one is. The
        // build happens outside the lock: it is pure catalog work and it is
        // the slowest part of a payout.
        std::vector<InventoryItem> items;
        items.reserve(names.size());
        for (const std::string& name : names) {
            GrantSpec spec;
            spec.catalogName = name;
            spec.quantity = 1;
            std::vector<InventoryItem> built;
            if (!build_grant_items(spec, built, errorOut) || built.empty()) {
                if (errorOut.empty()) {
                    errorOut = "\"" + name + "\" could not be created.";
                }
                return false;
            }
            for (InventoryItem& item : built) {
                item.origin = kSeasonRewardOriginCode;
                items.push_back(std::move(item));
            }
        }

        std::lock_guard<std::mutex> lock(mutex_);
        int version = 0;
        if (!repository_.upsert_player(steamId, std::string(), version)) {
            errorOut = repository_.last_error();
            return false;
        }
        if (!(spawn_ ? spawn_(steamId, items, version) : repository_.spawn_items(steamId, items, version))) {
            errorOut = repository_.last_error();
            return false;
        }
        // The same push every other server-side grant makes. Nothing new is
        // needed for a reward to show up in a running game: the inventory.txt
        // mtime poll picks it up within a couple of seconds, and the launcher's
        // own version poll is the fallback.
        if (broadcaster_) {
            broadcaster_("inv.update", "{\"steamId\":\"" + std::to_string(steamId) + "\"}");
        }
        return true;
    }

    bool credit_wallet(unsigned long long steamId, long long cents, const std::string& reason,
                       const std::string& refKey, unsigned long long actor,
                       const std::string& note, long long& balanceAfterOut,
                       bool& alreadyAppliedOut, std::string& errorOut) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return repository_.credit_wallet_cents(steamId, cents, reason, refKey, actor, note,
                                               balanceAfterOut, alreadyAppliedOut, errorOut);
    }

    bool reset_ratings(const std::vector<SeasonRatingReset>& resets,
                       std::string& errorOut) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return repository_.reset_season_ratings(resets, errorOut);
    }

    bool load_rated_players(std::vector<SeasonRatingReset>& playersOut,
                            std::string& errorOut) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!repository_.list_rated_players(playersOut)) {
            errorOut = repository_.last_error();
            return false;
        }
        return true;
    }

private:
    InventoryRepository& repository_;
    std::mutex& mutex_;
    const InventoryManager::EventBroadcaster& broadcaster_;
    SpawnFn spawn_;
};

}  // namespace

void InventoryManager::set_price_sheet_lookup(SheetPriceLookup lookup)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    sheetPriceLookup_ = std::move(lookup);
}

void InventoryManager::set_item_price_lookup(ItemPriceLookup lookup)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    itemPriceLookup_ = std::move(lookup);
    // A feed built before the sheet arrived is not worth keeping.
    bigDropsHostCachedAt_ = 0;
}

SeasonRewardPool InventoryManager::build_reward_pool(
    const std::vector<SeasonRewardBand>& bands) const
{
    // Every CS:GO-era weapon case the catalog holds. NOT every container: the
    // reward table's three columns say cases, and a souvenir package or an
    // autograph capsule is not one however similar its collection field
    // looks. And not a CS2 case (5 Oct 2026): Kilowatt, Gallery and Fever
    // are above kLastCsgoDefIndex and stay out of the pool.
    std::vector<std::string> candidates;
    candidates.reserve(256);
    for (const ItemCatalogEntry& entry : ITEM_CATALOG) {
        if (entry.collection == std::string_view("Cases") && is_weapon_case_name(entry.name) &&
            is_csgo_era_container(entry.defIndex)) {
            candidates.emplace_back(entry.name);
        }
    }

    // A copy of the callback, taken under no lock on purpose: this runs on the
    // rollover worker and the caller has already ensured it is installed.
    const SheetPriceLookup& lookup = sheetPriceLookup_;
    return build_case_pool(
        candidates, bands,
        [&lookup](const std::string& name) -> long long { return lookup ? lookup(name) : 0; },
        [](const std::string& name) -> bool {
            // The shop's own rule, applied to a pool instead of a shelf: never
            // promise something the grant path cannot then create. The built
            // rows are thrown away -- this is the check, not the grant.
            GrantSpec preview;
            preview.catalogName = name;
            preview.quantity = 1;
            std::vector<InventoryItem> previewItems;
            std::string previewError;
            return build_grant_items(preview, previewItems, previewError) && !previewItems.empty();
        });
}

void InventoryManager::maybe_start_season_rollover_locked()
{
    // Host only. A remote launcher noticing the boundary has already told the
    // host by asking it for the shop, and the host's own copy of this check
    // runs inside that request -- so the observation still travels, and the
    // work still happens exactly once, on the machine that owns the database.
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        return;
    }
    if (!sheetPriceLookup_) {
        return;  // not wired yet (early startup); the next observation retries
    }

    // 4 Dec 2026: this used to compare the newest season stored in
    // shop_seasons with the live one, and only paid when the live season was
    // newer. But the admin shop editor stores NEXT season's row ahead of time
    // (resolve_next_season_locked, so the next rotation can be stocked), so by
    // the time a season ended the newest stored row already WAS the live one,
    // and the check decided there was nothing to close. Season 11 ended with
    // no payout and no rank reset because of that.
    //
    // Now it asks the plain question instead: has the season before the live
    // one ended, and has it been paid? The run row answers the second half,
    // and run_season_rewards is safe to repeat, so asking every time costs a
    // single small query.
    const std::time_t now = std::time(nullptr);

    // At most one look a minute. Every shop request lands here, and once a
    // season is paid the answer stays "nothing to do" for a month.
    static std::atomic<long long> lastLook{0};
    const long long previousLook = lastLook.load();
    if (now - previousLook < 60) {
        return;
    }
    lastLook = now;

    // The RESOLVED season, not the calendar's: a season an admin extended has
    // not ended, and kicking a payout for the one before it because the first
    // Friday came round would pay everybody a fortnight early.
    SeasonRow live;
    if (!resolve_current_season_locked(now, live)) {
        return;
    }
    const int ended = live.seasonNumber - 1;
    if (ended <= 0) {
        return;
    }
    // Only a season this backend actually ran (it has a stored row). A fresh
    // backend has no history to pay for.
    SeasonRow endedRow;
    bool endedFound = false;
    if (!repository_->get_season(ended, endedRow, endedFound) || !endedFound) {
        return;
    }
    // Belt and braces: never for a season whose stored window is still open.
    if (endedRow.endsAt > now) {
        return;
    }
    // Already paid and reset: nothing to do. A run row that exists but never
    // finished (a crash, or a reset that failed) is retried; the run itself
    // takes over stale runs and skips everybody already paid.
    bool runExists = false;
    bool runFinished = false;
    if (!repository_->get_season_reward_run_state(ended, runExists, runFinished) || runFinished) {
        return;
    }
    static_cast<void>(start_season_rollover(ended, 0));
}

// Starts paying the season's rewards, once.
bool InventoryManager::start_season_rollover(int seasonNumber, unsigned long long actor)
{
    if (seasonNumber <= 0) {
        return false;
    }
    // One worker at a time. This is manners rather than correctness -- the
    // ledger makes concurrent runs harmless -- but every launcher on the
    // backend observes the same boundary within seconds of every other, and a
    // hundred threads all losing the same INSERT IGNORE is a lot of traffic to
    // prove a point that one thread proves.
    if (rolloverRunning_.exchange(true)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(rolloverMutex_);
    if (rolloverThread_.joinable()) {
        // The previous worker has already cleared the flag, so this joins a
        // thread that is finishing rather than one that is working -- and it
        // holds no lock by then, which is what makes joining from here safe.
        rolloverThread_.join();
    }
    rolloverThread_ = std::thread([this, seasonNumber, actor] {
        SeasonRewardOutcome outcome;
        std::string error;
        // Actor 0 is the automatic rollover: nobody pressed anything. An
        // admin-forced run stamps their own id, which is how the panel tells
        // "we paid this automatically" from "somebody retried it".
        //
        // Nothing is reported from here. The run row IS the report, and it is
        // written whether this succeeds, fails or is taken over -- so there is
        // nowhere for this return value to usefully go.
        // A throw here would be std::terminate for the host AND would leave
        // rolloverRunning_ set, refusing every later rollover until restart.
        try {
            static_cast<void>(run_season_rewards_for(seasonNumber, actor, outcome, error));
        } catch (const std::exception& exception) {
            log_error("host", std::string("Season reward run stopped: ") + exception.what());
        } catch (...) {
            log_error("host", "Season reward run stopped: non-standard exception");
        }
        rolloverRunning_ = false;
    });
    return true;
}

// The run itself, host-side.
bool InventoryManager::run_season_rewards_for(int seasonNumber, unsigned long long actor,
                                              SeasonRewardOutcome& outcomeOut,
                                              std::string& errorOut)
{
    outcomeOut = SeasonRewardOutcome{};
    errorOut.clear();

    // Read what the run needs under a SHORT lock and then let go. Everything
    // after this point takes the lock per operation, through the adapter.
    InventoryRepository* repository = nullptr;
    SeasonRewardPool pool;
    // The window the payout counts matches over. STORED FIRST: a season an
    // admin moved was played over the window they set, and deriving it from
    // the calendar here would pay out against a fortnight nobody played.
    std::time_t startsAt = 0;
    std::time_t endsAt = 0;
    {
        std::lock_guard<std::mutex> lock(backendMutex_);
        if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
            errorOut = "Only the database host can pay season rewards.";
            return false;
        }
        if (!sheetPriceLookup_) {
            errorOut = "The price sheet is not loaded, so cases cannot be banded.";
            return false;
        }
        repository = repository_.get();
        std::vector<SeasonRewardBand> bands;
        if (!repository->get_season_reward_bands(bands)) {
            errorOut = repository->last_error();
            return false;
        }
        if (bands.empty()) {
            errorOut = "No price bands are configured.";
            return false;
        }
        // Built inside the lock because it walks the catalog and calls the
        // price lookup; both are read-only, but the lookup is owned by this
        // object and may be replaced by set_price_sheet_lookup.
        pool = build_reward_pool(bands);

        SeasonRow stored;
        bool found = false;
        if (repository->get_season(seasonNumber, stored, found) && found) {
            startsAt = stored.startsAt;
            endsAt = stored.endsAt;
        } else {
            // Never recorded -- a season that predates the table, or one being
            // paid on a backend that has only just come up. The calendar is
            // the right answer there, and it is the only one available.
            const SeasonWindow derived = season_window_for_number(seasonNumber);
            startsAt = derived.startsAt;
            endsAt = derived.endsAt;
        }
        if (endsAt <= startsAt) {
            errorOut = "Season " + std::to_string(seasonNumber) + " has no window to pay over.";
            return false;
        }
        // Belt and braces behind the two entry points above: nothing is
        // written -- no run row, no grants -- for a season whose window is
        // still open, whoever asked.
        if (endsAt > std::time(nullptr)) {
            errorOut = season_name(seasonNumber) + " has not ended yet.";
            return false;
        }
    }

    RepositoryRewardStore store(*repository, backendMutex_, eventBroadcaster_,
                                [this](unsigned long long steamId, std::vector<InventoryItem>& items, int& version) {
                                    return spawn_or_pay_locked(steamId, items, version);
                                });
    // Seeded from random_device, and DELIBERATELY NOT the wear RNG: the wear
    // of a granted case is not a decision anybody makes, and sharing a
    // generator between "which case" and "how scratched" would make one
    // reproducible from the other.
    std::mt19937 rng{std::random_device{}()};
    outcomeOut = run_season_rewards(store, seasonNumber, startsAt, endsAt, pool, actor,
                                    std::time(nullptr), rng);
    if (!outcomeOut.started && outcomeOut.message.empty()) {
        errorOut = "The reward run could not be started.";
        return false;
    }
    return true;
}

// --- the reads and writes the bridge calls --------------------------------

// The reward table as a PLAYER reads it.
bool InventoryManager::season_rewards_table(std::vector<SeasonRewardTier>& tiersOut,
                                            std::vector<SeasonRewardBand>& bandsOut,
                                            int& seasonGamesOut, std::string& errorOut)
{
    errorOut.clear();
    tiersOut.clear();
    bandsOut.clear();
    seasonGamesOut = -1;
    const auto parse = [&](const std::vector<std::string>& lines) {
        for (const auto& line : lines) {
            if (line.rfind("STIER\t", 0) == 0) {
                SeasonRewardTier tier;
                if (parse_tier_line(line, tier)) {
                    tiersOut.push_back(std::move(tier));
                }
            } else if (line.rfind("SBAND\t", 0) == 0) {
                SeasonRewardBand band;
                if (parse_band_line(line, band)) {
                    bandsOut.push_back(std::move(band));
                }
            } else if (line.rfind("SGAMES\t", 0) == 0) {
                // Absent from hosts older than the 25-game rule; stays -1 then.
                seasonGamesOut = std::atoi(line.c_str() + 7);
            }
        }
    };
    {
        std::vector<std::string> fastLines;
        switch (remote_read("srtable", std::string(), fastLines, errorOut)) {
        case 1:
            parse(fastLines);
            return true;
        case 0:
            return false;
        default:
            break;
        }
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->get_season_reward_tiers(tiersOut) ||
            !repository_->get_season_reward_bands(bandsOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        // The player's games this season. A failure here only hides the
        // progress line; the table itself is still worth showing.
        SeasonRow season;
        int games = 0;
        if (resolve_current_season_locked(std::time(nullptr), season) &&
            repository_->count_season_games(status_.steamId64, season.startsAt, season.endsAt,
                                            games)) {
            seasonGamesOut = games;
        }
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("srtable", own_request_header(), lines, errorOut)) {
        return false;
    }
    parse(lines);
    return true;
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::season_rewards_admin_state(std::vector<SeasonRewardTier>& tiersOut,
                                                  std::vector<SeasonRewardBand>& bandsOut,
                                                  SeasonRewardPool& poolOut,
                                                  std::vector<SeasonRewardRun>& runsOut,
                                                  std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    tiersOut.clear();
    bandsOut.clear();
    runsOut.clear();
    poolOut = SeasonRewardPool{};
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) || !isAdmin ||
            !perms.creditWallet) {
            errorOut = "Admin access denied.";
            return false;
        }
        if (!repository_->get_season_reward_tiers(tiersOut) ||
            !repository_->get_season_reward_bands(bandsOut) ||
            !repository_->list_season_reward_runs(24, runsOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        // The pool is computed, never stored. That is the point of showing it:
        // a band that would come up empty is something to find out before the
        // season ends, and a number written down last month would not know.
        poolOut = build_reward_pool(bandsOut);
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("sradmin", own_request_header(), lines, errorOut)) {
        return false;
    }
    for (const auto& line : lines) {
        if (line.rfind("STIER\t", 0) == 0) {
            SeasonRewardTier tier;
            if (parse_tier_line(line, tier)) {
                tiersOut.push_back(std::move(tier));
            }
        } else if (line.rfind("SBAND\t", 0) == 0) {
            SeasonRewardBand band;
            if (parse_band_line(line, band)) {
                bandsOut.push_back(std::move(band));
            }
        } else if (line.rfind("SRUN\t", 0) == 0) {
            SeasonRewardRun run;
            if (parse_run_line(line, run)) {
                runsOut.push_back(std::move(run));
            }
        } else if (line.rfind("SPOOL\t", 0) == 0) {
            const std::vector<std::string> parts = split_tabs(line);
            if (parts.size() >= 3) {
                // The names alone, sized to the count: this side only ever
                // asks the pool how BIG a band is, and shipping four hundred
                // catalog names to draw one number would be silly.
                poolOut.byBand[decode_field(parts[1])] =
                    std::vector<std::string>(static_cast<std::size_t>(std::strtoull(
                                                 parts[2].c_str(), nullptr, 10)),
                                             std::string());
            }
        } else if (line.rfind("SPOOLX\t", 0) == 0) {
            const std::vector<std::string> parts = split_tabs(line);
            if (parts.size() >= 4) {
                poolOut.unpriced = std::atoi(parts[1].c_str());
                poolOut.unbanded = std::atoi(parts[2].c_str());
                poolOut.rejected = std::atoi(parts[3].c_str());
            }
        }
    }
    return true;
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::season_rewards_set_tier(const SeasonRewardTier& tier, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (!validate_reward_tier(tier, errorOut)) {
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) || !isAdmin ||
            !perms.creditWallet || !perms.spawnItems) {
            errorOut = "Admin access denied.";
            return false;
        }
        std::vector<SeasonRewardTier> before;
        repository_->get_season_reward_tiers(before);
        const SeasonRewardTier* previous = find_reward_tier(before, tier.tier);
        if (!repository_->set_season_reward_tier(tier, status_.steamId64, errorOut)) {
            return false;
        }
        // Before AND after in the audit line. "C1 now pays 500" is half a
        // record; what somebody investigating an economy wants is what it paid
        // yesterday, and the row that changed it.
        std::ostringstream detail;
        detail << tier.tier << ": ";
        if (previous != nullptr) {
            detail << previous->expensive << '/' << previous->medium << '/' << previous->cheap
                   << " @" << previous->moneyCents << "c -> ";
        }
        detail << tier.expensive << '/' << tier.medium << '/' << tier.cheap << " @"
               << tier.moneyCents << 'c';
        repository_->audit_admin_action(status_.steamId64, "season_reward_tier", 0, detail.str());
        return true;
    }
    std::ostringstream request;
    request << own_request_header();
    append_tier_line(request, "STIER", tier);
    std::vector<std::string> lines;
    return remote_call("srtier", request.str(), lines, errorOut);
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::season_rewards_set_bands(const std::vector<SeasonRewardBand>& bands,
                                                std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (!validate_reward_bands(bands, errorOut)) {
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) || !isAdmin ||
            !perms.creditWallet || !perms.spawnItems) {
            errorOut = "Admin access denied.";
            return false;
        }
        if (!repository_->set_season_reward_bands(bands, status_.steamId64, errorOut)) {
            return false;
        }
        std::ostringstream detail;
        for (const SeasonRewardBand& band : bands) {
            detail << band.band << '=' << band.minCents << '-' << band.maxCents << ' ';
        }
        repository_->audit_admin_action(status_.steamId64, "season_reward_bands", 0, detail.str());
        return true;
    }
    std::ostringstream request;
    request << own_request_header();
    for (const SeasonRewardBand& band : bands) {
        append_band_line(request, "SBAND", band);
    }
    std::vector<std::string> lines;
    return remote_call("srbands", request.str(), lines, errorOut);
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::season_rewards_run(int seasonNumber, std::string& messageOut,
                                          std::string& errorOut)
{
    messageOut.clear();
    errorOut.clear();
    if (seasonNumber <= 0) {
        errorOut = "That is not a season.";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(backendMutex_);
        if (!ready()) {
            errorOut = "Community backend is not connected.";
            return false;
        }
        if (status_.backendMode == BackendMode::HostDatabase) {
            AdminPermissions perms;
            bool isAdmin = false;
            if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) ||
                !isAdmin || !perms.creditWallet || !perms.spawnItems) {
                errorOut = "Admin access denied.";
                return false;
            }
            // Refused while the season is still running -- see the srrun
            // handler for what accepting it did.
            std::string openReason;
            if (season_still_open_locked(seasonNumber, openReason)) {
                errorOut = openReason;
                return false;
            }
            const unsigned long long actor = status_.steamId64;
            repository_->audit_admin_action(actor, "season_reward_run", 0,
                                            "season=" + std::to_string(seasonNumber));
            // Started inside the lock, which is safe: starting a worker does
            // not wait for it, and the worker's first act is to queue for this
            // same lock behind us.
            messageOut = start_season_rollover(seasonNumber, actor)
                ? ("Season " + std::to_string(seasonNumber) +
                   " rewards started. Refresh to see the result.")
                : "A reward run is already in progress.";
            return true;
        }
    }

    std::ostringstream request;
    std::vector<std::string> lines;
    {
        std::lock_guard<std::mutex> lock(backendMutex_);
        request << own_request_header() << "season=" << seasonNumber << '\n';
        if (!remote_call("srrun", request.str(), lines, errorOut)) {
            return false;
        }
    }
    messageOut = decode_field(line_value(lines, "message"));
    if (messageOut.empty()) {
        messageOut = "Season " + std::to_string(seasonNumber) + " rewards started.";
    }
    return true;
}

}  // namespace cs
