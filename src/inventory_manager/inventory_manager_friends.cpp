// ---------------------------------------------------------------------------
// Friends, the player search and who is online.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

// ---------------------------------------------------------------------------
// Friends / trading — the same interface in host and remote mode. All calls
// act as this launcher's own Steam identity.
// ---------------------------------------------------------------------------

// Finds players to add as a friend.
bool InventoryManager::search_players(const std::string& query,
                                      std::vector<std::pair<unsigned long long, std::string>>& playersOut,
                                      std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    playersOut.clear();
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->search_players(query, playersOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        return true;
    }
    std::ostringstream request;
    request << own_request_header() << "q=" << encode_field(query) << '\n';
    std::vector<std::string> lines;
    if (!remote_call("psearch", request.str(), lines, errorOut)) {
        return false;
    }
    for (const auto& line : lines) {
        if (line.rfind("PLAYER\t", 0) != 0) {
            continue;
        }
        const std::vector<std::string> parts = split_tabs(line);
        if (parts.size() < 3) {
            continue;
        }
        playersOut.emplace_back(std::strtoull(parts[1].c_str(), nullptr, 10), decode_field(parts[2]));
    }
    return true;
}

// Shared plumbing for the simple "act on one target player" friend actions.
bool InventoryManager::send_friend_request_to(unsigned long long targetSteamId, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->send_friend_request(status_.steamId64, targetSteamId, errorOut);
    }
    std::ostringstream request;
    request << own_request_header() << "target=" << targetSteamId << '\n';
    std::vector<std::string> lines;
    return remote_call("fsend", request.str(), lines, errorOut);
}

bool InventoryManager::accept_friend_request_from(unsigned long long targetSteamId, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->accept_friend_request(status_.steamId64, targetSteamId, errorOut);
    }
    std::ostringstream request;
    request << own_request_header() << "target=" << targetSteamId << '\n';
    std::vector<std::string> lines;
    return remote_call("faccept", request.str(), lines, errorOut);
}

// Declines an incoming request, cancels an outgoing one, or removes an accepted
// friend — the relationship is deleted in both directions.
bool InventoryManager::remove_friend_link_with(unsigned long long targetSteamId, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->remove_friend_link(status_.steamId64, targetSteamId, errorOut);
    }
    std::ostringstream request;
    request << own_request_header() << "target=" << targetSteamId << '\n';
    std::vector<std::string> lines;
    return remote_call("fremove", request.str(), lines, errorOut);
}

