// ---------------------------------------------------------------------------
// Changing an item a player owns: delete, stickers, charms, and who has held it.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

// Removes items, a few hundred at a time.
bool InventoryManager::delete_items(const std::vector<long long>& dbItemIds, const std::string& reason,
                                    int& deletedOut, std::string& errorOut)
{
    deletedOut = 0;
    errorOut.clear();
    if (dbItemIds.empty()) {
        errorOut = "nothing to delete";
        return false;
    }
    if (!status_.steamDetected || status_.steamId64 == 0) {
        errorOut = "no Steam account is signed in";
        return false;
    }

    std::lock_guard<std::mutex> lock(backendMutex_);
    if (!ready()) {
        errorOut = "the community host is not connected";
        return false;
    }

    if (status_.backendMode == BackendMode::HostDatabase) {
        int version = 0;
        if (!repository_->delete_items(status_.steamId64, dbItemIds, delete_history_reason(reason),
                                       deletedOut, version, errorOut)) {
            return false;
        }
        status_.inventoryVersion = version;
        return true;
    }

    // 18 Oct 2026: IN CHUNKS. The host refuses a delete naming more than
    // kMaxServiceItems (5,000) items -- "Too many items in request." -- and
    // a Clear of a 9,000-item inventory named them all in one. Each chunk is
    // its own host transaction (~100 ms per thousand, batched host-side
    // since M22). A storage unit in one chunk takes its contents with it
    // host-side, and the same contents named again in a later chunk are
    // "already gone", which the host skips rather than refuses. A chunk that
    // fails after earlier ones landed reports how far it got; the next sync
    // drops whatever the host did delete.
    constexpr std::size_t kDeleteChunk = 4000;
    for (std::size_t from = 0; from < dbItemIds.size(); from += kDeleteChunk) {
        const std::size_t to = std::min(dbItemIds.size(), from + kDeleteChunk);
        std::ostringstream request;
        request << own_request_header() << "reason=" << reason << '\n';
        for (std::size_t i = from; i < to; ++i) {
            request << "item=" << dbItemIds[i] << '\n';
        }
        std::vector<std::string> lines;
        std::string chunkError;
        if (!remote_call("delete", request.str(), lines, chunkError)) {
            errorOut = from == 0 ? chunkError
                                 : "Only " + std::to_string(deletedOut) + " of " + std::to_string(dbItemIds.size()) +
                                       " items were deleted before the host refused the rest: " + chunkError;
            return false;
        }
        deletedOut += std::atoi(line_value(lines, "deleted").c_str());
        const int version = std::atoi(line_value(lines, "version").c_str());
        if (version > 0) {
            status_.inventoryVersion = version;
        }
    }
    return true;
}

// STICKER STUDIO (21 Oct 2026): puts the player's own sticker items on one of
// their guns in ONE host transaction and uses the stickers up
// (InventoryRepository::craft_stickers).
bool InventoryManager::craft_stickers(long long weaponDbItemId,
                                      const std::vector<InventoryRepository::CraftSticker>& stickers,
                                      const std::vector<int>& scrapeSlots,
                                      InventoryRepository::CraftResult& resultOut,
                                      std::string& errorOut)
{
    resultOut = InventoryRepository::CraftResult{};
    errorOut.clear();
    if (weaponDbItemId <= 0 || (stickers.empty() && scrapeSlots.empty())) {
        errorOut = "nothing to craft";
        return false;
    }
    if (!status_.steamDetected || status_.steamId64 == 0) {
        errorOut = "no Steam account is signed in";
        return false;
    }

    std::lock_guard<std::mutex> lock(backendMutex_);
    if (!ready()) {
        errorOut = "the community host is not connected";
        return false;
    }

    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->craft_stickers(status_.steamId64, weaponDbItemId, stickers, scrapeSlots, resultOut, errorOut)) {
            return false;
        }
        status_.inventoryVersion = resultOut.inventoryVersion;
        return true;
    }

    std::ostringstream request;
    request << own_request_header() << "item=" << weaponDbItemId << '\n';
    for (const auto& sticker : stickers) {
        request << "sticker=" << sticker.slot << '|' << sticker.stickerItemId << '|' << sticker.kit << '|'
                << craft_placement_text(sticker.placement) << '\n';
    }
    for (int slot : scrapeSlots) {
        request << "scrape=" << slot << '\n';
    }
    std::vector<std::string> lines;
    if (!remote_call("craft", request.str(), lines, errorOut)) {
        // A host built before the studio answers a verb it does not know with
        // a sentence nobody can act on; say what it means.
        if (errorOut.find("Unknown action") != std::string::npos) {
            errorOut = "The community host is older than this launcher and cannot make crafts yet. "
                       "It needs updating first.";
        }
        return false;
    }
    resultOut.inventoryVersion = std::atoi(line_value(lines, "version").c_str());
    if (resultOut.inventoryVersion > 0) {
        status_.inventoryVersion = resultOut.inventoryVersion;
    }
    for (const auto& value : line_values(lines, "consumed")) {
        const long long id = std::strtoll(value.c_str(), nullptr, 10);
        if (id > 0) {
            resultOut.consumedItemIds.push_back(id);
        }
    }
    resultOut.stickerKits.assign(static_cast<std::size_t>(kGcStickerSlots), 0);
    resultOut.stickerWears.assign(static_cast<std::size_t>(kGcStickerSlots), 0.0F);
    resultOut.stickerPlacements.assign(static_cast<std::size_t>(kGcStickerSlots), StickerPlacement{});
    for (const auto& value : line_values(lines, "sticker")) {
        const std::vector<std::string> parts = split_pipes(value);
        if (parts.size() < 3) {
            continue;
        }
        const int slot = std::atoi(parts[0].c_str());
        if (slot < 0 || slot >= kGcStickerSlots) {
            continue;
        }
        const auto index = static_cast<std::size_t>(slot);
        resultOut.stickerKits[index] = std::atoi(parts[1].c_str());
        resultOut.stickerWears[index] = std::strtof(parts[2].c_str(), nullptr);
        if (parts.size() > 3 && !parts[3].empty()) {
            parse_sticker_placement_values(parts[3].c_str(), resultOut.stickerPlacements[index]);
        }
    }
    return true;
}

