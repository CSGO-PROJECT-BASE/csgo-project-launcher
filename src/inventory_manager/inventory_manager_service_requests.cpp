// ---------------------------------------------------------------------------
// The host's door: every launcher request arrives at handle_service_request and is checked, timed and
// sent to the feature that answers it.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"
#include "csgo_project/account_claim_rules.hpp"
#include "csgo_project/local_coordinator.hpp"

#include "csgo_project/host_web_service.hpp"

namespace cs {

namespace {

// The same answer as line_value(split_lines(text), key) for one key, without
// building the list of lines. `prefix` is the key with its '='.
[[maybe_unused]] std::string body_line_value(const std::string& text, std::string_view prefix)
{
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::size_t lineEnd = end;
        while (lineEnd > start && text[lineEnd - 1] == '\r') {
            --lineEnd;
        }
        if (lineEnd - start >= prefix.size() && text.compare(start, prefix.size(), prefix) == 0) {
            return text.substr(start + prefix.size(), lineEnd - start - prefix.size());
        }
        start = end + 1;
    }
    return {};
}

// 48 hex chars of OS entropy — the per-player identity token.
std::string generate_identity_token()
{
    std::random_device device;
    std::ostringstream out;
    for (int i = 0; i < 6; ++i) {
        char chunk[16];
        std::snprintf(chunk, sizeof(chunk), "%08x", device());
        out << chunk;
    }
    return out.str();
}

// ---------------------------------------------------------------------------
// Admin capabilities, across the wire.
//
// THIS PAIR IS THE ONLY THING A REMOTE-SERVICE LAUNCHER KNOWS ABOUT ITS OWN
// PERMISSIONS. In host-database mode the flags come straight out of
// get_admin_permissions and every one of them is there; in remote-service mode
// they arrive ONLY as this CSV, on the login response, and whatever is missing
// from it is false forever.
//
// That is not hypothetical. can_credit_wallet was added to the database, to
// AdminPermissions, to get_admin_permissions and to every server-side gate --
// and not to these two functions. The result was an admin whose row said 1,
// whose host enforced it correctly, and whose launcher hid the Wallet tab
// anyway, because the flag never crossed. Nothing failed; a bool was just
// quietly false.
//
// SO: A NEW FLAG ON AdminPermissions IS NOT DONE UNTIL IT IS IN BOTH OF THESE.
// There is no compiler check for it -- the struct is aggregate-initialised and
// a field nobody encodes is simply left at its default.
// ---------------------------------------------------------------------------

std::string admin_perms_to_csv(const AdminPermissions& perms)
{
    std::string csv;
    const auto add = [&csv](const char* flag) {
        if (!csv.empty()) csv.push_back(',');
        csv += flag;
    };
    if (perms.spawnItems) add("spawn");
    if (perms.banPlayers) add("ban");
    if (perms.manageInvites) add("invite");
    if (perms.moderateReports) add("moderate");
    if (perms.creditWallet) add("wallet");
    return csv;
}

// Where a hosted request's time goes: queued behind the host lock, or
// running. Logged on the way out so the host's own log answers "why was that
// unbox slow" without a client log -- the launcher's `mint timing` line
// measures the whole round trip and cannot tell the two apart.
//
// Phase 0 (M24): the line also carries bytes in and out, the statement count
// and the database time of the request (DatabaseManager::Stats, taken before
// and after), so "ran 400ms" splits into "of which 380ms was 61 statements"
// or "of which 3ms was the database" -- two different repairs. And once a
// minute a per-action aggregate is logged (requests, lock wait p-max and
// mean, hold mean and max), which is the queue-depth view: the mean wait
// times the arrival rate is how deep the lock's queue stood.
//
// Mint actions are always logged: they are rare and they are the ones a
// player is looking at a reveal animation for. Everything else (the polls,
// the saves) is logged only when it was slow, or the host log would be a
// scroll of ten-second version polls from every player at once.
class ServiceRequestTimer {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr long long kQuietBelowMs = 250;
    static constexpr long long kWarnWaitAboveMs = 500;
    static constexpr long long kAggregateEverySeconds = 60;

    // Called with the host lock held, so the aggregate needs no lock of its own.
    // `sender` (M31) is the steam id, for the per-request line only; the
    // per-minute aggregate stays keyed by action, or a busy minute's line
    // would list every player of every action.
    static void record(const std::string& action, const std::string& sender, Clock::time_point queuedAt,
                       Clock::time_point startedAt, std::size_t bytesIn, std::size_t bytesOut,
                       const DatabaseManager::Stats& db)
    {
        const auto now = Clock::now();
        const long long waitedMs = std::chrono::duration_cast<std::chrono::milliseconds>(startedAt - queuedAt).count();
        const long long ranMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - startedAt).count();
        aggregate(action, waitedMs, ranMs, now);
        const bool mintAction = action.rfind("mint_", 0) == 0;
        if (!mintAction && waitedMs + ranMs < kQuietBelowMs) {
            return;
        }
        const std::string line = action + (sender.empty() ? std::string() : " [" + sender + "]") +
                                 ": waited " + std::to_string(waitedMs) +
                                 "ms for the host lock, ran " + std::to_string(ranMs) + "ms (" +
                                 db.describe() + ", in=" + std::to_string(bytesIn) + "B out=" +
                                 std::to_string(bytesOut) + "B)";
        if (waitedMs >= kWarnWaitAboveMs) {
            log_warn("invsvc", line + " (the lock is the queue: see docs/MINT_INTEGRITY.md, Phase 11)");
        } else {
            log_debug("invsvc", line);
        }
    }

private:
    struct ActionAggregate {
        long long requests = 0;
        long long waitTotalMs = 0;
        long long waitMaxMs = 0;
        long long runTotalMs = 0;
        long long runMaxMs = 0;
    };

    static void aggregate(const std::string& action, long long waitedMs, long long ranMs, Clock::time_point now)
    {
        static std::map<std::string, ActionAggregate> byAction;
        static Clock::time_point windowStart = now;
        ActionAggregate& entry = byAction[action];
        ++entry.requests;
        entry.waitTotalMs += waitedMs;
        entry.waitMaxMs = (std::max)(entry.waitMaxMs, waitedMs);
        entry.runTotalMs += ranMs;
        entry.runMaxMs = (std::max)(entry.runMaxMs, ranMs);
        if (std::chrono::duration_cast<std::chrono::seconds>(now - windowStart).count() < kAggregateEverySeconds) {
            return;
        }
        std::string summary;
        long long totalRequests = 0;
        long long totalHoldMs = 0;
        for (const auto& [name, agg] : byAction) {
            totalRequests += agg.requests;
            totalHoldMs += agg.runTotalMs;
            summary += " " + name + "=" + std::to_string(agg.requests) + "(wait~" +
                       std::to_string(agg.waitTotalMs / agg.requests) + "/max" + std::to_string(agg.waitMaxMs) +
                       " hold~" + std::to_string(agg.runTotalMs / agg.requests) + "/max" +
                       std::to_string(agg.runMaxMs) + ")";
        }
        const long long windowSeconds =
            (std::max<long long>)(1, std::chrono::duration_cast<std::chrono::seconds>(now - windowStart).count());
        log_info("invsvc", "last " + std::to_string(windowSeconds) + "s: " + std::to_string(totalRequests) +
                               " request(s), the host lock was held " + std::to_string(totalHoldMs) + "ms (" +
                               std::to_string(totalHoldMs * 100 / (windowSeconds * 1000)) + "% of the window);" +
                               summary);
        byAction.clear();
        windowStart = now;
    }
};

}  // namespace

std::string InventoryManager::service_database_error(const std::string& message)
{
    serviceDatabaseFailed_ = true;
    return error_response(message);
}

// The account asking has no right to it. For a match drop that is the game
// servers' own account, so the fault is in our settings and not in the drop: it
// waits until that is put right (up to 7 days) instead of being thrown away.
std::string InventoryManager::service_account_refused(const std::string& action, const std::string& message)
{
    return action == "spawn" ? service_database_error(message) : error_response(message);
}

// The secret in the request is not the right one. Sending the same bytes again
// cannot help, so a match drop is refused (403): the game server puts it in its
// results_not_sent.txt, to be put in by hand, and its restarts carry on.
std::string InventoryManager::service_token_refused(const std::string& message)
{
    serviceTokenRefused_ = true;
    return error_response(message);
}

