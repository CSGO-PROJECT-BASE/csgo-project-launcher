// ---------------------------------------------------------------------------
// Who is who: each player's identity token, the identity lock ticket and the Discord link ticket.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

#include "csgo_project/host_web_service.hpp"

namespace cs {

// 7 Oct 2026: a one-use ticket for the Discord bot (discord_link_tickets.hpp).
// Empty with an error when the host is too old to know the action, or the
// launcher is not signed in.
bool InventoryManager::discord_link_ticket(std::string& ticketOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    ticketOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.steamId64 == 0) {
        errorOut = "Sign in first.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        ticketOut = discord_link::issue_ticket(status_.steamId64);
        return !ticketOut.empty();
    }
    std::ostringstream request;
    request << own_request_header();
    std::vector<std::string> lines;
    if (!remote_call("discord_ticket", request.str(), lines, errorOut)) {
        return false;
    }
    ticketOut = line_value(lines, "ticket");
    if (ticketOut.size() != 32) {
        ticketOut.clear();
        errorOut = "The community host did not send a Discord ticket.";
        return false;
    }
    return true;
}

// 14 Nov 2026: "Open a ticket" on the identity lock screen (identity_tickets.hpp).
// Allowed while signed out: the account is locked out, so nobody is signed in.
bool InventoryManager::send_identity_ticket(const IdentityTicketRequest& ticket, std::string& ticketOut,
                                            std::string& stateOut, bool& discordLinkedOut, std::string& codeOut,
                                            std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    codeOut.clear();
    ticketOut.clear();
    stateOut.clear();
    discordLinkedOut = false;
    if (!ready() || !serviceClient_) {
        errorOut = "The launcher is not connected to the community server. Check your internet and try again.";
        return false;
    }
    if (status_.steamId64 == 0) {
        errorOut = "Steam is not running, so the launcher does not know which account this is.";
        return false;
    }
    std::ostringstream request;
    request << own_request_header()
            << "note=" << encode_field(ticket.note) << '\n'
            << "install=" << encode_field(ticket.installId) << '\n'
            << "version=" << encode_field(ticket.launcherVersion) << '\n'
            << "pc=" << encode_field(ticket.pcName) << '\n'
            << "challenge=" << HostWebService::sha256_base64url(claim_key_for(status_.steamId64, true)) << '\n';
    std::vector<std::string> lines;
    if (!remote_call("identity_ticket", request.str(), lines, errorOut)) {
        return false;
    }
    ticketOut = line_value(lines, "ticket");
    stateOut = line_value(lines, "state");
    discordLinkedOut = line_value(lines, "discord") == "1";
    codeOut = line_value(lines, "code");
    if (ticketOut.empty()) {
        errorOut = "The community server is too old to take tickets from the launcher. Open a ticket in the Discord.";
        return false;
    }
    return true;
}

// "steam64=key" lines beside the identity tokens, for requests still waiting.
std::string InventoryManager::claim_key_for(unsigned long long steamId64, bool create)
{
    if (steamId64 == 0) {
        return std::string();
    }
    const std::filesystem::path path = identityStorePath_.parent_path() / "unlock_requests.txt";
    const std::string prefix = std::to_string(steamId64) + "=";
    std::string all;
    {
        std::ifstream file(path);
        std::string line;
        while (std::getline(file, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
                line.pop_back();
            }
            if (line.rfind(prefix, 0) == 0) {
                if (HostWebService::is_valid_challenge(line.substr(prefix.size()))) {
                    return line.substr(prefix.size());
                }
            } else if (!line.empty()) {
                all += line + "\n";
            }
        }
    }
    if (!create) {
        return std::string();
    }
    const std::string key = HostWebService::random_hex(32);
    std::ofstream file(path, std::ios::trunc);
    file << all << prefix << key << "\n";
    file.flush();
    if (!file) {
        log_warn("identity", "The key of an unlock request could not be saved, so a yes from staff will not work.");
    }
    return key;
}

