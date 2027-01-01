// ---------------------------------------------------------------------------
// Making items: mint requests, the batch path, vouchers, the odds boost, the daily drift checks.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

namespace {

// A mint request mints REAL items and, for a purchase, spends REAL money, so
// its size is bounded here as well as on the client. The largest legitimate one
// is a pallet of presents: MaxGiftRecipients x PalletItemsPerRecipient in
// csgo_gc/networking_shared.h.
// (kMaxMintUnits lives on the class so the shop can chunk against it.)
constexpr std::size_t kMaxMintInputs = 16;

// The game's messages carry 32-bit ACCOUNT ids; every database key here is a
// 64-bit steam id. The offset is the individual-account constant and has never
// moved.
constexpr unsigned long long kSteamId64Base = 76561197960265728ULL;

// ---------------------------------------------------------------------------
// Streak detection.
//
// The question is not "did this player get lucky" -- somebody always has --
// but "is this run unlikely enough that a person should look at it". So it is
// a tail probability under the SAME table the roll used, including the admin
// profile when that is the profile the player rolled on, and it raises a row
// rather than doing anything about it.
//
// The numbers below are the compiled table's own shares (config.cpp): gold
// 1280/500480, Covert 3200/500480. The admin profile multiplies both by
// HostAdminRarityMultiplier and re-normalises, which is what makes an admin's
// own streak measured against an admin's own odds instead of looking
// permanently suspicious.
//
// THESE MOVE WITH csgo_gc/case_opening.h. That header holds the multiplier;
// this holds what the multiplier implies. Raising it there and not here would
// leave every admin measured against odds five times longer than the ones they
// actually rolled on -- which is not a crash, not a warning and not visible in
// any test: it is an integrity panel that fills up with the admins it was
// built to exonerate.
// ---------------------------------------------------------------------------
// The base table (config.cpp): blue 400000, purple 80000, pink 16000,
// red 3200, gold 1280 -- 500480 in total.
constexpr double kBaseTotal = 400000.0 + 80000.0 + 16000.0 + 3200.0 + 1280.0;
constexpr double kGoldShareBase = 1280.0 / kBaseTotal;
constexpr double kRedShareBase = 3200.0 / kBaseTotal;

// The admin profile: pink, red and gold at x3 (HostAdminRarityMultiplier),
// everything else untouched, re-normalised. Written out rather than derived so
// the numbers here and the multiplier in csgo_gc/case_opening.h are visibly
// the same arithmetic.
//
//   pink 16000 x3 = 48000, red 3200 x3 = 9600, gold 1280 x3 = 3840
//
// Re-normalising means the SHARE does not triple: gold goes from 1280/500480
// (0.256%) to 3840/541440 (0.709%), about 2.8x, because the three boosted
// grades now make up more of a bigger pool.
constexpr double kAdminTotal = 400000.0 + 80000.0 + 48000.0 + 9600.0 + 3840.0;
constexpr double kGoldShareAdmin = 3840.0 / kAdminTotal;
constexpr double kRedShareAdmin = 9600.0 / kAdminTotal;

// A window of 50 unboxes, and a tail below this raises a row. 1-in-20000 is
// loose enough that ordinary luck across a few hundred players does not fill
// the panel with noise, and tight enough that a doubled-odds cheat shows up
// within an evening.
constexpr int kStreakWindow = 50;
constexpr double kStreakThreshold = 1.0 / 20000.0;

// P(at least `hits` in `n` trials) with a per-trial probability p, computed as
// 1 - P(fewer than hits). n is small (the window is 50), so the direct sum is
// both exact enough and obviously right.
double tail_probability(int trials, int hits, double p)
{
    if (hits <= 0 || trials <= 0 || p <= 0.0 || p >= 1.0) {
        return 1.0;
    }
    double below = 0.0;
    double term = std::pow(1.0 - p, static_cast<double>(trials));  // k = 0
    for (int k = 0; k < hits && k <= trials; ++k) {
        below += term;
        // binomial recurrence: term(k+1) = term(k) * (n-k)/(k+1) * p/(1-p)
        term *= static_cast<double>(trials - k) / static_cast<double>(k + 1);
        term *= p / (1.0 - p);
    }
    const double tail = 1.0 - below;
    return tail < 0.0 ? 0.0 : tail;
}

}  // namespace

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::admin_odds_boost(bool set, bool enabled, bool hostScope, OddsBoost& stateOut,
                                       std::string& errorOut)
{
    stateOut = OddsBoost{};
    errorOut.clear();

    std::ostringstream request;
    request << own_request_header();
    if (set) {
        request << (hostScope ? "hostset=" : "set=") << (enabled ? 1 : 0) << '\n';
    }

    std::vector<std::string> lines;
    {
        std::lock_guard<std::mutex> lock(backendMutex_);
        if (!remote_call("oddsboost", request.str(), lines, errorOut)) {
            return false;
        }
    }
    stateOut.enabled = line_value(lines, "enabled") == "1";
    stateOut.hostEnabled = line_value(lines, "hostEnabled") == "1";
    stateOut.effective = line_value(lines, "effective") == "1";
    stateOut.canChange = line_value(lines, "canChange") == "1";
    stateOut.canChangeHost = line_value(lines, "canChangeHost") == "1";
    return true;
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::admin_mint_activity(int limit, const std::string& player,
                                           MintActivity& activityOut, std::string& errorOut)
{
    activityOut = MintActivity{};
    errorOut.clear();

    std::ostringstream request;
    request << own_request_header() << "limit=" << (limit > 0 ? limit : 100) << '\n';
    // Sent even when blank, so the line is always there and the host's
    // line_value read is never a missing-key case.
    request << "player=" << encode_field(player) << '\n';

    std::vector<std::string> lines;
    {
        std::lock_guard<std::mutex> lock(backendMutex_);
        if (!remote_call("mints", request.str(), lines, errorOut)) {
            return false;
        }
    }

    activityOut.builtIn = line_value(lines, "mintBuiltIn") == "1";
    activityOut.loaded = line_value(lines, "mintLoaded") == "1";
    activityOut.status = decode_field(line_value(lines, "mintStatus"));
    activityOut.itemsGamePath = decode_field(line_value(lines, "mintItemsGame"));
    activityOut.unusualLootListsPath = decode_field(line_value(lines, "mintLootLists"));
    activityOut.loadedAt =
        static_cast<std::time_t>(std::strtoll(line_value(lines, "mintLoadedAt").c_str(), nullptr, 10));
    activityOut.epochAt =
        static_cast<std::time_t>(std::strtoll(line_value(lines, "epochAt").c_str(), nullptr, 10));
    activityOut.epochRetiredItems = std::strtoll(line_value(lines, "epochRetiredItems").c_str(), nullptr, 10);
    activityOut.epochRetiredPlayers = std::strtoll(line_value(lines, "epochRetiredPlayers").c_str(), nullptr, 10);
    // Absent from an older host, which reads as false -- and false when a
    // search was asked for is how the panel knows not to claim these rows
    // belong to one player.
    activityOut.filterApplied = line_value(lines, "mintFiltered") == "1";

    for (const auto& line : lines) {
        if (line.rfind("MINTPATH\t", 0) == 0) {
            activityOut.searched.push_back(decode_field(line.substr(9)));
        } else if (line.rfind("MINTNOLIST\t", 0) == 0) {
            activityOut.unopenableContainers.push_back(decode_field(line.substr(11)));
        }
    }

    for (const auto& line : lines) {
        if (line.rfind("MINT\t", 0) != 0) {
            continue;
        }
        const std::vector<std::string> parts = split_tabs(line);
        if (parts.size() < 13) {
            continue;
        }
        InventoryRepository::MintEventRow event;
        event.mintId = std::strtoull(parts[1].c_str(), nullptr, 10);
        event.steamId = std::strtoull(parts[2].c_str(), nullptr, 10);
        event.persona = decode_field(parts[3]);
        event.kind = decode_field(parts[4]);
        event.oddsProfile = decode_field(parts[5]);
        event.consumedCount = std::atoi(parts[6].c_str());
        event.producedCount = std::atoi(parts[7].c_str());
        event.topRarity = std::atoi(parts[8].c_str());
        event.priceCents = std::strtoll(parts[9].c_str(), nullptr, 10);
        event.detail = decode_field(parts[10]);
        event.createdAt = static_cast<std::time_t>(std::strtoll(parts[11].c_str(), nullptr, 10));
        event.clientUid = decode_field(parts[12]);
        activityOut.events.push_back(std::move(event));
    }
    return true;
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::admin_list_integrity_events(
    bool openOnly, int limit,
    std::vector<InventoryRepository::IntegrityEventRow>& eventsOut, std::string& errorOut)
{
    eventsOut.clear();
    errorOut.clear();

    std::ostringstream request;
    request << own_request_header()
            << "open=" << (openOnly ? 1 : 0) << '\n'
            << "limit=" << (limit > 0 ? limit : 200) << '\n';

    std::vector<std::string> lines;
    {
        std::lock_guard<std::mutex> lock(backendMutex_);
        if (!remote_call("integrity", request.str(), lines, errorOut)) {
            return false;
        }
    }

    for (const auto& line : lines) {
        if (line.rfind("INTEGRITY\t", 0) != 0) {
            continue;
        }
        const std::vector<std::string> parts = split_tabs(line);
        if (parts.size() < 9) {
            continue;
        }
        InventoryRepository::IntegrityEventRow event;
        event.eventId = std::strtoull(parts[1].c_str(), nullptr, 10);
        event.steamId = std::strtoull(parts[2].c_str(), nullptr, 10);
        event.persona = decode_field(parts[3]);
        event.kind = decode_field(parts[4]);
        event.detail = decode_field(parts[5]);
        event.createdAt = static_cast<std::time_t>(std::strtoll(parts[6].c_str(), nullptr, 10));
        event.resolvedBy = std::strtoull(parts[7].c_str(), nullptr, 10);
        event.resolvedAt = static_cast<std::time_t>(std::strtoll(parts[8].c_str(), nullptr, 10));
        eventsOut.push_back(std::move(event));
    }
    return true;
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::admin_resolve_integrity_event(unsigned long long eventId,
                                                     std::string& errorOut)
{
    std::ostringstream request;
    request << own_request_header() << "event=" << eventId << '\n';
    std::vector<std::string> lines;
    std::lock_guard<std::mutex> lock(backendMutex_);
    return remote_call("integrityres", request.str(), lines, errorOut);
}

// Forwards ONE mint request from the game to the community host.
bool InventoryManager::mint_request(const std::string& action, const std::string& body,
                                    std::vector<std::string>& responseLinesOut,
                                    std::string& errorOut)
{
    responseLinesOut.clear();
    errorOut.clear();

    if (action.rfind("mint_", 0) != 0) {
        errorOut = "not a mint action";
        return false;
    }
    if (!status_.steamDetected || status_.steamId64 == 0) {
        errorOut = "no Steam account is signed in";
        return false;
    }

    // The game's lines, verbatim, under the launcher's own identity. The GC
    // supplied the item ids and the idempotency keys; it never sees the token
    // this header carries.
    std::string request = own_request_header() + body;
    if (!request.empty() && request.back() != '\n') {
        request += '\n';
    }

#ifdef CS_ADMIN_BUILD
    if (status_.backendMode == BackendMode::HostDatabase) {
        // This machine IS the host. Same handler the HTTP route reaches, with
        // the shared token the handler checks first -- own_request_header
        // carries the SERVICE token, which a host does not use.
        std::string localRequest = "token=" + settings_.apiToken + "\n" +
                                   "steam=" + std::to_string(status_.steamId64) + "\n" +
                                   "persona=" + encode_field(status_.steamPersonaName) + "\n" +
                                   "ptoken=" + identity_token_for(status_.steamId64) + "\n" + body;
        if (!localRequest.empty() && localRequest.back() != '\n') {
            localRequest += '\n';
        }
        // handle_service_request takes backendMutex_ itself; nothing here holds it.
        const auto localStart = std::chrono::steady_clock::now();
        const std::string response = handle_service_request(action, localRequest);
        lastMintMutexWaitMs_ = 0;  // the handler's own lock wait is in its [invsvc] line
        lastMintCallMs_ = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - localStart).count();
        note_mint_for_push_count();
        responseLinesOut = split_lines(response);
        if (line_value(responseLinesOut, "ok") != "1") {
            errorOut = decode_field(line_value(responseLinesOut, "error"));
            if (errorOut.empty()) {
                errorOut = "the host refused the request";
            }
            return false;
        }
        std::lock_guard<std::mutex> lock(backendMutex_);
        adopt_mint_version_locked(responseLinesOut);
        return true;
    }
#endif

    // Phase 0 (M24): the wait for the backend mutex is timed on its own. A
    // mint that arrives while a save is in flight sits here for the whole
    // save, and that wait used to be invisible inside "host" time.
    const auto beforeLock = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(backendMutex_);
    const auto afterLock = std::chrono::steady_clock::now();
    lastMintMutexWaitMs_ =
        std::chrono::duration_cast<std::chrono::milliseconds>(afterLock - beforeLock).count();
    note_mint_for_push_count();
    const bool ok = remote_call(action, request, responseLinesOut, errorOut);
    lastMintCallMs_ = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - afterLock).count();
    if (!ok) {
        return false;
    }
    adopt_mint_version_locked(responseLinesOut);
    return true;
}

void InventoryManager::note_mint_for_push_count()
{
    const long long now = savePushes_.load();
    pushesBetweenLastTwoMints_ = now - savePushesAtLastMint_.load();
    savePushesAtLastMint_ = now;
}

InventoryManager::SavePushStats InventoryManager::save_push_stats() const
{
    return {savePushes_.load(), pushesBetweenLastTwoMints_.load()};
}

// ---------------------------------------------------------------------------
// Detection, and only detection.
//
// Nothing here undoes a mint, changes an odd, or stops a player. It counts the
// last kStreakWindow unboxes, computes how unlikely that many golds (or reds)
// would be UNDER THE PROFILE THAT PLAYER ACTUALLY ROLLED ON, and writes an
// integrity_events row when the tail is small enough to be worth a human's
// attention.
//
// Measuring an admin against the admin table is the point of passing the
// profile in: otherwise every whitelisted admin would sit permanently at the
// top of the anomaly list for doing exactly what the owner asked for.
//
// Requires backendMutex_ (handle_service_request holds it).
// ---------------------------------------------------------------------------
void InventoryManager::note_unbox_streak_locked(unsigned long long steamId64, bool adminOdds)
{
#ifdef CS_ADMIN_BUILD
    if (!repository_) {
        return;
    }

    int mints = 0;
    int golds = 0;
    int reds = 0;
    std::string profile;
    if (!repository_->mint_streak_stats(steamId64, kStreakWindow, mints, golds, reds, profile)) {
        return;
    }
    if (mints < 10) {
        return;  // too few to say anything about
    }

    const double goldShare = adminOdds ? kGoldShareAdmin : kGoldShareBase;
    const double redShare = adminOdds ? kRedShareAdmin : kRedShareBase;

    const double goldTail = tail_probability(mints, golds, goldShare);
    const double redTail = tail_probability(mints, reds, redShare);

    if (goldTail >= kStreakThreshold && redTail >= kStreakThreshold) {
        return;
    }

    char detail[256];
    std::snprintf(detail, sizeof(detail),
                  "%d unboxes on the %s profile: %d gold (p=%.3g), %d Covert (p=%.3g)",
                  mints, adminOdds ? "admin3x" : "base", golds, goldTail, reds, redTail);
    repository_->record_integrity_event(steamId64, "rate_anomaly", detail);
    if (eventBroadcaster_) {
        broadcast_coalesced("integrity.event",
                          "{\"steamId\":\"" + std::to_string(steamId64) +
                              "\",\"kind\":\"rate_anomaly\"}");
    }
#else
    (void)steamId64;
    (void)adminOdds;
#endif
}

// M36 (6.2): the drift canaries.
void InventoryManager::run_drift_canaries_locked(std::time_t now)
{
#ifdef CS_ADMIN_BUILD
    if (!repository_) {
        return;
    }
    const auto started = std::chrono::steady_clock::now();
    InventoryRepository::DriftCounts counts;
    if (!repository_->drift_counts(counts)) {
        log_warn("canary", "drift counts failed: " + repository_->last_error());
        return;
    }
    // Players still sending dead rows: seen in the last hour.
    int deadRowSenders = 0;
    for (auto it = deadRowSendersAt_.begin(); it != deadRowSendersAt_.end();) {
        if (now - it->second > 3600) {
            it = deadRowSendersAt_.erase(it);
        } else {
            ++deadRowSenders;
            ++it;
        }
    }
    const long long tookMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    const std::string summary = "unlinked_rows=" + std::to_string(counts.unlinkedRows) +
                                " zero_definitions_in_use=" + std::to_string(counts.zeroDefinitionsInUse) +
                                " shared_keys=" + std::to_string(counts.sharedKeys) +
                                " dead_row_senders=" + std::to_string(deadRowSenders);
    if (counts.unlinkedRows == 0 && counts.zeroDefinitionsInUse == 0 && counts.sharedKeys == 0 &&
        deadRowSenders == 0) {
        log_info("canary", "all clear (" + summary + ", " + std::to_string(tookMs) + "ms)");
        return;
    }
    log_warn("canary", "drift: " + summary + (counts.sharedKeyExamples.empty() ? std::string() : " e.g. " + counts.sharedKeyExamples) +
                           " (" + std::to_string(tookMs) + "ms)");
    // One event per distinct summary, written again once a day while it lasts.
    // 10 Nov 2026: remembered here instead of asked of the database. The old
    // check read most of integrity_events (9 million rows), hit the 3.5 second
    // limit while the host's main lock was held, and could not match when
    // shared key examples were added on the end of the saved text, so it
    // wrote a new row every time in that case.
    const bool alreadyOpen = summary == canaryLastRecorded_ && now - canaryLastRecordedAt_ < 86400;
    if (!alreadyOpen) {
        canaryLastRecorded_ = summary;
        canaryLastRecordedAt_ = now;
        repository_->record_integrity_event(0, "drift_canary", summary + (counts.sharedKeyExamples.empty()
                                                                             ? std::string()
                                                                             : "; shared keys e.g. " + counts.sharedKeyExamples));
    }
#else
    (void)now;
#endif
}

// The "voucher=" line of a load or save answer. Taken as sent, including an
// absent one (an older host, or one that cannot sign): the game then carries
// no voucher and the server's voucher_mode says what that means. Nothing
// here is checked -- the launcher is a courier for it, like the game.
void InventoryManager::adopt_voucher_line(const std::vector<std::string>& lines)
{
    adopt_voucher(line_value(lines, "voucher"));
}

void InventoryManager::adopt_voucher(const std::string& voucher)
{
    // A fresh voucher is a change even when its entries are the same: it
    // carries a later expiry, and the game has to carry THAT one.
    if (voucher != status_.gcVoucher) {
        status_.gcVoucher = voucher;
        voucherChanged_ = true;
        log_debug("invsvc", voucher.empty() ? std::string("host issued no inventory voucher")
                                            : "adopted a new inventory voucher (" + std::to_string(voucher.size()) + " chars)");
    }
    voucherAdoptedAt_ = std::time(nullptr);
}

void InventoryManager::adopt_own_voucher_locked(const std::vector<InventoryItem>& items)
{
    // build_voucher_line returns "voucher=<base64>\n" or nothing.
    std::string line = build_voucher_line(status_.steamId64, status_.inventoryVersion, items);
    if (line.empty()) {
        adopt_voucher(std::string());
        return;
    }
    line.erase(0, std::string("voucher=").size());
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
        line.pop_back();
    }
    adopt_voucher(line);
}

