// ---------------------------------------------------------------------------
// Join in the launcher, no code (27 Dec 2026, the owner's yes to Q321).
//
// Host side: the checks on a join request, the Discord bot's yes
// (POST /v1/bot/join-approved) and letting a marked Steam account in at
// sign-in. The network part (asking the Discord bot) is join_launcher_host.cpp,
// outside the host lock. Launcher side: join_call, the request with this PC's
// Steam sign-in. Format: the one page named in join_launcher_rules.hpp.
//
// Off unless the host's database settings say join_in_launcher=1.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

#include "csgo_project/join_launcher_rules.hpp"
#include "csgo_project/launcher_activity.hpp"
#include "csgo_project/steam_proof.hpp"

namespace cs {

bool InventoryManager::join_in_launcher_on()
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    return settings_.joinInLauncher;
}

// The part of the check below that needs no database and no lock: the setting,
// the password, one Steam id. The settings are read once at start and never
// change after it (30 Dec 2026).
bool InventoryManager::join_sender_known(const std::string& body, unsigned long long& steamIdOut,
                                         std::string& errorOut) const
{
    steamIdOut = 0;
    const std::vector<std::string> lines = split_lines(body);
    if (!settings_.joinInLauncher) {
        errorOut = "off";
        return false;
    }
    if (settings_.apiToken.empty() || !secret_matches(line_value(lines, "token"), settings_.apiToken)) {
        errorOut = "Invalid access token.";
        return false;
    }
    const std::string steamText = line_value(lines, "steam");
    const auto isSteam = [](const std::string& line) { return line.rfind("steam=", 0) == 0; };
    if (std::count_if(lines.begin(), lines.end(), isSteam) != 1 || !join_launcher::valid_steam_text(steamText)) {
        errorOut = "Missing or invalid steam id.";
        return false;
    }
    steamIdOut = std::strtoull(steamText.c_str(), nullptr, 10);
    return true;
}

// For a join request answered outside the host lock (join_launcher_host.cpp):
// the shared service token, one real Steam id, this PC's Steam sign-in (not used
// up), the launcher ban gate, no account yet, and the setting on. errorOut holds
// a word the launcher knows: off, proof, banned, player, or a sentence.
bool InventoryManager::verify_join_sender(const std::string& body, unsigned long long& steamIdOut,
                                          std::string& installOut, std::string& errorOut)
{
    steamIdOut = 0;
    installOut.clear();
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
    if (!settings_.joinInLauncher) {
        errorOut = "off";
        return false;
    }
    if (settings_.apiToken.empty() || !secret_matches(line_value(lines, "token"), settings_.apiToken)) {
        errorOut = "Invalid access token.";
        return false;
    }
    int steamLines = 0;
    for (const std::string& line : lines) {
        if (line.rfind("steam=", 0) == 0) {
            ++steamLines;
        }
    }
    const std::string steamText = line_value(lines, "steam");
    if (steamLines != 1 || !join_launcher::valid_steam_text(steamText)) {
        errorOut = "Missing or invalid steam id.";
        return false;
    }
    const unsigned long long steamId64 = std::strtoull(steamText.c_str(), nullptr, 10);
    // This PC's Steam sign-in, not used up (the sign-in itself uses it later).
    const std::string code = line_value(lines, "claimcode");
    const std::string verifier = line_value(lines, "claimverifier");
    if (code.empty() || verifier.empty() || !steamProof_ ||
        steamProof_(steamId64, code, verifier, false) != SteamProofAnswer::Good) {
        errorOut = "proof";
        return false;
    }
    bool banned = false;
    BanRow ban;
    if (!repository_->get_active_ban(steamId64, banned, ban, BanScope::Launcher)) {
        errorOut = "Ban lookup failed: " + repository_->last_error();
        return false;
    }
    if (banned) {
        errorOut = "banned";
        return false;
    }
    bool exists = false;
    bool redeemed = false;
    if (!repository_->player_exists(steamId64, exists) || !repository_->has_invite_redemption(steamId64, redeemed)) {
        errorOut = "Player lookup failed: " + repository_->last_error();
        return false;
    }
    if (exists || redeemed) {
        errorOut = "player";
        return false;
    }
    steamIdOut = steamId64;
    installOut = decode_field(line_value(lines, "install"));
    return true;
#endif
}