std::string InventoryManager::handle_service_request(const std::string& action, const std::string& body)
{
#ifndef CS_ADMIN_BUILD
    // Player builds carry no hosting/service logic at all.
    (void)action;
    (void)body;
    return error_response("This launcher build cannot host the inventory service.");
#else
    // M31: the sender's steam id on the line. A 366 KB save that took two
    // seconds and queued nine other players behind it could not be traced to
    // a player from the host log alone (2026-09-08).
    // Read before the host lock is taken and without copying every line: it
    // used to split the whole body a second time while everyone else queued.
    const std::string steamText = body_line_value(body, "steam=");
    const auto queuedAt = ServiceRequestTimer::Clock::now();
    std::lock_guard<std::mutex> lock(backendMutex_);
    const auto startedAt = ServiceRequestTimer::Clock::now();
    const DatabaseManager::Stats dbBefore = database_.stats();
    serviceDatabaseFailed_ = false;
    serviceTokenRefused_ = false;
    std::string response = handle_service_request_locked(action, body);
    // 23 Dec 2026: A MATCH DROP THE DATABASE DID NOT TAKE. This was answered
    // with 200 and "ok=0", which the game server reads as "arrived": it threw
    // its copy away and the player never got the item. This text goes out as
    // 503 (local_coordinator.cpp), and the drop is sent again for up to 7 days.
    // Only with a reference, which is what makes a repeat safe.
    if ((serviceDatabaseFailed_ || serviceTokenRefused_) && action == "spawn" && response.rfind("ok=0", 0) == 0 &&
        !clean_request_ref(body_line_value(body, "ref=")).empty()) {
        static std::time_t loggedAt = 0;  // under backendMutex_
        if (const std::time_t now = std::time(nullptr); now - loggedAt >= 60) {
            loggedAt = now;
            log_error("inventory", std::string(serviceTokenRefused_ ? "MATCH DROPS ARE REFUSED; the game servers keep them in results_not_sent.txt: "
                                                               : "MATCH DROPS ARE WAITING on the game servers, which send them again: ") +
                                       body_line_value(response, "error="));
        }
        response = serviceTokenRefused_
                       ? "{\"ok\":false,\"refused\":true,\"error\":\"The token is not the right one.\"}"
                       : "{\"ok\":false,\"retry\":true,\"error\":\"The drop could not be saved yet. Send it again.\"}";
    }
    ServiceRequestTimer::record(action, steamText, queuedAt, startedAt, body.size(), response.size(),
                                database_.stats().minus(dbBefore));
    return response;
#endif
}

// The website's item reads (11 Nov 2026), for POST /v1/stats/web_items
// (web_items.hpp). The route's own password is checked before these are reached.
bool InventoryManager::web_inventory(unsigned long long steamId, std::vector<InventoryItem>& itemsOut,
                                     std::string& errorOut)
{
    itemsOut.clear();
    errorOut.clear();
#ifndef CS_ADMIN_BUILD
    (void)steamId;
    errorOut = "This launcher does not host the inventory service.";
    return false;
#else
    if (steamId == 0) {
        errorOut = "No such player.";
        return false;
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        errorOut = "This launcher does not host the inventory service.";
        return false;
    }
    std::vector<DefaultEquip> ignoredEquips;
    if (!repository_->load_inventory(steamId, itemsOut, ignoredEquips)) {
        errorOut = "Inventory load failed: " + repository_->last_error();
        itemsOut.clear();
        return false;
    }
    return true;
#endif
}

#ifdef CS_ADMIN_BUILD
// 1 read, 0 the read failed, -1 not on this connection now: use backendMutex_.
int InventoryManager::web_items_on_own_connection(const std::vector<unsigned long long>& itemIds,
                                                  std::vector<InventoryItem>& itemsOut, std::string& errorOut)
{
    DatabaseSettings settings;
    bool enabled = false;
    {
        std::lock_guard<std::mutex> listing(listingReadMutex_);
        enabled = listingReadEnabled_;
        settings = listingReadSettings_;
    }
    std::lock_guard<std::mutex> lock(webReadMutex_);
    if (!enabled) {
        webReadRepository_.reset();
        webReadDatabase_.disconnect();
        return -1;
    }
    // Counted from when the try ended, so the questions that waited behind a
    // slow one do not each try again in turn.
    const auto use_the_main_one_for_now = [&]() {
        webReadRepository_.reset();
        itemsOut.clear();
        webReadRetryAt_ = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        return -1;
    };
    if (webReadRepository_ && !webReadDatabase_.is_connected()) {
        webReadRepository_.reset();
    }
    if (!webReadRepository_) {
        if (std::chrono::steady_clock::now() < webReadRetryAt_) {
            return -1;
        }
        if (!webReadDatabase_.is_connected() && !webReadDatabase_.connect(settings)) {
            return use_the_main_one_for_now();
        }
        webReadRepository_ = std::make_unique<InventoryRepository>(webReadDatabase_);
        if (!webReadRepository_->load_definition_aliases()) {
            // Without the changed names, old items would keep their old ones.
            return use_the_main_one_for_now();
        }
    }
    if (!webReadRepository_->load_items_by_ids(itemIds, itemsOut)) {
        if (!webReadDatabase_.is_connected()) {
            return use_the_main_one_for_now();  // it dropped and would not open again
        }
        errorOut = "Item load failed: " + webReadRepository_->last_error();
        itemsOut.clear();
        return 0;
    }
    return 1;
}
#endif

// The items the web pages ask for.
bool InventoryManager::web_items(const std::vector<unsigned long long>& itemIds, std::vector<InventoryItem>& itemsOut,
                                 std::string& errorOut)
{
    itemsOut.clear();
    errorOut.clear();
#ifndef CS_ADMIN_BUILD
    (void)itemIds;
    errorOut = "This launcher does not host the inventory service.";
    return false;
#else
    if (const int own = web_items_on_own_connection(itemIds, itemsOut, errorOut); own >= 0) {
        return own == 1;
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        errorOut = "This launcher does not host the inventory service.";
        return false;
    }
    if (!repository_->load_items_by_ids(itemIds, itemsOut)) {
        errorOut = "Item load failed: " + repository_->last_error();
        itemsOut.clear();
        return false;
    }
    return true;
#endif
}

