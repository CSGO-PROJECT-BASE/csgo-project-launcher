// ---------------------------------------------------------------------------
// The host's answers to the admin launcher: one block per admin action. Every one checks the
// admin_whitelist permission it needs.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

namespace {

void append_run_line(std::ostringstream& stream, const SeasonRewardRun& run)
{
    stream << "SRUN\t" << run.seasonNumber << '\t' << static_cast<long long>(run.startedAt) << '\t'
           << static_cast<long long>(run.finishedAt) << '\t' << run.playerCount << '\t'
           << run.grantedCount << '\t' << run.failedCount << '\t' << run.skippedCount << '\t'
           << run.runBy << '\t' << encode_field(run.error) << '\n';
}

void append_season_line(std::ostringstream& stream, const SeasonRow& season, bool paid)
{
    stream << "SEASON\t" << season.seasonNumber << '\t'
           << static_cast<long long>(season.startsAt) << '\t'
           << static_cast<long long>(season.endsAt) << '\t'
           << (season.overridden ? 1 : 0) << '\t' << season.updatedBy << '\t'
           << static_cast<long long>(season.updatedAt) << '\t' << (paid ? 1 : 0) << '\t'
           // APPENDED, not inserted. A launcher built before this field reads
           // the eight columns it knows and ignores the ninth; one built after
           // it reads an eight-column line from an older host as an empty
           // name, which is the same thing as "derive it". Either way both
           // ends keep working, which is what putting it last buys.
           << encode_field(season.displayName) << '\n';
}

}  // namespace

#ifdef CS_ADMIN_BUILD
namespace {

// The idempotency uid of item number `index` of a spawn sent under a
// reference: 32 hex characters, the same every time for the same sender,
// reference and position, so a repeated spawn names the same rows.
std::string uid_from_request_ref(unsigned long long senderSteamId, const std::string& ref, std::size_t index)
{
    const std::string text =
        "spawn|" + std::to_string(senderSteamId) + "|" + ref + "|" + std::to_string(index);
    unsigned long long h1 = 1469598103934665603ULL;
    unsigned long long h2 = 0x9E3779B97F4A7C15ULL;
    for (const unsigned char c : text) {
        h1 = (h1 ^ c) * 1099511628211ULL;
        h2 = (h2 ^ c) * 0x100000001B3ULL;
        h2 ^= h2 >> 29;
    }
    char buffer[33];
    std::snprintf(buffer, sizeof(buffer), "%016llx%016llx", h1, h2);
    return std::string(buffer, 32);
}

}  // namespace

#endif

namespace {

// The pool as three counts plus what fell out of it, for the admin panel.
void append_pool_lines(std::ostringstream& stream, const SeasonRewardPool& pool)
{
    for (const auto& entry : pool.byBand) {
        stream << "SPOOL\t" << encode_field(entry.first) << '\t' << entry.second.size() << '\n';
    }
    stream << "SPOOLX\t" << pool.unpriced << '\t' << pool.unbanded << '\t' << pool.rejected << '\n';
}

}  // namespace

#ifdef CS_ADMIN_BUILD