// Makes the secret key that proves which items a player owns, once for each
// host.
bool InventoryManager::ensure_voucher_secret()
{
    if (!voucherSecret_.empty()) {
        return true;
    }
    if (voucherSecretTried_ || !repository_) {
        return false;
    }
    voucherSecretTried_ = true;

    std::string stored;
    if (!repository_->get_voucher_secret(stored)) {
        log_warn("invsvc", "voucher secret could not be read: " + repository_->last_error());
        return false;
    }
    if (stored.empty()) {
        // 32 random bytes as 64 hex characters. std::random_device is the
        // OS's generator on every platform this runs on.
        static const char* hex = "0123456789abcdef";
        std::random_device source;
        std::string fresh;
        fresh.reserve(64);
        for (int i = 0; i < 8; ++i) {
            const unsigned int word = source();
            for (int nibble = 7; nibble >= 0; --nibble) {
                fresh.push_back(hex[(word >> (nibble * 4)) & 0xF]);
            }
        }
        if (!repository_->set_voucher_secret_if_empty(fresh, stored) || stored.empty()) {
            log_warn("invsvc", "voucher secret could not be stored: " + repository_->last_error());
            return false;
        }
        log_info("invsvc", "generated the inventory voucher secret");
    }
    voucherSecret_ = stored;
    // 7 Oct 2026: the secret itself is NOT written to the log any more. It
    // is the one value the game servers trust an inventory by, and a host log
    // gets handed around when something needs looking at. The log now says
    // only that it exists and where to read it.
    log_info("invsvc", "the inventory voucher secret is ready (" + std::to_string(voucherSecret_.size()) +
                           " characters). It is kept in the host database (table host_settings, "
                           "column voucher_secret) and is not shown here. Each game server needs the same value in csgo_gc/config.txt as "
                           "\"voucher_secret\" (and \"voucher_mode\" there: 1 log, 2 strip, 3 kick)");
    return true;
}

