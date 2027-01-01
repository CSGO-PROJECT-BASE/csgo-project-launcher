// ---------------------------------------------------------------------------
//
// The only place a sign-in is ever made is the "load" request in
// inventory_manager_service_requests.cpp, which asks here first.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

#include "csgo_project/account_claims.hpp"
#include "csgo_project/admin_proof.hpp"
#include "csgo_project/local_coordinator.hpp"
#include "csgo_project/host_web_service.hpp"

namespace cs {

#ifdef CS_ADMIN_BUILD

namespace {

// Read at most once a minute. Only called with backendMutex_ held, which is
// what makes the statics here safe.
//
// THE LAST GOOD SETTINGS STAY when the file is wrong, empty or gone, also after a
// restart (they are kept in the database), and the log says so every ten
// minutes until it is right again.
const account_claim::Settings& claim_settings(DatabaseManager& database)
{
    static account_claim::Settings settings;
    static bool known = false;
    static std::time_t readAt = 0;
    static std::time_t loudAt = 0;
    const std::time_t now = std::time(nullptr);
    if (readAt != 0 && now >= readAt && now - readAt < 60) {
        return settings;
    }
    std::string error;
    if (!known) {
        bool kept = false;
        if (!account_claim::load_last_good(database, settings, kept, error)) {
            // Not remembered as read: asked again at the next claim.
            log_warn("identity", "The account claim settings last used could not be read: " + error);
            return settings;
        }
        known = kept;
    }
    readAt = now;
    const auto loud = [&](const std::string& what) {
        if (now - loudAt >= 600 || now < loudAt) {
            loudAt = now;
            log_error("identity", "csgo_project_account_claim.cfg " + what + " The host carries on with steam_proof=" +
                                      account_claim::level_name(settings.level) + " and admin_rights_need_steam=" +
                                      (settings.adminRightsNeedSteam ? "on" : "off") + ".");
        }
    };
    const std::filesystem::path path = host_folder() / L"csgo_project_account_claim.cfg";
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) && !ec) {
        if (known) {
            loud("WAS GONE and has been made again.");
        }
        std::ofstream file(path, std::ios::binary);
        file << account_claim::settings_file(settings);
    }
    std::string problem;
    const account_claim::Settings wanted = account_claim::parse_settings(read_whole_file(path), &problem);
    if (!problem.empty()) {
        loud("HAS A MISTAKE IN IT and was not used: " + problem + ".");
    } else {
        loudAt = 0;
        if (!known || !(wanted == settings)) {
            if (!account_claim::save_last_good(database, wanted, now, error)) {
                log_warn("identity", "The account claim settings could not be kept: " + error);
            }
            log_info("identity", std::string("Signing in through Steam to claim an account: ") +
                                     account_claim::level_name(wanted.level) + " (admins and reset accounts always). " +
                                     "Admin rights need a Steam sign-in: " + (wanted.adminRightsNeedSteam ? "on." : "OFF."));
        }
        settings = wanted;
        known = true;
    }
    admin_proof::set_required(settings.adminRightsNeedSteam);
    return settings;
}

account_claim::Limits& claim_limits()
{
    static account_claim::Limits limits;
    return limits;
}

// Wrong invitation codes only. More than a slip of the fingers needs, and far
// too few to guess one.
account_claim::Limits& invite_limits()
{
    static account_claim::Limits limits(40, 20, 20);
    return limits;
}

const char* proof_name(account_claim::Proof proof)
{
    return proof == account_claim::Proof::Steam   ? "steam"
         : proof == account_claim::Proof::Vps   ? "vps"
         : proof == account_claim::Proof::Staff ? "staff"
                                                  : "none";
}

}  // namespace

