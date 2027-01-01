// ---------------------------------------------------------------------------
// Keeping a player's inventory and the host's copy the same: loading, saving what changed, polling
// for changes.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

#include "csgo_project/launcher_activity.hpp"
#include "csgo_project/steam_proof.hpp"

namespace cs {

namespace {

AdminPermissions admin_perms_from_csv(const std::string& csv)
{
    // WHOLE TOKENS, not substrings.
    //
    // The original asked `csv.find("ban")`, which is right only for as long as
    // no flag name ever contains another -- a property nobody is checking and
    // which the next flag added here could quietly break. Splitting on the
    // commas the encoder writes costs a few lines and cannot go wrong that way.
    //
    // An unknown token is IGNORED rather than refused: a host newer than this
    // launcher may name a capability this build has never heard of, and the
    // correct response to that is to not have it, not to lose the four that
    // are understood.
    const auto has = [&csv](std::string_view flag) {
        std::size_t start = 0;
        while (start <= csv.size()) {
            const std::size_t comma = csv.find(',', start);
            const std::size_t end = comma == std::string::npos ? csv.size() : comma;
            if (std::string_view(csv).substr(start, end - start) == flag) {
                return true;
            }
            if (comma == std::string::npos) {
                break;
            }
            start = comma + 1;
        }
        return false;
    };

    AdminPermissions perms;
    perms.spawnItems = has("spawn");
    perms.banPlayers = has("ban");
    perms.manageInvites = has("invite");
    perms.moderateReports = has("moderate");
    perms.creditWallet = has("wallet");
    return perms;
}

}  // namespace

// Loads the authoritative inventory (+ default equips + the wallet, in US cents)
// from the active backend. walletBalanceCentsOut is -1 when unknown, which is
// NOT the same as a zero balance.
bool InventoryManager::load_player_inventory(std::vector<InventoryItem>& itemsOut,
                                             std::vector<DefaultEquip>& defaultEquipsOut,
                                             long long& walletBalanceCentsOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    itemsOut.clear();
    defaultEquipsOut.clear();
    walletBalanceCentsOut = -1;
    lastLoadError_.clear();

    if (!ready()) {
        return false;
    }

    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->load_inventory(status_.steamId64, itemsOut, defaultEquipsOut)) {
            lastLoadError_ = repository_->last_error();
            return false;
        }
        repository_->get_wallet_balance_cents(status_.steamId64, walletBalanceCentsOut);
        repository_->get_inventory_version(status_.steamId64, status_.inventoryVersion);
        repository_->touch_player_last_seen(status_.steamId64);
        refresh_own_admin_flags_locked();
        lastSyncFingerprint_ = fingerprint(itemsOut, defaultEquipsOut, walletBalanceCentsOut);
        adopt_own_voucher_locked(itemsOut);
        return true;
    }

    // Remote: the load call also creates/refreshes the player row server-side.
    // A pending invitation code rides along for first-time signups; the
    // service validates and consumes it (players are never trusted to decide
    // their own signup eligibility client-side).
    std::ostringstream request;
    request << own_request_header();
    if (!pendingInviteCode_.empty()) {
        request << "invite=" << encode_field(pendingInviteCode_) << '\n';
    }
    // 22 Dec 2026: the proof that this Steam account is ours, when the player
    // has just signed in through Steam or staff said yes to our request.
    request << "install=" << encode_field(LauncherActivity::get().install_id()) << '\n';
#if defined(CS_VERSION)
    request << "version=" << CS_VERSION << '\n';
