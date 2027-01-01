// ---------------------------------------------------------------------------
// What the Discord bot asks the host: bans, names, payouts, appeals, invites, Discord links.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

// The Discord bot's ban list, GET /v1/bot/bans (10 Nov 2026). The bot's password
// is checked in host_runtime.cpp before this is reached, the same way as the
// invite route.
std::pair<int, std::string> InventoryManager::handle_bot_bans()
{
#ifndef CS_ADMIN_BUILD
    return {404, "{\"ok\":false,\"error\":\"not_found\"}"};
#else
    std::vector<BanRow> bans;
    std::vector<BanRow> lifted;
    {
        std::lock_guard<std::mutex> lock(backendMutex_);
        if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
            return {503, "{\"ok\":false,\"error\":\"This launcher does not host the inventory service.\"}"};
        }
        // 11 Dec 2026: lifted in the last 14 days, with the reason. An older
        // database without lift_reason just gives none.
        repository_->list_recently_lifted_bans(static_cast<long long>(std::time(nullptr)) - 14LL * 86400LL, lifted);
        if (!repository_->list_permanent_bans(bans)) {
            json::Value out = json::Value::object();
            out.set("ok", false);
            out.set("error", "The ban list could not be read: " + repository_->last_error());
            return std::make_pair(503, out.serialize());
        }
    }
    json::Value list = json::Value::array();
    for (const BanRow& ban : bans) {
        json::Value entry = json::Value::object();
        entry.set("banId", static_cast<long long>(ban.banId));
        // As text: a Steam64 id does not survive being a JSON number.
        entry.set("steamId", std::to_string(ban.steamId));
        entry.set("name", ban.persona);
        entry.set("reason", ban.reason);
        entry.set("scope", std::string(ban_scope_text(ban.scope)));
        entry.set("createdAt", static_cast<long long>(ban.createdAt));
        entry.set("expiresAt", static_cast<long long>(ban.expiresAt));
        // 11 Nov 2026: the Discord id the host saved for this player (linked
        // or since unlinked), as text; "" when the host never heard of one.
        // The bot only uses it when it has no proven link of its own.
        entry.set("discordId", ban.discordId);
        list.push_back(std::move(entry));
    }
    json::Value liftedList = json::Value::array();
    for (const BanRow& ban : lifted) {
        json::Value entry = json::Value::object();
        entry.set("banId", static_cast<long long>(ban.banId));
        entry.set("steamId", std::to_string(ban.steamId));
        entry.set("name", ban.persona);
        entry.set("reason", ban.reason);
        entry.set("scope", std::string(ban_scope_text(ban.scope)));
        entry.set("liftedAt", static_cast<long long>(ban.liftedAt));
        entry.set("liftReason", ban.liftReason);
        entry.set("discordId", ban.discordId);
        liftedList.push_back(std::move(entry));
    }
    json::Value out = json::Value::object();
    out.set("ok", true);
    out.set("bans", std::move(list));
    out.set("lifted", std::move(liftedList));
    return std::make_pair(200, out.serialize());
#endif
}

// ---------------------------------------------------------------------------
// Identity token resets for the Discord bot (14 Nov 2026). identity_tickets.hpp
// ---------------------------------------------------------------------------