namespace {

// ---- charms and sticker slabs on guns (6 Dec 2026) ----------------------------

bool parse_charm_line(const std::string& value, WeaponCharm& out)
{
    const std::vector<std::string> parts = split_pipes(value);
    if (parts.size() < 4) {
        return false;
    }
    out.itemId = std::strtoll(parts[0].c_str(), nullptr, 10);
    out.charmId = std::atoi(parts[1].c_str());
    out.stickerKit = std::atoi(parts[2].c_str());
    out.placement = static_cast<std::uint32_t>(std::strtoul(parts[3].c_str(), nullptr, 10));
    out.pattern = parts.size() >= 5 ? std::atoi(parts[4].c_str()) : 0; // a CS2 charm's pattern (8 Dec 2026)
    return out.itemId > 0;
}

}  // namespace

// The charms on your guns.
bool InventoryManager::list_weapon_charms(std::vector<WeaponCharm>& out, std::string& errorOut)
{
    out.clear();
    errorOut.clear();
    if (!status_.steamDetected || status_.steamId64 == 0) {
        errorOut = "no Steam account is signed in";
        return false;
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (!ready()) {
        errorOut = "the community host is not connected";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->list_weapon_charms(status_.steamId64, out, errorOut);
    }
    std::vector<std::string> lines;
    if (!remote_call("charms", own_request_header(), lines, errorOut)) {
        if (errorOut.find("Unknown action") != std::string::npos) {
            errorOut = "The community host is older than this launcher and has no charms yet. It needs updating first.";
        }
        return false;
    }
    for (const auto& value : line_values(lines, "charm")) {
        WeaponCharm charm;
        if (parse_charm_line(value, charm) && weapon_charm_known(charm.charmId)) {
            out.push_back(charm);
        }
    }
    return true;
}

// The charms on these items, whoever owns them (11 Dec 2026), by their permanent
// item ids: the mark on an item card. Items without one are left out.
bool InventoryManager::list_item_charms(const std::vector<long long>& dbItemIds, std::vector<WeaponCharm>& out,
                                        std::string& errorOut)
{
    out.clear();
    errorOut.clear();
    if (dbItemIds.empty()) {
        return true;
    }
    if (!status_.steamDetected || status_.steamId64 == 0) {
        errorOut = "no Steam account is signed in";
        return false;
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (!ready()) {
        errorOut = "the community host is not connected";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->list_item_charms(dbItemIds, out, errorOut);
    }
    std::ostringstream body;
    body << own_request_header() << "items=";
    std::size_t sent = 0;
    for (const long long itemId : dbItemIds) {
        if (itemId <= 0) {
            continue;
        }
        if (sent >= InventoryRepository::kItemCharmsMost) {
            break;
        }
        body << (sent == 0 ? "" : ",") << itemId;
        ++sent;
    }
    body << '\n';
    if (sent == 0) {
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("charmsof", body.str(), lines, errorOut)) {
        if (errorOut.find("Unknown action") != std::string::npos) {
            errorOut = "The community host is older than this launcher and cannot say which items carry a charm yet.";
        }
        return false;
    }
    for (const auto& value : line_values(lines, "charm")) {
        WeaponCharm charm;
        if (parse_charm_line(value, charm) && weapon_charm_known(charm.charmId)) {
            out.push_back(charm);
        }
    }
    return true;
}

// Puts a charm on a gun.
bool InventoryManager::apply_weapon_charm(const InventoryRepository::CharmApply& request,
                                          InventoryRepository::CharmApplyResult& resultOut, std::string& errorOut)
{
    resultOut = InventoryRepository::CharmApplyResult{};
    errorOut.clear();
    if (request.weaponItemId <= 0) {
        errorOut = "no gun was named";
        return false;
    }
    if (!status_.steamDetected || status_.steamId64 == 0) {
        errorOut = "no Steam account is signed in";
        return false;
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (!ready()) {
        errorOut = "the community host is not connected";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        InventoryRepository::CharmApply priced = request;
        priced.priceCents = host_charm_price(request);
        if (priced.priceCents > 0 && request.expectedCents >= 0 && priced.priceCents > request.expectedCents) {
            errorOut = "The market price for that pattern went up since you looked. Check the new price and press again.";
            return false;
        }
        if (!repository_->apply_weapon_charm(status_.steamId64, priced, resultOut, errorOut)) {
            return false;
        }
        if (resultOut.inventoryVersion > 0) {
            status_.inventoryVersion = resultOut.inventoryVersion;
        }
        return true;
    }
    std::ostringstream body;
    body << own_request_header() << "item=" << request.weaponItemId << '\n'
         << "charm=" << request.charmId << '\n'
         << "sticker_item=" << request.stickerItemId << '\n'
         << "sticker_kit=" << request.stickerKit << '\n'
         << "placement=" << request.placement << '\n'
         << "key=" << request.requestKey << '\n'
         << "pattern=" << request.pattern << '\n'
         << "expected=" << request.expectedCents << '\n';
    std::vector<std::string> lines;
    if (!remote_call("charm", body.str(), lines, errorOut)) {
        if (errorOut.find("Unknown action") != std::string::npos) {
            errorOut = "The community host is older than this launcher and has no charms yet. It needs updating first.";
        }
        return false;
    }
    resultOut.inventoryVersion = std::atoi(line_value(lines, "version").c_str());
    if (resultOut.inventoryVersion > 0) {
        status_.inventoryVersion = resultOut.inventoryVersion;
    }
    parse_charm_line(line_value(lines, "charm"), resultOut.charm);
    resultOut.consumedItemId = std::strtoll(line_value(lines, "consumed").c_str(), nullptr, 10);
    const std::string balance = line_value(lines, "balanceCents");
    if (!balance.empty()) {
        resultOut.walletAfterCents = std::strtoll(balance.c_str(), nullptr, 10);
        resultOut.chargedCents = std::strtoll(line_value(lines, "chargedCents").c_str(), nullptr, 10);
    }
    resultOut.alreadyApplied = line_value(lines, "already") == "1";
    return true;
}

// What it costs to put a charm on.
bool InventoryManager::quote_charm_price(int charmId, int pattern, CharmQuote& out, std::string& errorOut)
{
    out = CharmQuote{};
    errorOut.clear();
    if (!weapon_charm_has_pattern(charmId)) {
        errorOut = "That charm has no pattern to price.";
        return false;
    }
    pattern = clamp_charm_pattern(pattern);
    if (!status_.steamDetected || status_.steamId64 == 0) {
        errorOut = "no Steam account is signed in";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(backendMutex_);
        if (!ready()) {
            errorOut = "the community host is not connected";
            return false;
        }
        if (status_.backendMode != BackendMode::HostDatabase) {
            std::ostringstream body;
            body << own_request_header() << "charm=" << charmId << '\n' << "pattern=" << pattern << '\n';
            std::vector<std::string> lines;
            if (!remote_call("charmprice", body.str(), lines, errorOut)) {
                if (errorOut.find("Unknown action") != std::string::npos) {
                    errorOut = "The community host is older than this launcher and cannot price charm patterns yet. It needs updating first.";
                }
                return false;
            }
            out.cents = std::strtoll(line_value(lines, "priceCents").c_str(), nullptr, 10);
            out.fromMarket = line_value(lines, "market") == "1";
            out.low = std::atoi(line_value(lines, "low").c_str());
            out.high = std::atoi(line_value(lines, "high").c_str());
            out.listings = std::atoi(line_value(lines, "listings").c_str());
            return out.cents > 0;
        }
    }
    // the host's own database: the price worked out here, as the host would
    const CharmPatternPrice price = CharmPatternPricing::instance().price(charmId, pattern);
    out.cents = price.cents;
    out.fromMarket = price.fromMarket;
    out.low = price.low;
    out.high = price.high;
    out.listings = price.listings;
    return out.cents > 0;
}

// --- market prices from the host (20 Dec 2026) ---------------------------
//
// Only the host asks CSFloat (it alone holds the key). A launcher sends the
// price keys of what it shows and gets back, per key, the host's market price,
// "none" (the sheet is the price) or "not yet". The host itself answers from
// its own list without a round trip.
int InventoryManager::fetch_market_prices(const std::vector<std::string>& keys,
                                          std::vector<InventoryPriceCache::KeyAnswer>& out)
{
    out.clear();
    if (keys.empty()) {
        return 1;
    }
    std::ostringstream body;
    {
        std::lock_guard<std::mutex> lock(backendMutex_);
        if (status_.backendMode == BackendMode::HostDatabase) {
            out = HostMarketPrices::instance().answer(keys);
            return 1;
        }
        if (!ready() || !status_.steamDetected || status_.steamId64 == 0) {
            return 0;
        }
        body << own_request_header();
    }
    for (const std::string& key : keys) {
        if (key.find_first_of("\r\n") == std::string::npos) {
            body << "key=" << key << '\n';
        }
    }
    std::vector<std::string> lines;
    std::string error;
    {
        std::lock_guard<std::mutex> lock(backendMutex_);
        if (!remote_call("prices", body.str(), lines, error)) {
            return error.find("Unknown action") != std::string::npos ? -1 : 0;
        }
    }
    for (const std::string& line : lines) {
        if (line.rfind("price=", 0) != 0) {
            continue;
        }
        // price=<state>\t<cents>\t<key>
        const std::size_t tab1 = line.find('\t');
        const std::size_t tab2 = tab1 == std::string::npos ? std::string::npos : line.find('\t', tab1 + 1);
        if (tab1 != 7 || tab2 == std::string::npos) {
            continue;
        }
        InventoryPriceCache::KeyAnswer answer;
        answer.state = line[6];
        answer.cents = std::strtoll(line.c_str() + tab1 + 1, nullptr, 10);
        answer.key = line.substr(tab2 + 1);
        out.push_back(std::move(answer));
    }
    return 1;
}

// --- profile bios ---------------------------------------------------------

// Who has held one item (host item id): its present holder and every hand it
// passed through, newest first. As public as the item itself: anyone who can see
// it on a profile or in a trade may ask.
bool InventoryManager::load_item_ownership(unsigned long long dbItemId, InventoryRepository::ItemOwnership& out,
                                           std::string& errorOut)
{
    out = InventoryRepository::ItemOwnership{};
    errorOut.clear();
    if (dbItemId == 0) {
        errorOut = "That item has no host record.";
        return false;
    }
    const auto parse = [&out](const std::vector<std::string>& lines) {
        // owner=<steamId>\t<deleted>\t<name>, then one H line per history row,
        // newest first: H\thistoryId\tpreviousOwner\tnewOwner\tchangedAt\treason\tname
        const std::vector<std::string> ownerParts = split_tabs(line_value(lines, "owner"));
        if (ownerParts.size() >= 3) {
            out.currentOwner = std::strtoull(ownerParts[0].c_str(), nullptr, 10);
            out.deleted = ownerParts[1] == "1";
            out.currentOwnerName = decode_field(ownerParts[2]);
        }
        for (const std::string& line : lines) {
            if (line.rfind("H\t", 0) != 0) {
                continue;
            }
            const std::vector<std::string> parts = split_tabs(line);
            if (parts.size() < 7) {
                continue;
            }
            InventoryRepository::OwnershipRecord record;
            record.historyId = std::strtoull(parts[1].c_str(), nullptr, 10);
            record.previousOwner = std::strtoull(parts[2].c_str(), nullptr, 10);
            record.newOwner = std::strtoull(parts[3].c_str(), nullptr, 10);
            record.changedAt = static_cast<std::time_t>(std::strtoll(parts[4].c_str(), nullptr, 10));
            record.reason = decode_field(parts[5]);
            record.newOwnerName = decode_field(parts[6]);
            out.history.push_back(std::move(record));
        }
    };
    const std::string itemLine = "item=" + std::to_string(dbItemId) + "\n";
    {
        std::vector<std::string> fastLines;
        switch (remote_read("ihist", itemLine, fastLines, errorOut)) {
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
        if (!repository_->load_item_ownership(dbItemId, out)) {
            errorOut = repository_->last_error().empty() ? "That item is not on the host."
                                                         : repository_->last_error();
            return false;
        }
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("ihist", own_request_header() + itemLine, lines, errorOut)) {
        return false;
    }
    parse(lines);
    return true;
}

}  // namespace cs