#endif
    std::string claimCode;
    std::string claimVerifier;
    const bool withProof = SteamProofJob::instance().proof_for(status_.steamId64, claimCode, claimVerifier);
    if (withProof) {
        request << "claimcode=" << claimCode << '\n' << "claimverifier=" << claimVerifier << '\n';
    }
    {
        const std::string claimKey = claim_key_for(status_.steamId64, false);
        if (!claimKey.empty()) {
            request << "claimkey=" << claimKey << '\n';
        }
    }
    std::vector<std::string> lines;
    std::string error;
    if (!remote_call("load", request.str(), lines, error)) {
        if (withProof && error.rfind("steam_proof_bad|", 0) == 0) {
            SteamProofJob::instance().forget();
        }
        // An older host says to open a ticket and nothing about Steam.
        if (error.rfind("steam_proof_", 0) == 0) {
            hostTakesSteamProof_.store(true);
        } else if (error.rfind("identity_mismatch|", 0) == 0) {
            hostTakesSteamProof_.store(error.find("through Steam") != std::string::npos);
        }
        lastLoadError_ = error;
        status_.message = "Inventory service load failed: " + error;
        return false;
    }
    pendingInviteCode_.clear();
    // First login: the service issues this launcher's identity token for the
    // Steam id; store it so future requests (from any session) can prove
    // ownership.
    const std::string issuedToken = line_value(lines, "ptoken");
    if (!issuedToken.empty()) {
        store_identity_token(status_.steamId64, issuedToken);
        SteamProofJob::instance().forget();
        forget_claim_key(status_.steamId64);
    } else if (withProof) {
        SteamProofJob::instance().forget();  // it was sent, and did not count
    }
    if (issuedToken.empty() && line_value(lines, "adminproof") != "1") {
        forget_claim_key(status_.steamId64);  // signed in: nothing is being waited for
    }
    // M24: the version is recorded only once the load is ACCEPTED (below the
    // count check). Recording it here made a rejected load look current, and
    // the version poll never asked again.
    const int loadedVersion = std::atoi(line_value(lines, "version").c_str());
    // A load older than the version this launcher already adopted from a mint
    // answer is a stale snapshot: adopting it would drop the row the mint just
    // created (and tombstone its key). Refuse it; the poll asks again.
    if (loadedVersion > 0 && status_.inventoryVersion > loadedVersion) {
        status_.message = "Inventory load ignored: the host answered version " + std::to_string(loadedVersion) +
                          " but this launcher has already adopted version " +
                          std::to_string(status_.inventoryVersion);
        log_warn("invsvc", status_.message);
        itemsOut.clear();
        defaultEquipsOut.clear();
        return false;
    }
    // The wallet, in US cents.
    //
    // A NEW key rather than the old "credits=" one, deliberately. The two
    // carry different units, and a launcher that read a credit balance as a
    // cent balance -- or the reverse -- would be silently wrong about money
    // rather than loudly broken. An absent key leaves the out-parameter at
    // -1 ("unknown"), which every caller already handles, so a client and a
    // host on opposite sides of this change disagree about nothing: they
    // simply do not exchange a balance until both are updated.
    const std::string balanceText = line_value(lines, "balanceCents");
    if (!balanceText.empty()) {
        walletBalanceCentsOut = std::strtoll(balanceText.c_str(), nullptr, 10);
    }
    // The name the host shows this player as: their chosen name when they
    // have one, absent otherwise (an older host never sends it). Adopted
    // here so the header, the profile and the matchmaking host all use the
    // same name from the first page drawn.
    //
    // NEVER TAKEN AWAY BY SILENCE (10 Oct 2026). This used to set "no chosen
    // name" whenever the line was missing. But the host also leaves the line
    // out when it could not read the name (a database hiccup on that one
    // query), and every later load -- the ten-second version poll, the ban
    // check -- ran through here. One bad answer and a player who HAD a name
    // was told "Set a username on your profile before searching for a match"
    // and shown their Steam name until they restarted. Names are locked once
    // chosen (27 Sep 2026): the only way to lose one is a paid Name Change,
    // which answers with the new name itself. So a load can add a name or
    // change it, and a load with no name line leaves a known name alone.
    {
        const std::string shown = decode_field(line_value(lines, "name"));
        const bool chosenBefore = status_.displayNameChosen;
        const std::string nameBefore = status_.personaName;
        if (!shown.empty()) {
            status_.personaName = shown;
            status_.displayNameChosen = true;
        } else if (!status_.displayNameChosen) {
            status_.personaName = status_.steamPersonaName;
        }
        if (chosenBefore != status_.displayNameChosen || nameBefore != status_.personaName) {
            nameStateChanged_ = true;
        }
        publish_identity();
    }
    // Server-granted admin capabilities (UI gating only; the service
    // re-authorises every privileged request).
    const std::string adminCsv = line_value(lines, "admin");
    const bool needsProof = line_value(lines, "adminproof") == "1";
    if (status_.isAdmin != !adminCsv.empty() || status_.adminNeedsProof != needsProof) {
        nameStateChanged_ = true;  // the page reads both again
    }
    status_.isAdmin = !adminCsv.empty();
    status_.adminNeedsProof = needsProof;
    status_.adminPerms = status_.isAdmin ? admin_perms_from_csv(adminCsv) : AdminPermissions{};
    adopt_voucher_line(lines);
    parse_response_items(lines, itemsOut);
    // M19: all or nothing. A load that parsed fewer items than the host said
    // it sent is not "a smaller inventory", it is an unreadable answer, and
    // adopting it would drop everything it lacks.
    const std::string countText = line_value(lines, "count");
    if (!countText.empty()) {
        const std::size_t expected = static_cast<std::size_t>(std::strtoull(countText.c_str(), nullptr, 10));
        if (expected != itemsOut.size()) {
            status_.message = "Inventory load rejected: the host sent " + std::to_string(expected) +
                              " item(s) and " + std::to_string(itemsOut.size()) + " could be read";
            log_warn("invsvc", status_.message);
            itemsOut.clear();
            defaultEquipsOut.clear();
            return false;
        }
    }
    parse_response_default_equips(lines, defaultEquipsOut);
    status_.inventoryVersion = loadedVersion;  // M24: accepted, so now it is ours
    lastSyncFingerprint_ = fingerprint(itemsOut, defaultEquipsOut, walletBalanceCentsOut);
    return true;
}