// Only a state that says it was approved through the launcher or the website
// (Steam proved the owner) writes a mark; anything else writes nothing.
// False when that approval no longer counts (its 7 days are over, or it was
// taken back): the screen then shows the form.
bool InventoryManager::join_mark_from_state(unsigned long long steamId64, const std::string& application,
                                            const std::string& via, long long approvedAt, bool& banned)
{
    banned = false;
#ifdef CS_ADMIN_BUILD
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_ || !settings_.joinInLauncher) {
        return true;
    }
    if (via != "launcher" && via != "website") {
        return true;
    }
    BanRow ban;
    if (!repository_->get_active_ban(steamId64, banned, ban, BanScope::Launcher)) {
        banned = false;
        return true;  // not known now: nothing is written, the sign-in asks everything again
    }
    if (banned) {
        return true;
    }
    std::string result;
    if (repository_->join_mark(steamId64, application, via, "state", result, approvedAt) && (result == "marked" || result == "replaced")) {
        repository_->audit_admin_action(0, "join_marked_from_state", steamId64, "application " + application);
    }
    bool marked = false;
    bool used = false;
    std::string standingVia;
    return !repository_->join_mark_state(steamId64, marked, used, standingVia) || marked;
#else
    (void)steamId64;
    (void)application;
    (void)via;
    (void)approvedAt;
    return true;
#endif
}

// 27 Dec 2026: join in the launcher, no code (inventory_manager_join.cpp,
// join_launcher_rules.hpp). POST /v1/bot/join-approved: the Discord bot's yes.
std::pair<int, std::string> InventoryManager::handle_bot_join_approved(const std::string& method,
                                                                       const std::string& body)
{
#ifndef CS_ADMIN_BUILD
    (void)method;
    (void)body;
    return {404, "{\"ok\":false,\"error\":\"not_found\"}"};
#else
    const auto refuse = [](int status, const std::string& error) {
        json::Value out = json::Value::object();
        out.set("ok", false);
        out.set("error", error);
        return std::make_pair(status, out.serialize());
    };
    if (method != "POST") {
        return refuse(405, "POST only");
    }
    join_launcher::Approved approved;
    std::string problem;
    if (!join_launcher::parse_approved(body, approved, problem)) {
        return refuse(400, problem);
    }
    std::string via;
    {
        std::string parseError;
        via = json::parse(body, parseError)["via"].as_string();
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        return refuse(503, "This launcher does not host the inventory service.");
    }
    if (!settings_.joinInLauncher) {
        return refuse(503, "switched_off");
    }
    // Lead, 27 Dec 2026: only applications from the launcher and the website,
    // where Steam proved the owner, send a yes or a no. Any other via, or none,
    // is a wrong field and writes nothing (agreed with web-bot).
    if (via != "launcher" && via != "website") {
        json::Value out = json::Value::object();
        out.set("ok", false);
        out.set("error", "field");
        out.set("field", "via");
        return std::make_pair(400, out.serialize());
    }
    std::string result;
    if (!approved.allowed) {
        if (!repository_->join_unmark(approved.steamId, approved.application, result)) {
            return refuse(503, "The mark could not be changed just now.");
        }
        repository_->audit_admin_action(0, "join_unmarked", approved.steamId,
                                        "application " + approved.application + ", " + result);
        json::Value out = json::Value::object();
        out.set("ok", true);
        out.set("result", result);
        return std::make_pair(200, out.serialize());
    }
    bool banned = false;
    BanRow ban;
    if (!repository_->get_active_ban(approved.steamId, banned, ban, BanScope::Launcher)) {
        return refuse(503, "The bans could not be read just now.");
    }
    if (banned) {
        return refuse(409, "banned");
    }
    if (!repository_->join_mark(approved.steamId, approved.application, via, "bot", result, approved.at)) {
        return refuse(503, "The mark could not be saved just now.");
    }
    if (result == "marked" || result == "replaced") {
        repository_->audit_admin_action(0, result == "marked" ? "join_marked" : "join_mark_replaced", approved.steamId,
                                        "application " + approved.application + ", via " + via);
    }
    json::Value out = json::Value::object();
    out.set("ok", true);
    if (result == "already") {
        out.set("already", true);
    } else if (result == "expired" || result == "taken_back") {
        out.set("result", result);
    }
    return std::make_pair(200, out.serialize());
#endif
}

