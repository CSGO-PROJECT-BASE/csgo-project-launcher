// ---------------------------------------------------------------------------
// Missions: the board, claiming one, and what each pays.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

#include "csgo_project/season_pass.hpp"

namespace cs {

namespace {

bool parse_mission_reward_line(const std::string& line, MissionRewardRow& rowOut)
{
    const std::vector<std::string> parts = split_tabs(line);
    if (parts.size() < 5) {
        return false;
    }
    rowOut.missionId = std::atoi(parts[1].c_str());
    rowOut.rewardCents = std::strtoll(parts[2].c_str(), nullptr, 10);
    rowOut.updatedBy = std::strtoull(parts[3].c_str(), nullptr, 10);
    rowOut.updatedAt = static_cast<std::time_t>(std::strtoll(parts[4].c_str(), nullptr, 10));
    rowOut.rewardStars = parts.size() > 5 && !parts[5].empty() ? std::atoi(parts[5].c_str()) : -1;
    return true;
}

}  // namespace

#ifdef CS_ADMIN_BUILD

// The mission part of handle_service_request_locked (which still decides that a
// request belongs here: its "missionAction" list). Same lock, same order of checks.
std::string InventoryManager::handle_mission_action_locked(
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
        repository_->touch_player_last_seen(steamId64);

        // Referrals: the Friends page's "Invite a friend" panel. Reading it
        // also gives any case that has become due (pay_due_referrals_locked).
        if (action == "referral") {
            // Anything this player is owed is given before the view is read,
            // so the list already says "Case received".
            pay_due_referrals_locked(steamId64);
            ReferralView view;
            if (!repository_->referral_view(steamId64, view)) {
                return error_response("Your friend code could not be read: " + repository_->last_error());
            }
            std::ostringstream response;
            // rewardCents=0: the reward is cases now. Sent so a launcher
            // older than this change reads a number instead of nothing.
            // Players who used a creator code are two numbers here and
            // nothing more: no name or Steam ID of theirs is ever sent.
            response << "ok=1\ncode=" << view.code << "\nreferredBy=" << encode_field(view.referredBy)
                     << "\ncanEnter=" << (view.canEnterCode ? 1 : 0) << "\nrewardCents=0"
                     << "\njoinedCase=" << encode_field(view.joinedCase)
                     << "\njoinedCases=" << view.joinedCases << "\nmatchesNeeded=" << view.matchesNeeded
                     << "\nrewardCases=" << view.rewardCases << "\ncreatorUsed=" << view.creatorUsed
                     << "\ncreatorRewarded=" << view.creatorRewarded << '\n';
            for (const ReferralFriend& friendRow : view.friends) {
                response << "FRIEND\t" << friendRow.steamId << '\t' << encode_field(friendRow.name) << '\t'
                         << friendRow.matches << '\t' << (friendRow.rewarded ? 1 : 0) << '\t'
                         << encode_field(friendRow.caseName) << '\t' << friendRow.cases << '\t'
                         << (friendRow.refused ? 1 : 0) << '\n';
            }
            return response.str();
        }
        if (action == "mcommends") {
            std::vector<std::pair<unsigned long long, long long>> counts;
            std::vector<unsigned long long> given;
            if (!repository_->match_commends(decode_field(line_value(lines, "match")), steamId64, counts, given)) {
                return error_response("Commends could not be read: " + repository_->last_error());
            }
            std::ostringstream response;
            response << "ok=1\n";
            for (const auto& [to, count] : counts) {
                response << "COUNT\t" << to << '\t' << count << '\n';
            }
            for (const unsigned long long to : given) {
                response << "GIVEN\t" << to << '\n';
            }
            return response.str();
        }
        // 7 Oct 2026: a one-use ticket that proves to the Discord bot that
        // this launcher really is this player (discord_link_tickets.hpp). It
        // sits in this group because the identity token has just been checked.
        if (action == "discord_ticket") {
            const std::string ticket = discord_link::issue_ticket(steamId64);
            if (ticket.empty()) {
                return error_response("A Discord ticket could not be made just now. Try again in a minute.");
            }
            return "ok=1\nticket=" + ticket + "\n";
        }
        if (action == "referral_set") {
            std::string referralError;
            if (!repository_->set_referrer(steamId64, decode_field(line_value(lines, "code")), referralError)) {
                return error_response(referralError.empty() ? "That code could not be saved." : referralError);
            }
            return "ok=1\n";
        }

        if (action == "commend") {
            const unsigned long long target = std::strtoull(line_value(lines, "target").c_str(), nullptr, 10);
            std::string commendError;
            if (!repository_->commend_player(steamId64, target, decode_field(line_value(lines, "match")),
                                             commendError)) {
                return error_response(commendError.empty() ? "That commend could not be saved." : commendError);
            }
            return "ok=1\n";
        }

        if (action == "missions") {
            MissionProgress progress;
            std::vector<int> claimed;
            std::vector<MissionRewardRow> overrides;
            if (!repository_->mission_progress(steamId64, progress)) {
                return error_response("Match history failed: " + repository_->last_error());
            }
            if (!repository_->mission_claimed_ids(steamId64, claimed)) {
                return error_response("Mission ledger failed: " + repository_->last_error());
            }
            if (!repository_->get_mission_rewards(overrides)) {
                return error_response("Mission rewards failed: " + repository_->last_error());
            }
            long long balanceCents = -1;
            repository_->get_wallet_balance_cents(steamId64, balanceCents);
            std::ostringstream response;
            response << "ok=1\nplayed=" << progress.played << "\nwon=" << progress.won << '\n'
                     << "dayPlayed=" << progress.dayPlayed << "\ndayWon=" << progress.dayWon << '\n'
                     << "weekPlayed=" << progress.weekPlayed << "\nweekWon=" << progress.weekWon << '\n'
                     << "weekWinMaps=" << progress.weekWinMaps << '\n'
                     // 25 Oct 2026: the season the season missions count in.
                     << "seasonNumber=" << progress.seasonNumber << "\nseasonEndsAt=" << progress.seasonEndsAt << '\n';
            if (balanceCents >= 0) {
                response << "balanceCents=" << balanceCents << '\n';
            }
            for (const int id : claimed) {
                response << "CLAIMED\t" << id << '\n';
            }
            for (const MissionRewardRow& row : overrides) {
                append_mission_reward_line(response, row);
            }
            // 6 Nov 2026: the Season Pass Stars each mission pays now, the
            // effective figure (PASS_LINK_SPEC.md section 1). Only the ones
            // that pay any; a launcher reads a missing line as none.
            // 20 Dec 2026: the new mission Stars from the season the host
            // setting names; the old figures before it.
            const int starSeason =
                repository_->star_season_at(static_cast<long long>(std::time(nullptr))).number;
            int newRulesFrom = 0;
            repository_->new_pass_from_season(starSeason, newRulesFrom);
            const bool newRules = season_pass::new_track_for(starSeason, newRulesFrom);
            for (const MissionDef& mission : mission_catalog()) {
                const int stars = effective_mission_stars(mission, overrides, newRules);
                if (stars > 0) {
                    response << "STARS\t" << mission.id << '\t' << stars << '\n';
                }
            }
            return response.str();
        }

        // mclaim
        const int missionId = std::atoi(line_value(lines, "mission").c_str());
        long long awarded = 0;
        long long balanceAfter = -1;
        bool alreadyClaimed = false;
        std::string claimError;
        long long awardedStars = 0;
        if (!repository_->claim_mission(steamId64, missionId, awarded, balanceAfter, alreadyClaimed,
                                        claimError, &awardedStars)) {
            return error_response(claimError);
        }
        if (eventBroadcaster_) {
            // The wallet moved; the header pill on every page shows it.
            eventBroadcaster_("inv.update", "{\"steamId\":\"" + std::to_string(steamId64) + "\"}");
        }
        std::ostringstream response;
        response << "ok=1\nawarded=" << awarded << "\nbalance=" << balanceAfter << '\n'
                 << "stars=" << awardedStars << '\n';  // 6 Nov 2026: the Stars this claim paid
        return response.str();
}

#endif

// --- missions -------------------------------------------------------------

// The signed-in player's board: counts, claims, effective rewards, wallet.
bool InventoryManager::missions_board(MissionBoard& boardOut, std::string& errorOut)
{
    errorOut.clear();
    boardOut = MissionBoard{};
    const auto parse = [&boardOut](const std::vector<std::string>& lines) {
        MissionProgress progress;
        progress.played = std::atoi(line_value(lines, "played").c_str());
        progress.won = std::atoi(line_value(lines, "won").c_str());
        // The repeating missions' counts. An older host sends none, and its
        // repeating cards then simply show no progress.
        progress.dayPlayed = std::atoi(line_value(lines, "dayPlayed").c_str());
        progress.dayWon = std::atoi(line_value(lines, "dayWon").c_str());
        progress.weekPlayed = std::atoi(line_value(lines, "weekPlayed").c_str());
        progress.weekWon = std::atoi(line_value(lines, "weekWon").c_str());
        progress.weekWinMaps = std::atoi(line_value(lines, "weekWinMaps").c_str());
        // 25 Oct 2026: when the season missions start again. An older host
        // sends none, and the cards then say nothing about a reset.
        progress.seasonNumber = std::atoi(line_value(lines, "seasonNumber").c_str());
        progress.seasonEndsAt = std::strtoll(line_value(lines, "seasonEndsAt").c_str(), nullptr, 10);
        std::vector<int> claimed;
        std::vector<MissionRewardRow> overrides;
        std::map<int, int> stars;  // 6 Nov 2026: STARS lines, the host's effective figures
        for (const auto& line : lines) {
            if (line.rfind("CLAIMED\t", 0) == 0) {
                const std::vector<std::string> parts = split_tabs(line);
                if (parts.size() >= 2) {
                    claimed.push_back(std::atoi(parts[1].c_str()));
                }
            } else if (line.rfind("MREWARD\t", 0) == 0) {
                MissionRewardRow row;
                if (parse_mission_reward_line(line, row)) {
                    overrides.push_back(row);
                }
            } else if (line.rfind("STARS\t", 0) == 0) {
                const std::vector<std::string> parts = split_tabs(line);
                if (parts.size() >= 3) {
                    stars[std::atoi(parts[1].c_str())] = std::atoi(parts[2].c_str());
                }
            }
        }
        boardOut = build_mission_board(progress, claimed, overrides);
        // The Stars are what the HOST says each mission pays: a mission with no
        // STARS line pays none -- which is also the truth about a host from
        // before the Season Pass, whatever the catalog here says.
        for (MissionBoardRow& row : boardOut.rows) {
            const auto found = stars.find(row.id);
            row.rewardStars = found == stars.end() ? 0 : found->second;
        }
        const std::string balanceText = line_value(lines, "balanceCents");
        if (!balanceText.empty()) {
            boardOut.walletCents = std::strtoll(balanceText.c_str(), nullptr, 10);
        }
    };
    std::vector<std::string> fastLines;
    switch (remote_read("missions", std::string(), fastLines, errorOut)) {
    case 1:
        parse(fastLines);
        return true;
    case 0:
        return false;
    default:
        break;
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.steamId64 == 0) {
        errorOut = "You are not signed in.";
        return false;
    }

    if (status_.backendMode == BackendMode::HostDatabase) {
        MissionProgress progress;
        std::vector<int> claimed;
        std::vector<MissionRewardRow> overrides;
        if (!repository_->mission_progress(status_.steamId64, progress) ||
            !repository_->mission_claimed_ids(status_.steamId64, claimed) ||
            !repository_->get_mission_rewards(overrides)) {
            errorOut = repository_->last_error();
            return false;
        }
        boardOut = build_mission_board(progress, claimed, overrides);
        repository_->get_wallet_balance_cents(status_.steamId64, boardOut.walletCents);
        return true;
    }

    std::vector<std::string> lines;
    if (!remote_call("missions", own_request_header(), lines, errorOut)) {
        return false;
    }
    parse(lines);
    return true;
}

// Claims one finished mission. The host decides whether it is finished and
// whether it was already paid; `awardedCentsOut` is what landed and
// `balanceAfterOut` the wallet afterwards.
bool InventoryManager::mission_claim(int missionId, long long& awardedCentsOut,
                                     long long& balanceAfterOut, std::string& errorOut,
                                     long long* awardedStarsOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    awardedCentsOut = 0;
    balanceAfterOut = -1;
    if (awardedStarsOut != nullptr) {
        *awardedStarsOut = 0;
    }
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.steamId64 == 0) {
        errorOut = "You are not signed in.";
        return false;
    }
    if (find_mission(missionId) == nullptr) {
        errorOut = "That mission does not exist.";
        return false;
    }