// 5 Dec 2026 (item log flood). The save handler used to write a refusal line
// once per host run per distinct line, and forgot them all whenever 20,000
// had been seen. Launchers send the same refused item on every save, so after
// each restart (and each time the memory filled) everything was written down
// again: about 11 million lines by December. A line is now written when:
//   - it has not been seen yet today (the memory is emptied once a day),
//   - this player has written fewer than kRefusalLinesPerDay lines of this
//     kind today (a launcher sending hundreds of different bad rows, or a
//     cheater trying values, cannot flood the table), and
//   - the same open line is not already in the table from the last 7 days
//     (so a restart, or a new day, does not write it again).
// Same lock as the save handler, like refusalsRecorded_ always was.
bool InventoryManager::refusal_line_is_new(unsigned long long steamId64, const std::string& kind,
                                           const std::string& detail)
{
    const long long now = static_cast<long long>(std::time(nullptr));
    const long long day = now / 86400;
    if (day != refusalsDay_) {
        refusalsDay_ = day;
        refusalsRecorded_.clear();
        refusalLinesToday_.clear();
    }
    if (refusalsRecorded_.size() > 200000) {
        refusalsRecorded_.clear();  // a safety net only; a normal day is far below this
    }
    if (!refusalsRecorded_.insert(std::to_string(steamId64) + '|' + kind + '|' + detail).second) {
        ++refusalsSuppressed_;
        return false;
    }
    int& linesToday = refusalLinesToday_[std::to_string(steamId64) + '|' + kind];
    if (linesToday >= kRefusalLinesPerDay) {
        if (linesToday == kRefusalLinesPerDay) {
            ++linesToday;
            repository_->record_integrity_event(
                steamId64, kind,
                "more than " + std::to_string(kRefusalLinesPerDay) + " " + kind +
                    " lines for this player today; the rest are refused the same way but not written down until tomorrow");
        }
        ++refusalsSuppressed_;
        return false;
    }
    if (repository_->has_recent_open_integrity_event(steamId64, kind, detail, now - 7LL * 86400)) {
        ++refusalsSuppressed_;
        return false;
    }
    ++linesToday;
    return true;
}