// Requires backendMutex_. Called by the sign-in ("load") in place of the code
// box when the account has no code yet. The checks that run before it (the
// ban gate, the PC gate) are the same as for a code.
//
// Only with this PC's Steam sign-in (withSteam): a mark has no secret of its
// own and a Steam id is public. A marked account without one is asked for it
// with the identity screen's own answer, which signs in again by itself after.
bool InventoryManager::join_sign_in_locked(unsigned long long steamId64, bool withSteam, bool& usedOut,
                                           std::string& errorOut)
{
    usedOut = false;
    errorOut.clear();
    if (!settings_.joinInLauncher || !repository_) {
        return true;
    }
    if (!withSteam) {
        bool marked = false;
        bool used = false;
        std::string via;
        if (repository_->join_mark_state(steamId64, marked, used, via) && marked && !used) {
            errorOut = "steam_proof_needed|Show that this Steam account is yours. Press Sign in through Steam.";
            return false;
        }
        return true;
    }
    // A code name nobody else holds: the code table's key refuses a clash,
    // so a clash is tried again with a new one.
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (repository_->join_use_mark(steamId64, generate_invite_code(), usedOut, errorOut)) {
            if (usedOut) {
                repository_->audit_admin_action(0, "join_signed_up", steamId64, "joined in the launcher");
            }
            return true;
        }
        bool redeemed = false;
        if (repository_->has_invite_redemption(steamId64, redeemed) && redeemed) {
            errorOut.clear();
            return true;  // made a moment ago by another sign-in: nothing twice
        }
    }
    return false;
}

// Requires backendMutex_. Only a player who joined in the launcher, and only
// while staff messages can reach them (the lead, 27 Dec 2026) or the host's
// own join_skip_discord is on (the lead, 29 Dec 2026).
bool InventoryManager::join_may_skip_discord_locked(unsigned long long steamId64)
{
    if (!settings_.joinInLauncher || (!settings_.messagesPageOpen && !settings_.joinSkipDiscord) || !repository_) {
        return false;
    }
    bool marked = false;
    bool used = false;
    std::string via;
    return repository_->join_mark_state(steamId64, marked, used, via) && marked && via == "launcher";
}

// Launcher side.
bool InventoryManager::join_call(const std::string& action, const std::string& extraLines,
                                 std::vector<std::string>& linesOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    linesOut.clear();
    errorOut.clear();
    if (!ready() || !serviceClient_) {
        errorOut = "The launcher is not connected to the community server.";
        return false;
    }
    if (status_.steamId64 == 0) {
        errorOut = "Steam is not running, so the launcher does not know which account this is.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        errorOut = "This launcher is the host.";
        return false;
    }
    std::string claimCode;
    std::string claimVerifier;
    if (!SteamProofJob::instance().proof_for(status_.steamId64, claimCode, claimVerifier)) {
        errorOut = "proof";
        return false;
    }
    std::ostringstream request;
    request << own_request_header() << "install=" << encode_field(LauncherActivity::get().install_id()) << '\n'
            << "claimcode=" << claimCode << '\n'
            << "claimverifier=" << claimVerifier << '\n'
            << extraLines;
    return remote_call(action, request.str(), linesOut, errorOut);
}

}  // namespace cs
