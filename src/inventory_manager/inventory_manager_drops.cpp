// ---------------------------------------------------------------------------
// Match drops and float medals: big drops on the Home page, a player's own drops, float ranks.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

namespace {

bool parse_drop_line(const std::string& line, InventoryRepository::RecentDrop& drop)
{
    const std::vector<std::string> parts = split_tabs(line);
    if (parts.size() < 6 || parts[0] != "DROP") {
        return false;
    }
    drop.ownerSteamId = std::strtoull(parts[1].c_str(), nullptr, 10);
    drop.ownerName = decode_field(parts[2]);
    drop.droppedAt = static_cast<std::time_t>(std::strtoll(parts[3].c_str(), nullptr, 10));
    drop.priceCents = std::strtoll(parts[4].c_str(), nullptr, 10);
    std::string itemLine = "ITEM";
    for (std::size_t index = 5; index < parts.size(); ++index) {
        itemLine += '\t';
        itemLine += parts[index];
    }
    return drop.ownerSteamId != 0 && parse_item_line(itemLine, drop.item);
}

}  // namespace

// Float medals (2026-09-06): which of the signed-in player's skins are the
// No.1/2/3 lowest float of that exact skin across every player on the host.
// Ranks 1-3 only; everything else has no entry.
bool InventoryManager::float_ranks(std::vector<InventoryRepository::FloatRank>& ranksOut,
                                   std::string& errorOut)
{
    ranksOut.clear();
    errorOut.clear();
    const std::time_t now = std::time(nullptr);
    // M27: TTL only. The cache used to drop whenever the inventory version
    // moved, and the version moves on every save -- three or four per unbox
    // -- so every unbox asked the host to rank the whole community three or
    // four times (128-1551 ms each, under the host lock; 2026-09-08 log). A
    // medal appearing up to kFloatRanksTtlSeconds late is the trade ❓.
    {
        std::lock_guard<std::mutex> cacheLock(readCacheMutex_);
        if (floatRanksCachedAt_ != 0 && now - floatRanksCachedAt_ < kFloatRanksTtlSeconds) {
            ranksOut = floatRanksCache_;
            return true;
        }
    }
    const auto parse = [&ranksOut](const std::vector<std::string>& lines) {
        for (const auto& line : lines) {
            if (line.rfind("RANK\t", 0) != 0) {
                continue;
            }
            const std::vector<std::string> parts = split_tabs(line);
            if (parts.size() < 4) {
                continue;
            }
            InventoryRepository::FloatRank rank;
            rank.dbItemId = std::strtoll(parts[1].c_str(), nullptr, 10);
            rank.rank = std::atoi(parts[2].c_str());
            rank.contenders = std::atoi(parts[3].c_str());
            // 8 Nov 2026: the highest float medal, from a host new enough to send it.
            rank.worstRank = parts.size() >= 5 ? std::atoi(parts[4].c_str()) : 0;
            const bool lowest = rank.rank >= 1 && rank.rank <= 3;
            const bool highest = !lowest && rank.worstRank >= 1 && rank.worstRank <= 3;
            if (!highest) {
                rank.worstRank = 0;
            }
            if (rank.dbItemId > 0 && (lowest || highest)) {
                if (!lowest) {
                    rank.rank = 0;
                }
                ranksOut.push_back(rank);
            }
        }
    };
    const auto keep = [&]() {
        std::lock_guard<std::mutex> cacheLock(readCacheMutex_);
        floatRanksCache_ = ranksOut;
        floatRanksCachedAt_ = now;
    };
    std::vector<std::string> fastLines;
    switch (remote_read("floatranks", std::string(), fastLines, errorOut)) {
    case 1:
        parse(fastLines);
        keep();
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
        if (!repository_->float_ranks(status_.steamId64, ranksOut)) {
            errorOut = repository_->last_error();
            return false;
        }
    } else {
        std::ostringstream request;
        request << own_request_header();
        std::vector<std::string> lines;
        if (!remote_call("floatranks", request.str(), lines, errorOut)) {
            return false;
        }
        parse(lines);
    }
    keep();
    floatRanksCachedVersion_ = status_.inventoryVersion;
    return true;
}