// Requires backendMutex_. Loads the player's inventory from the host and
// appends to `items` every row whose dbItemId is in `missing` and is not
// already there. Host mode reads the repository; remote mode calls `load`.
// True when at least one row was appended.
bool InventoryManager::fetch_missing_rows(const std::vector<long long>& missing,
                                          const std::vector<InventoryItem>& items,
                                          std::vector<InventoryItem>& restoredOut)
{
    std::vector<InventoryItem> hostItems;
    // M24: the version this reload carries is recorded only if its rows are
    // adopted (below). A reload nobody adopts must not move the version the
    // launcher claims, or the next save would speak for a state it never held.
    int reloadedVersion = status_.inventoryVersion;
    if (status_.backendMode == BackendMode::HostDatabase) {
        std::vector<DefaultEquip> ignoredDefaults;
        if (!repository_->load_inventory(status_.steamId64, hostItems, ignoredDefaults)) {
            return false;
        }
    } else {
        std::vector<std::string> loadLines;
        std::string loadError;
        if (!remote_call("load", own_request_header(), loadLines, loadError)) {
            log_warn("invsvc", "could not fetch the rows the host kept: " + loadError);
            return false;
        }
        reloadedVersion = std::atoi(line_value(loadLines, "version").c_str());
        parse_response_items(loadLines, hostItems);
    }

    std::unordered_set<long long> held;
    for (const auto& item : items) {
        if (item.dbItemId != 0) {
            held.insert(item.dbItemId);
        }
    }
    std::unordered_set<long long> wanted(missing.begin(), missing.end());
    int appended = 0;
    for (auto& row : hostItems) {
        if (row.dbItemId == 0 || wanted.count(row.dbItemId) == 0 || held.count(row.dbItemId) != 0) {
            continue;
        }
        row.itemId = 0;  // a fresh local id is assigned when the row is adopted
        restoredOut.push_back(std::move(row));
        ++appended;
    }
    if (appended > 0) {
        log_warn("invsvc", "the host kept " + std::to_string(appended) +
                               " item(s) this launcher's save did not name; restoring them from the host");
        status_.inventoryVersion = reloadedVersion;  // adopted, so now it is ours
    }
    return appended > 0;
}