// Forgets the key of an account on this PC.
void InventoryManager::forget_claim_key(unsigned long long steamId64)
{
    const std::filesystem::path path = identityStorePath_.parent_path() / "unlock_requests.txt";
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        return;
    }
    const std::string prefix = std::to_string(steamId64) + "=";
    std::string all;
    {
        std::ifstream file(path);
        std::string line;
        while (std::getline(file, line)) {
            if (!line.empty() && line.rfind(prefix, 0) != 0) {
                all += line + "\n";
            }
        }
    }
    if (all.empty()) {
        std::filesystem::remove(path, ec);
        return;
    }
    std::ofstream(path, std::ios::trunc) << all;
}

// 11 Nov 2026: a Discord link, asked of the community host (discord_link_rules.hpp).
int InventoryManager::discord_link_status(unsigned long long target, std::vector<std::string>& linesOut,
                                          std::string& errorOut)
{
    linesOut.clear();
    errorOut.clear();
    const std::string extra = target == 0 ? std::string() : "target=" + std::to_string(target) + "\n";
    return remote_read("discord_status", extra, linesOut, errorOut);
}

// Requires backendMutex_. Whether `presentedToken` is the identity token the
// host issued this Steam id (players.auth_token). False only when the
// database could not be read.
//
// SPEED (7 Oct 2026): every per-player request checks this, and each check was
// one SELECT under the host's single lock -- some 700 a minute at peak. The
// last token read for a player is now remembered for kPlayerTokenTtlSeconds.
// Only a MATCH is ever answered from memory: anything else (no entry, an old
// entry, or a token that differs from the remembered one) reads the database
// before deciding, so a token reset by hand in the database is honoured for
// the new launcher at once, and stops being accepted from the old one within
// the same half minute a hand-written ban takes to bite.
bool InventoryManager::player_token_matches_locked(unsigned long long steamId64,
                                                   const std::string& presentedToken, bool& matchesOut)
{
    matchesOut = false;
    if (!repository_ || steamId64 == 0) {
        return true;  // nothing to ask; no match
    }
    const std::time_t now = std::time(nullptr);
    if (!presentedToken.empty()) {
        const auto cached = playerTokenCache_.find(steamId64);
        if (cached != playerTokenCache_.end() && now - cached->second.checkedAt < kPlayerTokenTtlSeconds &&
            cached->second.token == presentedToken) {
            matchesOut = true;
            return true;
        }
    }
    std::string storedToken;
    if (!repository_->get_player_auth_token(steamId64, storedToken)) {
        return false;
    }
    if (storedToken.empty()) {
        playerTokenCache_.erase(steamId64);
        return true;
    }
    if (playerTokenCache_.size() > 5000) {
        playerTokenCache_.clear();  // bounded like banGateCache_
    }
    playerTokenCache_[steamId64] = PlayerTokenEntry{now, storedToken};
    matchesOut = presentedToken == storedToken;
    return true;
}

// ---------------------------------------------------------------------------
// Local identity-token store: "steam64=token" lines next to the launcher.
// Contains no database credentials — it only proves this PC first registered
// the given Steam accounts with the inventory service.
// ---------------------------------------------------------------------------

// Per-player identity token issued by the hosted service on first login, cached
// locally (csgo_project_identity.cfg) and sent with every remote request so
// nobody else can act as this Steam id.
void InventoryManager::load_identity_tokens()
{
    identityTokens_.clear();

    const auto readStore = [](const std::filesystem::path& path,
                              std::vector<std::pair<unsigned long long, std::string>>& out) {
        std::ifstream file(path);
        if (!file) {
            return;
        }
        std::string line;
        while (std::getline(file, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
                line.pop_back();
            }
            const std::size_t separator = line.find('=');
            if (separator == std::string::npos) {
                continue;
            }
            const unsigned long long steamId64 = std::strtoull(line.substr(0, separator).c_str(), nullptr, 10);
            const std::string token = line.substr(separator + 1);
            if (steamId64 != 0 && !token.empty()) {
                out.emplace_back(steamId64, token);
            }
        }
    };

    readStore(identityStorePath_, identityTokens_);

    // One-time migration: merge tokens from the legacy next-to-the-exe file
    // (pre — tokens were lost whenever players redownloaded the launcher).
    if (legacyIdentityStorePath_ != identityStorePath_) {
        std::vector<std::pair<unsigned long long, std::string>> legacyTokens;
        readStore(legacyIdentityStorePath_, legacyTokens);
        bool migrated = false;
        for (const auto& legacy : legacyTokens) {
            const bool known = std::any_of(identityTokens_.begin(), identityTokens_.end(),
                                           [&](const auto& entry) { return entry.first == legacy.first; });
            if (!known) {
                identityTokens_.push_back(legacy);
                migrated = true;
            }
        }
        if (migrated) {
            save_identity_tokens();
        }
    }
    publish_identity_tokens();
}