// Identity token resets for the Discord bot (14 Nov 2026), every route under
// /v1/bot/identity/ (see identity_tickets.hpp).
std::pair<int, std::string> InventoryManager::handle_bot_identity(const std::string& method, const std::string& action,
                                                                  const std::string& body)
{
#ifndef CS_ADMIN_BUILD
    (void)method;
    (void)action;
    (void)body;
    return {404, "{\"ok\":false,\"error\":\"not_found\"}"};
#else
    const auto refuse = [](int status, const std::string& error) {
        json::Value out = json::Value::object();
        out.set("ok", false);
        out.set("error", error);
        return std::make_pair(status, out.serialize());
    };
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        return refuse(503, "This launcher does not host the inventory service.");
    }
    const std::time_t now = std::time(nullptr);
    std::string error;
    if (action == "feed") {
        if (method != "GET") {
            return refuse(405, "GET only");
        }
        std::string feed;
        if (!identity_tickets::feed_json(database_, feed, error)) {
            return refuse(503, "The reset requests could not be read: " + error);
        }
        return std::make_pair(200, feed);
    }
    if (method != "POST") {
        return refuse(405, "POST only");
    }
    std::string parseError;
    const json::Value request = json::parse(body, parseError);
    const unsigned long long ticketId = std::strtoull(request["id"].as_string().c_str(), nullptr, 10);
    const std::string byWho = request["by"].as_string();

    if (action == "posted") {
        if (ticketId == 0) {
            return refuse(400, "id is needed, as text.");
        }
        if (!identity_tickets::mark_posted(database_, ticketId, request["channelId"].as_string(), now, error)) {
            return refuse(503, "The request could not be updated: " + error);
        }
        return std::make_pair(200, std::string("{\"ok\":true}"));
    }
    if (action == "refuse") {
        if (ticketId == 0 || byWho.empty()) {
            return refuse(400, "id and by are needed.");
        }
        bool found = false;
        if (!identity_tickets::refuse(database_, ticketId, byWho, now, found, error)) {
            return refuse(503, "The request could not be closed: " + error);
        }
        if (!found) {
            return refuse(409, "That request is already closed.");
        }
        log_info("invsvc", "Identity reset request #" + std::to_string(ticketId) + " refused by " + byWho);
        return std::make_pair(200, std::string("{\"ok\":true}"));
    }
    if (action == "reset") {
        // The id travels as a string: a Steam64 id does not survive being a
        // JSON number.
        const unsigned long long steamId = std::strtoull(request["steamId"].as_string().c_str(), nullptr, 10);
        if (!identity_tickets::valid_steam_id(steamId)) {
            return refuse(400, "steamId must be a 17-digit Steam64 id, sent as text.");
        }
        if (byWho.empty()) {
            return refuse(400, "by (the moderator) is needed.");
        }
        // 28 Dec 2026 (the owner: "yeah only me"): an admin's account is never reset
        // here, whoever asks. "ownerOnly" has the bot ask owner-look next.
        AdminPermissions resetPerms;
        bool resetAdmin = false;
        if (!repository_->get_listed_admin_permissions(steamId, resetPerms, resetAdmin)) {
            return refuse(503, "The admin list could not be read, so nothing was changed. Try again in a minute.");
        }
        if (resetAdmin) {
            json::Value out = json::Value::object();
            out.set("ok", false);
            out.set("ownerOnly", true);
            out.set("error", std::string("This account is on the admin list, so only the owner can reset it."));
            return std::make_pair(403, out.serialize());
        }
        std::string shownName;
        bool found = false;
        bool hadToken = false;
        bool newAccount = false;
        bool closed = false;
        if (!identity_tickets::reset_token(database_, steamId, byWho, ticketId, now, shownName, found, hadToken,
                                           newAccount, closed, error)) {
            return refuse(503, "The token could not be reset: " + error);
        }
        if (closed) {
            return refuse(409, "That request is already closed.");
        }
        if (!found) {
            return refuse(404, "No launcher account has that Steam id.");
        }
        // Forgotten here as well, so the very next sign-in is given a new one
        // straight away instead of after the short memory runs out.
        // 22 Dec 2026: and everywhere else on the host, with any launcher still
        // open on the account told to ask again.
        end_sign_ins_locked(steamId, byWho);
        log_info("invsvc", "Identity token of " + std::to_string(steamId) + " (" + shownName + ") reset by " + byWho +
                               (ticketId != 0 ? " from request #" + std::to_string(ticketId) : std::string()) +
                               (hadToken ? std::string() : " (there was no token to reset)"));
        json::Value out = json::Value::object();
        out.set("ok", true);
        out.set("steamId", std::to_string(steamId));
        out.set("name", shownName);
        out.set("hadToken", hadToken);
        out.set("newAccount", newAccount);
        out.set("isAdmin", resetAdmin);
        identity_tickets::add_ban(database_, steamId, out);  // staff's yes opens no banned account
        {
            PlayerDiscordRow link;
            bool linked = false;
            repository_->get_player_discord(steamId, link, linked);
            out.set("discordId", linked && link.unlinkedAt == 0 ? link.discordUserId : std::string());
        }
        return std::make_pair(200, out.serialize());
    }
    return refuse(404, "not_found");