// Pushes the given inventory (+ the wallet, in US cents) to the backend (diff in
// one transaction server-side) and increments players.inventory_version.
bool InventoryManager::sync_player_inventory(std::vector<InventoryItem>& items,
                                             std::vector<DefaultEquip>& defaultEquips,
                                             long long walletBalanceCents,
                                             std::vector<std::pair<int, long long>>& assignedIdsOut,
                                             bool& inventoryReplacedOut,
                                             std::vector<InventoryItem>* restoredRowsOut,
                                             std::vector<std::pair<int, long long>>* deadRowsOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    assignedIdsOut.clear();
    inventoryReplacedOut = false;
    if (deadRowsOut) {
        deadRowsOut->clear();
    }
    std::vector<InventoryItem> restoredLocal;
    std::vector<InventoryItem>& restored = restoredRowsOut ? *restoredRowsOut : restoredLocal;
    restored.clear();

    if (!ready()) {
        return false;
    }

    const std::string current = fingerprint(items, defaultEquips, walletBalanceCents);
    if (current == lastSyncFingerprint_) {
        return true;  // nothing changed since the last sync
    }
    // M33 (4.4): the host refuses more than kMaxServiceItems; say so HERE,
    // once, instead of sending a 1 MB body every few seconds to be refused.
    // Approaching the limit is worth a line too, while a player can still
    // act on it.
    if (items.size() > kMaxServiceItems) {
        if (!inventoryTooLargeWarned_) {
            inventoryTooLargeWarned_ = true;
            log_warn("invsvc", "the inventory has " + std::to_string(items.size()) + " items; the host saves at most " +
                                   std::to_string(kMaxServiceItems) + ", so nothing is being pushed until it is smaller");
        }
        status_.message = "Inventory too large to save (" + std::to_string(items.size()) + " of " +
                          std::to_string(kMaxServiceItems) + " items) - delete or trade some items.";
        return false;
    }
    if (items.size() > kMaxServiceItems * 9 / 10 && !inventoryNearLimitWarned_) {
        inventoryNearLimitWarned_ = true;
        log_warn("invsvc", "the inventory has " + std::to_string(items.size()) + " items; the host saves at most " +
                               std::to_string(kMaxServiceItems));
    }

    if (status_.backendMode == BackendMode::HostDatabase) {
        std::vector<long long> missing;
        if (!repository_->save_inventory(status_.steamId64, items, defaultEquips, assignedIdsOut,
                                         status_.inventoryVersion, /*trustedDefinitions=*/true,
                                         nullptr, &missing, /*applyLocks=*/true, deadRowsOut)) {
            return false;
        }
        // 7 Oct 2026: the wallet is NOT written from here any more. This
        // used to store the launcher's own figure for the account signed in
        // on the host PC, straight over whatever the database held and with
        // no ledger row -- so money that reached that account a moment
        // earlier (a trade somebody else accepted, a mission, a credit) was
        // overwritten by the stale local number if a save landed before the
        // next poll. A remote player's save has ignored its balance since D4;
        // this is the same rule for the host's own account. Money moves
        // through the ledger paths (mint_purchase, trades, credit_wallet_cents,
        // the name change) and nowhere else, and the launcher's copy follows
        // the database (load_player_inventory, adopt_wallet_balance).
        (void)walletBalanceCents;
        repository_->touch_player_last_seen(status_.steamId64);
        if (!missing.empty()) {
            // M27 (F18): handed back separately, never merged into the
            // snapshot -- see the declaration.
            fetch_missing_rows(missing, items, restored);
        }
        lastSyncFingerprint_ = fingerprint(items, defaultEquips, walletBalanceCents);
        {
            std::vector<InventoryItem> storedItems;
            std::vector<DefaultEquip> storedDefaults;
            if (repository_->load_inventory(status_.steamId64, storedItems, storedDefaults)) {
                adopt_own_voucher_locked(storedItems);
            }
        }
        return true;
    }

    // Remote: ship the full item list plus the version this launcher last saw;
    // the host performs the transactional diff. Up to two attempts: a version
    // conflict (admin spawned items or a trade completed while we were online)
    // triggers a reload, merge of our not-yet-stored items, and one retry on
    // the fresh state.
    for (int attempt = 0; attempt < 2; ++attempt) {
        // M37: the lines that decide what the host stores, built first so
        // they can be compared with the last push the host accepted. The
        // persist hook raises a push on every game-file tick, and most of
        // them carry exactly what the host already has.
        std::ostringstream payload;
        std::size_t omittedRefused = 0;
        for (const auto& item : items) {
            if (!hostRefusedUids_.empty() && hostRefusedUids_.count(item.clientUid) != 0) {
                ++omittedRefused;  // the host said no to creating this row; not again
                continue;
            }
            append_item_line(payload, item);
        }
        append_default_equip_lines(payload, defaultEquips);
        const std::string payloadText = payload.str();
        std::string signature;
        {
            unsigned long long h1 = 1469598103934665603ULL, h2 = 0x9E3779B97F4A7C15ULL;
            for (const unsigned char c : payloadText) {
                h1 = (h1 ^ c) * 1099511628211ULL;
                h2 = (h2 ^ c) * 0x100000001B3ULL;
            }
            signature = std::to_string(h1) + "-" + std::to_string(h2) + "-" + std::to_string(payloadText.size());
        }
        if (attempt == 0 && signature == lastSavedSignature_ && status_.inventoryVersion == lastSavedVersion_) {
            ++savePushesSkipped_;
            if (savePushesSkipped_ == 1 || savePushesSkipped_ % 100 == 0) {
                log_debug("invsvc", "save push skipped: nothing changed since the last one the host stored (" +
                                        std::to_string(savePushesSkipped_) + " skipped so far)");
            }
            return true;
        }

        std::ostringstream request;
        request << own_request_header()
                << "version=" << status_.inventoryVersion << '\n'
                // M23: this launcher's ITEM lines carry the padlock, and the
                // host may apply it. A save without this line leaves locks as
                // stored, which is what an older launcher's silence means.
                << "locks=1\n";
        if (walletBalanceCents >= 0) {
            request << "balanceCents=" << walletBalanceCents << '\n';
        }
        request << payloadText;
        std::vector<std::string> lines;
        std::string error;
        // Phase 0 (M24): every push, sized. The save is the launcher's
        // heaviest request by an order of magnitude, and "how big, how often"
        // is the number Phase 2's partial saves are judged against.
        const std::string requestBody = request.str();
        const long long pushNumber = ++savePushes_;
        const auto pushStart = std::chrono::steady_clock::now();
        const bool saved = remote_call("save", requestBody, lines, error);
        log_debug("invsvc", "save push #" + std::to_string(pushNumber) + " attempt " +
                                std::to_string(attempt + 1) + ": " + std::to_string(items.size()) +
                                " item(s), " + std::to_string(requestBody.size()) + " bytes, " +
                                std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                   std::chrono::steady_clock::now() - pushStart).count()) +
                                "ms, " + (saved ? "ok" : "failed: " + error));
        if (saved) {
            status_.inventoryVersion = std::atoi(line_value(lines, "version").c_str());
            lastSavedSignature_ = signature;
            lastSavedVersion_ = status_.inventoryVersion;
            adopt_voucher_line(lines);
            if (omittedRefused != 0) {
                log_debug("invsvc", "save push #" + std::to_string(pushNumber) + " left out " +
                                        std::to_string(omittedRefused) + " item(s) the host refused to create earlier");
            }
            std::vector<long long> missing;
            for (const auto& line : lines) {
                if (line.rfind("REFUSED\t", 0) == 0) {
                    // M37: REFUSED<TAB>kind<TAB>clientUid<TAB>dbItemId<TAB>detail.
                    // A row the host will not create is not sent again this
                    // session (it was, on every push, forever). The local copy
                    // stays: refusing to store it is the host's call, deleting
                    // it is the player's.
                    const std::vector<std::string> refusedParts = split_tabs(line);
                    if (refusedParts.size() >= 3 && refusedParts[1] == "refused_new_item" && !refusedParts[2].empty()) {
                        const std::string uid = decode_field(refusedParts[2]);
                        if (hostRefusedUids_.insert(uid).second) {
                            log_warn("invsvc", "the host refused to create an item this launcher holds (" +
                                                   (refusedParts.size() >= 5 ? decode_field(refusedParts[4]) : std::string("no detail")) +
                                                   "); it will not be sent again this session");
                        }
                    }
                    continue;
                }
                if (line.rfind("MISSING\t", 0) == 0) {
                    missing.push_back(std::strtoll(line.c_str() + 8, nullptr, 10));
                    continue;
                }
                if (line.rfind("DEAD\t", 0) == 0) {
                    // M31: a row the host says is no longer ours.
                    const std::vector<std::string> deadParts = split_tabs(line);
                    if (deadParts.size() >= 3 && deadRowsOut) {
                        deadRowsOut->emplace_back(std::atoi(deadParts[1].c_str()),
                                                  std::strtoll(deadParts[2].c_str(), nullptr, 10));
                    }
                    continue;
                }
                if (line.rfind("ASSIGNED\t", 0) != 0) {
                    continue;
                }
                const std::vector<std::string> parts = split_tabs(line);
                if (parts.size() < 3) {
                    continue;
                }
                const int localId = std::atoi(parts[1].c_str());
                const long long dbId = std::strtoll(parts[2].c_str(), nullptr, 10);
                assignedIdsOut.emplace_back(localId, dbId);
                for (auto& item : items) {
                    if (item.itemId == localId) {
                        item.dbItemId = dbId;
                    }
                }
            }
            if (!missing.empty()) {
                // The host kept rows this launcher's save did not name (M19).
                // M27 (F18): they go back in `restored`, in the host's id
                // space, for the window thread to adopt onto its current
                // state -- NOT into `items`, whose casket refs are local ids.
                fetch_missing_rows(missing, items, restored);
            }
            lastSyncFingerprint_ = fingerprint(items, defaultEquips, walletBalanceCents);
            return true;
        }

        // Anything but a version conflict (or a conflict on the retry) fails.
        if (attempt == 1 || error.find("version conflict") == std::string::npos) {
            status_.message = "Inventory service save failed: " + error;
            return false;
        }

        // Conflict recovery: fetch the authoritative inventory, keep our items
        // that the backend has never seen (dbItemId == 0), retry on top.
        std::vector<std::string> loadLines;
        std::string loadError;
        if (!remote_call("load", own_request_header(), loadLines, loadError)) {
            status_.message = "Inventory service reload failed: " + loadError;
            return false;
        }
        status_.inventoryVersion = std::atoi(line_value(loadLines, "version").c_str());
        std::vector<InventoryItem> merged;
        parse_response_items(loadLines, merged);
        // Re-unite an unstored local item (dbItemId == 0) with the server row
        // that IS that item — an insert whose response was lost. Keeping both
        // minted one extra copy per conflict cycle, compounding every few
        // seconds into hundreds of duplicates.
        std::unordered_set<long long> claimedDbIds;
        for (const auto& item : items) {
            if (item.dbItemId != 0) {
                claimedDbIds.insert(item.dbItemId);
            }
        }
        const auto samePhysicalItem = [](const InventoryItem& a, const InventoryItem& b) {
            return a.itemName == b.itemName
                && a.paintSeed == b.paintSeed
                && a.paintKit == b.paintKit
                && a.souvenir == b.souvenir
                && (a.statTrakCount >= 0) == (b.statTrakCount >= 0)
                && std::fabs(a.floatValue - b.floatValue) < 0.0001F;
        };
        for (auto& item : items) {
            if (item.dbItemId != 0) {
                continue;
            }
            InventoryItem* match = nullptr;
            for (auto& row : merged) {
                if (row.dbItemId == 0 || claimedDbIds.count(row.dbItemId) != 0) {
                    continue;
                }
                if (!item.clientUid.empty() && row.clientUid == item.clientUid) {
                    match = &row;
                    break;
                }
                if (match == nullptr && samePhysicalItem(row, item)) {
                    match = &row;
                }
            }
            if (match != nullptr) {
                claimedDbIds.insert(match->dbItemId);
                if (match->clientUid.empty()) {
                    match->clientUid = item.clientUid;
                }
                if (match->gcItemId == 0) {
                    match->gcItemId = item.gcItemId;
                }
                continue;
            }
            merged.push_back(std::move(item));  // genuinely unknown to the server
        }
        items = std::move(merged);
        inventoryReplacedOut = true;
    }
    return false;
}