// The friends and the open requests.
bool InventoryManager::list_friends(std::vector<FriendLinkRow>& linksOut, std::string& errorOut)
{
    linksOut.clear();
    errorOut.clear();
    const auto parse = [&linksOut](const std::vector<std::string>& lines) {
        for (const auto& line : lines) {
            FriendLinkRow link;
            if (parse_friend_line(line, link)) {
                linksOut.push_back(std::move(link));
            }
        }
    };
    const unsigned long long serial = remoteWriteSerial_.load();
    {
        std::lock_guard<std::mutex> cacheLock(readCacheMutex_);
        if (friendsReadSerial_ == serial && friendsReadAt_ != std::chrono::steady_clock::time_point{} &&
            std::chrono::steady_clock::now() - friendsReadAt_ < std::chrono::seconds(2)) {
            linksOut = friendsReadCache_;
            return true;
        }
    }
    std::vector<std::string> fastLines;
    switch (remote_read("flist", std::string(), fastLines, errorOut)) {
    case 1:
        parse(fastLines);
        {
            std::lock_guard<std::mutex> cacheLock(readCacheMutex_);
            friendsReadCache_ = linksOut;
            friendsReadAt_ = std::chrono::steady_clock::now();
            friendsReadSerial_ = serial;
        }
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
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->list_friend_links(status_.steamId64, linksOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        for (auto& link : linksOut) {
            link.presence = effective_presence_locked(link.steamId, link.lastSeenAt);
        }
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("flist", own_request_header(), lines, errorOut)) {
        return false;
    }
    parse(lines);
    return true;
}

// Another player's PUBLIC friends list for their profile page: accepted links
// only (state == 1). Pending requests are filtered server-side and never reach
// the caller.
bool InventoryManager::load_partner_friends(unsigned long long targetSteamId,
                                           std::vector<FriendLinkRow>& linksOut,
                                           std::string& errorOut)
{
    linksOut.clear();
    errorOut.clear();
    if (targetSteamId == 0) {
        errorOut = "Invalid player.";
        return false;
    }
    const auto parse = [&](const std::vector<std::string>& lines) {
        for (const auto& line : lines) {
            FriendLinkRow link;
            if (parse_friend_line(line, link) && link.state == 1) {
                linksOut.push_back(std::move(link));
            }
        }
    };
    const std::string targetLine = "target=" + std::to_string(targetSteamId) + "\n";
    {
        std::vector<std::string> fastLines;
        switch (remote_read("pfriends", targetLine, fastLines, errorOut)) {
        case 1:
            parse(fastLines);
            return true;
        case 0:
            return false;
        default:
            break;
        }
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->list_public_friends(targetSteamId, linksOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        for (auto& link : linksOut) {
            link.presence = effective_presence_locked(link.steamId, link.lastSeenAt);
        }
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("pfriends", own_request_header() + targetLine, lines, errorOut)) {
        return false;
    }
    parse(lines);
    return true;
}

// Effective wire status for a player: the matchmaking service's authoritative
// view first (connected to a game server / queued), then their live heartbeat
// when fresh, otherwise online/offline derived from players.last_seen_at (covers
// launchers that only run the version poll).
int InventoryManager::effective_presence_locked(unsigned long long steamId64, std::time_t lastSeenAt) const
{
    constexpr std::time_t kPresenceStaleSeconds = 45;
    if (presenceOverride_) {
        const int authoritative = presenceOverride_(steamId64);
        if (authoritative >= 0) {
            return authoritative;
        }
    }
    const std::time_t now = std::time(nullptr);
    const auto live = livePresence_.find(steamId64);
    if (live != livePresence_.end() && now - live->second.reportedAt <= kPresenceStaleSeconds) {
        return live->second.status;
    }
    // No fresh heartbeat: fall back to the touch every launcher performs on
    // its 10s version poll (older clients never send "hb"). Both the saved
    // time and the host's own memory of it (19 Dec 2026): the saved one is
    // written once a minute, so on its own it ran out between two writes.
    if (repository_) {
        lastSeenAt = std::max(lastSeenAt, repository_->last_heard_from(steamId64));
    }
    return (lastSeenAt != 0 && now - lastSeenAt <= kPresenceStaleSeconds) ? 1 : 0;
}

void InventoryManager::set_presence_override_provider(PresenceOverride provider)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    presenceOverride_ = std::move(provider);
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool InventoryManager::sync_presence(int ownStatus,
                                     std::vector<std::pair<unsigned long long, int>>& friendPresenceOut,
                                     std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    friendPresenceOut.clear();
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (ownStatus < 1 || ownStatus > 5) {
        ownStatus = 1;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        livePresence_[status_.steamId64] = LivePresence{ownStatus, std::time(nullptr)};
        repository_->touch_player_last_seen(status_.steamId64);
        std::vector<FriendLinkRow> links;
        if (!repository_->list_friend_links(status_.steamId64, links)) {
            errorOut = repository_->last_error();
            return false;
        }
        friendPresenceOut.emplace_back(status_.steamId64,
                                       effective_presence_locked(status_.steamId64, std::time(nullptr)));
        for (const auto& link : links) {
            friendPresenceOut.emplace_back(link.steamId,
                                           effective_presence_locked(link.steamId, link.lastSeenAt));
        }
        return true;
    }
    std::ostringstream request;
    request << own_request_header() << "pstatus=" << ownStatus << '\n';
    std::vector<std::string> lines;
    if (!remote_call("hb", request.str(), lines, errorOut)) {
        return false;
    }
    for (const auto& line : lines) {
        if (line.rfind("PRES\t", 0) != 0) {
            continue;
        }
        const std::vector<std::string> parts = split_tabs(line);
        if (parts.size() < 3) {
            continue;
        }
        const unsigned long long steamId = std::strtoull(parts[1].c_str(), nullptr, 10);
        if (steamId != 0) {
            friendPresenceOut.emplace_back(steamId, std::atoi(parts[2].c_str()));
        }
    }
    return true;
}

}  // namespace cs