#endif
}

// ---------------------------------------------------------------------------
// Giveaway payouts for the Discord bot (14 Nov 2026)
// ---------------------------------------------------------------------------

// Giveaway payouts for the Discord bot (14 Nov 2026), POST /v1/bot/payout. Pays
// launcher balance and/or Stars to one winner, found by Steam id or by the
// Discord account they connected in the launcher.
std::pair<int, std::string> InventoryManager::handle_bot_payout(const std::string& body)
{
#ifndef CS_ADMIN_BUILD
    (void)body;
    return {404, "{\"ok\":false,\"error\":\"not_found\"}"};
#else
    const auto refuse = [](int status, const std::string& error) {
        json::Value out = json::Value::object();
        out.set("ok", false);
        out.set("error", error);
        return std::make_pair(status, out.serialize());
    };
    std::string parseError;
    const json::Value request = json::parse(body, parseError);
    const long long walletCents = request["walletCents"].as_integer(0);
    const long long stars = request["stars"].as_integer(0);
    const std::string ref = clean_request_ref(request["ref"].as_string());
    const std::string note = request["note"].as_string().substr(0, 200);
    if (ref.empty()) {
        return refuse(400, "ref must be 8 to 40 letters, digits, - or _.");
    }
    if (walletCents < 0 || stars < 0 || (walletCents == 0 && stars == 0)) {
        return refuse(400, "Give walletCents, stars or both, above 0.");
    }
    if (walletCents > 0) {
        std::string amountError;
        if (!validate_wallet_topup(walletCents, amountError)) {
            return refuse(400, amountError);
        }
    }
    if (stars > 100000) {
        return refuse(400, "A Star payout is at most 100000.");
    }

    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        return refuse(503, "This launcher does not host the inventory service.");
    }

    // Who is paid: the Steam id the bot sends (from a link made with the
    // launcher's Connect Discord button), or else the Discord account the
    // host saved from that same button. A Steam id typed in by a player is
    // never enough, which is why the bot only sends proven ones.
    unsigned long long target = std::strtoull(request["steamId"].as_string().c_str(), nullptr, 10);
    const std::string discordText = request["discordId"].as_string();
    if (target == 0 && !discordText.empty()) {
        const unsigned long long discordId = std::strtoull(discordText.c_str(), nullptr, 10);
        std::vector<DbRow> rows;
        if (discordId == 0 ||
            !database_.query("SELECT steam_id FROM player_discord WHERE discord_user_id = ? AND unlinked_at = 0",
                             {discordId}, rows)) {
            return refuse(503, "The Discord link could not be read: " + database_.last_error());
        }
        if (rows.size() > 1) {
            return refuse(409, "That Discord account is connected to more than one launcher account.");
        }
        if (rows.size() == 1 && rows.front().columns[0]) {
            target = std::strtoull(rows.front().columns[0]->c_str(), nullptr, 10);
        }
    }
    if (target == 0) {
        return refuse(404, "That Discord account is not connected to a launcher account.");
    }
    bool exists = false;
    if (!repository_->player_exists(target, exists)) {
        return refuse(503, "Player lookup failed: " + repository_->last_error());
    }
    if (!exists) {
        return refuse(404, "That player has no launcher account.");
    }

    json::Value out = json::Value::object();
    out.set("ok", true);
    out.set("steamId", std::to_string(target));
    const std::string refKey = "giveaway:" + ref;
    if (walletCents > 0) {
        long long balanceAfter = 0;
        bool alreadyApplied = false;
        std::string error;
        if (!repository_->credit_wallet_cents(target, walletCents, "giveaway", refKey, 0, note, balanceAfter,
                                              alreadyApplied, error)) {
            return refuse(503, "The balance could not be paid: " + error);
        }
        out.set("walletPaid", true);
        out.set("walletReplay", alreadyApplied);
        out.set("balanceCents", balanceAfter);
        if (!alreadyApplied) {
            repository_->audit_admin_action(0, "giveaway_wallet", target,
                                            std::to_string(walletCents) + "c -- " + note);
        }
    }
    if (stars > 0) {
        const InventoryRepository::StarSeason season =
            repository_->star_season_at(static_cast<long long>(std::time(nullptr)));
        bool alreadyApplied = false;
        std::string error;
        // Into the spendable balance, not the season's earned count, the
        // same as an admin's Star grant.
        if (!repository_->credit_stars(target, season.number, 0, stars, "giveaway", refKey, 0, note, alreadyApplied,
                                       error)) {
            // The balance above (if any) is already paid; the bot sends the
            // same ref again and only the Stars are tried a second time.
            return refuse(503, "The Stars could not be paid: " + error);
        }
        out.set("starsPaid", true);
        out.set("starsReplay", alreadyApplied);
        if (!alreadyApplied) {
            repository_->audit_admin_action(0, "giveaway_stars", target, std::to_string(stars) + " -- " + note);
        }
    }
    log_info("invsvc", "Giveaway payout to " + std::to_string(target) + ": " + std::to_string(walletCents) +
                           " cents, " + std::to_string(stars) + " Stars (" + ref + ")");
    if (eventBroadcaster_) {
        eventBroadcaster_("inv.update", "{\"steamId\":\"" + std::to_string(target) + "\"}");
    }
    return std::make_pair(200, out.serialize());