// Requires backendMutex_.
//
// A mint bumps the requester's inventory_version on the host, and the response
// says what it became. Recording it here is what stops the next version poll
// from seeing the launcher's OWN mint as somebody else's change and answering
// it with a full `load` (and the save that follows every load). Measured: one
// unbox used to cost mint + save + version + load + save on the host, and the
// host serialises all of those behind one lock for every player at once.
void InventoryManager::adopt_mint_version_locked(const std::vector<std::string>& responseLines)
{
    const int version = std::atoi(line_value(responseLines, "version").c_str());
    if (version > 0) {
        status_.inventoryVersion = version;
    }
}

// Cheap change detection: sets changedOut when the backend's inventory_version
// moved past the version this launcher last saw (e.g. an admin spawned items
// into this player's inventory).
bool InventoryManager::poll_backend_version(bool& changedOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    changedOut = false;

    if (!ready()) {
        return false;
    }

    // The voucher is refreshed on this tick, well inside its TTL, so a
    // launcher that sits open for hours never hands the game an expired one.
    // 10 Nov 2026: or at once when a game server asked for one (it is
    // holding this player's skins back until it has a voucher covering them).
    const bool refreshAsked = voucherRefreshRequested_.exchange(false);
    const bool voucherDue = refreshAsked || std::time(nullptr) - voucherAdoptedAt_ >= kVoucherRefreshSeconds;
    if (refreshAsked) {
        log_info("invsvc", "a game server asked for a fresh inventory voucher; asking the host for one now");
    }

    int backendVersion = 0;
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->get_inventory_version(status_.steamId64, backendVersion)) {
            return false;
        }
        repository_->touch_player_last_seen(status_.steamId64);
        if (voucherDue) {
            std::vector<InventoryItem> storedItems;
            std::vector<DefaultEquip> storedDefaults;
            if (repository_->load_inventory(status_.steamId64, storedItems, storedDefaults)) {
                adopt_own_voucher_locked(storedItems);
            }
        }
    } else {
        std::ostringstream request;
        request << own_request_header();
        if (voucherDue) {
            request << "voucher=1\n";
        }
        std::vector<std::string> lines;
        std::string error;
        if (!remote_call("version", request.str(), lines, error)) {
            return false;
        }
        backendVersion = std::atoi(line_value(lines, "version").c_str());
        if (voucherDue) {
            // An older host answers without one; keep what we have rather
            // than dropping it, and ask again after the usual interval.
            if (!line_value(lines, "voucher").empty()) {
                adopt_voucher_line(lines);
            } else {
                voucherAdoptedAt_ = std::time(nullptr);
            }
        }
    }

    changedOut = backendVersion != status_.inventoryVersion;
    return true;
}

