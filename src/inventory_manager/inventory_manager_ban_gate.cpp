// ---------------------------------------------------------------------------
// The ban gate of the launcher's door, on the host (own file since 30 Dec 2026).
//
// Every request passes here first. A banned account's own sign-in is refused
// here, and none is ever given out for it. Who is told that it is a ban, and
// why, is in ban_answer_rules.hpp. An account that is not banned costs what it
// did before: one look in the short memory.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

#include "csgo_project/account_claim_rules.hpp"
#include "csgo_project/ban_answer_rules.hpp"
#include "csgo_project/local_coordinator.hpp"
#include "csgo_project/sign_up_limits.hpp"

namespace cs {

#ifdef CS_ADMIN_BUILD

// M32: the answer is remembered per steam id for kBanGateTtlSeconds. It is
// asked on EVERY request -- ~700 a minute at peak -- and its two reads were the
// slowest statements left on the host after the disk setting. A ban or an unban
// made through this host clears it, so only one written straight into the
// database by hand waits for the time to run out.
//
// A ban of matchmaking only does not close this door: that player keeps their
// inventory, friends and profile. False when the database could not be read.
bool InventoryManager::launcher_ban_locked(unsigned long long steamId64, bool& bannedOut, BanRow& banOut)
{
    const std::time_t now = std::time(nullptr);
    const auto remembered = banGateCache_.find(steamId64);
    if (remembered != banGateCache_.end() && now - remembered->second.checkedAt < kBanGateTtlSeconds) {
        bannedOut = remembered->second.banned;
        banOut = remembered->second.ban;
        return true;
    }
    bannedOut = false;
    if (!repository_->get_active_ban(steamId64, bannedOut, banOut, BanScope::Launcher)) {
        return false;
    }
    if (banGateCache_.size() > 5000) {
        banGateCache_.clear();
    }
    banGateCache_[steamId64] = BanGateEntry{now, bannedOut, banOut};
    return true;
}

// Empty: the request may go on. Otherwise the whole answer to send back.
std::string InventoryManager::ban_gate_locked(const std::string& action, const std::vector<std::string>& lines,
                                              unsigned long long steamId64, const std::string& presentedToken)
{
    // The sign-up screen's question is counted before anything is answered, a
    // ban included. One address, install and account may only ask so often.
    if (action == "invite_state") {
        static account_claim::Limits stateLimits = sign_up_limits::question_limits();
        if (!stateLimits.allow(LocalCoordinator::current_peer_address(), decode_field(line_value(lines, "install")),
                               std::to_string(steamId64), static_cast<long long>(std::time(nullptr)))) {
            return error_response("Asked too often. Wait a while, then try again.");
        }
    }

    bool banned = false;
    BanRow ban;
    if (!launcher_ban_locked(steamId64, banned, ban)) {
        return service_database_error("Ban lookup failed: " + repository_->last_error());
    }
    if (!banned) {
        return std::string();
    }

    // The sign-in this launcher holds for the account.
    bool own = false;
    if (!player_token_matches_locked(steamId64, presentedToken, own)) {
        return error_response("Identity lookup failed: " + repository_->last_error());
    }
    if (!own && action == "invite_state") {
        const std::string code = line_value(lines, "claimcode");
        const std::string verifier = line_value(lines, "claimverifier");
        own = !code.empty() && !verifier.empty() && steamProof_ &&
              steamProof_(steamId64, code, verifier, false) == SteamProofAnswer::Good;
    }
    if (!own && action == "load") {
        // The sign-in's own checks and limits, with their own refusals: the same
        // answer as for an account that is not banned. Nothing is used up.
        bool exists = false;
        std::string storedToken;
        if (!repository_->player_exists(steamId64, exists) ||
            !repository_->get_player_auth_token(steamId64, storedToken)) {
            return error_response("Player lookup failed: " + repository_->last_error());
        }
        AccountClaim claim;
        const std::string refusal =
            check_account_claim_locked(lines, steamId64, presentedToken, storedToken, exists, claim);
        if (!refusal.empty()) {
            return error_response(refusal);
        }
        // An account without a sign-in could be given one here with no proof
        // at all. Never a banned one: Steam first, and then the ban is told.
        own = claim.give && claim.proof != "none";
        if (!own) {
            return error_response(line_value(lines, "claim") == "1" ? ban_answer::kShowSteam
                                                                    : ban_answer::kUpdateFirst);
        }
    }
    if (own) {
        return error_response(format_ban_message(ban));
    }
    // Without proof the request goes on and meets the same refusal as on any
    // account: everything below checks the sign-in itself, and anything that did
    // not would be open to everybody by naming another account. An answer of our
    // own here would be the one thing that gives the ban away.
    return std::string();
}

// A request to staff: a banned account that gets no sign-in without proof is
// locked too, so a player who can't open Steam's website is not sent in circles.
bool InventoryManager::ban_needs_staff_locked(unsigned long long steamId64)
{
    bool banned = false;
    BanRow ban;
    return launcher_ban_locked(steamId64, banned, ban) && banned;
}

#endif  // CS_ADMIN_BUILD

}  // namespace cs