#endif
}

// A ban appeal accepted on Discord (16 Dec 2026), POST /v1/bot/appeal-lift.
std::pair<int, std::string> InventoryManager::handle_bot_appeal_lift(const std::string& body, bool checkOnly)
{
#ifndef CS_ADMIN_BUILD
    (void)body;
    (void)checkOnly;
    return {404, "{\"ok\":false,\"error\":\"not_found\"}"};
#else
    const auto refuse = [](int status, const std::string& error) {
        json::Value out = json::Value::object();
        out.set("ok", false);
        out.set("error", error);
        return std::make_pair(status, out.serialize());
    };
    std::string parseError;
    const json::Value request = json::parse(body, parseError);
    const unsigned long long target = std::strtoull(request["steamId"].as_string().c_str(), nullptr, 10);
    if (target < 76561197960265728ULL) {
        return refuse(400, "steamId must be the player's 64-bit Steam id.");
    }
    const long long appealId = request["appealId"].as_integer(0);
    const unsigned long long staffSteamId =
        std::strtoull(request["staffSteamId"].as_string().c_str(), nullptr, 10);
    std::string staffName = request["staffName"].as_string().substr(0, 60);
    if (staffName.empty()) {
        staffName = "staff";
    }
    // 22 Dec 2026 review: Accept lifts every active ban, so a ban given after
    // the appeal was sent (say a new cheating ban while a chat ban appeal
    // waited) must never be lifted by surprise. appealSentAt is when the player
    // sent the appeal (0 = unknown, no check); liftNewer is staff's second,
    // clear press that says "lift that one too".
    const long long appealSentAt = request["appealSentAt"].as_integer(0);
    const bool liftNewer = request["liftNewer"].is_bool() && request["liftNewer"].as_bool();
    std::string reply = request["reply"].as_string();
    for (char& c : reply) {
        if (c == '\r' || c == '\n' || c == '\t') {
            c = ' ';
        }
    }
    // The lift reason the admin launcher would ask for, filled in from the
    // appeal: which appeal, who accepted it, and what they told the player.
    const std::string reason = "Ban appeal " + (appealId > 0 ? "#" + std::to_string(appealId) + " " : std::string())
                               + "accepted on Discord by " + staffName + ": " + reply;
    if (!checkOnly && !lift_reason_ok(reason)) {
        return refuse(400, kLiftReasonNeeded);
    }

    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        return refuse(503, "This launcher does not host the inventory service.");
    }
    bool banned = false;
    BanRow existing;
    if (!repository_->get_active_ban(target, banned, existing, BanScope::All)) {
        return refuse(503, "The ban could not be read: " + repository_->last_error());
    }
    // get_active_ban answers the newest active ban, so one row says whether
    // any ban is newer than the appeal.
    const bool newer = banned && appealSentAt > 0 && static_cast<long long>(existing.createdAt) > appealSentAt;
    json::Value newerBan = json::Value::object();
    if (newer) {
        newerBan.set("reason", existing.reason.substr(0, 300));
        newerBan.set("createdAt", static_cast<long long>(existing.createdAt));
        newerBan.set("expiresAt", static_cast<long long>(existing.expiresAt));
        newerBan.set("scope", std::string(ban_scope_text(existing.scope)));
    }
    json::Value out = json::Value::object();
    out.set("ok", true);
    out.set("steamId", std::to_string(target));
    if (checkOnly) {
        out.set("banned", banned);
        if (newer) {
            out.set("newerBan", newerBan);
        }
        return std::make_pair(200, out.serialize());
    }
    if (newer && !liftNewer) {
        json::Value stop = json::Value::object();
        stop.set("ok", false);
        stop.set("error", std::string("newer_ban"));
        stop.set("newerBan", newerBan);
        log_info("invsvc", "Ban appeal " + std::to_string(appealId) + ": not lifted, " + std::to_string(target)
                               + " has a ban newer than the appeal");
        return std::make_pair(409, stop.serialize());
    }
    if (!banned) {
        // Already lifted (by hand in the admin launcher, or it ran out).
        out.set("lifted", false);
        return std::make_pair(200, out.serialize());
    }
    // Nobody lifts their own ban, through the Discord bot either.
    if (staffSteamId == target) {
        return refuse(403, "You cannot lift your own ban. Ask another member of staff.");
    }
    std::string error;
    if (!repository_->unban_player(target, staffSteamId, nullptr, reason, error)) {
        return refuse(503, error.empty() ? std::string("The ban could not be lifted.") : error);
    }
    repository_->audit_admin_action(staffSteamId, "unban", target,
                                    "ban appeal accepted on Discord, reason=" + trim_lift_reason(reason));
    notify_ban_lifted_locked(target);
    log_info("invsvc", "Ban appeal " + std::to_string(appealId) + " accepted on Discord by " + staffName
                           + ": every ban on " + std::to_string(target) + " lifted");
    out.set("lifted", true);
    return std::make_pair(200, out.serialize());