// Inventory vouchers (csgo_gc/voucher.h) -- host side.
std::string InventoryManager::build_voucher_line(unsigned long long steamId64, int inventoryVersion,
                                                 const std::vector<InventoryItem>& items)
{
#if CS_HAVE_GC_MINT
    if (!ensure_voucher_secret()) {
        return std::string();
    }

    std::vector<VoucherEntry> entries;
    entries.reserve(items.size());
    for (const InventoryItem& item : items) {
        cs::GcLook look;
        if (!cs::gc_look_of(item, look)) {
            continue;  // not shown to the game at all
        }
        VoucherEntry entry;
        entry.defIndex = static_cast<uint32_t>(look.defIndex);
        entry.paintKit = static_cast<uint32_t>(look.paintKit);
        entry.seed = look.seed < 0 ? VoucherEntry::AnySeed : look.seed;
        entry.hasWear = look.hasWear;
        if (look.hasWear) {
            static_assert(sizeof(float) == sizeof(uint32_t), "float bits");
            std::memcpy(&entry.wearBits, &look.wear, sizeof(float));
        }
        entry.statTrak = look.statTrak;
        entry.customName = look.customName;
        for (int slot = 0; slot < VoucherEntry::StickerSlots; ++slot) {
            entry.stickers[slot] = static_cast<uint32_t>(look.stickers[slot]);
        }
        entries.push_back(std::move(entry));
    }

    const auto now = static_cast<uint64_t>(std::time(nullptr));
    const std::string text = Voucher::Build(steamId64, now, now + static_cast<uint64_t>(kVoucherTtlSeconds),
                                            static_cast<uint64_t>(inventoryVersion), entries, voucherSecret_);
    return "voucher=" + Voucher::Base64Encode(text) + "\n";
#else
    (void)steamId64;
    (void)inventoryVersion;
    (void)items;
    if (!voucherUnavailableLogged_) {
        voucherUnavailableLogged_ = true;
        log_warn("invsvc", "this host build has no mint library, so it cannot sign inventories: "
                           "game servers set to check vouchers will hold every player's items back");
    }
    return std::string();
#endif
}