// Fills claimOut. The answer is empty when the load may go on, or the refusal
// to send back. Nothing is used up here: a load that is turned away further
// down (no invite code yet) can be sent again with the same proof.
std::string InventoryManager::check_account_claim_locked(const std::vector<std::string>& lines,
                                                         unsigned long long steamId64,
                                                         const std::string& presentedToken,
                                                         const std::string& storedToken, bool exists,
                                                         AccountClaim& claimOut)
{
    using account_claim::Answer;
    using account_claim::Proof;
    claimOut = AccountClaim{};
    account_claim::Asked asked;
    asked.exists = exists;
    asked.hasSignIn = !storedToken.empty();
    asked.matches = asked.hasSignIn && presentedToken == storedToken;
    const std::string code = line_value(lines, "claimcode");
    const std::string key = line_value(lines, "claimkey");
    if (asked.matches && code.empty() && key.empty()) {
        return std::string();  // everybody who is already signed in, with no more reads
    }

    AdminPermissions perms;
    if (!repository_->get_listed_admin_permissions(steamId64, perms, asked.isAdmin)) {
        return "The account could not be checked just now. Try again in a minute.";
    }
    const std::time_t now = std::time(nullptr);
    const account_claim::Settings settings = claim_settings(database_);
    const std::string address = LocalCoordinator::current_peer_address();

    account_claim::Record record;
    record.steamId = steamId64;
    record.before = !exists ? "new" : asked.matches ? "same" : asked.hasSignIn ? "other" : "empty";
    record.installId = decode_field(line_value(lines, "install"));
    record.launcherVersion = decode_field(line_value(lines, "version"));
    record.address = settings.keepAddressDays > 0 ? address : std::string();
    record.admin = asked.isAdmin;
    std::string error;
    const auto refused = [&](const char* why, const std::string& answer) {
        record.proof = proof_name(asked.proof);
        record.outcome = "refused";
        record.why = why;
        if (!account_claim::save_record(database_, record, now, error)) {
            log_warn("identity", "A refused claim could not be written down: " + error);
        }
        return answer;
    };
    const auto too_often = [&]() {
        return !claim_limits().allow(address, record.installId, std::to_string(steamId64),
                                     static_cast<long long>(now));
    };
    // Past the limit nothing is written down either, or a flood would fill the table.
    const std::string wait = "steam_proof_bad|Too many tries. Wait an hour, then try again.";

    // 1. A code from a Steam sign-in in this PC's browser.
    if (!code.empty()) {
        const std::string verifier = line_value(lines, "claimverifier");
        const SteamProofAnswer answer =
            steamProof_ ? steamProof_(steamId64, code, verifier, false) : SteamProofAnswer::Expired;
        if (answer == SteamProofAnswer::Good) {
            asked.proof = Proof::Steam;
            claimOut.code = code;
            claimOut.verifier = verifier;
        } else if (asked.matches) {
            // Signed in as they were. An admin's page says it did not work.
        } else if (too_often()) {
            return wait;
        } else if (answer == SteamProofAnswer::WrongAccount) {
            return refused("another steam account",
                           "steam_proof_bad|You signed in to a different Steam account in the browser. Press Sign in "
                           "through Steam again and pick the account Steam is using on this PC.");
        } else {
            return refused("old or wrong code",
                           "steam_proof_bad|That Steam sign-in has run out. Press Sign in through Steam again.");
        }
    }

    // 2. The key of a request staff said yes to. For players only.
    if (asked.proof == Proof::None && !asked.hasSignIn && !asked.isAdmin) {
        if (!identity_tickets::was_reset(database_, steamId64, asked.wasReset, error)) {
            log_warn("identity", "The resets could not be read: " + error);
            return "The account could not be checked just now. Try again in a minute.";
        }
        if (!identity_tickets::find_grant(database_, steamId64,
                                          key.empty() ? std::string() : HostWebService::sha256_base64url(key), now,
                                          asked.grantWaiting, claimOut.grantTicket, error)) {
            log_warn("identity", "The unlock requests could not be read: " + error);
            return "The account could not be checked just now. Try again in a minute.";
        }
        if (claimOut.grantTicket != 0) {
            asked.proof = Proof::Staff;
        }
    }

    // 3. For admins: this launcher's code was typed on the VPS.
    if (asked.proof == Proof::None && asked.isAdmin && !key.empty()) {
        if (!identity_tickets::find_vps_grant(database_, steamId64, HostWebService::sha256_base64url(key), now,
                                              claimOut.grantTicket, error)) {
            log_warn("identity", "The unlock requests could not be read: " + error);
            return "The account could not be checked just now. Try again in a minute.";
        }
        if (claimOut.grantTicket != 0) {
            asked.proof = Proof::Vps;
        }
    }

    const Answer answer = account_claim::decide(settings.level, asked);
    if (answer == Answer::SignedIn) {
        return std::string();
    }
    if (answer == Answer::Give) {
        // A new player's is counted once it is really given: a load that still
        // needs an invitation code is not a claim.
        if (asked.proof == Proof::None && exists && too_often()) {
            return wait;
        }
        claimOut.give = true;
        claimOut.admin = asked.isAdmin;
        claimOut.proof = proof_name(asked.proof);
        claimOut.before = record.before;
        claimOut.installId = record.installId;
        claimOut.launcherVersion = record.launcherVersion;
        claimOut.address = record.address;
        return std::string();
    }
    if (answer == Answer::NeedProof) {
        // An older launcher does not know this answer and would carry on with
        // its own copy of the inventory. It does know the lock screen.
        if (line_value(lines, "claim") != "1") {
            const std::string update =
                "identity_mismatch|Update the launcher to sign in to this account. Close it from the tray, open it "
                "again and let it update.";
            return too_often() ? update : refused("launcher too old", update);
        }
        return "steam_proof_needed|Show that this Steam account is yours. Press Sign in through Steam.";
    }
    return "identity_mismatch|This Steam account is linked to a different launcher. This happens after a new PC, a "
           "fresh Windows or a reinstall. Press Sign in through Steam, or open a ticket and a moderator will help.";
}