// The host's side of big_drops, shared by a host that reads its own database and
// the service handler. Requires backendMutex_.
bool InventoryManager::big_drops_host_locked(std::vector<InventoryRepository::RecentDrop>& dropsOut,
                                             std::string& errorOut)
{
    dropsOut.clear();
    const std::time_t now = std::time(nullptr);
    if (bigDropsHostCachedAt_ != 0 && now - bigDropsHostCachedAt_ < kBigDropsHostTtlSeconds) {
        dropsOut = bigDropsHostCache_;
        return true;
    }
    if (!itemPriceLookup_) {
        // Early start-up, before the sheet is loaded. Saying so beats an
        // empty feed that reads as "nobody has dropped anything".
        errorOut = "The host has not loaded its price sheet yet.";
        return false;
    }
    // Every skin dropped in the window, newest first, a page at a time; the
    // sheet decides which clear the bar. Paging stops as soon as the feed is
    // full, so a busy week costs a page or two rather than the whole week,
    // and this runs under the host lock. Bounded at kBigDropsMaxPages pages
    // either way.
    const long long since = static_cast<long long>(now) - kBigDropsWindowSeconds;
    unsigned long long before = 0;
    for (int page = 0; page < kBigDropsMaxPages && dropsOut.size() < kBigDropsMax; ++page) {
        std::vector<InventoryRepository::RecentDrop> rows;
        if (!repository_->recent_drops(since, 0, true, kBigDropsPageRows, rows, before)) {
            errorOut = "Drops lookup failed: " + repository_->last_error();
            return false;
        }
        for (InventoryRepository::RecentDrop& row : rows) {
            before = row.historyId;
            const long long cents = itemPriceLookup_(row.item);
            if (cents < kBigDropMinUsdCents) {
                continue;
            }
            row.priceCents = cents;
            dropsOut.push_back(std::move(row));
            if (dropsOut.size() >= kBigDropsMax) {
                break;
            }
        }
        if (static_cast<int>(rows.size()) < kBigDropsPageRows || before == 0) {
            break;  // the window is exhausted
        }
    }
    bigDropsHostCache_ = dropsOut;
    bigDropsHostCachedAt_ = now;
    return true;
}

// The Home page's big drops feed (28 Sep 2026): every match drop on the host in
// the last seven days that the price sheet values at kBigDropMinUsdCents or
// more, newest first, at most kBigDropsMax.
bool InventoryManager::big_drops(std::vector<InventoryRepository::RecentDrop>& dropsOut, std::string& errorOut)
{
    dropsOut.clear();
    errorOut.clear();
    const std::time_t now = std::time(nullptr);
    {
        std::lock_guard<std::mutex> cacheLock(readCacheMutex_);
        if (bigDropsCachedAt_ != 0 && now - bigDropsCachedAt_ < kBigDropsTtlSeconds) {
            dropsOut = bigDropsCache_;
            return true;
        }
    }
    const auto parse = [&dropsOut](const std::vector<std::string>& lines) {
        for (const std::string& line : lines) {
            InventoryRepository::RecentDrop drop;
            if (parse_drop_line(line, drop)) {
                dropsOut.push_back(std::move(drop));
            }
        }
    };
    const auto keep = [&]() {
        std::lock_guard<std::mutex> cacheLock(readCacheMutex_);
        bigDropsCache_ = dropsOut;
        bigDropsCachedAt_ = now;
    };
    const auto explain = [&errorOut]() {
        if (errorOut.find("Unknown action") != std::string::npos) {
            errorOut = "This community host has not been updated for the drops feed yet.";
        }
    };
    std::vector<std::string> fastLines;
    switch (remote_read("bigdrops", std::string(), fastLines, errorOut)) {
    case 1:
        parse(fastLines);
        keep();
        return true;
    case 0:
        explain();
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
        if (!big_drops_host_locked(dropsOut, errorOut)) {
            return false;
        }
    } else {
        std::vector<std::string> lines;
        if (!remote_call("bigdrops", own_request_header(), lines, errorOut)) {
            explain();
            return false;
        }
        parse(lines);
    }
    keep();
    return true;
}

// The signed-in player's own match drops since `sinceEpoch` (the host's clock,
// which is also the clock match times are on), any value, newest first. For the
// after-match screen.
bool InventoryManager::my_drops_since(long long sinceEpoch, std::vector<InventoryRepository::RecentDrop>& dropsOut,
                                      std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    dropsOut.clear();
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->recent_drops(sinceEpoch, status_.steamId64, false, 50, dropsOut)) {
            errorOut = "Drops lookup failed: " + repository_->last_error();
            return false;
        }
        if (itemPriceLookup_) {
            for (InventoryRepository::RecentDrop& drop : dropsOut) {
                drop.priceCents = itemPriceLookup_(drop.item);
            }
        }
        return true;
    }
    std::ostringstream request;
    request << own_request_header() << "since=" << sinceEpoch << "\n";
    std::vector<std::string> lines;
    if (!remote_call("mydrops", request.str(), lines, errorOut)) {
        if (errorOut.find("Unknown action") != std::string::npos) {
            errorOut = "This community host has not been updated for match drops yet.";
        }
        return false;
    }
    for (const std::string& line : lines) {
        InventoryRepository::RecentDrop drop;
        if (parse_drop_line(line, drop)) {
            dropsOut.push_back(std::move(drop));
        }
    }
    return true;
}

}  // namespace cs