// ===========================================================================
// 18 Oct 2026: batched mints -- `mint_unbox_batch` and `mint_tradeup_batch`.
//
// One request opens up to kMaxMintBatchUnboxes containers or runs up to
// kMaxMintBatchContracts contracts, in ONE transaction (mint_batch). Each unit
// is still its own mint in every way that matters afterwards: its own
// idempotency key, its own roll on the same odds profile, its own consumed
// rows, item and mint_events row. What is shared is the cost: one round trip,
// one load of every input, one set of statements, one version bump.
//
// Bodies, after the usual header lines:
//   unbox:   uid= / crate= / crate_name=, one triple per container, in order
//   tradeup: contract=<uid>, then that contract's input= / input_name= lines
//
// A unit the roll refuses (a container with no loot list, a contract the GC
// rules out) is refused ALONE and named on a UNIT line; nothing of it is
// consumed. A failure to load or consume the inputs fails the whole request
// with nothing written, and the launcher then asks one unit at a time, which
// names the reason per item. An older host answers "Unknown action." and the
// launcher falls back to single requests for good.
//
// Answer: ok=1, version=, batch=1 (replay=1 for a lost answer re-asked), one
//   UNIT<TAB>uid<TAB>ok|refused<TAB>reason   per unit, then the ITEM lines.
// No GCITEM lines: nothing that sends a batch has a game waiting to draw.
// ===========================================================================
std::string InventoryManager::handle_mint_batch_locked(const std::string& action,
                                                       const std::vector<std::string>& lines,
                                                       unsigned long long steamId64, bool adminOdds)
{
#ifndef CS_ADMIN_BUILD
    (void)action;
    (void)lines;
    (void)steamId64;
    (void)adminOdds;
    return error_response("This launcher build cannot host the inventory service.");
#else
    MintService& mint = MintService::instance();
    const bool unboxBatch = action == "mint_unbox_batch";

    struct PendingUnit {
        std::string uid;
        std::vector<long long> ids;
        std::vector<std::string> names;
    };
    std::vector<PendingUnit> pending;

    if (unboxBatch) {
        const std::vector<std::string> uids = line_values(lines, "uid");
        const std::vector<std::string> crates = line_values(lines, "crate");
        const std::vector<std::string> names = line_values(lines, "crate_name");
        if (uids.empty() || uids.size() > kMaxMintBatchUnboxes) {
            return error_response("A batch opens between 1 and " + std::to_string(kMaxMintBatchUnboxes) +
                                  " containers.");
        }
        if (crates.size() != uids.size() || (!names.empty() && names.size() != uids.size())) {
            return error_response("Every container in a batch needs its own idempotency key.");
        }
        for (std::size_t i = 0; i < uids.size(); ++i) {
            PendingUnit unit;
            unit.uid = uids[i];
            unit.ids.push_back(std::strtoll(crates[i].c_str(), nullptr, 10));
            if (!names.empty()) {
                unit.names.push_back(names[i]);
            }
            pending.push_back(std::move(unit));
        }
    } else {
        // In order: `contract=` opens a contract, its inputs follow it.
        for (const std::string& line : lines) {
            if (line.rfind("contract=", 0) == 0) {
                PendingUnit unit;
                unit.uid = line.substr(9);
                pending.push_back(std::move(unit));
            } else if (line.rfind("input_name=", 0) == 0) {
                if (pending.empty()) {
                    return error_response("A contract's inputs must follow its contract= line.");
                }
                pending.back().names.push_back(line.substr(11));
            } else if (line.rfind("input=", 0) == 0) {
                if (pending.empty()) {
                    return error_response("A contract's inputs must follow its contract= line.");
                }
                pending.back().ids.push_back(std::strtoll(line.c_str() + 6, nullptr, 10));
            }
        }
        if (pending.empty() || pending.size() > kMaxMintBatchContracts) {
            return error_response("A batch runs between 1 and " + std::to_string(kMaxMintBatchContracts) +
                                  " contracts.");
        }
        for (const PendingUnit& unit : pending) {
            if (unit.ids.size() != 10 && unit.ids.size() != 5) {
                return error_response("A contract takes 10 items, or 5 for the Covert contract.");
            }
            if (!unit.names.empty() && unit.names.size() != unit.ids.size()) {
                return error_response("Every contract input needs its name, or none do.");
            }
        }
    }

    std::vector<std::string> uids;
    std::vector<long long> allIds;
    for (const PendingUnit& unit : pending) {
        if (unit.uid.size() != 32) {
            return error_response("Malformed idempotency key.");
        }
        for (long long dbItemId : unit.ids) {
            if (dbItemId <= 0) {
                return error_response("That request names an item that does not exist.");
            }
            allIds.push_back(dbItemId);
        }
        uids.push_back(unit.uid);
    }

    const auto describe = [](std::ostringstream& out, const std::string& uid, bool ok, const std::string& reason) {
        out << "UNIT\t" << uid << '\t' << (ok ? "ok" : "refused") << '\t' << encode_field(reason) << '\n';
    };

    // ---- a lost answer, asked again -------------------------------------
    //
    // BEFORE the inputs are loaded: a batch that committed has consumed them,
    // and load_items_for_mint would refuse a request whose only fault is that
    // its first answer never arrived.
    {
        std::unordered_map<std::string, long long> found;
        if (!repository_->find_client_uids(uids, found)) {
            return error_response("Mint lookup failed: " + repository_->last_error());
        }
        if (!found.empty()) {
            if (found.size() != uids.size()) {
                return error_response("mixed replay: some of those idempotency keys already exist");
            }
            repository_->record_integrity_event(steamId64, "mint_replay",
                                                action + " of " + std::to_string(uids.size()) +
                                                    " replayed with uid " + uids.front());
            int version = 0;
            repository_->get_inventory_version(steamId64, version);
            std::ostringstream response;
            response << "ok=1\nversion=" << version << "\nbatch=1\nreplay=1\n";
            std::vector<InventoryItem> stored(pending.size());
            for (std::size_t i = 0; i < pending.size(); ++i) {
                std::string loadError;
                if (!repository_->load_minted_item(steamId64, found.at(pending[i].uid), stored[i], loadError)) {
                    return error_response("Replay failed: " + loadError);
                }
                stored[i].clientUid = pending[i].uid;
                describe(response, pending[i].uid, true, std::string());
            }
            for (const InventoryItem& item : stored) {
                append_item_line(response, item);
            }
            return response.str();
        }
    }

    // ---- every input at once: ownership, liveness, locks, units, trades ---
    std::vector<InventoryItem> loaded;
    {
        std::string loadError;
        if (!repository_->load_items_for_mint(steamId64, allIds, loaded, loadError)) {
            return error_response(loadError);
        }
        if (loaded.size() != allIds.size()) {
            return error_response("That request names no usable items.");
        }
    }
    // M24: the name the launcher believes each id is, as the single path checks.
    {
        std::size_t k = 0;
        for (const PendingUnit& unit : pending) {
            for (std::size_t j = 0; j < unit.ids.size(); ++j, ++k) {
                if (j >= unit.names.size() || unit.names[j].empty() || unit.names[j] == loaded[k].itemName) {
                    continue;
                }
                repository_->record_integrity_event(
                    steamId64, "mint_input_mismatch",
                    "the launcher named row " + std::to_string(unit.ids[j]) + " as '" + unit.names[j] +
                        "' but it is '" + loaded[k].itemName + "'");
                return error_response("the launcher and the host disagree about which item '" + unit.names[j] +
                                      "' is (the host holds '" + loaded[k].itemName +
                                      "' under that id); nothing was consumed - restart the launcher and try again");
            }
        }
    }

    // ---- roll each unit -------------------------------------------------
    std::vector<InventoryRepository::MintUnit> units;
    std::vector<std::pair<std::string, std::string>> refused;  // uid, why
    std::unordered_set<std::string> containerRefusalsLogged;
    {
        std::size_t k = 0;
        for (const PendingUnit& unit : pending) {
            const std::vector<InventoryItem> inputs(loaded.begin() + static_cast<std::ptrdiff_t>(k),
                                                    loaded.begin() + static_cast<std::ptrdiff_t>(k + unit.ids.size()));
            k += unit.ids.size();

            MintedItem result;
            std::string why;
            InventoryRepository::MintUnit minted;
            if (unboxBatch) {
                const InventoryItem& crate = inputs.front();
                if (!mint.is_container(crate)) {
                    why = mint.container_refusal(crate);
                    // One integrity event per container NAME per batch: the
                    // single path files one per ask, and the launcher stops
                    // asking about a name after its first refusal.
                    if (containerRefusalsLogged.insert(crate.itemName).second) {
                        repository_->record_integrity_event(
                            steamId64, "implausible_item",
                            "tried to open '" + crate.itemName + "', which has no loot list: " + why);
                        log_warn("mint", "unbox refused for " + std::to_string(steamId64) + ": " + why);
                    }
                    refused.emplace_back(unit.uid, why);
                    continue;
                }
                if (!mint.unbox(crate, adminOdds, unit.uid, result, why)) {
                    refused.emplace_back(unit.uid, why.empty() ? std::string("the roll failed") : why);
                    continue;
                }
                minted.kind = "unbox";
                minted.detail = crate.itemName + " -> " + result.item.itemName;
            } else {
                const bool redContract = inputs.size() == 5;
                bool finishless = false;
                for (const InventoryItem& input : inputs) {
                    int paintKit = input.paintKit;
                    if (paintKit == 0) {
                        if (const ItemCatalogEntry* entry = InventoryRepository::catalog_entry(input.itemName)) {
                            paintKit = entry->paintKitId;
                        }
                    }
                    if (paintKit == 0 || input.itemType != InventoryItemType::Skin) {
                        refused.emplace_back(unit.uid, "'" + input.itemName + "' has no finish (a vanilla knife, a "
                                                       "base weapon, a sticker or a collectible cannot be used in a "
                                                       "contract). Nothing was consumed.");
                        finishless = true;
                        break;
                    }
                }
                if (finishless) {
                    continue;
                }
                if (!mint.trade_up(inputs, redContract, unit.uid, result, why)) {
                    refused.emplace_back(unit.uid, why.empty() ? std::string("the contract failed") : why);
                    continue;
                }
                minted.kind = redContract ? "red_tradeup" : "tradeup";
                minted.detail = std::to_string(inputs.size()) + " in -> " + result.item.itemName;
            }
            minted.consumeDbItemIds = unit.ids;
            minted.minted.ownerSteamId = steamId64;
            minted.minted.item = result.item;
            units.push_back(std::move(minted));
        }
    }

    // ---- one transaction for everything that rolled ---------------------
    int version = 0;
    bool replay = false;
    if (!units.empty()) {
        std::string mintError;
        if (!repository_->mint_batch(steamId64, adminOdds ? "admin3x" : "base", units, replay, version,
                                     mintError)) {
            return error_response(mintError);
        }
        if (replay) {
            // Our own earlier attempt won the race inside the transaction:
            // describe what IS stored, never the fresh rolls (see mint_items'
            // caller for why that distinction produced "dupes").
            repository_->record_integrity_event(steamId64, "mint_replay",
                                                action + " raced its own earlier attempt");
            for (InventoryRepository::MintUnit& unit : units) {
                InventoryItem stored;
                std::string loadError;
                if (!repository_->load_minted_item(steamId64, unit.minted.item.dbItemId, stored, loadError)) {
                    return error_response("Replay failed: " + loadError);
                }
                stored.clientUid = unit.minted.item.clientUid;
                unit.minted.item = stored;
            }
        } else {
            if (unboxBatch) {
                note_unbox_streak_locked(steamId64, adminOdds);
            }
            // One nudge for the whole batch (it carries nothing anyway).
            if (eventBroadcaster_) {
                broadcast_coalesced("mint.event", "{}");
            }
        }
    } else {
        repository_->get_inventory_version(steamId64, version);
    }
    repository_->touch_player_last_seen(steamId64);

    std::ostringstream response;
    response << "ok=1\nversion=" << version << "\nbatch=1\n";
    if (replay) {
        response << "replay=1\n";
    }
    for (const InventoryRepository::MintUnit& unit : units) {
        describe(response, unit.minted.item.clientUid, true, std::string());
    }
    for (const auto& [uid, why] : refused) {
        describe(response, uid, false, why);
    }
    for (const InventoryRepository::MintUnit& unit : units) {
        append_item_line(response, unit.minted.item);
    }
    return response.str();
#endif
}

#ifdef CS_ADMIN_BUILD