// Uses the proof up and writes the claim down, just before the new sign-in is
// saved. False, with the refusal, when it must not go on.
bool InventoryManager::use_account_claim_locked(const AccountClaim& claim, unsigned long long steamId64,
                                                std::string& refusalOut)
{
    refusalOut.clear();
    // The last look before an admin's account changes hands, whatever was
    // worked out before this.
    if (claim.admin && claim.proof != "steam" && claim.proof != "vps") {
        log_warn("identity", "Refused to give admin account " + std::to_string(steamId64) + " without a Steam proof.");
        refusalOut = "Admin accounts need a Steam sign-in.";
        return false;
    }
    const std::time_t now = std::time(nullptr);
    std::string error;
    if (claim.proof == "steam" &&
        (!steamProof_ || steamProof_(steamId64, claim.code, claim.verifier, true) != SteamProofAnswer::Good)) {
        refusalOut = "steam_proof_bad|That Steam sign-in has run out. Press Sign in through Steam again.";
        return false;
    }
    if (claim.proof == "none" && claim.before == "new" &&
        !claim_limits().allow(LocalCoordinator::current_peer_address(), claim.installId, std::to_string(steamId64),
                              static_cast<long long>(now))) {
        refusalOut = "steam_proof_bad|Too many new accounts from here. Wait an hour, then try again.";
        return false;
    }
    if (claim.proof == "staff" || claim.proof == "vps") {
        bool used = false;
        if (!identity_tickets::use_grant(database_, claim.grantTicket, now, used, error) || !used) {
            refusalOut = "steam_proof_bad|That request has already been used. Press Sign in through Steam, or open a "
                         "new ticket.";
            return false;
        }
    }
    account_claim::Record record;
    record.steamId = steamId64;
    record.proof = claim.proof;
    record.before = claim.before;
    record.outcome = "given";
    record.installId = claim.installId;
    record.launcherVersion = claim.launcherVersion;
    record.address = claim.address;
    record.admin = claim.admin;
    if (!account_claim::save_record(database_, record, now, error)) {
        log_warn("identity", "A claim of " + std::to_string(steamId64) + " could not be written down: " + error);
        // An admin's account is never handed over without a trace.
        if (claim.admin) {
            refusalOut = "The host could not write this sign-in down. Try again in a minute.";
            return false;
        }
    }
    if (claim.before != "new") {
        log_info("identity", "Account " + std::to_string(steamId64) + " given to a launcher, proof: " + claim.proof +
                                 ", it was " + claim.before + (claim.admin ? ". ADMIN ACCOUNT." : "."));
    }
    return true;
}