std::string InventoryManager::fingerprint(const std::vector<InventoryItem>& items,
                                          const std::vector<DefaultEquip>& defaultEquips,
                                          long long walletBalanceCents)
{
    std::ostringstream stream;
    // Renaming this key deliberately invalidates every cached fingerprint, so
    // the first sync after the conversion is a full push rather than a no-op
    // that leaves the host holding a balance in the old unit.
    stream << "balanceCents:" << walletBalanceCents << '\n';
    for (const auto& item : items) {
        stream << item.dbItemId << '|' << item.itemName << '|' << item.floatValue << '|'
               << static_cast<int>(item.rarity) << '|' << item.collectionName << '|'
               << static_cast<int>(item.itemType) << '|' << item.paintSeed << '|' << item.paintKit << '|'
               << (item.souvenir ? 1 : 0) << '|' << item.tournamentEventId << '|'
               << item.statTrakCount << '|' << item.nameTag << '|'
               << static_cast<long long>(item.acquiredAt) << '|'
               << static_cast<long long>(item.tradeLockUntil) << '|';
        for (const int kit : item.stickerKits) {
            stream << kit << ',';
        }
        stream << '|' << join_wears(item.stickerWears);
        stream << '|' << join_equips(item.equippedState);
        stream << '|' << item.casketId;
        stream << '|' << item.clientUid;
        // C2: a changed GC binding alone must trigger a push, or it never persists
        stream << '|' << item.gcItemId;
        // M23: so does a padlock, now that the host keeps it
        stream << '|' << (item.locked ? 1 : 0);
        // ... and where a sticker was placed (20 Oct 2026)
        stream << '|' << join_sticker_placements(item.stickerPlacements);
        stream << '\n';
    }
    stream << "--defaults--\n";
    for (const auto& defaultEquip : defaultEquips) {
        stream << defaultEquip.itemDefinition << ':' << defaultEquip.classId << ':' << defaultEquip.slotId << '\n';
    }
    return stream.str();
}

}  // namespace cs