// The mint part of handle_service_request_locked (which still decides that a
// request belongs here: its "mintAction" list). Same lock, same order of checks.
std::string InventoryManager::handle_mint_action_locked(
        const std::string& action, const std::vector<std::string>& lines,
        unsigned long long steamId64, const std::string& presentedToken)
{
        // 7 Oct 2026: through the short per-player memory of the token
        // (player_token_matches_locked) -- the same check, one database read
        // fewer on nearly every request.
        bool tokenMatches = false;
        if (!player_token_matches_locked(steamId64, presentedToken, tokenMatches)) {
            return error_response("Identity lookup failed: " + repository_->last_error());
        }
        if (!tokenMatches) {
            return error_response("Identity token mismatch — load the inventory first to register this launcher.");
        }

        MintService& mint = MintService::instance();
        if (!mint.available()) {
            // Decision 1, at its plainest: no offline path, no client-side
            // fallback, and nothing consumed. The action fails visibly.
            return error_response(mint.status());
        }

        // M24 (Phase 3.5): the schema handshake. The GC names the files it
        // rolled the request against; a request from files this host does not
        // share is refused before anything is consumed. A request that names
        // NO schema is from a DLL older than this check ❓ -- accepted, and
        // logged, until every player is on the shipped pair.
        {
            // "<items_game>-<unusual_loot_lists>", one FNV-1a 64 per file.
            // Only items_game.txt gates: it is what the client must share to
            // DRAW what the host rolled. The loot lists decide what the host
            // rolls and the client never rolls, so a difference there is
            // logged (once per player per host start) and allowed.
            const std::string theirs = line_value(lines, "schema");
            const std::string ours = mint.schema_hash();
            const auto halves = [](const std::string& hash) {
                const std::size_t dash = hash.find('-');
                return std::make_pair(hash.substr(0, dash),
                                      dash == std::string::npos ? std::string() : hash.substr(dash + 1));
            };
            const auto [theirItems, theirLoot] = halves(theirs);
            const auto [ourItems, ourLoot] = halves(ours);
            if (!theirs.empty() && !ours.empty() && theirItems != ourItems) {
                log_warn("mint", action + " refused for " + std::to_string(steamId64) +
                                     ": items_game.txt " + theirItems + " does not match the host's " + ourItems +
                                     " (loot lists " + theirLoot + " / " + ourLoot + ")");
                repository_->record_integrity_event(steamId64, "schema_mismatch",
                                                    action + " from items_game " + theirItems + ", host has " +
                                                        ourItems);
                return error_response("Your game's items_game.txt is not the one this host rolls from "
                                      "(yours " + theirItems.substr(0, 8) + ", host " + ourItems.substr(0, 8) +
                                      "). Update the game files from the launcher and try again. "
                                      "Nothing was consumed.");
            }
            if (!theirs.empty() && !ours.empty() && !ourLoot.empty() && theirLoot != ourLoot) {
                static std::unordered_set<unsigned long long> lootMismatchLogged;
                if (lootMismatchLogged.insert(steamId64).second) {
                    log_warn("mint", std::to_string(steamId64) + "'s unusual_loot_lists.txt (" + theirLoot +
                                         ") differs from the host's (" + ourLoot +
                                         "); allowed - the host rolls, the client only draws");
                }
            }
            if (theirs.empty()) {
                log_debug("mint", action + " from " + std::to_string(steamId64) +
                                      " named no schema (an older csgo_gc); accepted");
            }
        }

        // 6 Nov 2026: the Season Pass from the game -- a tier claimed on
        // its pass page, Stars spent in its Armory. The token, the mint
        // library and the schema handshake above apply; the odds profile does
        // not (the pass and the Armory roll the same for everyone). 10 Nov
        // 2026: answered BEFORE the odds reads below, which it never used --
        // two or three database reads fewer while everyone else waits on the
        // host lock for this answer (the Armory's "item not retrievable" fix).
        if (action == "mint_pass_claim" || action == "mint_op_redeem") {
            repository_->touch_player_last_seen(steamId64);
            return pass_action_locked(action, steamId64, lines);
        }

        // Whose odds? The database's answer about the REQUESTER, asked here and
        // never taken from the request. A player build, a patched client and a
        // hand-written HTTP call all get the same answer.
        AdminPermissions perms;
        bool isAdmin = false;
        repository_->get_admin_permissions(steamId64, perms, isAdmin);
        // TWO answers, both the host's own, and both required.
        //
        // Being on admin_whitelist says this requester MAY roll the admin
        // profile; host_settings.admin_odds_enabled says the profile is
        // switched on at all. The switch can only take the boost away -- it is
        // ANDed with the whitelist, never ORed, so no setting anywhere can
        // hand boosted odds to somebody the whitelist did not name.
        //
        // A failed read leaves `boostEnabled` false: if the host cannot tell
        // whether the boost is on, the answer is that it is off. Nobody is
        // owed better-than-published odds, and a database blip must not be a
        // way to get them.
        bool boostEnabled = false;
        repository_->admin_odds_enabled(boostEnabled);
        // ...and the admin's OWN toggle (2026-09-06): each admin can step off
        // the boosted profile from their launcher's settings. Three answers,
        // all the host's, all ANDed: whitelist, host switch, own toggle.
        bool ownBoost = false;
        if (isAdmin) {
            repository_->admin_odds_preference(steamId64, ownBoost);
        }
        const bool adminOdds = isAdmin && boostEnabled && ownBoost;

        // 18 Oct 2026: many containers, or many contracts, in one request
        // (the launcher's quick open and auto trade-up). Everything above --
        // the token, the mint library, the schema handshake and whose odds
        // -- is shared with the single actions; the rest is its own.
        if (action == "mint_unbox_batch" || action == "mint_tradeup_batch") {
            return handle_mint_batch_locked(action, lines, steamId64, adminOdds);
        }

        const std::vector<std::string> uids = line_values(lines, "uid");
        // 18 Oct 2026: a purchase may carry up to kMaxMintPurchaseUnits (the
        // admin shelf's 1,000 in one request; mint_items writes them in a
        // handful of multi-row statements). Everything else keeps 64.
        const std::size_t maxUnits = action == "mint_purchase" ? InventoryManager::kMaxMintPurchaseUnits
                                                               : InventoryManager::kMaxMintUnits;
        if (uids.empty() || uids.size() > maxUnits) {
            return error_response("A mint request needs between 1 and " + std::to_string(maxUnits) +
                                  " idempotency keys.");
        }
        for (const auto& uid : uids) {
            if (uid.size() != 32) {
                return error_response("Malformed idempotency key.");
            }
        }

        InventoryRepository::MintRequest request;
        request.requesterSteamId = steamId64;
        // Recorded per mint, and read back by the integrity panel. It names
        // the profile the roll ACTUALLY used, which is why it is derived from
        // `adminOdds` (whitelist AND switch) rather than from isAdmin: an
        // admin who unboxed while the switch was off rolled the base table and
        // must be measured against the base table forever after.
        request.oddsProfile = adminOdds ? "admin3x" : "base";

        std::vector<InventoryRepository::MintedRow> minted;
        std::vector<std::string> gcItemLines;
        std::string mintError;

        // ---- resolve and load the inputs, whatever the action -------------
        const auto resolve_inputs = [&](const char* key, std::vector<InventoryItem>& itemsOut,
                                        std::string& errorOut) {
            std::vector<long long> dbIds;
            for (const auto& value : line_values(lines, key)) {
                const long long dbItemId = std::strtoll(value.c_str(), nullptr, 10);
                if (dbItemId <= 0) {
                    errorOut = "That request names an item that does not exist.";
                    return false;
                }
                dbIds.push_back(dbItemId);
            }
            if (dbIds.empty() || dbIds.size() > kMaxMintInputs) {
                errorOut = "That request names no usable items.";
                return false;
            }
            // Ownership, liveness, trade locks and casket membership -- all
            // proved against the database, here, whatever the launcher said.
            if (!repository_->load_items_for_mint(steamId64, dbIds, itemsOut, errorOut)) {
                return false;
            }
            // M24: the launcher says which item it BELIEVES each id is
            // (`<key>_name=`, one per id, same order). A row that loads under
            // a different name is a translation that landed on the wrong row
            // -- the thing that produced "has no paint kit" for a skin and
            // once consumed the wrong item -- and it is refused here, before
            // anything is rolled or consumed, with an integrity event so the
            // aliasing is counted rather than guessed at. Older launchers
            // send no names and are not checked.
            const std::vector<std::string> names = line_values(lines, std::string(key) + "_name");
            if (!names.empty() && names.size() == itemsOut.size()) {
                for (std::size_t i = 0; i < itemsOut.size(); ++i) {
                    if (names[i].empty() || names[i] == itemsOut[i].itemName) {
                        continue;
                    }
                    repository_->record_integrity_event(
                        steamId64, "mint_input_mismatch",
                        "the launcher named row " + std::to_string(dbIds[i]) + " as '" + names[i] +
                            "' but it is '" + itemsOut[i].itemName + "'");
                    errorOut = "the launcher and the host disagree about which item '" + names[i] +
                               "' is (the host holds '" + itemsOut[i].itemName +
                               "' under that id); nothing was consumed - restart the launcher and try again";
                    return false;
                }
            }
            request.consumeDbItemIds = dbIds;
            return true;
        };

        if (action == "mint_unbox") {
            std::vector<InventoryItem> inputs;
            if (!resolve_inputs("crate", inputs, mintError)) {
                return error_response(mintError);
            }
            if (inputs.size() != 1) {
                return error_response("An unbox opens exactly one container.");
            }
            if (!mint.is_container(inputs.front())) {
                // Named in full: the catalog name, the def the schema was
                // asked about and the file it was asked against. The short
                // "not a container" hid which row the launcher had named
                // (M18) behind what read like a player-side mistake.
                const std::string why = mint.container_refusal(inputs.front());
                repository_->record_integrity_event(
                    steamId64, "implausible_item",
                    "tried to open '" + inputs.front().itemName + "', which has no loot list: " + why);
                log_warn("mint", "unbox refused for " + std::to_string(steamId64) + ": " + why);
                return error_response(why);
            }

            MintedItem result;
            if (!mint.unbox(inputs.front(), adminOdds, uids.front(), result, mintError)) {
                return error_response(mintError);
            }

            request.kind = "unbox";
            request.detail = inputs.front().itemName + " -> " + result.item.itemName;
            InventoryRepository::MintedRow row;
            row.ownerSteamId = steamId64;
            row.item = result.item;
            minted.push_back(std::move(row));
            gcItemLines.push_back(result.gcItemLine);

        } else if (action == "mint_tradeup") {
            std::vector<InventoryItem> inputs;
            if (!resolve_inputs("input", inputs, mintError)) {
                return error_response(mintError);
            }
            // 10 is the stock contract; 5 is the custom Covert -> gold one
            // (RED_TRADE_UPS.md). The count is the only discriminator the
            // client's own recipe id is not reliable enough to be.
            const bool redContract = inputs.size() == 5;
            if (inputs.size() != 10 && !redContract) {
                return error_response("A contract takes 10 items, or 5 for the Covert contract.");
            }
            // M24 (Phase 3.4): the guard before the library, host side. A row
            // whose finish is unknown -- no paint kit on the row and none in
            // any catalog for its name -- is refused by name here, before
            // anything is consumed, instead of coming back from the roll as
            // "has no paint kit" for a number the player never saw.
            for (const InventoryItem& input : inputs) {
                int paintKit = input.paintKit;
                if (paintKit == 0) {
                    if (const ItemCatalogEntry* entry = InventoryRepository::catalog_entry(input.itemName)) {
                        paintKit = entry->paintKitId;
                    }
                }
                if (paintKit == 0 || input.itemType != InventoryItemType::Skin) {
                    return error_response("'" + input.itemName + "' has no finish (a vanilla knife, a base "
                                          "weapon, a sticker or a collectible cannot be used in a contract). "
                                          "Nothing was consumed.");
                }
            }

            MintedItem result;
            if (!mint.trade_up(inputs, redContract, uids.front(), result, mintError)) {
                return error_response(mintError);
            }

            request.kind = redContract ? "red_tradeup" : "tradeup";
            request.detail = std::to_string(inputs.size()) + " in -> " + result.item.itemName;
            InventoryRepository::MintedRow row;
            row.ownerSteamId = steamId64;
            row.item = result.item;
            minted.push_back(std::move(row));
            gcItemLines.push_back(result.gcItemLine);

        } else if (action == "mint_purchase") {
            // 7 Oct 2026: A REPEAT OF A PURCHASE THAT ALREADY WENT THROUGH is
            // recognised first, before any of the checks below. The launcher
            // sends a purchase again with the SAME keys when the first answer
            // was lost. The transaction has always refused to charge or mint
            // twice for one key -- but the request never reached it if, in
            // the seconds between, the flash round had closed or sold its
            // last unit, the shelf had changed or the weekly unlock had been
            // lost: the repeat was refused as if nothing had been bought,
            // when the player had paid and held the item. A repeat is now
            // handed straight to the transaction, which answers with the
            // stored items and takes nothing (price 0 here, and its replay
            // path charges nothing whatever the price).
            bool purchaseRepeat = false;
            {
                bool firstKeyStored = false;
                if (repository_->client_uid_exists(uids.front(), firstKeyStored) && firstKeyStored) {
                    purchaseRepeat = true;
                    for (const std::string& uid : uids) {
                        InventoryRepository::MintedRow row;
                        row.ownerSteamId = steamId64;
                        row.item.clientUid = uid;
                        minted.push_back(std::move(row));
                    }
                    request.kind = "purchase";
                    request.priceCents = 0;
                    request.detail = "repeat of an earlier purchase";
                }
            }
            if (!purchaseRepeat) {
            // No inputs to consume; the wallet is the input, and the price is
            // the HOST's. This is where the wallet becomes authoritative.
            const std::vector<std::string> defs = line_values(lines, "def");
            if (defs.size() != uids.size()) {
                return error_response("Every purchased unit needs its own idempotency key.");
            }
            if (!sheetPriceLookup_) {
                return error_response("This host has no price sheet installed, so it cannot sell.");
            }

            // ---- the SHOP's price, when this is a shop purchase -----------
            //
            // Every caller of mint_purchase sells a container at the price
            // sheet's own valuation -- the in-game store, and (since 6 Nov
            // 2026) the launcher's shop, which now stocks every priced case,
            // capsule and souvenir package at the sheet. There is no curated
            // shelf, no per-player shelf and no key surcharge any more: the
            // sheet figure IS the price, for everyone, and it is computed
            // HERE from `def` -- never read from the request -- so a client
            // cannot name a cheap item and mint an expensive one, nor name
            // its own price.
            //
            // `shop=1` still marks the launcher's shop, for the two things
            // the sheet cannot price: `flash=<id>` narrows the purchase to one
            // live flash round (its own discounted figure, one unit under the
            // stock claim), and the tools shelf (name tag, storage unit) sells
            // at the fixed prices in shop_tools.hpp. A launcher that sends a
            // plain container with or without `shop=1` is charged the same.
            //
            // THE WEEKLY UNLOCK IS GONE TOO (6 Nov 2026; shop_unlock.hpp was
            // "play N matches this week to buy a container", 24 Sep - 6 Nov).
            // Nothing is gated: a signed-in player with the money buys.
            const bool shopMode = line_value(lines, "shop") == "1";
            const unsigned long long shopFlashId =
                shopMode ? std::strtoull(line_value(lines, "flash").c_str(), nullptr, 10) : 0;

            const FlashRoundRow* shopFlashRound = nullptr;
            FlashRoundRow shopFlashRow;
            if (shopFlashId != 0) {
                // The round BY ID, not from the live list. The launcher
                // has already claimed this purchase's unit under the row
                // lock (claim_flash_stock), and that claim is the only
                // stock check there is. Reading the live list here -- as
                // this did until 2026-09-12 -- re-applied the
                // stock_sold<stock_total filter AFTER the claim had moved
                // the counter, so the last unit of every round was refused
                // as "no longer running", released, and offered again:
                // rounds sat at 99/100 until their clock ran out. The
                // window and the cancellation are still checked, because
                // the claim's own checks were a moment ago and a pull can
                // land in between.
                if (!repository_->get_flash_round(shopFlashId, shopFlashRow)) {
                    return error_response("Flash rounds failed: " + repository_->last_error());
                }
                if (shopFlashRow.flashId == 0) {
                    return error_response("That flash round does not exist.");
                }
                const std::time_t nowSeconds = std::time(nullptr);
                if (shopFlashRow.cancelledAt != 0) {
                    return error_response("That flash round has been pulled.");
                }
                if (nowSeconds < shopFlashRow.startsAt || nowSeconds >= shopFlashRow.endsAt) {
                    return error_response("That flash round is no longer running.");
                }
                shopFlashRound = &shopFlashRow;
                if (defs.size() != 1) {
                    // The stock claim is one unit under a row lock, and a
                    // multi-unit claim path does not exist deliberately.
                    return error_response("A flash round sells one unit per purchase.");
                }
            }

            // The price of one minted unit, in US cents: the bare sheet, a
            // tool's fixed price, or the flash round's discounted figure.
            // -1 (or 0) is "not for sale here" and refuses the whole
            // purchase before anything is written or charged.
            // 20 Dec 2026 (review; the owner, "25 ye"): the price of one unit the
            // player was shown ("expect="). The buy is refused when this host's
            // price is higher, and refused outright without one: a launcher
            // from before this change shows the sheet's price, not the week's.
            const std::string expectText = line_value(lines, "expect");
            if (const std::string refusal = HostShopPrices::missing_price_refusal({expectText}, 1); !refusal.empty()) {
                return error_response(refusal);
            }
            const long long expectedUnitCents = std::max(0LL, std::strtoll(expectText.c_str(), nullptr, 10));
            const bool weeklyPrices = HostShopPrices::instance().configured();
            const auto shop_unit_price = [&](const std::string& itemName) -> long long {
                // 20 Dec 2026: this week's shop price (CSFloat, else the sheet,
                // fixed for the week: host_shop_prices.hpp) when the host has
                // one; the sheet otherwise, as before.
                const long long weekCents = weeklyPrices ? HostShopPrices::instance().week_cents(itemName) : 0;
                const long long sheetCents = weekCents > 0 ? weekCents : sheetPriceLookup_(itemName);
                if (!shopMode) {
                    return sheetCents;
                }
                // The tools shelf: a name tag and a storage unit, at the fixed
                // prices in shop_tools.hpp -- the same file the launcher's
                // shelf quotes from. Not on the sheet, and never sold out of a
                // flash round.
                if (const long long toolCents = cs::shop_tool_price_cents(itemName); toolCents > 0) {
                    return shopFlashRound != nullptr ? -1 : toolCents;
                }
                if (shopFlashRound != nullptr) {
                    if (shopFlashRound->itemName != itemName) {
                        return -1;  // the round does not sell this
                    }
                    // 20 Dec 2026: fixed for the whole round, the first time it
                    // is priced (the weekly table, else the sheet).
                    if (weeklyPrices) {
                        return HostShopPrices::instance().flash_cents(*shopFlashRound);
                    }
                    return sheetCents > 0
                        ? flash_price_cents(sheetCents, shopFlashRound->priceOffsetPercent)
                        : static_cast<long long>(shopFlashRound->price);
                }
                // The sheet's own figure -- the same one the launcher's shop
                // drew on the card (bridge_commands: shop/catalog).
                return sheetCents;
            };

            long long total = 0;
            std::string detail;
            for (std::size_t i = 0; i < defs.size(); ++i) {
                MintedItem result;
                if (!mint.purchase(std::atoi(defs[i].c_str()), uids[i], result, mintError)) {
                    return error_response(mintError);
                }
                // Nothing has been written yet: the rows are inserted and the
                // wallet debited in one transaction after this loop, so a
                // refusal here takes nothing and charges nothing.
                const long long price = shop_unit_price(result.item.itemName);
                if (price <= 0) {
                    return error_response("'" + result.item.itemName + "' is not for sale here.");
                }
                if (price > expectedUnitCents) {
                    // Nothing written, nothing charged: the launcher frees the
                    // flash unit it claimed and the player looks again.
                    return error_response("The price has changed since you looked. Look at the shop again.");
                }
                total += price;
                detail += (detail.empty() ? "" : ", ") + result.item.itemName;

                InventoryRepository::MintedRow row;
                row.ownerSteamId = steamId64;
                row.item = result.item;
                minted.push_back(std::move(row));
                gcItemLines.push_back(result.gcItemLine);
            }

            request.kind = "purchase";
            request.priceCents = total;
            request.detail = detail;
            // 7 Oct 2026: the round, so the transaction uses up the unit this
            // player is holding and refuses a purchase that holds none.
            request.flashId = shopFlashRound != nullptr ? shopFlashRound->flashId : 0;
            }  // !purchaseRepeat

        } else if (action == "mint_sticker") {
            // 6 Nov 2026: ONE STICKER, BY KIT, AT THE SHEET -- the sticker
            // studio's "pay for a sticker you don't have". The mint library
            // sells by items_game def index, and every sticker is def 1209
            // with the kit riding in an attribute, so `mint_purchase` cannot
            // sell one: this builds the item the way an admin grant does
            // (build_grant_items, from the catalog entry the kit names) and
            // then goes through exactly the purchase transaction -- the same
            // wallet debit, the same idempotent uids, the same replay.
            //
            //   kit=<sticker kit>   one line per unit, paired with uid= in order
            //
            // The NAME and the PRICE are the host's: the kit picks a catalog
            // entry here and the sheet prices that entry's name, so a launcher
            // cannot name a cheap sticker and receive a dear one, nor name its
            // own price. At most kGcStickerSlots units, because that is the
            // most one craft can place; a shop that sells stickers by the
            // hundred is a different feature.
            //
            // A repeat (the same uids again after a lost answer) is handed to
            // the transaction with nothing priced, exactly as a purchase is.
            bool stickerRepeat = false;
            {
                bool firstKeyStored = false;
                if (repository_->client_uid_exists(uids.front(), firstKeyStored) && firstKeyStored) {
                    stickerRepeat = true;
                    for (const std::string& uid : uids) {
                        InventoryRepository::MintedRow row;
                        row.ownerSteamId = steamId64;
                        row.item.clientUid = uid;
                        minted.push_back(std::move(row));
                    }
                    request.kind = "purchase";
                    request.priceCents = 0;
                    request.detail = "repeat of an earlier sticker purchase";
                }
            }
            if (!stickerRepeat) {
                const std::vector<std::string> kits = line_values(lines, "kit");
                if (kits.size() != uids.size()) {
                    return error_response("Every purchased sticker needs its own idempotency key.");
                }
                if (kits.size() > static_cast<std::size_t>(kGcStickerSlots)) {
                    return error_response("At most " + std::to_string(kGcStickerSlots) +
                                          " stickers are bought in one go.");
                }
                if (!sheetPriceLookup_) {
                    return error_response("This host has no price sheet installed, so it cannot sell.");
                }

                // The sticker entries by kit, built once: ten thousand of
                // them in the generated catalog (ITEM_CATALOG, plus the
                // hand-added EXTRA_ITEM_CATALOG), which is static data, so
                // the pointers live as long as the process.
                static const std::unordered_map<int, const cs::ItemCatalogEntry*> stickersByKit = []() {
                    std::unordered_map<int, const cs::ItemCatalogEntry*> byKit;
                    const auto take = [&byKit](const cs::ItemCatalogEntry& entry) {
                        if (entry.collection == std::string_view("Stickers") && entry.defIndex > 0) {
                            byKit.emplace(entry.defIndex, &entry);
                        }
                    };
                    for (const cs::ItemCatalogEntry& entry : cs::ITEM_CATALOG) take(entry);
                    for (const cs::ItemCatalogEntry& entry : cs::EXTRA_ITEM_CATALOG) take(entry);
                    return byKit;
                }();

                // 20 Dec 2026 (the owner, "24 - b"): the studio sells at the weekly
                // price (HostShopPrices::sticker_buy_cents) when the host has one.
                // The launcher sends the price each sticker was shown at
                // ("expect=", one per kit) and is refused if the host's is
                // higher. Without them (a launcher from before this change)
                // the buy is refused (the owner, "25 ye").
                const std::vector<std::string> expects = line_values(lines, "expect");
                if (const std::string refusal = HostShopPrices::missing_price_refusal(expects, kits.size());
                    !refusal.empty()) {
                    return error_response(refusal);
                }
                const bool weeklyStickers = HostShopPrices::instance().configured();
                long long total = 0;
                std::string detail;
                for (std::size_t i = 0; i < kits.size(); ++i) {
                    const int kit = std::atoi(kits[i].c_str());
                    const auto found = kit > 0 ? stickersByKit.find(kit) : stickersByKit.end();
                    if (found == stickersByKit.end()) {
                        return error_response("Sticker kit " + kits[i] + " is not in this host's catalog.");
                    }
                    const std::string name(found->second->name);
                    // This week's studio price; without the weekly table the
                    // sheet's, else the flat price.
                    const long long buyNow = static_cast<long long>(std::time(nullptr));
                    const long long price = weeklyStickers
                                                ? HostShopPrices::instance().sticker_buy_cents(name, buyNow)
                                                : sticker_sale_cents(sheetPriceLookup_(name));
                    if (price == HostShopPrices::kBeingPriced) {
                        // Review: CSFloat has just been asked; a waiting price
                        // never goes into the week. Nothing written or charged.
                        HostShopPrices::instance().save_if_changed();
                        return error_response(name + " is being priced, so it can't be bought yet. Try again later.");
                    }
                    if (price > std::strtoll(expects[i].c_str(), nullptr, 10)) {
                        return error_response("The price of " + name +
                                              " has changed since you looked. Reopen the studio and try again.");
                    }
                    GrantSpec spec;
                    spec.catalogName = name;
                    spec.quantity = 1;
                    std::vector<InventoryItem> built;
                    std::string buildError;
                    if (!build_grant_items(spec, built, buildError) || built.size() != 1) {
                        return error_response("'" + name + "' could not be made: " +
                                              (buildError.empty() ? std::string("the catalog refused it") : buildError));
                    }
                    InventoryItem item = std::move(built.front());
                    if (item.itemType != InventoryItemType::Sticker) {
                        return error_response("'" + name + "' is not a sticker.");
                    }
                    item.clientUid = uids[i];
                    item.dbItemId = 0;           // a new row, never a replacement
                    item.equippedState.clear();  // arrives unequipped...
                    item.casketId = 0;           // ...and in the main inventory
                    // kEconItemOrigin_Purchased: what the game is told, the same
                    // as a store purchase the mint library rolls.
                    item.origin = 2;

                    // The GCITEM line a purchase carries, described from the
                    // built item the way a replay describes a stored one.
                    std::string gcLine;
                    std::string lineError;
                    if (!mint.gc_item_line_for_stored(item, "purchase", gcLine, lineError)) {
                        return error_response("'" + name + "' cannot be described to the game: " + lineError);
                    }

                    total += price;
                    detail += (detail.empty() ? "" : ", ") + name;

                    InventoryRepository::MintedRow row;
                    row.ownerSteamId = steamId64;
                    row.item = std::move(item);
                    minted.push_back(std::move(row));
                    gcItemLines.push_back(gcLine);
                }

                HostShopPrices::instance().save_if_changed();  // once per purchase, not per sticker
                request.kind = "purchase";
                request.priceCents = total;
                request.detail = detail;
            }  // !stickerRepeat

        } else {  // mint_gift
            std::vector<InventoryItem> inputs;
            if (!resolve_inputs("gift", inputs, mintError)) {
                return error_response(mintError);
            }
            if (inputs.size() != 1) {
                return error_response("A gift opens exactly one package.");
            }

            // One recipient per roll, in the order the game server's roster
            // gave them. A pallet repeats a recipient, which is what makes it
            // a pallet.
            const std::vector<std::string> recipients = line_values(lines, "recipient");
            if (recipients.size() != uids.size()) {
                return error_response("Every gift roll needs a recipient and an idempotency key.");
            }

            std::vector<MintedItem> results;
            if (!mint.gift(inputs.front(), uids, results, mintError)) {
                return error_response(mintError);
            }

            request.kind = "gift";
            request.detail = inputs.front().itemName + " -> " +
                             std::to_string(results.size()) + " roll(s)";

            for (std::size_t i = 0; i < results.size(); ++i) {
                // The game sends 32-bit ACCOUNT ids; steam ids are what the
                // database keys on.
                const unsigned long long accountId =
                    std::strtoull(recipients[i].c_str(), nullptr, 10);
                if (accountId == 0) {
                    return error_response("A gift recipient was not identified.");
                }
                const unsigned long long recipientSteamId = accountId + kSteamId64Base;

                if (recipientSteamId == steamId64) {
                    return error_response("A gift cannot be opened for yourself. Nothing was consumed.");
                }
                bool recipientExists = false;
                if (!repository_->player_exists(recipientSteamId, recipientExists)) {
                    return error_response("Recipient lookup failed: " + repository_->last_error());
                }
                if (!recipientExists) {
                    return error_response("One of the players that gift would go to is not registered "
                                          "with the community. Nothing was consumed.");
                }

                InventoryRepository::MintedRow row;
                row.ownerSteamId = recipientSteamId;
                row.item = results[i].item;
                minted.push_back(std::move(row));
                // A gift's rolls belong to OTHER players. The opener's own game
                // must not be handed a GCITEM line for them, or it would draw
                // items it does not own.
            }
        }

        // ---- the inventory limit (6 Dec 2026, item_limits.hpp) ------------
        //
        // A purchase that would take the main inventory past the limit is
        // refused before anything is charged, and so is a storage unit past
        // the tenth. A gift package's rolls for a player whose inventory is
        // full are paid to them as wallet money instead (after the mint, so
        // nothing is paid if it fails). Opening a case and trade-ups are not
        // checked: they never add to the count.
        std::vector<InventoryItem> giftRollsPaid;
        std::vector<unsigned long long> giftRollsPaidTo;
        if (request.kind == "purchase" && request.priceCents > 0) {
            long long counted = 0;
            long long unitsBought = 0;
            for (const auto& row : minted) {
                if (row.ownerSteamId == steamId64 && counts_towards_item_limit(row.item)) {
                    ++counted;
                }
                if (row.item.itemName == "Storage Unit") {
                    ++unitsBought;
                }
            }
            if (counted > 0) {
                long long held = 0;
                if (!repository_->count_main_inventory(steamId64, kMainInventoryLimit + 1, held)) {
                    return error_response("Your inventory could not be counted, so nothing was bought: " +
                                          repository_->last_error());
                }
                if (held + counted > kMainInventoryLimit) {
                    const long long room = std::max(0LL, kMainInventoryLimit - held);
                    if (room == 0) {
                        return error_response("Your inventory is full (" + with_commas(kMainInventoryLimit) +
                                              " items). Make room first: quick sell items or put some in a "
                                              "storage unit. Nothing was bought and no money was taken.");
                    }
                    return error_response("That would take your inventory past " +
                                          with_commas(kMainInventoryLimit) + " items. You have room for " +
                                          with_commas(room) + " more. Nothing was bought and no money was taken.");
                }
            }
            if (unitsBought > 0) {
                long long units = 0;
                if (!repository_->count_storage_units(steamId64, units)) {
                    return error_response("Your storage units could not be counted, so nothing was bought: " +
                                          repository_->last_error());
                }
                if (units + unitsBought > kStorageUnitLimit) {
                    return error_response("You can have at most " + std::to_string(kStorageUnitLimit) +
                                          " storage units, and you have " + std::to_string(units) +
                                          ". Nothing was bought and no money was taken.");
                }
            }
        }
        if (request.kind == "gift") {
            std::map<unsigned long long, long long> roomFor;
            std::vector<InventoryRepository::MintedRow> kept;
            for (auto& row : minted) {
                if (!counts_towards_item_limit(row.item)) {
                    kept.push_back(std::move(row));
                    continue;
                }
                auto room = roomFor.find(row.ownerSteamId);
                if (room == roomFor.end()) {
                    long long held = 0;
                    if (!repository_->count_main_inventory(row.ownerSteamId, kMainInventoryLimit + 1, held)) {
                        return error_response("A gift recipient's inventory could not be counted. Nothing was "
                                              "consumed.");
                    }
                    room = roomFor.emplace(row.ownerSteamId, std::max(0LL, kMainInventoryLimit - held)).first;
                }
                if (room->second > 0) {
                    --room->second;
                    kept.push_back(std::move(row));
                } else {
                    giftRollsPaid.push_back(row.item);
                    giftRollsPaidTo.push_back(row.ownerSteamId);
                }
            }
            if (kept.empty()) {
                return error_response("Everyone that gift would go to has a full inventory. Nothing was "
                                      "consumed.");
            }
            minted = std::move(kept);
        }

        bool replay = false;
        int version = 0;
        long long balanceAfter = -1;
        // 8 Nov 2026: a mint the database stopped only because it was busy
        // (statement time limit, lock wait, deadlock) was rolled back whole,
        // so it is run once more after a short pause. The uids make a second
        // run safe: it can never charge or mint twice. Only when the first
        // try was quick enough that a second still answers the launcher in
        // time (it waits 12 seconds).
        const auto mintStartedAt = std::chrono::steady_clock::now();
        bool mintOk = repository_->mint_items(request, minted, replay, version, balanceAfter, mintError);
        if (!mintOk && repository_->last_mint_was_busy()) {
            const long long firstTryMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                             std::chrono::steady_clock::now() - mintStartedAt).count();
            log_warn("mint", action + " for " + std::to_string(steamId64) + " stopped after " +
                                 std::to_string(firstTryMs) + "ms because the database was busy (" +
                                 mintError + ")" + (firstTryMs < 4500 ? "; trying once more" : ""));
            if (firstTryMs < 4500) {
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                mintError.clear();
                replay = false;
                version = 0;
                balanceAfter = -1;
                mintOk = repository_->mint_items(request, minted, replay, version, balanceAfter, mintError);
            }
        }
        if (!mintOk) {
            if (repository_->last_mint_was_busy()) {
                return error_response("The host is very busy right now, so this was stopped before "
                                      "anything changed. Nothing was bought and no money was taken. "
                                      "Please try again in a moment.");
            }
            return error_response(mintError);
        }

        // Gift rolls that did not fit (see the inventory limit above): each
        // recipient is paid for theirs, once per roll (the roll's uid).
        for (std::size_t index = 0; index < giftRollsPaid.size(); ++index) {
            long long cents = 0;
            pay_for_items_that_do_not_fit_locked(giftRollsPaidTo[index], {giftRollsPaid[index]},
                                                 "full:gift:" + giftRollsPaid[index].clientUid, cents);
            if (cents > 0 && eventBroadcaster_) {
                eventBroadcaster_("inv.update",
                                  "{\"steamId\":\"" + std::to_string(giftRollsPaidTo[index]) + "\"}");
            }
        }

        if (replay) {
            // Benign on its own (a lost response), worth counting in bulk.
            repository_->record_integrity_event(
                steamId64, "mint_replay",
                request.kind + " replayed with uid " + uids.front());

            // AN EXACT REPLAY DESCRIBES THE STORED ITEM, NOT THE FRESH ROLL.
            //
            // The roll runs before the repository is asked, so by the time it
            // says "that uid already exists" this handler is holding a SECOND
            // item -- a different float, a different seed, quite possibly a
            // different skin -- with the first one's database id stamped onto
            // it. Sending that down told the game to draw one item while the
            // database held another; the launcher's next cold read of its file
            // showed the truth, which is how it presented as "a dupe of the
            // item from that package". Replays used to be rare (a lost HTTP
            // response). The GC now retries a sent-but-unanswered mint with the
            // same uid by design, so this path is ordinary and has to be exact.
            gcItemLines.clear();
            for (auto& row : minted) {
                InventoryItem stored;
                std::string loadError;
                if (!repository_->load_minted_item(row.ownerSteamId, row.item.dbItemId, stored,
                                                   loadError)) {
                    return error_response("Replay failed: " + loadError);
                }
                row.item = stored;
                if (row.ownerSteamId == steamId64) {
                    std::string line;
                    std::string lineError;
                    if (!mint.gc_item_line_for_stored(stored, request.kind, line, lineError)) {
                        return error_response("Replay failed: " + lineError);
                    }
                    gcItemLines.push_back(line);
                }
            }
        }

        // ---- streak detection, after the fact ----------------------------
        //
        // DETECTION ONLY. Nothing here undoes a mint or changes an odd; it
        // decides whether a row appears in the integrity panel for a person to
        // look at. Compared against the profile the player ACTUALLY rolled on,
        // so an admin's own 2x streak is measured against 2x.
        if (!replay && request.kind == "unbox") {
            note_unbox_streak_locked(steamId64, adminOdds);
        }

        // A nudge for the host's own Minting panel, carrying NOTHING about who
        // or what. Every launcher on the backend receives coordinator events,
        // so a payload naming the player and the item would tell the whole
        // community what everyone else just unboxed. The panel re-reads the
        // feed, and the `mints` action is admin-gated on the server, which is
        // where that decision belongs.
        if (eventBroadcaster_ && !replay) {
            broadcast_coalesced("mint.event", "{}");
        }

        // Recipients of a gift find out through their own version poll; push
        // it so they see it now rather than in ten seconds.
        if (eventBroadcaster_) {
            std::set<unsigned long long> notified;
            for (const auto& row : minted) {
                if (row.ownerSteamId != steamId64 && notified.insert(row.ownerSteamId).second) {
                    eventBroadcaster_("inv.update",
                                      "{\"steamId\":\"" + std::to_string(row.ownerSteamId) + "\"}");
                }
            }
        }

        repository_->touch_player_last_seen(steamId64);

        std::ostringstream response;
        response << "ok=1\nversion=" << version << '\n';
        if (replay) {
            response << "replay=1\n";
        }
        if (balanceAfter >= 0) {
            response << "balanceCents=" << balanceAfter << '\n';
        }
        // WHAT IT COST, as the host decided it. The shop's receipt quotes this
        // rather than the figure the page computed: the launcher may compute a
        // price to DRAW a shelf, but the number on the receipt has to be the
        // number that left the wallet, or the two can come apart the moment an
        // admin moves an offset between the page loading and the click.
        if (request.priceCents > 0) {
            response << "priceCents=" << request.priceCents << '\n';
        }
        // The launcher adopts the ITEM lines into its own state (which is what
        // removes the import->push echo for mints); the GCITEM lines are passed
        // straight through to the game.
        for (const auto& row : minted) {
            if (row.ownerSteamId == steamId64) {
                append_item_line(response, row.item);
            }
        }
        for (const auto& gcItemLine : gcItemLines) {
            response << gcItemLine << '\n';
        }
        return response.str();
}

#endif

}  // namespace cs