// The new sign-in is saved: whatever held the old one is out.
void InventoryManager::after_account_claim_locked(const AccountClaim& claim, unsigned long long steamId64)
{
    // For everybody, not only admins: somebody made an admin later has it already.
    if ((claim.proof == "steam" || claim.proof == "vps") &&
        !admin_proof::remember(database_, steamId64, claim.proof, std::time(nullptr))) {
        log_warn("identity", "How account " + std::to_string(steamId64) + " signed in could not be kept" +
                                 (claim.admin ? ", so it has no admin rights: " : ": ") + database_.last_error());
    }
    if (claim.before == "new") {
        return;
    }
    std::string error;
    if (claim.proof == "steam" &&
        !identity_tickets::close_waiting(database_, steamId64, "the player, through Steam", std::time(nullptr), error)) {
        log_warn("identity", "A waiting unlock request could not be closed: " + error);
    }
    end_sign_ins_locked(steamId64, "a new sign-in on another launcher (" + claim.proof + ")");
}

// An account's sign-in was reset or replaced. Every place on the host that
// remembers the old one forgets it now, instead of when its memory runs out
// (matchmaking kept it for ten minutes, admin actions there included). A
// launcher still open on the account finds out from its own next request, within
// ten seconds; it is not announced, as every launcher would hear whose it was.
void InventoryManager::end_sign_ins_locked(unsigned long long steamId64, const std::string& /*why*/)
{
    playerTokenCache_.erase(steamId64);
    if (signInEnded_) {
        signInEnded_(steamId64);
    }
}

// "Open a ticket": whether this account is locked for a launcher that has no
// proof, so there is something for staff to decide.
bool InventoryManager::account_needs_staff_locked(unsigned long long steamId64, const std::string& presentedToken,
                                                  const std::string& storedToken, bool& isAdminOut)
{
    isAdminOut = false;
    account_claim::Asked asked;
    AdminPermissions perms;
    asked.hasSignIn = !storedToken.empty();
    asked.matches = asked.hasSignIn && presentedToken == storedToken;
    // Not known counts as locked: a request is only a request.
    if (!repository_->get_listed_admin_permissions(steamId64, perms, asked.isAdmin) ||
        !repository_->player_exists(steamId64, asked.exists)) {
        return true;
    }
    isAdminOut = asked.isAdmin;
    // An admin who is signed in, with no rights until they show it is them.
    if (asked.isAdmin && asked.matches) {
        bool proved = false;
        return !admin_proof::proved(database_, steamId64, proved) || !proved;
    }
    std::string error;
    if (!asked.hasSignIn && !identity_tickets::was_reset(database_, steamId64, asked.wasReset, error)) {
        return true;
    }
    const account_claim::Answer answer = account_claim::decide(claim_settings(database_).level, asked);
    return answer == account_claim::Answer::NeedProof || answer == account_claim::Answer::OtherOwner;
}

// Wrong invitation codes. Looked at before a code is tried, so somebody over the
// number cannot go on guessing; only wrong ones count.
bool InventoryManager::too_many_invite_codes_locked(const std::vector<std::string>& lines, unsigned long long steamId64,
                                                    bool wrongOne)
{
    const std::string address = LocalCoordinator::current_peer_address();
    const std::string install = decode_field(line_value(lines, "install"));
    const long long now = static_cast<long long>(std::time(nullptr));
    return wrongOne ? !invite_limits().allow(address, install, std::to_string(steamId64), now)
                    : invite_limits().full(address, install, std::to_string(steamId64), now);
}

#endif  // CS_ADMIN_BUILD

void InventoryManager::set_steam_proof_checker(SteamProofChecker checker)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    steamProof_ = std::move(checker);
}

void InventoryManager::set_sign_in_ended_handler(std::function<void(unsigned long long)> handler)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    signInEnded_ = std::move(handler);
}

void InventoryManager::account_claim_upkeep()
{
#ifdef CS_ADMIN_BUILD
    std::lock_guard<std::mutex> lock(backendMutex_);
    static std::time_t wipedAt = 0;
    const std::time_t now = std::time(nullptr);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        return;
    }
    const account_claim::Settings settings = claim_settings(database_);  // a change is taken up here too
    if (now - wipedAt < 3600) {
        return;
    }
    wipedAt = now;
    account_claim::wipe_old_addresses(database_, settings.keepAddressDays, now);
#endif
}

}  // namespace cs