// The admin part of handle_service_request_locked (which still decides that a
// request belongs here: its "adminAction" list). Same lock, same order of checks.
std::string InventoryManager::handle_admin_action_locked(
        const std::string& action, const std::vector<std::string>& lines,
        unsigned long long steamId64, const std::string& persona, const std::string& presentedToken)
{
        // 7 Oct 2026: through the short per-player memory of the token
        // (player_token_matches_locked) -- the same check, one database read
        // fewer on nearly every request.
        bool tokenMatches = false;
        if (!player_token_matches_locked(steamId64, presentedToken, tokenMatches)) {
            return service_database_error("Identity lookup failed: " + repository_->last_error());
        }
        if (!tokenMatches) {
            return service_token_refused("Identity token mismatch — load the inventory first to register this launcher.");
        }

        AdminPermissions perms;
        bool isAdmin = false;
        bool needsProof = false;
        if (!repository_->get_admin_permissions(steamId64, perms, isAdmin, &needsProof)) {
            return service_database_error("Admin lookup failed: " + repository_->last_error());
        }
        if (needsProof) {
            return service_account_refused(action, "Your admin rights need a Steam sign-in first. Open the newest admin launcher and "
                                  "press Sign in through Steam.");
        }
        if (!isAdmin) {
            return service_account_refused(action, "Admin access denied.");
        }

        if (action == "amatchdrops") {
            std::string document;
            std::string error;
            if (!match_drops_state_locked(perms, document, error)) {
                return error_response(error);
            }
            return "ok=1\njson=" + document + "\n";
        }

        if (action == "players") {
            if (!perms.spawnItems && !perms.banPlayers && !perms.moderateReports) {
                return error_response("Admin access denied.");
            }
            std::vector<std::pair<unsigned long long, std::string>> players;
            if (!repository_->list_players(players)) {
                return error_response("Player list failed: " + repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\n";
            for (const auto& player : players) {
                response << "PLAYER\t" << player.first << '\t' << encode_field(player.second) << '\n';
            }
            return response.str();
        }

        if (action == "spawn") {
            if (!perms.spawnItems) {
                return service_account_refused(action, "Admin access denied.");
            }
            const unsigned long long targetSteamId =
                std::strtoull(line_value(lines, "target").c_str(), nullptr, 10);
            if (targetSteamId == 0) {
                return error_response("Missing or invalid target steam id.");
            }
            std::vector<InventoryItem> items;
            for (const auto& line : lines) {
                InventoryItem item;
                if (line.rfind("ITEM\t", 0) == 0 && parse_item_line(line, item)) {
                    item.dbItemId = 0;          // spawns are always new instances
                    item.equippedState.clear();  // granted items arrive unequipped
                    item.casketId = 0;           // ...and in the main inventory
                    items.push_back(std::move(item));
                }
                if (items.size() > kMaxServiceItems) {
                    return error_response("Too many items in request.");
                }
            }
            if (items.empty()) {
                return error_response("Nothing to spawn.");
            }
            // 7 Oct 2026: AN OPTIONAL RETRY REFERENCE, `ref=`. A spawn whose
            // answer was lost (a timeout after the host had already stored
            // it) and was then sent again gave the items twice. A sender
            // that names a reference -- 8 to 40 letters, digits, '-' or '_',
            // the same one on the retry -- now gets each item a fixed
            // idempotency uid made from it, and a repeat of a spawn that is
            // already stored is answered "done" without storing anything. No
            // reference means exactly what it always did: every request is a
            // new spawn.
            const std::string spawnRef = clean_request_ref(line_value(lines, "ref"));
            {
                if (!spawnRef.empty()) {
                    bool alreadyStored = false;
                    for (std::size_t index = 0; index < items.size(); ++index) {
                        InventoryItem& item = items[index];
                        if (item.clientUid.empty()) {
                            item.clientUid = uid_from_request_ref(steamId64, spawnRef, index);
                        }
                        // Any of them, not only the first: with a full inventory
                        // the first can have been paid instead of given.
                        if (!alreadyStored && item.itemType != InventoryItemType::Key) {
                            if (!repository_->client_uid_exists(item.clientUid, alreadyStored)) {
                                return service_database_error("Spawn failed: " + repository_->last_error());
                            }
                        }
                    }
                    if (alreadyStored) {
                        int storedVersion = 0;
                        repository_->get_inventory_version(targetSteamId, storedVersion);
                        return "ok=1\nversion=" + std::to_string(storedVersion) + "\nreplay=1\n";
                    }
                }
            }
            int version = 0;
            // Ensure the target player row exists even if they never logged in yet.
            if (!repository_->upsert_player(targetSteamId, std::string(), version)) {
                return service_database_error("Player setup failed: " + repository_->last_error());
            }
            std::ostringstream detail;
            detail << items.size() << " item(s):";
            for (const auto& item : items) {
                detail << ' ' << item.itemName << ';';
            }
            // A match drop (the game server plugin's rewards.sp comes this
            // way) or an admin's grant. Past the inventory limit (6 Dec 2026)
            // what does not fit is paid as wallet money instead.
            long long paidCents = 0;
            if (!(spawnRef.empty() ? spawn_or_pay_locked(targetSteamId, items, version, &paidCents)
                                   : spawn_or_pay_once_locked(targetSteamId, items, version, &paidCents))) {
                return service_database_error("Spawn failed: " + repository_->last_error());
            }
            if (paidCents > 0) {
                detail << " inventory full, paid " << paidCents << " cents instead of what did not fit;";
            }
            repository_->audit_admin_action(steamId64, "spawn_items", targetSteamId, detail.str());
            // Push the update to the recipient's live session immediately;
            // the 10s version poll stays as the fallback.
            if (eventBroadcaster_) {
                eventBroadcaster_("inv.update", "{\"steamId\":\"" + std::to_string(targetSteamId) + "\"}");
            }
            return "ok=1\nversion=" + std::to_string(version) + "\n" +
                   (paidCents > 0 ? "paidCents=" + std::to_string(paidCents) + "\n" : std::string());
        }

        // The shop shelf and the flash-round schedule. Gated on spawnItems:
        // stocking the shop is deciding what enters players' inventories, and
        // that is the same authority as granting an item outright.
        if (action == "shopadmin" || action == "shoprot" || action == "flashnew" ||
            action == "flashcancel") {
            if (!perms.spawnItems) {
                return error_response("Admin access denied.");
            }

            if (action == "shopadmin") {
                SeasonRow current{std::atoi(line_value(lines, "season").c_str()),
                                  static_cast<std::time_t>(std::strtoll(line_value(lines, "starts").c_str(), nullptr, 10)),
                                  static_cast<std::time_t>(std::strtoll(line_value(lines, "ends").c_str(), nullptr, 10))};
                SeasonRow next{std::atoi(line_value(lines, "nextseason").c_str()),
                               static_cast<std::time_t>(std::strtoll(line_value(lines, "nextstarts").c_str(), nullptr, 10)),
                               static_cast<std::time_t>(std::strtoll(line_value(lines, "nextends").c_str(), nullptr, 10))};
                if (current.seasonNumber <= 0) {
                    const SeasonWindow window = season_for(std::time(nullptr));
                    current = SeasonRow{window.number, window.startsAt, window.endsAt};
                }
                if (next.seasonNumber <= 0) {
                    const SeasonWindow window = next_season_after(std::time(nullptr));
                    next = SeasonRow{window.number, window.startsAt, window.endsAt};
                }
                resolve_current_season_locked(std::time(nullptr), current);
                resolve_next_season_locked(current, next);

                std::vector<ShopRotationRow> currentRotation;
                std::vector<ShopRotationRow> nextRotation;
                std::vector<FlashRoundRow> flash;
                if (!repository_->get_shop_rotation(current.seasonNumber, currentRotation) ||
                    !repository_->get_shop_rotation(next.seasonNumber, nextRotation) ||
                    !repository_->list_flash_rounds(/*liveOnly=*/false, std::time(nullptr), flash)) {
                    return error_response("Shop read failed: " + repository_->last_error());
                }
                std::ostringstream response;
                response << "ok=1\n"
                         << "season=" << current.seasonNumber << '\n'
                         << "starts=" << static_cast<long long>(current.startsAt) << '\n'
                         << "ends=" << static_cast<long long>(current.endsAt) << '\n'
                         << "nextseason=" << next.seasonNumber << '\n'
                         << "nextstarts=" << static_cast<long long>(next.startsAt) << '\n'
                         << "nextends=" << static_cast<long long>(next.endsAt) << '\n';
                for (const ShopRotationRow& row : currentRotation) {
                    append_rotation_line(response, "ROT", row);
                }
                for (const ShopRotationRow& row : nextRotation) {
                    append_rotation_line(response, "NROT", row);
                }
                for (const FlashRoundRow& round : flash) {
                    append_flash_line(response, round);
                }
                return response.str();
            }

            if (action == "shoprot") {
                const int seasonNumber = std::atoi(line_value(lines, "season").c_str());
                if (seasonNumber <= 0) {
                    return error_response("Missing season.");
                }
                std::vector<ShopRotationRow> rows;
                for (const auto& line : lines) {
                    ShopRotationRow row;
                    if (line.rfind("ROT\t", 0) == 0 && parse_rotation_line(line, row)) {
                        row.seasonNumber = seasonNumber;
                        rows.push_back(std::move(row));
                    }
                }
                std::string error;
                if (!repository_->set_shop_rotation(seasonNumber, rows, error)) {
                    return error_response(error);
                }
                repository_->audit_admin_action(steamId64, "shop_rotation", 0,
                                                "season=" + std::to_string(seasonNumber) +
                                                    " slots=" + std::to_string(rows.size()));
                if (eventBroadcaster_) {
                    eventBroadcaster_("shop.changed", "{}");
                }
                return "ok=1\n";
            }

            if (action == "flashnew") {
                FlashRoundRow round;
                round.seasonNumber = std::atoi(line_value(lines, "season").c_str());
                round.itemName = decode_field(line_value(lines, "name"));
                round.price = std::atoi(line_value(lines, "price").c_str());
                // Absent from an older admin launcher, which sent an absolute
                // price and nothing else. 0 then, and `price` above is what
                // the round sells at -- the same pairing every other read of
                // these two fields uses.
                round.priceOffsetPercent = std::atoi(line_value(lines, "offset").c_str());
                if (round.priceOffsetPercent < -kFlashMaxOffsetPercent ||
                    round.priceOffsetPercent > kFlashMaxOffsetPercent) {
                    return error_response("A flash price may be nudged by at most " +
                                          std::to_string(kFlashMaxOffsetPercent) +
                                          "% off the price sheet either way.");
                }
                round.stockTotal = std::atoi(line_value(lines, "stock").c_str());
                round.startsAt =
                    static_cast<std::time_t>(std::strtoll(line_value(lines, "starts").c_str(), nullptr, 10));
                round.endsAt =
                    static_cast<std::time_t>(std::strtoll(line_value(lines, "ends").c_str(), nullptr, 10));
                round.createdBy = steamId64;
                unsigned long long flashId = 0;
                std::string error;
                if (!repository_->create_flash_round(round, flashId, error)) {
                    return error_response(error);
                }
                repository_->audit_admin_action(steamId64, "flash_round_create", 0,
                                                round.itemName + " x" + std::to_string(round.stockTotal) +
                                                    " @" + std::to_string(round.price) + "c (" +
                                                    std::to_string(round.priceOffsetPercent) +
                                                    "% off sheet)");
                if (eventBroadcaster_) {
                    eventBroadcaster_("shop.changed", "{}");
                }
                return "ok=1\nflash=" + std::to_string(flashId) + "\n";
            }

            const unsigned long long flashId =
                std::strtoull(line_value(lines, "flash").c_str(), nullptr, 10);
            std::string error;
            if (!repository_->cancel_flash_round(flashId, error)) {
                return error_response(error);
            }
            repository_->audit_admin_action(steamId64, "flash_round_cancel", 0,
                                            "flash=" + std::to_string(flashId));
            if (eventBroadcaster_) {
                eventBroadcaster_("shop.changed", "{}");
            }
            return "ok=1\n";
        }

        if (action == "aban" || action == "aunban") {
            banGateCache_.clear();  // M32: the next request of anyone re-reads the table
        }
        if (action == "aban") {
            if (!perms.banPlayers) {
                return error_response("Admin access denied.");
            }
            const unsigned long long targetSteamId =
                std::strtoull(line_value(lines, "target").c_str(), nullptr, 10);
            if (targetSteamId == 0) {
                return error_response("Missing or invalid target steam id.");
            }
            const std::string reason = decode_field(line_value(lines, "reason"));
            const BanScope scope = ban_scope_from_text(line_value(lines, "scope"));
            const std::time_t expiresAt =
                static_cast<std::time_t>(std::strtoll(line_value(lines, "expires").c_str(), nullptr, 10));
            std::string error;
            if (!repository_->ban_player(targetSteamId, reason, steamId64, expiresAt, scope, error)) {
                return error_response(error);
            }
            repository_->audit_admin_action(steamId64, "ban", targetSteamId,
                "reason=" + reason + " expires=" + (expiresAt == 0 ? "never" : std::to_string(expiresAt)));
            if (eventBroadcaster_) {
                eventBroadcaster_("player.banned", "{\"steamId\":\"" + std::to_string(targetSteamId) + "\"}");
            }
            // Out of the match they are in, now (host_runtime.cpp wires this
            // to the game servers).
            if (banEnforcer_) {
                banEnforcer_(targetSteamId, true, reason);
            }
            return "ok=1\n";
        }

        // Beside the ban verbs, and gated on the same capability. Removing
        // what somebody wrote about themselves is the same authority as
        // removing their account, and a smaller version of it.
        //
        // CLEAR ONLY. There is no admin path that WRITES a bio: a moderation
        // tool that can put words on another player's profile is a moderation
        // tool that can impersonate them, and nothing here needs that.
        if (action == "bioclear") {
            if (!perms.banPlayers) {
                return error_response("Admin access denied.");
            }
            const unsigned long long targetSteamId =
                std::strtoull(line_value(lines, "target").c_str(), nullptr, 10);
            if (targetSteamId == 0) {
                return error_response("Missing or invalid target steam id.");
            }
            std::string bioError;
            if (!repository_->set_player_bio(targetSteamId, std::string(), bioError)) {
                return error_response(bioError.empty() ? "That bio could not be cleared."
                                                       : bioError);
            }
            repository_->audit_admin_action(steamId64, "bio_clear", targetSteamId, std::string());
            return "ok=1\n";
        }

        if (action == "aunban") {
            if (!perms.banPlayers) {
                return error_response("Admin access denied.");
            }
            const unsigned long long targetSteamId =
                std::strtoull(line_value(lines, "target").c_str(), nullptr, 10);
            if (targetSteamId == 0) {
                return error_response("Missing or invalid target steam id.");
            }
            const std::string scopeText = line_value(lines, "scope");
            const BanScope scope = ban_scope_from_text(scopeText);
            // 11 Dec 2026: a reason is required. An admin launcher from
            // before then sends none and is refused, with words that say why.
            const std::string reason = decode_field(line_value(lines, "reason"));
            if (!lift_reason_ok(reason)) {
                return error_response(std::string(kLiftReasonNeeded)
                                      + " If there is no box for it, update the admin launcher.");
            }
            // Nobody lifts their own ban.
            if (steamId64 == targetSteamId) {
                return error_response("You cannot lift your own ban. Ask another member of staff.");
            }
            std::string error;
            // An older admin build sends no scope; lift everything, which is
            // what it believed it was asking for.
            if (!repository_->unban_player(targetSteamId, steamId64,
                                           scopeText.empty() ? nullptr : &scope, reason, error)) {
                return error_response(error);
            }
            repository_->audit_admin_action(steamId64, "unban", targetSteamId,
                                            (scopeText.empty() ? std::string() : "scope=" + scopeText + " ")
                                                + "reason=" + trim_lift_reason(reason));
            notify_ban_lifted_locked(targetSteamId);
            return "ok=1\n";
        }

        if (action == "abans") {
            if (!perms.banPlayers) {
                return error_response("Admin access denied.");
            }
            std::vector<BanRow> bans;
            if (!repository_->list_bans(bans)) {
                return error_response("Ban list failed: " + repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\n";
            for (const auto& ban : bans) {
                response << "BAN\t" << ban.steamId << '\t' << encode_field(ban.persona) << '\t'
                         << encode_field(ban.reason) << '\t' << ban.bannedBy << '\t'
                         << static_cast<long long>(ban.createdAt) << '\t'
                         << static_cast<long long>(ban.expiresAt) << '\t'
                         << ban_scope_text(ban.scope) << '\n';
            }
            return response.str();
        }

        if (action == "ainvnew") {
            if (!perms.manageInvites) {
                return error_response("Admin access denied.");
            }
            int maxUses = std::atoi(line_value(lines, "uses").c_str());
            if (maxUses < 1) {
                maxUses = 1;
            }
            if (maxUses > 1000) {
                maxUses = 1000;
            }
            const std::string code = generate_invite_code();
            if (!repository_->create_invite_code(code, steamId64, maxUses)) {
                return error_response("Invite creation failed: " + repository_->last_error());
            }
            repository_->audit_admin_action(steamId64, "invite_create", 0,
                "code=" + code + " max_uses=" + std::to_string(maxUses));
            return "ok=1\ncode=" + code + "\n";
        }

        if (action == "acreator") {
            ReferralDesk desk;
            std::string error;
            if (!referral_desk_locked(steamId64, line_value(lines, "op"), decode_field(line_value(lines, "code")),
                                      std::strtoull(line_value(lines, "owner").c_str(), nullptr, 10),
                                      decode_field(line_value(lines, "label")),
                                      decode_field(line_value(lines, "settings")), desk, error)) {
                return error_response(error);
            }
            std::ostringstream response;
            response << "ok=1\nsettings=" << encode_field(referral::settings_text(desk.settings))
                     << "\nmayChange=" << (desk.mayChange ? 1 : 0) << '\n';
            for (const CreatorCodeRow& row : desk.codes) {
                response << "CREATOR\t" << encode_field(row.code) << '\t' << row.steamId << '\t'
                         << encode_field(row.ownerName) << '\t' << encode_field(row.label) << '\t' << row.createdAt
                         << '\t' << row.joined << '\t' << row.finished << '\n';
            }
            for (const ReferralAlert& alert : desk.alerts) {
                response << "ALERT\t" << alert.id << '\t' << encode_field(alert.kind) << '\t'
                         << alert.inviterSteamId << '\t' << encode_field(alert.inviterName) << '\t'
                         << alert.newSteamId << '\t' << encode_field(alert.newName) << '\t'
                         << (alert.creator ? 1 : 0) << '\t' << alert.paidCount << '\t' << alert.createdAt << '\n';
            }
            return response.str();
        }

        if (action == "ainvrevoke") {
            if (!perms.manageInvites) {
                return error_response("Admin access denied.");
            }
            const std::string code = decode_field(line_value(lines, "code"));
            std::string error;
            if (!repository_->revoke_invite_code(code, error)) {
                return error_response(error);
            }
            repository_->audit_admin_action(steamId64, "invite_revoke", 0, "code=" + code);
            return "ok=1\n";
        }

        if (action == "ainvlist") {
            if (!perms.manageInvites) {
                return error_response("Admin access denied.");
            }
            std::vector<InviteCodeRow> codes;
            std::vector<InviteRedemptionRow> redemptions;
            if (!repository_->list_invite_codes(codes, redemptions)) {
                return error_response("Invite list failed: " + repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\n";
            for (const auto& code : codes) {
                // expires_at is APPENDED, not inserted: a launcher built before
                // this column existed reads fields 1-6 and ignores anything
                // after them, so an old client against a new host keeps
                // working rather than mis-parsing every row.
                response << "CODE\t" << encode_field(code.code) << '\t' << code.createdBy << '\t'
                         << static_cast<long long>(code.createdAt) << '\t' << code.maxUses << '\t'
                         << code.useCount << '\t' << static_cast<long long>(code.revokedAt) << '\t'
                         << static_cast<long long>(code.expiresAt) << '\n';
            }
            for (const auto& redemption : redemptions) {
                response << "RDMP\t" << encode_field(redemption.code) << '\t' << redemption.steamId << '\t'
                         << encode_field(redemption.persona) << '\t'
                         << static_cast<long long>(redemption.redeemedAt) << '\n';
            }
            return response.str();
        }

        // --- season windows -------------------------------------------
        //
        // Gated on spawnItems, the same capability that stocks the shop:
        // moving a season boundary decides which shelf is on sale and which
        // matches a payout will count, which is the same authority.
        if (action == "seasons" || action == "seasonwin" || action == "seasonname" ||
            action == "seasonadd" || action == "seasondel") {
            if (!perms.spawnItems) {
                return error_response("Admin access denied.");
            }
            if (action == "seasons") {
                SeasonRow current;
                if (!resolve_current_season_locked(std::time(nullptr), current)) {
                    return error_response("The current season could not be resolved.");
                }
                const int from = current.seasonNumber - 3 < 1 ? 1 : current.seasonNumber - 3;
                const int to = current.seasonNumber + 2;
                std::vector<SeasonRow> stored;
                if (!repository_->list_seasons(from, to, stored)) {
                    return error_response("Season read failed: " + repository_->last_error());
                }
                std::ostringstream response;
                response << "ok=1\ncurrent=" << current.seasonNumber << '\n';
                for (int number = from; number <= to; ++number) {
                    SeasonRow row;
                    bool found = false;
                    for (const SeasonRow& candidate : stored) {
                        if (candidate.seasonNumber == number) {
                            row = candidate;
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        const SeasonWindow derived = season_window_for_number(number);
                        row.seasonNumber = number;
                        row.startsAt = derived.startsAt;
                        row.endsAt = derived.endsAt;
                    }
                    bool paid = false;
                    repository_->season_rewards_are_paid(number, paid);
                    append_season_line(response, row, paid);
                }
                return response.str();
            }

            if (action == "seasonname") {
                const int target = std::atoi(line_value(lines, "season").c_str());
                std::string nameError;
                if (!repository_->set_season_name(target, line_value(lines, "name"), steamId64,
                                                  nameError)) {
                    return error_response(nameError);
                }
                repository_->audit_admin_action(steamId64, "season_name", 0,
                                                "season=" + std::to_string(target) + " name=" +
                                                    line_value(lines, "name"));
                if (eventBroadcaster_) {
                    eventBroadcaster_("shop.changed", "{}");
                }
                return "ok=1\n";
            }

            if (action == "seasonadd") {
                const int newDays = std::atoi(line_value(lines, "days").c_str());
                const std::string newName = line_value(lines, "name");
                SeasonRow created;
                std::string createError;
                if (!repository_->create_season(newDays, newName, steamId64, created,
                                                createError)) {
                    return error_response(createError);
                }
                repository_->audit_admin_action(
                    steamId64, "season_create", 0,
                    "season=" + std::to_string(created.seasonNumber) + " " +
                        std::to_string(static_cast<long long>(created.startsAt)) + "->" +
                        std::to_string(static_cast<long long>(created.endsAt)) +
                        " name=" + newName);
                if (eventBroadcaster_) {
                    eventBroadcaster_("shop.changed", "{}");
                }
                const std::string shown = created.displayName.empty()
                    ? season_name(created.seasonNumber)
                    : created.displayName;
                std::ostringstream response;
                response << "ok=1\nmessage=" << shown << " runs for "
                         << ((created.endsAt - created.startsAt) / 86400)
                         << " days, starting when the season before it ends.\n";
                return response.str();
            }

            if (action == "seasondel") {
                const int target = std::atoi(line_value(lines, "season").c_str());
                SeasonRow live;
                if (resolve_current_season_locked(std::time(nullptr), live) &&
                    live.seasonNumber == target) {
                    return error_response("That is the season running right now.");
                }
                std::string deleteError;
                if (!repository_->delete_season(target, deleteError)) {
                    return error_response(deleteError);
                }
                repository_->audit_admin_action(steamId64, "season_delete", 0,
                                                "season=" + std::to_string(target));
                if (eventBroadcaster_) {
                    eventBroadcaster_("shop.changed", "{}");
                }
                return "ok=1\n";
            }

            const int seasonNumber = std::atoi(line_value(lines, "season").c_str());
            const std::time_t startsAt =
                static_cast<std::time_t>(std::strtoll(line_value(lines, "starts").c_str(), nullptr, 10));
            const std::time_t endsAt =
                static_cast<std::time_t>(std::strtoll(line_value(lines, "ends").c_str(), nullptr, 10));
            std::string windowError;
            if (!validate_season_window(startsAt, endsAt, windowError)) {
                return error_response(windowError);
            }
            if (!repository_->set_season_window(seasonNumber, startsAt, endsAt, steamId64,
                                                windowError)) {
                return error_response(windowError);
            }
            repository_->audit_admin_action(steamId64, "season_window", 0,
                                            "season=" + std::to_string(seasonNumber) + " " +
                                                std::to_string(static_cast<long long>(startsAt)) +
                                                "->" +
                                                std::to_string(static_cast<long long>(endsAt)));
            if (eventBroadcaster_) {
                eventBroadcaster_("shop.changed", "{}");
            }
            return "ok=1\n";
        }

        // --- season rewards -------------------------------------------
        //
        // Gated on can_credit_wallet, and the two WRITES additionally on
        // can_spawn_items: editing this table decides both what enters
        // inventories and how much money is minted, so it needs both
        // authorities rather than either.
        if (action == "sradmin" || action == "srtier" || action == "srbands" ||
            action == "srrun") {
            if (!perms.creditWallet) {
                return error_response("Admin access denied.");
            }

            if (action == "sradmin") {
                std::vector<SeasonRewardTier> tiers;
                std::vector<SeasonRewardBand> bands;
                std::vector<SeasonRewardRun> runs;
                if (!repository_->get_season_reward_tiers(tiers) ||
                    !repository_->get_season_reward_bands(bands) ||
                    !repository_->list_season_reward_runs(24, runs)) {
                    return error_response("Reward read failed: " + repository_->last_error());
                }
                std::ostringstream response;
                response << "ok=1\n";
                for (const SeasonRewardTier& tier : tiers) {
                    append_tier_line(response, "STIER", tier);
                }
                for (const SeasonRewardBand& band : bands) {
                    append_band_line(response, "SBAND", band);
                }
                for (const SeasonRewardRun& run : runs) {
                    append_run_line(response, run);
                }
                // The pool is computed for the REMOTE admin too, on the host
                // that has the price sheet. A player machine's sheet may be a
                // different vintage, and the pool that matters is the one the
                // run will actually draw from.
                append_pool_lines(response, build_reward_pool(bands));
                return response.str();
            }

            if (!perms.spawnItems) {
                return error_response("Admin access denied.");
            }

            if (action == "srtier") {
                SeasonRewardTier tier;
                bool found = false;
                for (const auto& line : lines) {
                    if (line.rfind("STIER\t", 0) == 0 && parse_tier_line(line, tier)) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    return error_response("Nothing to save.");
                }
                std::vector<SeasonRewardTier> before;
                repository_->get_season_reward_tiers(before);
                const SeasonRewardTier* previous = find_reward_tier(before, tier.tier);
                std::string error;
                if (!repository_->set_season_reward_tier(tier, steamId64, error)) {
                    return error_response(error);
                }
                std::ostringstream detail;
                detail << tier.tier << ": ";
                if (previous != nullptr) {
                    detail << previous->expensive << '/' << previous->medium << '/'
                           << previous->cheap << " @" << previous->moneyCents << "c -> ";
                }
                detail << tier.expensive << '/' << tier.medium << '/' << tier.cheap << " @"
                       << tier.moneyCents << 'c';
                repository_->audit_admin_action(steamId64, "season_reward_tier", 0, detail.str());
                return "ok=1\n";
            }

            if (action == "srbands") {
                std::vector<SeasonRewardBand> bands;
                for (const auto& line : lines) {
                    SeasonRewardBand band;
                    if (line.rfind("SBAND\t", 0) == 0 && parse_band_line(line, band)) {
                        bands.push_back(std::move(band));
                    }
                }
                std::string error;
                if (!repository_->set_season_reward_bands(bands, steamId64, error)) {
                    return error_response(error);
                }
                std::ostringstream detail;
                for (const SeasonRewardBand& band : bands) {
                    detail << band.band << '=' << band.minCents << '-' << band.maxCents << ' ';
                }
                repository_->audit_admin_action(steamId64, "season_reward_bands", 0, detail.str());
                return "ok=1\n";
            }

            // srrun. Started, not awaited: this reply is written with the
            // backend lock held and the run needs that lock per operation, so
            // waiting here would deadlock rather than merely be slow. The run
            // row is the result, and the panel reads it back.
            const int seasonNumber = std::atoi(line_value(lines, "season").c_str());
            if (seasonNumber <= 0) {
                return error_response("Missing season.");
            }
            // A season that is still running is refused, with the date. This
            // form used to accept any number, and a run typed against the
            // live season paid nobody, wrote its run row anyway, and left
            // the season's window frozen -- which is how the season editor
            // came to refuse every edit around a season nobody had played.
            std::string openReason;
            if (season_still_open_locked(seasonNumber, openReason)) {
                return error_response(openReason);
            }
            repository_->audit_admin_action(steamId64, "season_reward_run", 0,
                                            "season=" + std::to_string(seasonNumber));
            const bool started = start_season_rollover(seasonNumber, steamId64);
            std::ostringstream response;
            response << "ok=1\nmessage="
                     << encode_field(started
                            ? "Season " + std::to_string(seasonNumber) +
                                  " rewards started. Refresh to see the result."
                            : std::string("A reward run is already in progress."))
                     << '\n';
            return response.str();
        }

        if (action == "wcredit") {
            if (!perms.creditWallet) {
                return error_response("Admin access denied.");
            }
            const unsigned long long targetSteamId =
                std::strtoull(line_value(lines, "target").c_str(), nullptr, 10);
            if (targetSteamId == 0) {
                return error_response("Missing or invalid target steam id.");
            }
            const long long amount =
                std::strtoll(line_value(lines, "amount").c_str(), nullptr, 10);
            // Refused HERE as well as on the client. A top-up is not a debit,
            // and the client that asked is a program on somebody's machine.
            std::string amountError;
            if (!validate_wallet_topup(amount, amountError)) {
                return error_response(amountError);
            }
            const std::string note = decode_field(line_value(lines, "note"));
            int ignoredVersion = 0;
            if (!repository_->upsert_player(targetSteamId, std::string(), ignoredVersion)) {
                return error_response("Player setup failed: " + repository_->last_error());
            }
            long long balanceAfter = 0;
            bool alreadyApplied = false;
            std::string error;
            // 7 Oct 2026: AN OPTIONAL RETRY REFERENCE, `ref=` (8 to 40
            // letters, digits, '-' or '_'). Every credit used to get a fresh
            // random key here, so a credit that was sent again after a lost
            // answer paid twice. A sender that names a reference, and the
            // same one on the retry, is paid once: the ledger's unique key
            // refuses the second and this answers with the balance as it
            // stands. No reference means a fresh key, as before -- two
            // presses of the button are still two top-ups.
            const std::string creditRef = clean_request_ref(line_value(lines, "ref"));
            if (!repository_->credit_wallet_cents(targetSteamId, amount, "admin_credit",
                                                  "admin:" + (creditRef.empty() ? generate_wallet_ref() : creditRef),
                                                  steamId64,
                                                  note, balanceAfter, alreadyApplied, error)) {
                return error_response(error);
            }
            if (alreadyApplied) {
                // The first copy of this request did the work, the audit row
                // and the nudge; this one only reports the result.
                return "ok=1\nbalance=" + std::to_string(balanceAfter) + "\nreplay=1\n";
            }
            repository_->audit_admin_action(steamId64, "wallet_credit", targetSteamId,
                                            std::to_string(amount) + "c" +
                                                (note.empty() ? std::string() : " -- " + note));
            if (eventBroadcaster_) {
                eventBroadcaster_("inv.update",
                                  "{\"steamId\":\"" + std::to_string(targetSteamId) + "\"}");
            }
            return "ok=1\nbalance=" + std::to_string(balanceAfter) + "\n";
        }

        // ---- mission rewards -----------------------------------------
        //
        // Gated on creditWallet, like the top-up above and for the same
        // reason: what a mission pays is the dial on how much money the board
        // mints, and turning it is the same authority as crediting a wallet
        // by hand. Reading the overrides is gated the same way -- the player
        // board already shows the effective figure to everybody, so there is
        // nothing to hide, but a panel that can only read is a panel that
        // invites the click it then refuses.
        if (action == "mrewards" || action == "mreward") {
            if (!perms.creditWallet) {
                return error_response("Admin access denied.");
            }
            if (action == "mrewards") {
                std::vector<MissionRewardRow> overrides;
                if (!repository_->get_mission_rewards(overrides)) {
                    return error_response("Mission rewards failed: " + repository_->last_error());
                }
                std::ostringstream response;
                response << "ok=1\n";
                for (const MissionRewardRow& row : overrides) {
                    append_mission_reward_line(response, row);
                }
                return response.str();
            }

            const int missionId = std::atoi(line_value(lines, "mission").c_str());
            if (find_mission(missionId) == nullptr) {
                return error_response("That mission does not exist.");
            }
            // Either or both of `cents=` and (6 Nov 2026) `stars=`; a line
            // that is not there leaves that half alone. Older launchers send
            // cents= alone, as they always have.
            const std::string centsText = line_value(lines, "cents");
            const std::string starsText = line_value(lines, "stars");
            if (centsText.empty() && starsText.empty()) {
                return error_response("Nothing to change.");
            }
            std::string rewardError;
            if (!centsText.empty()) {
                const long long cents = std::strtoll(centsText.c_str(), nullptr, 10);
                // 0 is the undo; anything else is bounds-checked by the repository.
                const bool ok = cents == 0
                    ? repository_->clear_mission_reward(missionId, rewardError)
                    : repository_->set_mission_reward(missionId, cents, steamId64, rewardError);
                if (!ok) {
                    return error_response(rewardError);
                }
                repository_->audit_admin_action(steamId64, "mission_reward", 0,
                                                "mission=" + std::to_string(missionId) + " cents=" +
                                                    std::to_string(cents));
            }
            if (!starsText.empty()) {
                // A negative figure is the undo: back to the catalog's Stars.
                const int stars = std::atoi(starsText.c_str());
                if (!repository_->set_mission_reward_stars(missionId, stars, steamId64, rewardError)) {
                    return error_response(rewardError);
                }
                repository_->audit_admin_action(steamId64, "mission_reward_stars", 0,
                                                "mission=" + std::to_string(missionId) + " stars=" +
                                                    (stars < 0 ? std::string("default") : std::to_string(stars)));
            }
            return "ok=1\n";
        }

        // ---- Season Pass Stars by hand, and the pass for everyone ----
        //
        // 6 Nov 2026 (PASS_LINK_SPEC.md section 3). The item-spawn permission:
        // Stars become items (the pass's tiers, the Armory), so handing them
        // out is the authority to hand out items. `astars`: target=, stars=
        // (may be negative), earned=1 to move the pass's progress as well as
        // the balance (0: the balance only), note=, optional ref= for a retry
        // (8 to 40 of letters, digits, '-' or '_'; none = a fresh key, so two
        // presses are two grants). `passall`: on=1|0.
        if (action == "astars" || action == "passall") {
            if (!perms.spawnItems) {
                return error_response("Admin access denied.");
            }
            if (action == "passall") {
                const bool on = line_value(lines, "on") == "1";
                if (!repository_->set_season_pass_everyone(on, steamId64)) {
                    return error_response("The switch could not be saved: " + repository_->last_error());
                }
                return std::string("ok=1\neveryone=") + (on ? "1" : "0") + "\n";
            }
            const unsigned long long targetSteamId =
                std::strtoull(line_value(lines, "target").c_str(), nullptr, 10);
            if (targetSteamId == 0) {
                return error_response("Missing or invalid target steam id.");
            }
            const long long stars = std::strtoll(line_value(lines, "stars").c_str(), nullptr, 10);
            if (stars == 0 || stars < -100000 || stars > 100000) {
                return error_response("A Star grant is between -100000 and 100000, and not 0.");
            }
            const bool toEarned = line_value(lines, "earned") == "1";
            const std::string note = decode_field(line_value(lines, "note"));
            bool exists = false;
            if (!repository_->player_exists(targetSteamId, exists)) {
                return error_response("Player lookup failed: " + repository_->last_error());
            }
            if (!exists) {
                return error_response("That player is not registered on this backend.");
            }
            const InventoryRepository::StarSeason season =
                repository_->star_season_at(static_cast<long long>(std::time(nullptr)));
            const std::string starsRef = clean_request_ref(line_value(lines, "ref"));
            bool alreadyApplied = false;
            std::string starsError;
            if (!repository_->credit_stars(targetSteamId, season.number, toEarned ? stars : 0, toEarned ? 0 : stars,
                                           "admin", "admin:" + (starsRef.empty() ? generate_wallet_ref() : starsRef),
                                           steamId64, note, alreadyApplied, starsError)) {
                return error_response(starsError);
            }
            if (!alreadyApplied) {
                repository_->audit_admin_action(steamId64, "stars_grant", targetSteamId,
                                                std::to_string(stars) + (toEarned ? " earned" : " balance") +
                                                    (note.empty() ? std::string() : " -- " + note));
            }
            InventoryRepository::StarTotals totals;
            repository_->star_totals(targetSteamId, season, totals);
            std::ostringstream response;
            response << "ok=1\nseason=" << season.number << "\nearned=" << totals.earned
                     << "\nbalance=" << totals.balance << '\n';
            if (alreadyApplied) {
                response << "replay=1\n";
            }
            return response.str();
        }

        // ---- the mint feed -------------------------------------------
        //
        // "Is the host actually rolling?" is a different question from "did an
        // item appear", and only the ledger answers it. Gated on
        // moderateReports like the integrity list: reading what the community
        // has been unboxing is oversight, not the authority to grant anything.
        //
        // The mint STATUS rides along in the same response deliberately. An
        // empty feed has two very different causes -- nobody has opened a case,
        // or this host cannot roll at all -- and a panel that cannot tell them
        // apart sends people looking for a bug in the wrong half.
        // The host-wide admin unbox-odds switch: read by any admin, changed
        // only by one who may spawn items.
        //
        // That is the same permission on purpose. Granting yourself a 10x
        // chance at a knife and spawning yourself a knife are the same power
        // wearing different hats, and an admin trusted with one is exactly the
        // set trusted with the other. `spawnItems` already means "may create
        // value out of nothing on this host".
        //
        // Served here rather than read straight off the database by the button,
        // so a remote admin launcher and the host's own get the same answer
        // through the same re-authorised path -- the build a caller is running
        // is not an authorisation.
        if (action == "namepriceset") {
            // Setting a shop price is choosing what the shop sells for, which
            // is the shop's authority: spawnItems, as on the shelf panel.
            if (!perms.spawnItems) {
                return error_response("Admin access denied.");
            }
            const long long cents = std::strtoll(line_value(lines, "cents").c_str(), nullptr, 10);
            std::string priceError;
            if (!repository_->set_name_change_price_cents(cents, steamId64, priceError)) {
                return error_response(priceError.empty() ? "That price could not be saved." : priceError);
            }
            long long stored = 0;
            repository_->name_change_price_cents(stored);
            return "ok=1\npriceCents=" + std::to_string(stored) + "\n";
        }

        if (action == "memberperksset") {
            // Deciding what a membership gives is deciding what enters
            // inventories at the end of a match: spawnItems, like the shop.
            if (!perms.spawnItems) {
                return error_response("Admin access denied.");
            }
            // Starts from what is stored, so a launcher that sends only some
            // of the settings changes only those. One that is not acceptable
            // refuses the whole save rather than half of it.
            MemberPerks perks;
            repository_->member_perks(perks);
            for (const char* key : {"clips", "colours", "drops", "supporterWin", "supporterLoss", "plusWin",
                                    "plusLoss", "taxSupporter", "taxPlus", "quickSupporter", "quickPlus"}) {
                bool sent = false;
                const std::string prefix = std::string(key) + "=";
                for (const std::string& line : lines) {
                    if (line.compare(0, prefix.size(), prefix) == 0) {
                        sent = true;
                        break;
                    }
                }
                if (sent && !member_perks_set(perks, key, line_value(lines, key))) {
                    return error_response(std::string("That is not a setting the host accepts (") + key + ").");
                }
            }
            std::string perksError;
            if (!repository_->set_member_perks(perks, steamId64, perksError)) {
                return error_response(perksError.empty() ? "The perks could not be saved." : perksError);
            }
            MemberPerks stored;
            repository_->member_perks(stored);
            return "ok=1\n" + member_perks_text(stored, '\n');
        }

        if (action == "oddsboost") {
            // Two switches, two scopes (2026-09-06).
            //
            //   set=<0|1>      this admin's OWN toggle. Any whitelisted admin
            //                  may flip their own -- it can only take their
            //                  boost away, and it is theirs to give up.
            //   hostset=<0|1>  the host-wide switch, as before: item-spawn
            //                  permission required, because turning the
            //                  profile on for everybody is the same power as
            //                  spawning value.
            //
            // The answer carries both and the AND of them, which is what an
            // unbox actually rolls with.
            const std::string requestedSet = line_value(lines, "set");
            if (!requestedSet.empty()) {
                if (!repository_->set_admin_odds_preference(steamId64, requestedSet == "1")) {
                    return error_response("Could not change your odds setting: " +
                                          repository_->last_error());
                }
            }
            const std::string requestedHostSet = line_value(lines, "hostset");
            if (!requestedHostSet.empty()) {
                if (!perms.spawnItems) {
                    return error_response("Admin access denied.");
                }
                if (!repository_->set_admin_odds_enabled(requestedHostSet == "1", steamId64)) {
                    return error_response("Could not change the odds switch: " +
                                          repository_->last_error());
                }
            }
            bool hostEnabled = false;
            if (!repository_->admin_odds_enabled(hostEnabled)) {
                return error_response("Could not read the odds switch: " +
                                      repository_->last_error());
            }
            bool ownEnabled = false;
            if (!repository_->admin_odds_preference(steamId64, ownEnabled)) {
                return error_response("Could not read your odds setting: " +
                                      repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\n"
                     << "enabled=" << (ownEnabled ? 1 : 0) << '\n'
                     << "hostEnabled=" << (hostEnabled ? 1 : 0) << '\n'
                     << "effective=" << (ownEnabled && hostEnabled ? 1 : 0) << '\n'
                     // Their own toggle is always theirs to flip; the host
                     // switch only with the item-spawn permission, so the page
                     // can draw a disabled control instead of offering one
                     // that will be refused.
                     << "canChange=1\n"
                     << "canChangeHost=" << (perms.spawnItems ? 1 : 0) << '\n';
            return response.str();
        }

        if (action == "mints") {
            if (!perms.moderateReports) {
                return error_response("Admin access denied.");
            }

            const int limit = std::atoi(line_value(lines, "limit").c_str());
            // Blank from any launcher that does not send it, which is what an
            // older one does -- and blank is the whole feed, so an old client
            // against a new host behaves exactly as it always did.
            const std::string player = decode_field(line_value(lines, "player"));
            std::vector<InventoryRepository::MintEventRow> events;
            if (!repository_->list_mint_events(limit, player, events)) {
                return error_response("Mint list failed: " + repository_->last_error());
            }
            // Echoed back so the panel can tell "nothing matched" from "this
            // host is too old to have filtered anything". An older host sends
            // no such line and simply ignores the player= it does not know
            // about -- which would hand the page the whole community's feed
            // under one player's name, and that is a lie a search box must
            // never tell. See MintActivity::filterApplied.
            const bool filtered = !player.empty();

            const MintService::Info mint = MintService::instance().info();

            std::ostringstream response;
            response << "ok=1\n"
                     << "mintBuiltIn=" << (mint.builtIn ? 1 : 0) << '\n'
                     << "mintLoaded=" << (mint.loaded ? 1 : 0) << '\n'
                     << "mintStatus=" << encode_field(mint.status) << '\n'
                     << "mintItemsGame=" << encode_field(mint.itemsGamePath) << '\n'
                     << "mintLootLists=" << encode_field(mint.unusualLootListsPath) << '\n'
                     << "mintLoadedAt=" << static_cast<long long>(mint.loadedAt) << '\n'
                     << "mintFiltered=" << (filtered ? 1 : 0) << '\n';

            // The epoch, on the same panel as the feed, because they answer
            // one question between them: "is the host really the only source
            // of items here?" The feed shows what it has minted; the epoch
            // shows that nothing predating it survived to compete.
            InventoryRepository::EconomyEpoch epoch;
            if (repository_->economy_epoch(epoch)) {
                response << "epochAt=" << static_cast<long long>(epoch.establishedAt) << '\n'
                         << "epochRetiredItems=" << epoch.retiredItems << '\n'
                         << "epochRetiredPlayers=" << epoch.retiredPlayers << '\n';
            }

            // One line each, so a path containing a tab or a newline (which
            // encode_field flattens) cannot break the record separator.
            for (const auto& directory : mint.searched) {
                response << "MINTPATH\t" << encode_field(directory) << '\n';
            }
            for (const auto& container : mint.unopenableContainers) {
                response << "MINTNOLIST\t" << encode_field(container) << '\n';
            }

            for (const auto& event : events) {
                // MINT<TAB>id<TAB>steamId<TAB>persona<TAB>kind<TAB>oddsProfile
                //     <TAB>consumed<TAB>produced<TAB>topRarity<TAB>priceCents
                //     <TAB>detail<TAB>createdAt<TAB>clientUid
                response << "MINT\t" << event.mintId
                         << '\t' << event.steamId
                         << '\t' << encode_field(event.persona)
                         << '\t' << encode_field(event.kind)
                         << '\t' << encode_field(event.oddsProfile)
                         << '\t' << event.consumedCount
                         << '\t' << event.producedCount
                         << '\t' << event.topRarity
                         << '\t' << event.priceCents
                         << '\t' << encode_field(event.detail)
                         << '\t' << static_cast<long long>(event.createdAt)
                         << '\t' << encode_field(event.clientUid) << '\n';
            }
            return response.str();
        }

        // ---- the integrity panel -------------------------------------
        //
        // Gated on moderateReports, like the report queue: an integrity event
        // is a moderation item, and the person who reads it is the person who
        // reads reports. Deliberately NOT gated on spawnItems -- being allowed
        // to grant an item is not the same authority as being allowed to see
        // who has been trying to forge one.
        if (action == "integrity" || action == "integrityres") {
            if (!perms.moderateReports) {
                return error_response("Admin access denied.");
            }

            if (action == "integrityres") {
                const unsigned long long eventId =
                    std::strtoull(line_value(lines, "event").c_str(), nullptr, 10);
                if (eventId == 0) {
                    return error_response("Missing or invalid integrity event id.");
                }
                std::string error;
                if (!repository_->resolve_integrity_event(eventId, steamId64, error)) {
                    return error_response(error);
                }
                repository_->audit_admin_action(steamId64, "integrity_resolve", 0,
                                                "event " + std::to_string(eventId));
                return "ok=1\n";
            }

            const bool openOnly = line_value(lines, "open") == "1";
            const int limit = std::atoi(line_value(lines, "limit").c_str());
            std::vector<InventoryRepository::IntegrityEventRow> events;
            if (!repository_->list_integrity_events(limit, openOnly, events)) {
                return error_response("Integrity list failed: " + repository_->last_error());
            }

            std::ostringstream response;
            response << "ok=1\n";
            for (const auto& event : events) {
                // INTEGRITY<TAB>id<TAB>steamId<TAB>persona<TAB>kind<TAB>detail
                //          <TAB>createdAt<TAB>resolvedBy<TAB>resolvedAt
                response << "INTEGRITY\t" << event.eventId
                         << '\t' << event.steamId
                         << '\t' << encode_field(event.persona)
                         << '\t' << encode_field(event.kind)
                         << '\t' << encode_field(event.detail)
                         << '\t' << static_cast<long long>(event.createdAt)
                         << '\t' << event.resolvedBy
                         << '\t' << static_cast<long long>(event.resolvedAt) << '\n';
            }
            return response.str();
        }

        if (action == "areports") {
            if (!perms.moderateReports) {
                return error_response("Admin access denied.");
            }
            std::vector<ReportRow> reports;
            if (!repository_->list_reports(reports)) {
                return error_response("Report list failed: " + repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\n";
            for (auto& report : reports) {
                fill_demo_url(report);
                response << "REPORT\t" << report.reportId << '\t' << report.reporterSteamId << '\t'
                         << encode_field(report.reporterPersona) << '\t' << report.subjectSteamId << '\t'
                         << encode_field(report.subjectPersona) << '\t' << encode_field(report.reason) << '\t'
                         << static_cast<long long>(report.createdAt) << '\t'
                         << static_cast<long long>(report.resolvedAt) << '\t' << report.resolvedBy << '\t'
                         << encode_field(report.matchId) << '\t' << encode_field(report.demoFile) << '\t'
                         << encode_field(report.demoUrl) << '\n';
                // The reported player's chat messages (9 Dec 2026), one line
                // each after their report. An older admin launcher skips
                // lines it does not know.
                for (const ReportChatLine& line : report.chat) {
                    response << "RCHAT\t" << report.reportId << '\t' << static_cast<long long>(line.at) << '\t'
                             << encode_field(line.source) << '\t' << (line.teamOnly ? 1 : 0) << '\t'
                             << encode_field(line.matchId) << '\t' << encode_field(line.map) << '\t'
                             << encode_field(line.name) << '\t' << encode_field(line.text) << '\n';
                }
            }
            return response.str();
        }

        if (action == "arestore") {
            // M35: the restore action. spawnItems, not moderateReports --
            // putting rows into an inventory is the grant authority.
            if (!perms.spawnItems) {
                return error_response("Admin access denied.");
            }
            const unsigned long long target = std::strtoull(line_value(lines, "target").c_str(), nullptr, 10);
            const std::string reason = decode_field(line_value(lines, "reason"));
            const long long from = std::strtoll(line_value(lines, "from").c_str(), nullptr, 10);
            const long long to = std::strtoll(line_value(lines, "to").c_str(), nullptr, 10);
            const bool dry = line_value(lines, "dry") == "1";
            InventoryRepository::RestoreResult result;
            std::string error;
            if (!repository_->restore_removed_items(target, reason, from, to, dry, result, error)) {
                return error_response("Restore failed: " + error);
            }
            if (!dry && result.restored > 0) {
                repository_->audit_admin_action(steamId64, "restore", target,
                                                std::to_string(result.restored) + " row(s), reason='" + reason +
                                                    "', window " + std::to_string(from) + ".." + std::to_string(to));
                log_info("invsvc", "admin " + std::to_string(steamId64) + " restored " +
                                       std::to_string(result.restored) + " row(s) to " + std::to_string(target));
            }
            std::ostringstream response;
            response << "ok=1\nRESTORE\t" << result.matched << '\t' << result.restored << '\n';
            for (const auto& entry : result.namesByCount) {
                response << "NAME\t" << entry.second << '\t' << encode_field(entry.first) << '\n';
            }
            return response.str();
        }

        // Rating given back by a moderator (6 Dec 2026). moderateReports or
        // banPlayers: the people who deal with players' match complaints.
        if (action == "aelorefund") {
            if (!perms.moderateReports && !perms.banPlayers) {
                return error_response("Admin access denied.");
            }
            const unsigned long long target = std::strtoull(line_value(lines, "target").c_str(), nullptr, 10);
            std::string document;
            std::string error;
            if (!elo_refund_action_locked(steamId64, decode_field(line_value(lines, "what")), target,
                                          decode_field(line_value(lines, "match")),
                                          decode_field(line_value(lines, "reason")), document, error)) {
                return error_response(error.empty() ? std::string("The rating could not be given back.") : error);
            }
            return "ok=1\njson=" + document + "\n";
        }

        // Case Watch access given by hand (7 Dec 2026). Same people as
        // giving rating back.
        // The admin fill-in boxes (20 Dec 2026): any admin, and not logged -- it
        // is asked on every few keys, changes nothing and shows only names.
        if (action == "afindplayer") {
            std::vector<PlayerLookupHit> players;
            bool more = false;
            std::string error;
            if (!find_players_locked(decode_field(line_value(lines, "q")),
                                     std::atoi(line_value(lines, "limit").c_str()), players, more, error)) {
                return error_response("Player search failed: " + error);
            }
            std::ostringstream response;
            response << "ok=1\nmore=" << (more ? 1 : 0) << '\n';
            for (const auto& hit : players) {
                // FOUND, id, name, Steam name, Discord, seen, first seen, banned,
                // others with the name, what matched, then every earlier name.
                response << "FOUND\t" << hit.player.steamId << '\t' << encode_field(hit.player.name) << '\t'
                         << encode_field(hit.player.steamName) << '\t' << encode_field(hit.player.discord) << '\t'
                         << hit.player.lastSeenAt << '\t' << hit.player.createdAt << '\t' << (hit.banned ? 1 : 0)
                         << '\t' << hit.sameName << '\t' << hit.matched;
                for (const auto& old : hit.player.earlier) {
                    response << '\t' << encode_field(old);
                }
                response << '\n';
            }
            return response.str();
        }

        if (action == "awatchaccess") {
            if (!perms.moderateReports && !perms.banPlayers) {
                return error_response("Admin access denied.");
            }
            const unsigned long long target = std::strtoull(line_value(lines, "target").c_str(), nullptr, 10);
            std::string document;
            std::string error;
            if (!watch_access_action_locked(steamId64, decode_field(line_value(lines, "what")), target,
                                            decode_field(line_value(lines, "reason")), document, error)) {
                return error_response(error.empty() ? std::string("Case Watch access could not be changed.")
                                                    : error);
            }
            return "ok=1\njson=" + document + "\n";
        }

        if (action == "aresolve") {
            if (!perms.moderateReports) {
                return error_response("Admin access denied.");
            }
            const unsigned long long reportId =
                std::strtoull(line_value(lines, "report").c_str(), nullptr, 10);
            std::string error;
            if (!repository_->resolve_report(reportId, steamId64, error)) {
                return error_response(error);
            }
            repository_->audit_admin_action(steamId64, "report_resolve", 0,
                "report_id=" + std::to_string(reportId));
            return "ok=1\n";
        }

        // Trades overhaul: the moderation view of one player's offers. Gated
        // on moderateReports because that is the person who fields the "I
        // was scammed" report the History tab will produce.
        if (action == "atrades") {
            if (!perms.moderateReports) {
                return error_response("Admin access denied.");
            }
            const unsigned long long targetSteamId =
                std::strtoull(line_value(lines, "target").c_str(), nullptr, 10);
            int flipped = 0;
            static_cast<void>(repository_->expire_due_trades(std::time(nullptr), flipped));
            std::vector<TradeRow> trades;
            std::vector<TradeItemRow> tradeItems;
            if (!repository_->list_trades_for_admin(targetSteamId, trades, tradeItems)) {
                return error_response("Trade list failed: " + repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\n";
            for (const auto& trade : trades) {
                append_trade_line(response, trade);
            }
            for (const auto& entry : tradeItems) {
                append_trade_item_line(response, entry);
            }
            return response.str();
        }
        if (action == "atcancel") {
            if (!perms.moderateReports) {
                return error_response("Admin access denied.");
            }
            const unsigned long long tradeId =
                std::strtoull(line_value(lines, "trade").c_str(), nullptr, 10);
            std::string error;
            if (!repository_->cancel_trade_as_admin(tradeId, error)) {
                return error_response(error);
            }
            repository_->audit_admin_action(steamId64, "trade_cancel", 0, "trade=" + std::to_string(tradeId));
            return "ok=1\n";
        }

        return error_response("Unknown action.");
}

#endif

}  // namespace cs