#endif
}

// ---------------------------------------------------------------------------
// Discord links through the host (11 Nov 2026). See discord_link_rules.hpp.
// ---------------------------------------------------------------------------

// The checks every hosted-service request passes, for a request answered outside
// the host lock: the shared service token, the sender's Steam id, the launcher
// ban gate and the sender's identity token.
bool InventoryManager::verify_service_sender(const std::string& body, unsigned long long& steamIdOut,
                                             std::string& errorOut)
{
    steamIdOut = 0;
    errorOut.clear();
#ifndef CS_ADMIN_BUILD
    (void)body;
    errorOut = "This launcher build cannot host the inventory service.";
    return false;
#else
    const std::vector<std::string> lines = split_lines(body);
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        errorOut = "This launcher does not host the inventory service.";
        return false;
    }
    if (settings_.apiToken.empty()) {
        errorOut = "Inventory service disabled (no api_token configured on the host).";
        return false;
    }
    if (!secret_matches(line_value(lines, "token"), settings_.apiToken)) {
        errorOut = "Invalid access token.";
        return false;
    }
    // One player per request, named by a real Steam id (the same rule as
    // matchmaking_request_refusal: a second steam line is a trick, not a typo).
    int steamLines = 0;
    for (const std::string& line : lines) {
        if (line.rfind("steam=", 0) == 0) {
            ++steamLines;
        }
    }
    const std::string steamText = line_value(lines, "steam");
    const unsigned long long steamId64 = std::strtoull(steamText.c_str(), nullptr, 10);
    if (steamLines != 1 || steamText.size() != 17 || steamId64 == 0 ||
        steamText.find_first_not_of("0123456789") != std::string::npos) {
        errorOut = "Missing or invalid steam id.";
        return false;
    }
    // Whose account it is comes first: a ban is only told to its owner
    // (30 Dec 2026, ban_answer_rules.hpp).
    bool tokenMatches = false;
    if (!player_token_matches_locked(steamId64, line_value(lines, "ptoken"), tokenMatches)) {
        errorOut = "Identity lookup failed: " + repository_->last_error();
        return false;
    }
    if (!tokenMatches) {
        errorOut = "Identity token mismatch — load the inventory first to register this launcher.";
        return false;
    }
    // The launcher door's ban gate, through the same short memory as every
    // other request.
    bool banned = false;
    BanRow ban;
    if (!launcher_ban_locked(steamId64, banned, ban)) {
        errorOut = "Ban lookup failed: " + repository_->last_error();
        return false;
    }
    if (banned) {
        errorOut = format_ban_message(ban);
        return false;
    }
    steamIdOut = steamId64;
    return true;