void InventoryManager::publish_identity_tokens()
{
    {
        std::lock_guard<std::mutex> lock(publishedTokensMutex_);
        publishedTokens_ = identityTokens_;
    }
    publish_remote_snapshot_locked();
}

InventoryManager::IdentitySnapshot InventoryManager::identity_snapshot() const
{
    std::lock_guard<std::mutex> lock(identitySnapshotMutex_);
    return identitySnapshot_;
}

void InventoryManager::publish_identity()
{
    IdentitySnapshot next;
    next.steamId64 = status_.steamId64;
    next.personaName = status_.personaName;
    {
        std::lock_guard<std::mutex> lock(identitySnapshotMutex_);
        identitySnapshot_ = std::move(next);
    }
    publish_remote_snapshot_locked();
}

std::string InventoryManager::identity_token_snapshot(unsigned long long steamId64) const
{
    std::lock_guard<std::mutex> lock(publishedTokensMutex_);
    for (const auto& entry : publishedTokens_) {
        if (entry.first == steamId64) {
            return entry.second;
        }
    }
    return {};
}

bool InventoryManager::check_player_token(unsigned long long steamId64, const std::string& token)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_ || steamId64 == 0 || token.empty()) {
        return false;
    }
    bool matches = false;
    return player_token_matches_locked(steamId64, token, matches) && matches;
}

void InventoryManager::save_identity_tokens() const
{
    // 7 Oct 2026: written to a file beside it and then swapped in. This used
    // to open the real file and write over it, so a crash, a power cut or a
    // full disk part way through left it empty or cut short -- and a player
    // whose token is gone cannot sign in again until an admin resets their
    // account. The old file now stays whole until the new one is complete.
    const auto write_to = [this](const std::filesystem::path& path) {
        std::ofstream file(path, std::ios::trunc);
        if (!file) {
            return false;
        }
        file << "# CS:GO Project — per-player identity tokens issued by the inventory\n"
                "# service. Deleting a line means the matching Steam account must be reset\n"
                "# by the community admin before this PC can sync again.\n";
        for (const auto& entry : identityTokens_) {
            file << entry.first << '=' << entry.second << '\n';
        }
        file.flush();
        return static_cast<bool>(file);
    };
    std::filesystem::path temporary = identityStorePath_;
    temporary += ".tmp";
    std::error_code ec;
    if (write_to(temporary)) {
        std::filesystem::rename(temporary, identityStorePath_, ec);
        if (!ec) {
            return;
        }
        // The swap was refused (something has the file open). Fall back to
        // the old way rather than lose a token that was only just issued.
        std::filesystem::remove(temporary, ec);
    }
    write_to(identityStorePath_);
}

std::string InventoryManager::identity_token_for(unsigned long long steamId64) const
{
    for (const auto& entry : identityTokens_) {
        if (entry.first == steamId64) {
            return entry.second;
        }
    }
    return {};
}

void InventoryManager::store_identity_token(unsigned long long steamId64, const std::string& token)
{
    for (auto& entry : identityTokens_) {
        if (entry.first == steamId64) {
            entry.second = token;
            save_identity_tokens();
            publish_identity_tokens();
            return;
        }
    }
    identityTokens_.emplace_back(steamId64, token);
    save_identity_tokens();
    publish_identity_tokens();
}

}  // namespace cs