// Every item request to the host comes in here and goes to the right function.
// Only the host answers them.
std::string InventoryManager::handle_service_request_locked(const std::string& action, const std::string& body)
{
#ifndef CS_ADMIN_BUILD
    (void)action;
    (void)body;
    return error_response("This launcher build cannot host the inventory service.");
#else
    // Only the database host serves requests, and only when a token is set.
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        return service_database_error("This launcher does not host the inventory service.");
    }
    if (settings_.apiToken.empty()) {
        return service_database_error("Inventory service disabled (no api_token configured on the host).");
    }

    const std::vector<std::string> lines = split_lines(body);
    if (!secret_matches(line_value(lines, "token"), settings_.apiToken)) {
        return service_token_refused("Invalid access token.");
    }

    if (action == "ping") {
        return "ok=1\n";
    }

    {
        // M36: the canaries, when due. Cheap to ask; they run a few times a
        // day and a few hundred milliseconds each.
        const std::time_t nowCanary = std::time(nullptr);
        if (canariesLastRunAt_ == 0) {
            canariesLastRunAt_ = nowCanary - kCanaryIntervalSeconds + 120;  // first run ~2 min after start
        } else if (nowCanary - canariesLastRunAt_ >= kCanaryIntervalSeconds) {
            canariesLastRunAt_ = nowCanary;
            run_drift_canaries_locked(nowCanary);
        }
    }

    // Every other action acts as a specific player: the SENDER's steam id.
    const unsigned long long steamId64 = std::strtoull(line_value(lines, "steam").c_str(), nullptr, 10);
    if (steamId64 == 0) {
        return error_response("Missing or invalid steam id.");
    }
    const std::string persona = decode_field(line_value(lines, "persona"));
    const std::string presentedToken = line_value(lines, "ptoken");

    // Ban gate: a banned steam id is rejected on EVERY entry point. The ban
    // itself is told only to the account's owner (inventory_manager_ban_gate.cpp).
    if (const std::string refusal = ban_gate_locked(action, lines, steamId64, presentedToken); !refusal.empty()) {
        return refusal;
    }

    // 14 Nov 2026: "Open a ticket" on the launcher's identity lock screen
    // (identity_tickets.hpp). Answered BEFORE any token check on purpose: the
    // launcher sending it is the one the host does not recognise for this
    // account. All it can do is leave a request; nothing about the account
    // changes until a moderator resets the token from the Discord bot. A ban
    // is told above to the account's owner only; anybody else gets the same
    // answer as for any account.
    if (action == "identity_ticket") {
        std::string storedToken;
        if (!repository_->get_player_auth_token(steamId64, storedToken)) {
            return error_response("Identity lookup failed: " + repository_->last_error());
        }
        // 22 Dec 2026: an account with no sign-in can be locked too now, for a
        // player who cannot open Steam's website (account_claim_rules.hpp).
        bool adminAccount = false;
        if (!account_needs_staff_locked(steamId64, presentedToken, storedToken, adminAccount) &&
            !ban_needs_staff_locked(steamId64)) {
            return error_response("identity_fine|This launcher is not locked out of the account any more. "
                                  "Press Try again.");
        }
        // 22 Dec 2026: staff cannot let an admin in. The request is kept for the
        // file on the VPS, for when Steam is down, and the bot never sees it.
        const std::string challenge = line_value(lines, "challenge");
        if (adminAccount && !HostWebService::is_valid_challenge(challenge)) {
            return error_response("A ticket cannot unlock this account. Press Sign in through Steam.");
        }
        if (storedToken.empty() && challenge.empty()) {
            return error_response("Update the launcher first. Close it from the tray, open it again and let it update.");
        }
        identity_tickets::NewTicket ticket;
        ticket.steamId = steamId64;
        ticket.persona = persona;
        ticket.note = decode_field(line_value(lines, "note"));
        ticket.installId = decode_field(line_value(lines, "install"));
        ticket.launcherVersion = decode_field(line_value(lines, "version"));
        ticket.pcName = decode_field(line_value(lines, "pc"));
        ticket.hadLocalToken = !presentedToken.empty();
        ticket.challenge = HostWebService::is_valid_challenge(challenge) ? challenge : std::string();
        ticket.peerAddress = LocalCoordinator::current_peer_address();
        ticket.forVps = adminAccount;
        // Only for the file on the VPS. A player's request has no code (the owner,
        // 23 Dec 2026): staff press Reset token once and nothing else.
        if (adminAccount) {
            std::string random = HostWebService::random_hex(4);
            std::transform(random.begin(), random.end(), random.begin(),
                           [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
            ticket.matchCode = random.substr(0, 4) + "-" + random.substr(4);
        }
        unsigned long long ticketId = 0;
        std::string matchCode;
        std::string ticketError;
        const identity_tickets::OpenResult opened =
            identity_tickets::open_ticket(database_, ticket, std::time(nullptr), ticketId, matchCode, ticketError);
        if (opened == identity_tickets::OpenResult::Failed) {
            log_warn("invsvc", "An identity reset request for " + std::to_string(steamId64) +
                                   " could not be saved: " + ticketError);
            return error_response("The request could not be saved just now. Try again in a minute.");
        }
        PlayerDiscordRow discordRow;
        bool discordFound = false;
        repository_->get_player_discord(steamId64, discordRow, discordFound);
        const bool linked = discordFound && !discordRow.discordUserId.empty() && discordRow.unlinkedAt == 0;
        const char* state = opened == identity_tickets::OpenResult::Created          ? "new"
                          : opened == identity_tickets::OpenResult::AlreadyWaiting ? "waiting"
                                                                                    : "soon";
        if (opened == identity_tickets::OpenResult::Created) {
            log_info("invsvc", "Identity reset request #" + std::to_string(ticketId) + " opened for " +
                                   std::to_string(steamId64) + (linked ? " (Discord linked)" : " (no Discord link)"));
        }
        std::ostringstream response;
        response << "ok=1\nticket=" << ticketId << "\nstate=" << (adminAccount && !matchCode.empty() ? "vps" : state)
                 << "\ndiscord=" << (linked ? 1 : 0) << "\ncode=" << matchCode << '\n';
        return response.str();
    }

    // 22 Dec 2026: where this Steam account's request for an invitation code
    // is up to, for the launcher's sign-up screen. Answered before any token
    // check: somebody signing up has no sign-in yet. It only says which of a
    // few plain states applies, never a code, and changes nothing. The ban
    // gate above counts the questions, and tells a ban to the owner only.
    //   player  - already has an account (or used a code): just sign in
    //   code    - the bot made a code for this account and it is unused
    //   checking, staff, fix, denied - what the Discord check last said
    //   none    - nothing known
    //
    // Review round (22 Dec 2026): anybody can name any Steam id here, so
    // without proof the answer is only code, checking or none: staff and fix
    // read as checking, denied (and when they may try again) as none. The
    // whole answer only goes to a launcher that has just proved the account
    // through Steam in this PC's browser (claimcode and claimverifier, checked
    // without using them up: the sign-up's own load uses them). One address,
    // install and account may only ask so often.
    if (action == "invite_state") {
        bool proven = false;
        {
            const std::string code = line_value(lines, "claimcode");
            const std::string verifier = line_value(lines, "claimverifier");
            proven = !code.empty() && !verifier.empty() && steamProof_ &&
                     steamProof_(steamId64, code, verifier, false) == SteamProofAnswer::Good;
        }
        bool exists = false;
        bool redeemed = false;
        if (!repository_->player_exists(steamId64, exists) ||
            !repository_->has_invite_redemption(steamId64, redeemed)) {
            return error_response("Player lookup failed: " + repository_->last_error());
        }
        std::string state = exists || redeemed ? "player" : "none";
        long long retryAt = 0;
        if (state == "none") {
            bool waiting = false;
            if (repository_->has_waiting_player_invite_code(steamId64, waiting) && waiting) {
                state = "code";
            }
        }
        if (state == "none") {
            std::string checkState;
            if (repository_->get_invite_check_state(steamId64, checkState, retryAt) &&
                (checkState == "checking" || checkState == "staff" || checkState == "fix" || checkState == "denied")) {
                state = checkState;
            }
        }
        // The website's way to verify without Discord, once it is live
        // (web_verify_url in the database settings file; empty = hidden).
        // And whether this account verified on the website, so may skip the
        // launcher's Discord link step. Review round 2: only to the account's
        // own signed-in launcher (its identity token) or a Steam proof, never
        // to a stranger, as it mostly marks players in Russia.
        bool webVerified = false;
        {
            bool ownLauncher = false;
            if (!proven) {
                player_token_matches_locked(steamId64, presentedToken, ownLauncher);
            }
            if (proven || ownLauncher) {
                repository_->is_web_verified(steamId64, webVerified);
                // 27 Dec 2026: joined in the launcher, only while the host allows it.
                webVerified = webVerified || join_may_skip_discord_locked(steamId64);
            }
        }
        if (!proven) {
            if (state == "staff" || state == "fix") {
                state = "checking";
            } else if (state == "denied") {
                state = "none";
            }
            retryAt = 0;
        }
        return "ok=1\nstate=" + state + "\nretry=" + std::to_string(state == "denied" ? retryAt : 0) +
               "\nproven=" + (proven ? "1" : "0") + "\nwebverify=" + encode_field(settings_.webVerifyUrl) +
               "\ndiscordoptional=" + (webVerified ? "1" : "0") +
               (settings_.joinInLauncher ? "\njoin=1\n" : "\n");  // 29 Dec 2026: the sign-up form is on
    }

    if (action == "version") {
        // 7 Oct 2026: the identity token is checked here too. This was the
        // one per-player action that was not: anyone holding the shared
        // service token could name any Steam id, mark that player as online
        // and read their inventory version. Every launcher has always sent
        // its token with this request (own_request_header), and the check
        // costs nothing on a repeat (player_token_matches_locked).
        {
            bool tokenMatches = false;
            if (!player_token_matches_locked(steamId64, presentedToken, tokenMatches)) {
                return error_response("Identity lookup failed: " + repository_->last_error());
            }
            if (!tokenMatches) {
                return error_response("Identity token mismatch — load the inventory first to register this launcher.");
            }
        }
        int version = 0;
        if (!repository_->get_inventory_version(steamId64, version)) {
            return error_response("Version lookup failed: " + repository_->last_error());
        }
        // Every online launcher polls this endpoint, so it doubles as the
        // presence heartbeat behind the friends-list online indicator.
        repository_->touch_player_last_seen(steamId64);
        std::string reply = "ok=1\nversion=" + std::to_string(version) + "\n";
        // A launcher whose voucher is getting old asks for a fresh one here
        // (voucher=1) rather than re-loading its whole inventory. One extra
        // read every kVoucherRefreshSeconds per online player.
        if (line_value(lines, "voucher") == "1") {
            std::vector<InventoryItem> items;
            std::vector<DefaultEquip> defaultEquips;
            if (repository_->load_inventory(steamId64, items, defaultEquips)) {
                reply += build_voucher_line(steamId64, version, items);
            }
        }
        return reply;
    }

    if (action == "load") {
        // Signup gate: a steam id with no player row yet must present a valid
        // invitation code (validated + consumed server-side). Existing players
        // are grandfathered; whitelisted admins never need a code. A steam id
        // that already consumed a code passes (retry after a failed signup).
        bool exists = false;
        if (!repository_->player_exists(steamId64, exists)) {
            return error_response("Player lookup failed: " + repository_->last_error());
        }
        // 22 Dec 2026: may this launcher have the account at all? See
        // account_claim_rules.hpp. A launcher that is already signed in goes
        // straight past. Asked before anything below is written or used up.
        std::string storedToken;
        if (!repository_->get_player_auth_token(steamId64, storedToken)) {
            return error_response("Identity lookup failed: " + repository_->last_error());
        }
        AccountClaim claim;
        {
            const std::string refusal =
                check_account_claim_locked(lines, steamId64, presentedToken, storedToken, exists, claim);
            if (!refusal.empty()) {
                return error_response(refusal);
            }
        }
        if (!exists) {
            AdminPermissions perms;
            bool isAdmin = false;
            repository_->get_listed_admin_permissions(steamId64, perms, isAdmin);
            bool alreadyRedeemed = false;
            repository_->has_invite_redemption(steamId64, alreadyRedeemed);
            // 27 Dec 2026: approved through "join in the launcher" (or by the
            // Discord bot with the switch on): let in without a code, once
            // (inventory_manager_join.cpp).
            // Review round 1: with no Steam sign-in but a code sent, the code
            // way goes on as before (codes keep working for 30 days).
            const bool joinWithSteam = claim.proof == "steam";
            const bool codeSent = !decode_field(line_value(lines, "invite")).empty();
            if (!isAdmin && !alreadyRedeemed && (joinWithSteam || !codeSent)) {
                bool joinUsed = false;
                std::string joinError;
                if (!join_sign_in_locked(steamId64, joinWithSteam, joinUsed, joinError)) {
                    return error_response(joinError.rfind("steam_proof_needed|", 0) == 0 ? joinError
                                                                                       : "Sign-up failed: " + joinError);
                }
                alreadyRedeemed = joinUsed;
            }
            if (!isAdmin && !alreadyRedeemed) {
                const std::string invite = decode_field(line_value(lines, "invite"));
                if (invite.empty()) {
                    return error_response("invite_required");
                }
                if (too_many_invite_codes_locked(lines, steamId64, false)) {
                    return error_response("invite_invalid|Too many wrong codes. Wait an hour, then try again.");
                }
                std::string inviteError;
                if (!repository_->redeem_invite_code(invite, steamId64, inviteError)) {
                    too_many_invite_codes_locked(lines, steamId64, true);
                    return error_response("invite_invalid|" + inviteError);
                }
            }
        }

        // Identity check: the first launcher to claim a Steam id is issued a
        // token; afterwards only requests presenting that token are accepted.
        //
        // 7 Oct 2026: checked BEFORE upsert_player, not after. upsert_player
        // writes the persona name and the last-login time, so a load that
        // named somebody else's Steam id with the wrong token was refused --
        // but only after it had already renamed that player's Steam name on
        // the host. The token is read first now (a player with no row yet
        // reads as "no token", exactly as before), and a mismatch writes
        // nothing.
        //
        // 22 Dec 2026: read at the top of this action now. This is the second
        // look: without a claim nothing but the account's own sign-in passes,
        // and an account with none does not pass either.
        if (!claim.give && (storedToken.empty() || presentedToken != storedToken)) {
            // 14 Nov 2026: marked "identity_mismatch|" so the launcher can
            // tell this apart from a host that could not answer. It now
            // locks the account and offers a ticket (identity_tickets.hpp)
            // instead of carrying on with the local inventory. An older
            // launcher does not know the mark and behaves as before.
            return error_response(
                "identity_mismatch|This Steam account is linked to a different launcher. This happens after a new PC, "
                "a fresh Windows or a reinstall. Press Sign in through Steam, or open a ticket and a moderator will help.");
        }

        int version = 0;
        if (!repository_->upsert_player(steamId64, persona, version)) {
            return error_response("Player setup failed: " + repository_->last_error());
        }

        std::string issuedToken;
        if (claim.give) {
            std::string refusal;
            if (!use_account_claim_locked(claim, steamId64, refusal)) {
                return error_response(refusal);
            }
            issuedToken = generate_identity_token();
            if (!repository_->set_player_auth_token(steamId64, issuedToken)) {
                return error_response("Identity setup failed: " + repository_->last_error());
            }
            after_account_claim_locked(claim, steamId64);
        }
        // The token this player holds from here on, remembered for the
        // requests that follow a load (player_token_matches_locked).
        playerTokenCache_[steamId64] =
            PlayerTokenEntry{std::time(nullptr), issuedToken.empty() ? storedToken : issuedToken};

        std::vector<InventoryItem> items;
        std::vector<DefaultEquip> defaultEquips;
        if (!repository_->load_inventory(steamId64, items, defaultEquips)) {
            return error_response("Inventory load failed: " + repository_->last_error());
        }
        long long balanceCents = -1;
        repository_->get_wallet_balance_cents(steamId64, balanceCents);
        repository_->touch_player_last_seen(steamId64);
        std::ostringstream response;
        response << "ok=1\nversion=" << version << '\n';
        if (balanceCents >= 0) {
            response << "balanceCents=" << balanceCents << '\n';
        }
        if (!issuedToken.empty()) {
            response << "ptoken=" << issuedToken << '\n';
        }
        // The chosen display name, when there is one, so the launcher shows
        // it from its first page. Absent when the player has not picked one.
        //
        // A FAILED READ FAILS THE LOAD (10 Oct 2026). It used to fall through
        // and answer with no name line, which every launcher read as "this
        // player has no name" -- so a database hiccup on this one query
        // told a named player to set a username. Failing the whole answer is
        // the honest version: the launcher keeps what it had and the next
        // ten-second poll asks again.
        {
            std::string chosen;
            if (!repository_->get_player_display_name(steamId64, chosen)) {
                return error_response("Name lookup failed: " + repository_->last_error());
            }
            if (!chosen.empty()) {
                response << "name=" << encode_field(chosen) << '\n';
            }
        }
        // Admin capability flags ride along so admin launchers can unlock
        // their UI (informational only — re-checked on every admin request).
        //
        // SENT FOR EVERY WHITELISTED ACCOUNT (6 Oct 2026), flags or no flags.
        // This used to require perms.any(), so an admin_whitelist row with no
        // capability ticked produced no line at all -- and the launcher
        // derives isAdmin from the line's presence, so that admin was not an
        // admin anywhere in its UI: no Admin section, no Quick open, no Admin
        // shop. "member" is a token no launcher understands, which is the
        // point: admin_perms_from_csv ignores unknown tokens, so an older
        // launcher reads it as "an admin with no flags" as well.
        {
            AdminPermissions perms;
            bool isAdmin = false;
            bool needsProof = false;
            if (repository_->get_admin_permissions(steamId64, perms, isAdmin, &needsProof) && isAdmin) {
                const std::string csv = admin_perms_to_csv(perms);
                response << "admin=" << (csv.empty() ? std::string("member") : csv) << '\n';
            } else if (needsProof) {
                // 22 Dec 2026: the new admin launcher shows the button. An older
                // one just has no admin pages.
                response << "adminproof=1\n";
            }
        }
        // M19: how many ITEM lines follow. A launcher that parses fewer
        // (a line it cannot read, a body cut short) must not adopt what it
        // got as the whole inventory -- the save that followed such an adopt
        // used to delete the rest.
        response << "count=" << items.size() << '\n';
        for (const auto& item : items) {
            append_item_line(response, item);
        }
        append_default_equip_lines(response, defaultEquips);
        // The host's signature over what it just served (see build_voucher_line).
        response << build_voucher_line(steamId64, version, items);
        return response.str();
    }

    if (action == "save") {
        // Saves always require a valid identity token — no token, no writes.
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

        // Optimistic concurrency: reject saves computed against a stale
        // inventory (e.g. an admin spawned items while this player was
        // online). The client reloads, merges and retries.
        const std::string clientVersionText = line_value(lines, "version");
        if (!clientVersionText.empty()) {
            int currentVersion = 0;
            if (!repository_->get_inventory_version(steamId64, currentVersion)) {
                return error_response("Version lookup failed: " + repository_->last_error());
            }
            if (std::atoi(clientVersionText.c_str()) != currentVersion) {
                return error_response("version conflict — inventory changed on the server");
            }
        }

        // M37: the signature of what this save would store, and the replay.
        // FNV-1a over the storage-relevant lines, twice with different
        // offsets, plus the line count: a false match would skip a real
        // save, so the key is 128 bits and the byte count.
        std::string saveSignature;
        {
            unsigned long long h1 = 1469598103934665603ULL, h2 = 0x9E3779B97F4A7C15ULL;
            std::size_t counted = 0, bytes = 0;
            for (const auto& line : lines) {
                // 7 Oct 2026: the default-equip lines are written as "DEFEQ"
                // (append_default_equip_lines, and what this handler parses
                // below). This used to test for "DEFAULT_EQUIP", which no
                // launcher sends, so those lines were left out of the
                // signature: a save that changed ONLY a default weapon
                // choice looked identical to the last one, was answered from
                // memory and never stored.
                if (line.rfind("ITEM\t", 0) != 0 && line.rfind("DEFEQ\t", 0) != 0 &&
                    line.rfind("locks=", 0) != 0) {
                    continue;
                }
                ++counted; bytes += line.size();
                for (const unsigned char c : line) {
                    h1 = (h1 ^ c) * 1099511628211ULL;
                    h2 = (h2 ^ c) * 0x100000001B3ULL;
                }
                h1 = (h1 ^ 0x0A) * 1099511628211ULL;
                h2 = (h2 ^ 0x0A) * 0x100000001B3ULL;
            }
            saveSignature = std::to_string(h1) + "-" + std::to_string(h2) + "-" + std::to_string(counted) + "-" +
                            std::to_string(bytes);
        }
        if (!clientVersionText.empty()) {
            const auto replay = lastSaveBySender_.find(steamId64);
            if (replay != lastSaveBySender_.end() && replay->second.signature == saveSignature &&
                replay->second.version == std::atoi(clientVersionText.c_str())) {
                // Nothing this launcher holds has changed since the host last
                // stored it, and nothing on the host has either (the version
                // matched above). Same answer, no statements.
                ++savesReplayed_;
                repository_->touch_player_last_seen(steamId64);  // throttled to once a minute inside
                if (savesReplayed_ % 500 == 1) {
                    log_info("invsvc", "save from " + std::to_string(steamId64) +
                                           " identical to the one already stored; answered from memory (" +
                                           std::to_string(savesReplayed_) + " such saves this run)");
                }
                return replay->second.response;
            }
        }

        std::vector<InventoryItem> items;
        for (const auto& line : lines) {
            InventoryItem item;
            if (line.rfind("ITEM\t", 0) == 0 && parse_item_line(line, item)) {
                items.push_back(std::move(item));
            }
            if (items.size() > kMaxServiceItems) {
                return error_response("This inventory has more than " + std::to_string(kMaxServiceItems) +
                                      " items, which is more than the host can save; nothing was changed. "
                                      "Delete or trade some items, or ask the host owner to raise the limit.");
            }
        }
        std::vector<DefaultEquip> defaultEquips;
        parse_response_default_equips(lines, defaultEquips);
        int version = 0;
        if (!repository_->upsert_player(steamId64, persona, version)) {
            return error_response("Player setup failed: " + repository_->last_error());
        }
        std::vector<std::pair<int, long long>> assignedIds;
        std::vector<InventoryRepository::SaveRefusal> refusals;
        std::vector<long long> omittedRows;
        std::vector<std::pair<int, long long>> deadRows;  // M31
        const bool applyLocks = line_value(lines, "locks") == "1";  // M23
        if (!repository_->save_inventory(steamId64, items, defaultEquips, assignedIds, version,
                                         /*trustedDefinitions=*/false, &refusals, &omittedRows,
                                         applyLocks, &deadRows)) {
            return error_response("Inventory save failed: " + repository_->last_error());
        }

        // ---- rows the save did not mention -------------------------------
        //
        // M19: they stay. The launcher is told which (MISSING lines below) and
        // fetches them back; one integrity row per save records that it
        // happened, because a launcher that keeps omitting live rows is a
        // launcher reading a half-written game file, and that is worth seeing
        // in the panel even though nothing was lost.
        if (!omittedRows.empty()) {
            std::string sample;
            for (std::size_t i = 0; i < omittedRows.size() && i < 8; ++i) {
                sample += (i ? "," : "") + std::to_string(omittedRows[i]);
            }
            // 5 Dec 2026: once, not on every save (it was a line per save).
            const std::string omittedDetail = std::to_string(omittedRows.size()) +
                                              " live row(s) missing from a save, kept: " + sample +
                                              (omittedRows.size() > 8 ? ",..." : "");
            if (refusal_line_is_new(steamId64, "save_omitted_rows", omittedDetail)) {
                repository_->record_integrity_event(steamId64, "save_omitted_rows", omittedDetail);
            }
            log_warn("invsvc", "save from " + std::to_string(steamId64) + " omitted " +
                                   std::to_string(omittedRows.size()) + " live row(s); kept and reported");
        }

        // ---- the wallet is not the client's ------------------------------
        //
        // `balanceCents` used to be written verbatim from this line (D4). It is
        // now IGNORED, and a save that carries a balance different from the
        // stored one is recorded: the launcher sends the figure it last read,
        // so a mismatch is either a stale read (harmless, and the response
        // below corrects it) or somebody typing their own balance. Money moves
        // through wcredit, mint_purchase and the shop, and nowhere else.
        // Bounded like banGateCache_: a key per distinct refusal (and per
        // stale balance pair, which changes with every purchase) for the
        // whole run of a 24/7 host otherwise only ever grows. Clearing costs
        // at most one repeated integrity event per key.
        // (5 Dec 2026: refusal_line_is_new keeps the set bounded now, a day at a time.)
        const std::string balanceText = line_value(lines, "balanceCents");
        long long storedBalance = -1;
        repository_->get_wallet_balance_cents(steamId64, storedBalance);
        if (!balanceText.empty() && storedBalance >= 0) {
            const long long claimed = std::strtoll(balanceText.c_str(), nullptr, 10);
            if (claimed != storedBalance) {
                // M37: a stale launcher balance is re-sent on every save until
                // the launcher re-reads it; one event per distinct pair.
                const std::string balanceDetail = "save carried balanceCents=" + std::to_string(claimed) +
                                                  ", stored is " + std::to_string(storedBalance);
                if (refusal_line_is_new(steamId64, "refused_balance", balanceDetail)) {
                    repository_->record_integrity_event(steamId64, "refused_balance", balanceDetail);
                }
            }
        }

        // ---- refusals are named, and recorded ----------------------------
        //
        // Named so the launcher can drop the offending entry locally instead of
        // pushing it again on every tick; recorded so a human sees the pattern.
        // Neither happened before: an item the host would not store was simply
        // skipped, in silence, forever.
        for (const auto& refusal : refusals) {
            if (refusal.quiet) {
                // 5 Dec 2026: an older launcher's own pattern for a skin stored
                // with none. Still refused (and named below), not written down.
                ++refusalsSuppressed_;
                continue;
            }
            // M37: the same refusal on the next save (and the one after, every
            // few seconds, from every launcher) is not new information.
            const std::string refusalDetail =
                (refusal.dbItemId != 0 ? "item " + std::to_string(refusal.dbItemId) + ": "
                                       : std::string("new item: ")) +
                refusal.detail +
                (refusal.clientUid.empty() ? std::string() : " [uid " + refusal.clientUid + "]");
            if (!refusal_line_is_new(steamId64, refusal.kind, refusalDetail)) {
                continue;
            }
            repository_->record_integrity_event(steamId64, refusal.kind, refusalDetail);
            if (eventBroadcaster_) {
                // Online admin launchers refresh their panel now rather than
                // on whatever schedule they happen to poll on.
                broadcast_coalesced("integrity.event",
                                  "{\"steamId\":\"" + std::to_string(steamId64) +
                                      "\",\"kind\":\"" + refusal.kind + "\"}");
            }
        }

        repository_->touch_player_last_seen(steamId64);
        // M31: a save that names hundreds of rows WITHOUT their database ids
        // -- every one re-united by uid and answered with an ASSIGNED line --
        // is a launcher that is not keeping the ids it is told. One player's
        // launcher did this with ~1,200 rows on every save, and every save
        // was 2,000+ statements and two seconds of the host lock.
        if (assignedIds.size() >= 50 && deadRows.size() < assignedIds.size() / 2) {
            log_warn("invsvc", "save from " + std::to_string(steamId64) + " carried " +
                                   std::to_string(assignedIds.size()) +
                                   " item(s) with no database id that resolved to existing rows by uid; "
                                   "that launcher is not keeping the ids it is told (old build, or a state "
                                   "file it cannot write?)");
        }
        std::ostringstream response;
        response << "ok=1\nversion=" << version << '\n';
        if (storedBalance >= 0) {
            response << "balanceCents=" << storedBalance << '\n';
        }
        // A fresh voucher over the inventory AS STORED (a mint, a trade or a
        // grant is followed by a save, so this is where a new item gets
        // vouched for). One extra read per save; the launcher rewrites
        // inventory.txt with it and the game re-publishes its cache.
        {
            std::vector<InventoryItem> storedItems;
            std::vector<DefaultEquip> storedDefaults;
            if (repository_->load_inventory(steamId64, storedItems, storedDefaults)) {
                response << build_voucher_line(steamId64, version, storedItems);
            }
        }
        for (const auto& assigned : assignedIds) {
            response << "ASSIGNED\t" << assigned.first << '\t' << assigned.second << '\n';
        }
        for (const auto& refusal : refusals) {
            // REFUSED<TAB>kind<TAB>clientUid<TAB>dbItemId<TAB>detail
            response << "REFUSED\t" << refusal.kind
                     << '\t' << encode_field(refusal.clientUid)
                     << '\t' << refusal.dbItemId
                     << '\t' << encode_field(refusal.detail) << '\n';
        }
        for (long long omitted : omittedRows) {
            // MISSING<TAB>dbItemId -- a live row the save did not list. Still
            // the player's; the launcher fetches it back (sync_player_inventory).
            response << "MISSING\t" << omitted << '\n';
        }
        for (const auto& dead : deadRows) {
            // DEAD<TAB>localId<TAB>dbItemId -- a row the launcher sent that is
            // no longer this player's (deleted, traded away, consumed). The
            // launcher drops its copy (M31). Older launchers ignore the line.
            response << "DEAD\t" << dead.first << '\t' << dead.second << '\n';
        }
        if (!deadRows.empty()) {
            log_info("invsvc", "save from " + std::to_string(steamId64) + " carried " +
                                   std::to_string(deadRows.size()) +
                                   " row(s) that are no longer this player's; told the launcher to drop them");
            deadRowSendersAt_[steamId64] = std::time(nullptr);  // M36
        }
        // M32: what a save's answer was made of, whenever it was more than
        // "ok". A 25 KB answer with none of the lines above logged could not
        // be read from the host log (2026-09-08).
        if (!assignedIds.empty() || !refusals.empty() || !omittedRows.empty()) {
            log_debug("invsvc", "save from " + std::to_string(steamId64) + " answered: assigned=" +
                                    std::to_string(assignedIds.size()) + " refused=" +
                                    std::to_string(refusals.size()) + " missing=" +
                                    std::to_string(omittedRows.size()) + " dead=" +
                                    std::to_string(deadRows.size()) +
                                    (refusalsSuppressed_ ? " (refusals already on record this run: " +
                                                               std::to_string(refusalsSuppressed_) + ")"
                                                         : ""));
        }
        // M37: remember what was stored and how it was answered. A save that
        // assigned ids or reported dead rows changes the launcher's next
        // snapshot, so its signature will differ and this entry simply never
        // matches; a save that changed nothing matches on the next tick.
        {
            // One entry per player who ever saved, each holding a whole
            // response; it is only a shortcut, so past a cap it starts over.
            if (lastSaveBySender_.size() > 5000 && lastSaveBySender_.count(steamId64) == 0) {
                lastSaveBySender_.clear();
            }
            SaveReplay& replay = lastSaveBySender_[steamId64];
            replay.signature = saveSignature;
            replay.version = version;
            replay.response = response.str();
        }
        return response.str();
    }

    if (action == "delete") {
        // ---- the only removal path a player has (M19) ---------------------
        //
        // Same identity gate as a save: no token, no removals. `item=<dbId>`
        // lines name the rows; `reason=` is delete or clear and lands in
        // ownership_history verbatim, so the audit can tell "the player
        // pressed delete" from "the player pressed clear" from "a save lost
        // it" (which no longer exists as a path).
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

        std::vector<long long> dbItemIds;
        for (const auto& value : line_values(lines, "item")) {
            const long long dbItemId = std::strtoll(value.c_str(), nullptr, 10);
            if (dbItemId > 0) {
                dbItemIds.push_back(dbItemId);
            }
            if (dbItemIds.size() > kMaxServiceItems) {
                return error_response("Too many items in request.");
            }
        }
        if (dbItemIds.empty()) {
            return error_response("Nothing to delete.");
        }
        const std::string reason = delete_history_reason(line_value(lines, "reason"));

        int deleted = 0;
        int version = 0;
        std::string deleteError;
        if (!repository_->delete_items(steamId64, dbItemIds, reason, deleted, version, deleteError)) {
            return error_response(deleteError.empty() ? "The host could not delete those items." : deleteError);
        }
        repository_->touch_player_last_seen(steamId64);

        std::ostringstream response;
        response << "ok=1\nversion=" << version << '\n'
                 << "deleted=" << deleted << '\n';
        return response.str();
    }

    if (action == "craft") {
        // ---- the sticker studio's Make craft (21 Oct 2026) ----------------
        //
        // Same identity gate as a delete. `item=<dbId>` names the gun;
        // `sticker=<slot>|<dbId>|<kit>|<placement>` lines name the sticker
        // items that go on and where; `scrape=<slot>` lines the stickers
        // already on the gun that come off (destroyed). One host transaction
        // (InventoryRepository::craft_stickers): the stickers go on, the
        // sticker items are used up, or nothing happens. The answer is the
        // gun's whole layout afterwards and the ids that were consumed.
        bool tokenMatches = false;
        if (!player_token_matches_locked(steamId64, presentedToken, tokenMatches)) {
            return error_response("Identity lookup failed: " + repository_->last_error());
        }
        if (!tokenMatches) {
            return error_response("Identity token mismatch — load the inventory first to register this launcher.");
        }

        const long long weaponDbItemId = std::strtoll(line_value(lines, "item").c_str(), nullptr, 10);
        if (weaponDbItemId <= 0) {
            return error_response("Nothing to craft.");
        }
        std::vector<InventoryRepository::CraftSticker> stickers;
        for (const auto& value : line_values(lines, "sticker")) {
            const std::vector<std::string> parts = split_pipes(value);
            if (parts.size() < 3) {
                return error_response("Malformed sticker line.");
            }
            InventoryRepository::CraftSticker sticker;
            sticker.slot = std::atoi(parts[0].c_str());
            sticker.stickerItemId = std::strtoll(parts[1].c_str(), nullptr, 10);
            sticker.kit = std::atoi(parts[2].c_str());
            if (parts.size() > 3 && !parts[3].empty()
                && !parse_sticker_placement_values(parts[3].c_str(), sticker.placement)) {
                return error_response("Malformed sticker placement.");
            }
            stickers.push_back(sticker);
            if (stickers.size() > static_cast<std::size_t>(kGcStickerSlots)) {
                return error_response("A gun holds at most ten stickers.");
            }
        }
        std::vector<int> scrapeSlots;
        for (const auto& value : line_values(lines, "scrape")) {
            scrapeSlots.push_back(std::atoi(value.c_str()));
            if (scrapeSlots.size() > static_cast<std::size_t>(kGcStickerSlots)) {
                return error_response("A gun holds at most ten stickers.");
            }
        }
        if (stickers.empty() && scrapeSlots.empty()) {
            return error_response("Nothing to craft: no sticker was placed or scraped.");
        }

        InventoryRepository::CraftResult result;
        std::string craftError;
        if (!repository_->craft_stickers(steamId64, weaponDbItemId, stickers, scrapeSlots, result, craftError)) {
            return error_response(craftError.empty() ? "The host could not make that craft." : craftError);
        }
        repository_->touch_player_last_seen(steamId64);

        std::ostringstream response;
        response << "ok=1\nversion=" << result.inventoryVersion << '\n';
        for (long long id : result.consumedItemIds) {
            response << "consumed=" << id << '\n';
        }
        for (std::size_t slot = 0; slot < result.stickerKits.size(); ++slot) {
            if (result.stickerKits[slot] == 0) {
                continue;
            }
            const StickerPlacement placement =
                slot < result.stickerPlacements.size() ? result.stickerPlacements[slot] : StickerPlacement{};
            char wear[32];
            std::snprintf(wear, sizeof(wear), "%.6f",
                          slot < result.stickerWears.size() ? static_cast<double>(result.stickerWears[slot]) : 0.0);
            response << "sticker=" << slot << '|' << result.stickerKits[slot] << '|' << wear << '|'
                     << craft_placement_text(placement) << '\n';
        }
        return response.str();
    }

    if (action == "charmprice") {
        // ---- a CS2 charm's price in a pattern (8 Dec 2026) ---------------
        // The Sticker studio asks as the player moves the pattern slider. The
        // host works it out (CharmPatternPricing: CSFloat listings near that
        // pattern, kept for six hours a band) and charges the same.
        bool tokenMatches = false;
        if (!player_token_matches_locked(steamId64, presentedToken, tokenMatches)) {
            return error_response("Identity lookup failed: " + repository_->last_error());
        }
        if (!tokenMatches) {
            return error_response("Identity token mismatch — load the inventory first to register this launcher.");
        }
        const int charmId = std::atoi(line_value(lines, "charm").c_str());
        if (!weapon_charm_has_pattern(charmId)) {
            return error_response("That charm has no pattern to price.");
        }
        const int pattern = clamp_charm_pattern(std::atoll(line_value(lines, "pattern").c_str()));
        const CharmPatternPrice price = CharmPatternPricing::instance().price(charmId, pattern);
        std::ostringstream response;
        response << "ok=1\npriceCents=" << price.cents << "\nmarket=" << (price.fromMarket ? 1 : 0)
                 << "\nlow=" << price.low << "\nhigh=" << price.high << "\nlistings=" << price.listings << '\n';
        return response.str();
    }

    if (action == "prices") {
        // ---- market prices for a launcher (20 Dec 2026) ------------------
        // the owner: every price from CSFloat first, the sheet when it has none.
        // Only this host asks CSFloat (its key is in csgo_project_db.cfg);
        // the launchers send price keys and show what this answers, so what
        // they show and what the host pays come from the same list. A key not
        // known yet is queued here and answered "w"; the launcher asks again.
        bool tokenMatches = false;
        if (!player_token_matches_locked(steamId64, presentedToken, tokenMatches)) {
            return error_response("Identity lookup failed: " + repository_->last_error());
        }
        if (!tokenMatches) {
            return error_response("Identity token mismatch — load the inventory first to register this launcher.");
        }
        std::vector<std::string> keys;
        for (const std::string& line : lines) {
            if (line.rfind("key=", 0) == 0 && line.size() > 4 && keys.size() < 200) {
                keys.push_back(line.substr(4));
            }
        }
        std::ostringstream response;
        response << "ok=1\n";
        // Known names only, no seeds, and a limit per player (HostMarketPrices::answer).
        for (const InventoryPriceCache::KeyAnswer& answer : HostMarketPrices::instance().answer(keys, steamId64)) {
            response << "price=" << answer.state << '\t' << answer.cents << '\t' << answer.key << '\n';
        }
        return response.str();
    }

    if (action == "charmsof") {
        // ---- the charms on these items, whoever owns them (11 Dec 2026) ----
        // For the mark an item card wears in an inventory, a trade or an
        // auction. One read by item id. A charm is seen by everyone in the
        // game anyway, so only a known launcher is asked for.
        bool tokenMatches = false;
        if (!player_token_matches_locked(steamId64, presentedToken, tokenMatches)) {
            return error_response("Identity lookup failed: " + repository_->last_error());
        }
        if (!tokenMatches) {
            return error_response("Identity token mismatch — load the inventory first to register this launcher.");
        }
        std::vector<long long> itemIds;
        const std::string wanted = line_value(lines, "items");
        const char* at = wanted.c_str();
        while (*at != '\0' && itemIds.size() < InventoryRepository::kItemCharmsMost) {
            char* end = nullptr;
            const long long itemId = std::strtoll(at, &end, 10);
            if (end == at) {
                break;
            }
            if (itemId > 0) {
                itemIds.push_back(itemId);
            }
            at = *end == ',' ? end + 1 : end;
            if (*end != ',' && *end != '\0') {
                break;
            }
        }
        std::vector<WeaponCharm> charms;
        std::string listError;
        if (!repository_->list_item_charms(itemIds, charms, listError)) {
            return error_response(listError.empty() ? "The host could not read those charms." : listError);
        }
        std::ostringstream response;
        response << "ok=1\n";
        for (const WeaponCharm& charm : charms) {
            response << "charm=" << charm.itemId << '|' << charm.charmId << '|' << charm.stickerKit << '|'
                     << charm.placement << '|' << charm.pattern << '\n';
        }
        return response.str();
    }
    if (action == "charms" || action == "charm") {
        // ---- charms and sticker slabs on guns (6 Dec 2026) -----------------
        //
        // `charms` lists the player's guns that carry one; `charm` puts one
        // on, moves it or takes it off (InventoryRepository::apply_weapon_charm,
        // one transaction). Same identity gate as a craft.
        bool tokenMatches = false;
        if (!player_token_matches_locked(steamId64, presentedToken, tokenMatches)) {
            return error_response("Identity lookup failed: " + repository_->last_error());
        }
        if (!tokenMatches) {
            return error_response("Identity token mismatch — load the inventory first to register this launcher.");
        }
        std::ostringstream response;
        if (action == "charms") {
            std::vector<WeaponCharm> charms;
            std::string listError;
            if (!repository_->list_weapon_charms(steamId64, charms, listError)) {
                return error_response(listError.empty() ? "The host could not read your charms." : listError);
            }
            response << "ok=1\n";
            for (const WeaponCharm& charm : charms) {
                response << "charm=" << charm.itemId << '|' << charm.charmId << '|' << charm.stickerKit << '|'
                         << charm.placement << '|' << charm.pattern << '\n';
            }
            return response.str();
        }
        InventoryRepository::CharmApply request;
        request.weaponItemId = std::strtoll(line_value(lines, "item").c_str(), nullptr, 10);
        request.charmId = std::atoi(line_value(lines, "charm").c_str());
        request.stickerItemId = std::strtoll(line_value(lines, "sticker_item").c_str(), nullptr, 10);
        request.stickerKit = std::atoi(line_value(lines, "sticker_kit").c_str());
        request.placement = static_cast<std::uint32_t>(std::strtoul(line_value(lines, "placement").c_str(), nullptr, 10));
        request.requestKey = line_value(lines, "key");
        // a CS2 charm's pattern and the host's price for it (8 Dec 2026); an
        // older launcher sends neither and gets pattern 0 at that price
        request.pattern = clamp_charm_pattern(std::atoll(line_value(lines, "pattern").c_str()));
        const std::string expected = line_value(lines, "expected");
        request.expectedCents = expected.empty() ? -1 : std::strtoll(expected.c_str(), nullptr, 10);
        request.priceCents = host_charm_price(request);
        if (request.priceCents > 0 && request.expectedCents >= 0 && request.priceCents > request.expectedCents) {
            return error_response("The market price for that pattern went up since you looked. Check the new price and press again.");
        }
        InventoryRepository::CharmApplyResult result;
        std::string applyError;
        if (!repository_->apply_weapon_charm(steamId64, request, result, applyError)) {
            return error_response(applyError.empty() ? "The host could not put that charm on." : applyError);
        }
        repository_->touch_player_last_seen(steamId64);
        response << "ok=1\nversion=" << result.inventoryVersion << '\n'
                 << "charm=" << result.charm.itemId << '|' << result.charm.charmId << '|' << result.charm.stickerKit
                 << '|' << result.charm.placement << '|' << result.charm.pattern << '\n';
        if (result.consumedItemId > 0) {
            response << "consumed=" << result.consumedItemId << '\n';
        }
        if (result.walletAfterCents >= 0) {
            response << "balanceCents=" << result.walletAfterCents << '\n'
                     << "chargedCents=" << result.chargedCents << '\n';
        }
        if (result.alreadyApplied) {
            response << "already=1\n";
        }
        return response.str();
    }

    // ==================================================================
    // Minting — the only way an item comes into existence.
    //
    // unbox, tradeup (both contracts), purchase, gift. Authenticated exactly
    // like `save`: shared token, sender steam id, per-player identity token,
    // ban gate first (all four already done above).
    //
    // The ids in these bodies are permanent DATABASE ids.
    //
    // The GAME has never known one and must not learn one -- it speaks
    // inventory.txt file keys. The player's own LAUNCHER translates, in
    // ClientState::db_item_ids_for_gc_keys, because it is the only party
    // holding the local id, the file key and the database id at once. A first
    // attempt did this here instead, against `item_instances.gc_item_id`, and
    // it was wrong: that column is only populated once the GAME has written the
    // item to its file and the launcher has imported that write, so a case the
    // launcher granted had gc_item_id = 0 on the server and every unbox of one
    // was refused as "not in your inventory".
    //
    // Trusting the launcher's translation costs nothing, because OWNERSHIP is
    // still proved here: load_items_for_mint and the consume loop are both
    // scoped `WHERE owner_steam_id = ?`. A launcher naming ids it does not own
    // is refused, which is the check that actually matters.
    //
    // Each action is ONE transaction (InventoryRepository::mint_items):
    // consume, roll-result-in, insert, bump versions, write the mint_events
    // row, commit. A replay with the same uid returns the existing row and
    // consumes nothing.
    // ==================================================================
    const bool mintAction = action == "mint_unbox" || action == "mint_tradeup" ||
                            action == "mint_purchase" || action == "mint_sticker" ||
                            action == "mint_gift" ||
                            action == "mint_unbox_batch" || action == "mint_tradeup_batch" ||
                            // 6 Nov 2026: the game's pass page and Armory
                            // (src/inventory_pass.cpp, PASS_LINK_SPEC.md).
                            action == "mint_pass_claim" || action == "mint_op_redeem";
    if (mintAction) {
        return handle_mint_action_locked(action, lines, steamId64, presentedToken);
    }

    // ------------------------------------------------------------------
    // Shop, as a player: what is on the shelf, and taking one unit of a flash
    // round's global stock.
    //
    // The stock claim is the reason this is a server action at all. The count
    // is one row here; every launcher on the backend claims against it under a
    // row lock, so "only 100 of these exist" is true across all of them rather
    // than true once per client.
    // ------------------------------------------------------------------
    const bool shopAction = action == "shopstate" || action == "flashclaim" ||
                            action == "flashrelease" || action == "srtable" ||
                            action == "nameprice" ||
                            // 7 Oct 2026: what the memberships give. Its handler sits in
                            // this block, and was unreachable until it was named here.
                            action == "memberperks";
    if (shopAction) {
        return handle_shop_action_locked(action, lines, steamId64, presentedToken);
    }

    // ------------------------------------------------------------------
    // Missions, as a player: the board, and claiming one.
    //
    // A server action for the same reason the flash-round claim is: the count
    // is the host's (elo_history), the reward is the host's (mission_rewards)
    // and the payment is a ledger row under a UNIQUE key, so "paid once" is
    // true across every launcher the player ever signs in from. The identity
    // token is checked because a claim moves money into the sender's wallet,
    // and a spoofed steam id must not be able to collect somebody else's.
    // ------------------------------------------------------------------
    // "commend" rides the same identity check: a commend is given IN the
    // sender's name, so the sender must be who they say.
    // The Season Pass (6 Nov 2026, src/inventory_pass.cpp): the launcher's
    // pass page. Same identity check as missions -- a claim gives items to
    // the sender, so the sender must be who they say.
    if (is_pass_action(action)) {
        bool tokenOk = false;
        if (!player_token_matches_locked(steamId64, presentedToken, tokenOk)) {
            return error_response("Identity lookup failed: " + repository_->last_error());
        }
        if (!tokenOk) {
            return error_response("Identity token mismatch — load the inventory first to register this launcher.");
        }
        repository_->touch_player_last_seen(steamId64);
        return pass_action_locked(action, steamId64, lines);
    }

    // XP, prestige and Case Watch (2 Nov 2026, src/inventory_progression.cpp):
    // the game's own requests through its GC. Same identity check as missions,
    // since a report, a commend and a verdict are made in the sender's name.
    if (is_progression_action(action)) {
        bool tokenOk = false;
        if (!player_token_matches_locked(steamId64, presentedToken, tokenOk)) {
            return error_response("Identity lookup failed: " + repository_->last_error());
        }
        if (!tokenOk) {
            return error_response("Identity token mismatch — load the inventory first to register this launcher.");
        }
        repository_->touch_player_last_seen(steamId64);
        return progression_action_locked(action, steamId64, lines);
    }

    const bool missionAction = action == "missions" || action == "mclaim" || action == "commend" ||
                               action == "referral" || action == "referral_set" || action == "mcommends" ||
                               action == "discord_ticket";
    if (missionAction) {
        return handle_mission_action_locked(action, lines, steamId64, presentedToken);
    }

    // 22 Dec 2026: the crash ticket button (crash_tickets.hpp). The identity
    // token is checked inside, so only a signed-in launcher can ask.
    if (action == "crash_ticket" || action == "crash_ticket_state") {
        return handle_crash_ticket_locked(action, lines, steamId64, presentedToken);
    }

    // 22 Dec 2026: accepting the terms (inventory_manager_legal.cpp). The
    // identity token is checked inside.
    if (action == "legal_state" || action == "legal_accept" || action == "legal_fps_set") {
        return handle_legal_locked(action, lines, steamId64, presentedToken);
    }

    // 23 Dec 2026: the website's Messages page, the unread count only
    // (inventory_manager_messages.cpp). The identity token is checked inside.
    if (action == "messages_unread") {
        return handle_messages_unread_locked(steamId64, presentedToken);
    }
    // ------------------------------------------------------------------
    // Admin actions. Authorisation model, applied to EVERY request:
    //   1. the sender must prove their identity (steam id + the per-player
    //      auth token issued at first login) — a spoofed steam id fails here;
    //   2. the sender's steam id must be on the server-side admin_whitelist
    //      with the specific capability the action needs — launcher builds,
    //      config flags and client-reported roles are never consulted;
    //   3. every mutating action is written to the append-only audit log.
    // ------------------------------------------------------------------
    const bool adminAction =
        action == "players" || action == "spawn" || action == "aban" || action == "aunban" ||
        action == "abans" || action == "ainvnew" || action == "ainvrevoke" || action == "ainvlist" ||
        action == "areports" || action == "aresolve" || action == "arestore" ||
        action == "shopadmin" ||
        action == "shoprot" || action == "flashnew" || action == "flashcancel" ||
        action == "sradmin" || action == "srtier" || action == "srbands" ||
        action == "srrun" || action == "wcredit" || action == "seasons" ||
        action == "seasonwin" || action == "seasonname" || action == "seasonadd" ||
        action == "seasondel" || action == "bioclear" || action == "integrity" ||
        action == "integrityres" ||
        action == "mints" || action == "oddsboost" ||
        action == "mrewards" || action == "mreward" ||
        // 6 Nov 2026: Season Pass Stars by hand, and the pass for everyone.
        action == "astars" || action == "passall" ||
        // The Shop's Name Change price (item-spawn permission, like the shop).
        action == "namepriceset" ||
        // 7 Oct 2026: saving what the memberships give (item-spawn
        // permission). Same story as above: no name here, no handler.
        action == "memberperksset" ||
        // Trades overhaul: one player's offers, and cancelling one.
        action == "atrades" || action == "atcancel" ||
        // Creator codes: list, add, remove (manageInvites).
        action == "acreator" ||
        // 6 Dec 2026: rating given back by a moderator.
        action == "aelorefund" ||
        // 7 Dec 2026: Case Watch access given by hand.
        action == "awatchaccess" ||
        // 20 Dec 2026: the admin fill-in boxes' player search.
        action == "afindplayer" ||
        // 23 Dec 2026: match drops that wait or were refused.
        action == "amatchdrops";
    if (adminAction) {
        return handle_admin_action_locked(action, lines, steamId64, persona, presentedToken);
    }

    // ------------------------------------------------------------------
    // Friends / trading. Every action below acts AS the requesting player,
    // so it requires the same per-player identity token as "save".
    // ------------------------------------------------------------------
    const bool socialAction =
        action == "psearch" || action == "fsend" || action == "faccept" || action == "fremove" ||
        action == "flist" || action == "hb" || action == "pinv" || action == "pfriends" ||
        // Float medals: reads as the requesting player (or `target=`, which is
        // as public as a profile backpack). Same allow-list caveat as bioget.
        action == "floatranks" ||
        action == "tcreate" || action == "tcreatecash" || action == "tcreateunit" ||
        action == "taccept" || action == "tcancel" || action == "tlist" || action == "report" ||
        // Trades overhaul (2026-09-14): a counter offer (its own verb so an
        // old host refuses the whole thing), blocks, the offers-from and
        // reverse-view settings, the Looking-for board, the not-for-trade
        // list. All act as the requesting player.
        action == "tcounter" || action == "bset" || action == "bdel" || action == "blist" ||
        action == "tsget" || action == "tsset" || action == "dsearch" ||
        action == "lflist" || action == "lfadd" || action == "lfdel" || action == "lfmatch" ||
        action == "nflist" || action == "nfset" ||
        // Reading a bio is as public as reading a profile, and writing one
        // acts as the requesting player -- which is exactly what this block's
        // identity check is for. THE HANDLERS BELOW ARE UNREACHABLE WITHOUT
        // THIS LINE: the dispatch is an allow-list, so a verb missing from it
        // falls past every handler in the block to "Unknown action." at the
        // bottom of the function -- which reads to an operator as a host that
        // has not been updated, on a host that has.
        action == "bioget" || action == "bioset" ||
        // 22 Dec 2026: the role a player picks for the personal coach.
        action == "coachroleset" ||
        // 4 Oct 2026: who has held an item (the 3D preview's ownership strip).
        // As public as the item: `item=` is a host item id, and anyone who
        // can see the item on a profile or in a trade may ask.
        action == "ihist" ||
        // The chosen display name, written as the requesting player.
        action == "nameset" ||
        // A paid name change from the Shop (27 Sep 2026).
        action == "namebuy" ||
        // M39: the profile showcase, written as the requesting player.
        action == "sshow" ||
        // 19 Nov 2026: socials (read as public as the bio, written as the
        // requesting player) and today's highlight clip count for the free
        // and paid limits (the requesting player's own).
        action == "socget" || action == "socset" || action == "clipcount" || action == "clipuse" ||
        // 30 Nov 2026: three loadouts to switch between. All three act as
        // the requesting player on their own loadouts only.
        action == "loadsets" || action == "loadswitch" || action == "loadack" || action == "loadname" ||
        // 28 Sep 2026: the Home page's big drops feed (every player's match
        // drops worth GBP 500 or more, the last seven days: as public as the
        // ladder) and the requesting player's own drops for the after-match
        // screen.
        action == "bigdrops" || action == "mydrops";
    if (socialAction) {
        return handle_social_action_locked(action, lines, steamId64, presentedToken);
    }

    return error_response("Unknown action.");
#endif  // CS_ADMIN_BUILD
}

std::string InventoryManager::encode_service_item_line(const InventoryItem& item)
{
    std::ostringstream out;
    append_item_line(out, item);
    std::string line = out.str();
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
        line.pop_back();
    }
    return line;
}


// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::string InventoryManager::encode_service_field(const std::string& value)
{
    return encode_field(value);
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::string InventoryManager::decode_service_field(const std::string& value)
{
    return decode_field(value);
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool InventoryManager::parse_service_trade_line(const std::string& line, TradeRow& tradeOut)
{
    tradeOut = TradeRow{};
    return parse_trade_line(line, tradeOut);
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool InventoryManager::parse_service_trade_item_line(const std::string& line, TradeItemRow& entryOut)
{
    entryOut = TradeItemRow{};
    return parse_trade_item_line(line, entryOut);
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool InventoryManager::parse_service_friend_line(const std::string& line, FriendLinkRow& linkOut)
{
    linkOut = FriendLinkRow{};
    return parse_friend_line(line, linkOut);
}

}  // namespace cs