#endif
}

// Saves what the bot said about one player's link in player_discord. Linked: the
// Discord id and name, and "last confirmed" now.
void InventoryManager::record_discord_link(unsigned long long steamId, bool linked,
                                           const std::string& discordUserId, const std::string& discordUsername)
{
#ifndef CS_ADMIN_BUILD
    (void)steamId;
    (void)linked;
    (void)discordUserId;
    (void)discordUsername;
#else
    if (steamId == 0) {
        return;
    }
    const unsigned long long discordNumber = std::strtoull(discordUserId.c_str(), nullptr, 10);
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        return;
    }
    const std::time_t now = std::time(nullptr);
    const bool ok = linked && discordNumber != 0
                        ? repository_->upsert_player_discord(steamId, discordNumber, discordUsername, now)
                        : repository_->mark_player_discord_unlinked(steamId, now);
    if (!ok) {
        // Most often a Steam id the players table has never seen (the row
        // needs one). Nothing to do about it here; the next look-up tries again.
        log_warn("discord", "Could not save the Discord link of " + std::to_string(steamId) + ": " +
                  repository_->last_error());
    }
#endif
}

// The saved row for one player, for the admin "last seen" fallback.
bool InventoryManager::stored_discord_link(unsigned long long steamId, PlayerDiscordRow& rowOut, bool& foundOut)
{
    rowOut = PlayerDiscordRow();
    foundOut = false;
#ifndef CS_ADMIN_BUILD
    (void)steamId;
    return false;
#else
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_ || steamId == 0) {
        return false;
    }
    return repository_->get_player_discord(steamId, rowOut, foundOut);
#endif
}

// Steam ids whose saved row is still marked linked (the daily copy).
bool InventoryManager::stored_linked_discord_steam_ids(std::vector<unsigned long long>& steamIdsOut)
{
    steamIdsOut.clear();
#ifndef CS_ADMIN_BUILD
    return false;
#else
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        return false;
    }
    return repository_->list_linked_player_discord(steamIdsOut);
#endif
}