    if (status_.backendMode == BackendMode::HostDatabase) {
        bool alreadyClaimed = false;
        if (!repository_->claim_mission(status_.steamId64, missionId, awardedCentsOut,
                                        balanceAfterOut, alreadyClaimed, errorOut, awardedStarsOut)) {
            return false;
        }
        if (eventBroadcaster_) {
            // The wallet moved. Same event a top-up sends, for the same reason.
            eventBroadcaster_("inv.update",
                              "{\"steamId\":\"" + std::to_string(status_.steamId64) + "\"}");
        }
        return true;
    }

    std::ostringstream request;
    request << own_request_header() << "mission=" << missionId << '\n';
    std::vector<std::string> lines;
    if (!remote_call("mclaim", request.str(), lines, errorOut)) {
        return false;
    }
    awardedCentsOut = std::strtoll(line_value(lines, "awarded").c_str(), nullptr, 10);
    balanceAfterOut = std::strtoll(line_value(lines, "balance").c_str(), nullptr, 10);
    if (awardedStarsOut != nullptr) {
        *awardedStarsOut = std::strtoll(line_value(lines, "stars").c_str(), nullptr, 10);  // absent: 0
    }
    return true;
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::mission_rewards_admin(std::vector<MissionRewardRow>& rowsOut,
                                             std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    rowsOut.clear();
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
        if (!repository_->get_mission_rewards(rowsOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        return true;
    }

    std::vector<std::string> lines;
    if (!remote_call("mrewards", own_request_header(), lines, errorOut)) {
        return false;
    }
    for (const auto& line : lines) {
        if (line.rfind("MREWARD\t", 0) == 0) {
            MissionRewardRow row;
            if (parse_mission_reward_line(line, row)) {
                rowsOut.push_back(row);
            }
        }
    }
    return true;
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::mission_reward_set(int missionId, long long rewardCents,
                                          std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (find_mission(missionId) == nullptr) {
        errorOut = "That mission does not exist.";
        return false;
    }
    // 0 is the undo. Anything else is bounds-checked here as well as on the
    // host, so an obviously wrong figure is refused before it travels.
    if (rewardCents != 0 && !validate_mission_reward(rewardCents, errorOut)) {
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
        const bool ok = rewardCents == 0
            ? repository_->clear_mission_reward(missionId, errorOut)
            : repository_->set_mission_reward(missionId, rewardCents, status_.steamId64, errorOut);
        if (!ok) {
            return false;
        }
        repository_->audit_admin_action(status_.steamId64, "mission_reward", 0,
                                        "mission=" + std::to_string(missionId) + " cents=" +
                                            std::to_string(rewardCents));
        return true;
    }

    std::ostringstream request;
    request << own_request_header() << "mission=" << missionId << '\n'
            << "cents=" << rewardCents << '\n';
    std::vector<std::string> lines;
    return remote_call("mreward", request.str(), lines, errorOut);
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::mission_reward_stars_set(int missionId, int stars, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (find_mission(missionId) == nullptr) {
        errorOut = "That mission does not exist.";
        return false;
    }
    if (stars >= 0 && !validate_mission_stars(stars, errorOut)) {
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
        if (!repository_->set_mission_reward_stars(missionId, stars, status_.steamId64, errorOut)) {
            return false;
        }
        repository_->audit_admin_action(status_.steamId64, "mission_reward_stars", 0,
                                        "mission=" + std::to_string(missionId) + " stars=" +
                                            (stars < 0 ? std::string("default") : std::to_string(stars)));
        return true;
    }

    // `stars=` with no `cents=`: the host leaves the money alone.
    std::ostringstream request;
    request << own_request_header() << "mission=" << missionId << '\n'
            << "stars=" << (stars < 0 ? -1 : stars) << '\n';
    std::vector<std::string> lines;
    return remote_call("mreward", request.str(), lines, errorOut);
}

}  // namespace cs