// The Discord bot's invite route, POST /v1/invites/for-player (28 Sep 2026). The
// bot's password is checked in host_runtime.cpp before this is reached.
std::pair<int, std::string> InventoryManager::handle_bot_invite(const std::string& body)
{
#ifndef CS_ADMIN_BUILD
    (void)body;
    return {404, "{\"ok\":false,\"error\":\"not_found\"}"};
#else
    const auto refuse = [](int status, const std::string& error) {
        json::Value out = json::Value::object();
        out.set("ok", false);
        out.set("error", error);
        return std::make_pair(status, out.serialize());
    };

    // The id travels as a string: a Steam64 id does not survive being a JSON
    // number (a double holds 53 bits), so a number is refused, not rounded.
    std::string parseError;
    const json::Value request = json::parse(body, parseError);
    const std::string steamText = request["steamId"].as_string();
    bool digits = steamText.size() == 17;
    for (char c : steamText) {
        if (c < '0' || c > '9') {
            digits = false;
        }
    }
    const unsigned long long steamId64 = digits ? std::strtoull(steamText.c_str(), nullptr, 10) : 0ULL;
    if (steamId64 < 76561197960265728ULL) {
        return refuse(400, "steamId must be a 17-digit Steam64 id, sent as a string.");
    }
    const std::string discordId = request["discordId"].as_string();
    const std::string discordName = request["discordName"].as_string();
    // 22 Dec 2026: the bot may also say where a check is up to, without
    // asking for a code: "checking", "staff", "fix" or "denied" (with
    // "retryAt", epoch seconds, for denied). The launcher's sign-up screen
    // shows it (action invite_state). No "state" = asking for a code, as
    // before. Any other state is refused so a typo shows up in the bot log.
    const std::string checkState = request["state"].as_string();
    if (!checkState.empty() && checkState != "checking" && checkState != "staff" && checkState != "fix" &&
        checkState != "denied") {
        return refuse(400, "state must be checking, staff, fix or denied.");
    }

    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        return refuse(503, "This launcher does not host the inventory service.");
    }

    // Somebody who already has a launcher account (or has already used a
    // code) needs nothing: the bot tells them to just sign in.
    bool exists = false;
    bool redeemed = false;
    if (!repository_->player_exists(steamId64, exists) ||
        !repository_->has_invite_redemption(steamId64, redeemed)) {
        return refuse(503, "Player lookup failed: " + repository_->last_error());
    }
    if (exists || redeemed) {
        json::Value out = json::Value::object();
        out.set("ok", true);
        out.set("alreadyPlayer", true);
        return std::make_pair(200, out.serialize());
    }
    if (!checkState.empty()) {
        const json::Value& retry = request["retryAt"];
        const long long retryAt =
            checkState == "denied" && retry.is_number() ? static_cast<long long>(retry.as_number()) : 0;
        if (!repository_->set_invite_check_state(steamId64, checkState, retryAt)) {
            return refuse(503, "Check state save failed: " + repository_->last_error());
        }
        json::Value out = json::Value::object();
        out.set("ok", true);
        out.set("state", checkState);
        return std::make_pair(200, out.serialize());
    }

    std::string code;
    if (!repository_->find_player_invite_code(steamId64, code)) {
        return refuse(503, "Invite lookup failed: " + repository_->last_error());
    }
    const bool reused = !code.empty();
    if (!reused) {
        // A clash with an existing code is next to impossible (32^12), but the
        // primary key would refuse one, so try again rather than fail.
        for (int attempt = 0; attempt < 3 && code.empty(); ++attempt) {
            const std::string candidate = generate_invite_code();
            if (repository_->create_player_invite_code(candidate, steamId64)) {
                code = candidate;
            }
        }
        if (code.empty()) {
            return refuse(503, "Invite creation failed: " + repository_->last_error());
        }
    }
    // The code supersedes whatever the check said before.
    repository_->clear_invite_check_state(steamId64);
    // 22 Dec 2026: verified on the website, not Discord: the launcher lets
    // them skip the Discord link step (invite_state, discordoptional).
    const bool viaWeb = request["via"].as_string() == "web";
    // 23 Dec 2026: noted first, so if the mark below fails the bot can still
    // add it later with this code (POST /v1/bot/web-verified).
    if (viaWeb && !repository_->record_web_invite_code(code, steamId64)) {
        return refuse(503, "Could not record the website code: " + repository_->last_error());
    }
    if (viaWeb && !repository_->mark_web_verified(steamId64)) {
        return refuse(503, "Could not record the website check: " + repository_->last_error());
    }
    repository_->audit_admin_action(0, reused ? "invite_bot_resend" : "invite_bot_create", steamId64,
                                    "code=" + code + " discord=" + discordId + " name=" + discordName +
                                        (viaWeb ? " via=web" : ""));
    json::Value out = json::Value::object();
    out.set("ok", true);
    out.set("code", code);
    out.set("reused", reused);
    return std::make_pair(200, out.serialize());
#endif
}

}  // namespace cs
