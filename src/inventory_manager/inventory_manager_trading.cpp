// ---------------------------------------------------------------------------
// Trade offers, blocks, the Looking-for list and items marked not for trade.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

namespace {

bool parse_block_line(const std::string& line, BlockRow& block)
{
    const std::vector<std::string> parts = split_tabs(line);
    if (parts.size() < 3 || parts[0] != "BLOCK") {
        return false;
    }
    block.steamId = std::strtoull(parts[1].c_str(), nullptr, 10);
    block.persona = decode_field(parts[2]);
    block.createdAt = parts.size() > 3 ? static_cast<std::time_t>(std::strtoll(parts[3].c_str(), nullptr, 10)) : 0;
    return block.steamId != 0;
}

bool parse_want_line(const std::string& line, TradeWantRow& want)
{
    const std::vector<std::string> parts = split_tabs(line);
    if (parts.size() < 7 || parts[0] != "WANT") {
        return false;
    }
    want.wantId = std::strtoull(parts[1].c_str(), nullptr, 10);
    want.definitionId = std::strtoull(parts[2].c_str(), nullptr, 10);
    want.displayName = decode_field(parts[3]);
    want.wearMin = std::strtod(parts[4].c_str(), nullptr);
    want.wearMax = std::strtod(parts[5].c_str(), nullptr);
    want.statTrak = std::atoi(parts[6].c_str());
    want.createdAt = parts.size() > 7 ? static_cast<std::time_t>(std::strtoll(parts[7].c_str(), nullptr, 10)) : 0;
    return want.wantId != 0;
}

bool parse_definition_line(const std::string& line, DefinitionSearchRow& row)
{
    const std::vector<std::string> parts = split_tabs(line);
    if (parts.size() < 5 || parts[0] != "DEF") {
        return false;
    }
    row.definitionId = std::strtoull(parts[1].c_str(), nullptr, 10);
    row.displayName = decode_field(parts[2]);
    row.itemType = std::atoi(parts[3].c_str());
    row.rarity = std::atoi(parts[4].c_str());
    return row.definitionId != 0;
}

bool parse_match_line(const std::string& line, const char* tag, TradeWantMatchRow& match)
{
    const std::vector<std::string> parts = split_tabs(line);
    if (parts.size() < 7 || parts[0] != tag) {
        return false;
    }
    match.wantId = std::strtoull(parts[1].c_str(), nullptr, 10);
    match.ownerSteamId = std::strtoull(parts[2].c_str(), nullptr, 10);
    match.ownerPersona = decode_field(parts[3]);
    match.ownerLastSeenAt = static_cast<std::time_t>(std::strtoll(parts[4].c_str(), nullptr, 10));
    match.ownerPresence = std::atoi(parts[5].c_str());
    // Everything after the fixed prefix is the ITEM encoding.
    std::string itemLine = "ITEM";
    for (std::size_t index = 6; index < parts.size(); ++index) {
        itemLine += '\t';
        itemLine += parts[index];
    }
    return match.ownerSteamId != 0 && parse_item_line(itemLine, match.item);
}

// Comma-joined id list (tcreate give=/take= header values).
std::string join_id_list(const std::vector<long long>& ids)
{
    std::ostringstream out;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (i != 0) {
            out << ',';
        }
        out << ids[i];
    }
    return out.str();
}

}  // namespace

// Read-only snapshot of another player's main inventory for the trade page and
// the public profile page (works regardless of friendship status). noOffersOut,
// when given, receives the host ids of the items the target marked not for trade
// (trades overhaul) -- the composer leaves those out.
bool InventoryManager::load_partner_inventory(unsigned long long targetSteamId,
                                              std::vector<InventoryItem>& itemsOut,
                                              std::string& errorOut,
                                              std::vector<long long>* showcaseOut,
                                              std::vector<long long>* noOffersOut)
{
    itemsOut.clear();
    errorOut.clear();
    if (showcaseOut) {
        showcaseOut->clear();
    }
    if (noOffersOut) {
        noOffersOut->clear();
    }
    if (targetSteamId == 0) {
        errorOut = "Invalid trade partner.";
        return false;
    }
    const auto parse = [&](const std::vector<std::string>& lines) {
        parse_response_items(lines, itemsOut);
        if (noOffersOut) {
            // Trades overhaul: NF<TAB>dbItemId, one per item the partner marked
            // not for trade. Absent from an older host, which means none.
            for (const auto& line : lines) {
                if (line.rfind("NF\t", 0) == 0) {
                    const long long id = std::strtoll(line.c_str() + 3, nullptr, 10);
                    if (id > 0) {
                        noOffersOut->push_back(id);
                    }
                }
            }
        }
        if (showcaseOut) {
            // M39: SHOWCASE<TAB>position<TAB>dbItemId, in position order. Absent
            // from an older host, which is simply an empty showcase.
            for (const auto& line : lines) {
                if (line.rfind("SHOWCASE\t", 0) == 0) {
                    const std::vector<std::string> parts = split_tabs(line);
                    if (parts.size() >= 3) {
                        showcaseOut->push_back(std::strtoll(parts[2].c_str(), nullptr, 10));
                    }
                }
            }
        }
    };
    const std::string targetLine = "target=" + std::to_string(targetSteamId) + "\n";
    {
        std::vector<std::string> fastLines;
        switch (remote_read("pinv", targetLine, fastLines, errorOut)) {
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
        std::vector<DefaultEquip> ignoredEquips;
        if (!repository_->load_inventory(targetSteamId, itemsOut, ignoredEquips)) {
            errorOut = repository_->last_error();
            return false;
        }
        if (showcaseOut) {
            repository_->load_showcase(targetSteamId, *showcaseOut);
        }
        if (noOffersOut) {
            std::vector<unsigned long long> ids;
            if (repository_->list_no_offers(targetSteamId, ids)) {
                for (const unsigned long long id : ids) {
                    noOffersOut->push_back(static_cast<long long>(id));
                }
            }
        }
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("pinv", own_request_header() + targetLine, lines, errorOut)) {
        return false;
    }
    parse(lines);
    return true;
}

// Creates a pending trade offer: this player gives `giveDbItemIds` and requests
// `receiveDbItemIds` from the target.
bool InventoryManager::create_trade_offer(unsigned long long targetSteamId,
                                          const std::vector<long long>& giveDbItemIds,
                                          const std::vector<long long>& receiveDbItemIds,
                                          long long giveCents, long long receiveCents,
                                          std::string& errorOut, bool carriesUnits,
                                          const std::string& note, long long counterOfTradeId)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        std::vector<unsigned long long> give;
        std::vector<unsigned long long> take;
        for (const long long id : giveDbItemIds) {
            if (id > 0) give.push_back(static_cast<unsigned long long>(id));
        }
        for (const long long id : receiveDbItemIds) {
            if (id > 0) take.push_back(static_cast<unsigned long long>(id));
        }
        unsigned long long tradeId = 0;
        return repository_->create_trade(status_.steamId64, targetSteamId, give, take,
                                         giveCents, receiveCents, tradeId, errorOut, note,
                                         counterOfTradeId > 0 ? static_cast<unsigned long long>(counterOfTradeId) : 0);
    }
    // An offer WITH money goes to a different action, and that is the whole
    // compatibility story.
    //
    // A host built before this feature does not reject a line it has never
    // heard of -- line_value simply does not find "givecash", and the offer is
    // created for the items alone. The cash would vanish silently, and the
    // player who accepted it would be owed money nobody ever promised in a way
    // the database could see. So an offer carrying money asks for a verb that
    // only a host which UNDERSTANDS money answers: an old one replies "Unknown
    // action.", the player is told, and nothing is created.
    //
    // An items-only offer keeps using "tcreate", so nothing about trading
    // items changes for anybody.
    const bool carriesMoney = giveCents != 0 || receiveCents != 0;
    std::ostringstream request;
    request << own_request_header()
            << "target=" << targetSteamId << '\n'
            << "give=" << join_id_list(giveDbItemIds) << '\n'
            << "take=" << join_id_list(receiveDbItemIds) << '\n';
    if (carriesMoney) {
        request << "givecash=" << giveCents << '\n'
                << "takecash=" << receiveCents << '\n';
    }
    // The note rides on every verb (an old host ignores the line, which loses
    // nothing anybody was promised); a COUNTER is its own verb below, because
    // an old host that ignored "counter=" would create a plain offer and leave
    // the original open -- two offers over the same items.
    if (!note.empty()) {
        request << "note=" << encode_field(note) << '\n';
    }
    const bool counters = counterOfTradeId > 0;
    if (counters) {
        request << "counter=" << counterOfTradeId << '\n';
    }
    // The same story again for a STORAGE UNIT in the offer. A host built
    // before units travelled with their contents accepts "tcreate" for a unit
    // and then moves the unit's own row alone: the receiver gets an empty box
    // and the contents fall loose onto the sender's floor. So an offer with a
    // unit in it asks for a verb only a host that carries contents answers.
    // Newest verb wins when both apply -- a host that knows units knows money.
    const char* verb = counters ? "tcounter"
                                : (carriesUnits ? "tcreateunit" : (carriesMoney ? "tcreatecash" : "tcreate"));
    std::vector<std::string> lines;
    if (remote_call(verb, request.str(), lines, errorOut)) {
        return true;
    }

    // The host answered, and what it said was that it has never heard of the
    // verb. That is not a broken trade -- it is an out-of-date COMMUNITY HOST,
    // and "Unknown action." in a trade window is a sentence nobody can act on.
    //
    // Only rewritten for the money verb, and only for that one refusal: every
    // other message a host sends is its own reasoning about this particular
    // offer, and passing those through unedited is the rule everywhere else on
    // this path. This is the single case where the launcher knows something
    // about the message that the host could not have known.
    if (counters && errorOut.find("Unknown action") != std::string::npos) {
        errorOut = "This community host has not been updated for counter offers yet. "
                   "The host operator needs to update it; until then, decline and send a new offer.";
    } else if (carriesUnits && errorOut.find("Unknown action") != std::string::npos) {
        errorOut = "This community host has not been updated for storage units in trades yet. "
                   "The host operator needs to update it; until then, take the items out of the unit "
                   "and trade them on their own.";
    } else if (carriesMoney && errorOut.find("Unknown action") != std::string::npos) {
        errorOut = "This community host has not been updated for money in trades yet. "
                   "The host operator needs to update it; until then, trade the items on their own.";
    }
    return false;
}

// Atomically executes a pending trade this player received.
bool InventoryManager::accept_trade_offer(long long tradeId, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->accept_trade(static_cast<unsigned long long>(tradeId), status_.steamId64, errorOut);
    }
    std::ostringstream request;
    request << own_request_header() << "trade=" << tradeId << '\n';
    std::vector<std::string> lines;
    if (!remote_call("taccept", request.str(), lines, errorOut)) {
        return false;
    }
    // The trade changed this player's inventory server-side; the caller
    // reloads it right away, which refreshes the tracked version.
    return true;
}

// Cancels (sender) or declines (receiver) a pending trade.
bool InventoryManager::decline_trade_offer(long long tradeId, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->cancel_trade(static_cast<unsigned long long>(tradeId), status_.steamId64, errorOut);
    }
    std::ostringstream request;
    request << own_request_header() << "trade=" << tradeId << '\n';
    std::vector<std::string> lines;
    return remote_call("tcancel", request.str(), lines, errorOut);
}

// Pending offers + recent trade history for this player.
bool InventoryManager::list_trade_offers(std::vector<TradeRow>& tradesOut,
                                         std::vector<TradeItemRow>& itemsOut,
                                         std::string& errorOut)
{
    tradesOut.clear();
    itemsOut.clear();
    errorOut.clear();
    // M28: name the list we hold; the host answers "unchanged" when it is.
    std::string signature;
    {
        std::lock_guard<std::mutex> cacheLock(readCacheMutex_);
        signature = tradeListSignature_;
    }
    const std::string sigLine = signature.empty() ? std::string() : "sig=" + signature + "\n";
    const auto parse = [&](const std::vector<std::string>& lines) {
        std::lock_guard<std::mutex> cacheLock(readCacheMutex_);
        if (line_value(lines, "unchanged") == "1") {
            tradesOut = tradeListCache_.first;
            itemsOut = tradeListCache_.second;
            return;
        }
        for (const auto& line : lines) {
            if (line.rfind("TRADE\t", 0) == 0) {
                TradeRow trade;
                if (parse_trade_line(line, trade)) {
                    tradesOut.push_back(std::move(trade));
                }
            } else if (line.rfind("TITEM\t", 0) == 0 || line.rfind("TUNIT\t", 0) == 0) {
                TradeItemRow entry;
                if (parse_trade_item_line(line, entry)) {
                    itemsOut.push_back(std::move(entry));
                }
            }
        }
        tradeListSignature_ = line_value(lines, "sig");
        if (!tradeListSignature_.empty()) {
            tradeListCache_ = {tradesOut, itemsOut};
        }
    };
    std::vector<std::string> fastLines;
    switch (remote_read("tlist", sigLine, fastLines, errorOut)) {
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
    if (status_.backendMode == BackendMode::HostDatabase) {
        int flipped = 0;
        static_cast<void>(repository_->expire_due_trades(std::time(nullptr), flipped));
        if (!repository_->list_trades(status_.steamId64, tradesOut, itemsOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("tlist", own_request_header() + sigLine, lines, errorOut)) {
        return false;
    }
    parse(lines);
    return true;
}

// ---------------------------------------------------------------------------
// Trades overhaul (2026-09-14): blocks, who-may-offer, the Looking-for board,
// the not-for-trade list and the admin view. Every one of these is the same
// shape: act as the signed-in player, locally when this launcher IS the host,
// otherwise over the wire with a verb an older host answers "Unknown action."
// to -- which the bridge turns into "this host has not been updated".
// ---------------------------------------------------------------------------

bool InventoryManager::block_player(unsigned long long targetSteamId, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->block_player(status_.steamId64, targetSteamId, errorOut);
    }
    std::vector<std::string> lines;
    return remote_call("bset", own_request_header() + "target=" + std::to_string(targetSteamId) + "\n", lines, errorOut);
}

bool InventoryManager::unblock_player(unsigned long long targetSteamId, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->unblock_player(status_.steamId64, targetSteamId, errorOut);
    }
    std::vector<std::string> lines;
    return remote_call("bdel", own_request_header() + "target=" + std::to_string(targetSteamId) + "\n", lines, errorOut);
}

// The players you blocked.
bool InventoryManager::list_blocks(std::vector<BlockRow>& blocksOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    blocksOut.clear();
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->list_blocks(status_.steamId64, blocksOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("blist", own_request_header(), lines, errorOut)) {
        return false;
    }
    for (const auto& line : lines) {
        BlockRow block;
        if (line.rfind("BLOCK\t", 0) == 0 && parse_block_line(line, block)) {
            blocksOut.push_back(std::move(block));
        }
    }
    return true;
}

// offers_from: 0 anyone, 1 friends only, 2 nobody. reverseView: whether the
// Looking-for tab also lists who is looking for this player's items.
bool InventoryManager::get_trade_settings(int& offersFromOut, bool& reverseViewOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    offersFromOut = 0;
    reverseViewOut = false;
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->get_offers_from(status_.steamId64, offersFromOut) ||
            !repository_->get_wants_reverse_view(status_.steamId64, reverseViewOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("tsget", own_request_header(), lines, errorOut)) {
        return false;
    }
    offersFromOut = std::atoi(line_value(lines, "offers").c_str());
    reverseViewOut = line_value(lines, "reverse") == "1";
    return true;
}

bool InventoryManager::set_trade_settings(int offersFrom, bool reverseView, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->set_offers_from(status_.steamId64, offersFrom, errorOut) &&
               repository_->set_wants_reverse_view(status_.steamId64, reverseView, errorOut);
    }
    std::vector<std::string> lines;
    return remote_call("tsset",
                       own_request_header() + "offers=" + std::to_string(offersFrom) + "\nreverse=" +
                           (reverseView ? "1" : "0") + "\n",
                       lines, errorOut);
}

// Finds skins by name, for the wanted list.
bool InventoryManager::search_definitions(const std::string& query, std::vector<DefinitionSearchRow>& rowsOut,
                                          std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    rowsOut.clear();
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->search_definitions(query, rowsOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("dsearch", own_request_header() + "q=" + encode_field(query) + "\n", lines, errorOut)) {
        return false;
    }
    for (const auto& line : lines) {
        DefinitionSearchRow row;
        if (line.rfind("DEF\t", 0) == 0 && parse_definition_line(line, row)) {
            rowsOut.push_back(std::move(row));
        }
    }
    return true;
}

// Your wanted list.
bool InventoryManager::list_wants(std::vector<TradeWantRow>& wantsOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    wantsOut.clear();
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->list_wants(status_.steamId64, wantsOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("lflist", own_request_header(), lines, errorOut)) {
        return false;
    }
    for (const auto& line : lines) {
        TradeWantRow want;
        if (line.rfind("WANT\t", 0) == 0 && parse_want_line(line, want)) {
            wantsOut.push_back(std::move(want));
        }
    }
    return true;
}

bool InventoryManager::add_want(unsigned long long definitionId, double wearMin, double wearMax, int statTrak,
                                std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        unsigned long long wantId = 0;
        return repository_->add_want(status_.steamId64, definitionId, wearMin, wearMax, statTrak, wantId, errorOut);
    }
    std::ostringstream request;
    request << own_request_header() << "def=" << definitionId << '\n'
            << "wmin=" << wearMin << '\n' << "wmax=" << wearMax << '\n' << "st=" << statTrak << '\n';
    std::vector<std::string> lines;
    return remote_call("lfadd", request.str(), lines, errorOut);
}

bool InventoryManager::remove_want(unsigned long long wantId, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->remove_want(status_.steamId64, wantId, errorOut);
    }
    std::vector<std::string> lines;
    return remote_call("lfdel", own_request_header() + "want=" + std::to_string(wantId) + "\n", lines, errorOut);
}

// Which players have something on your wanted list.
bool InventoryManager::match_wants(std::vector<TradeWantMatchRow>& matchesOut,
                                   std::vector<TradeWantMatchRow>& wantedOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    matchesOut.clear();
    wantedOut.clear();
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->match_wants(status_.steamId64, matchesOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        bool reverse = false;
        if (repository_->get_wants_reverse_view(status_.steamId64, reverse) && reverse &&
            !repository_->match_wanted_from_me(status_.steamId64, wantedOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        for (TradeWantMatchRow& match : matchesOut) {
            match.ownerPresence = effective_presence_locked(match.ownerSteamId, match.ownerLastSeenAt);
        }
        for (TradeWantMatchRow& match : wantedOut) {
            match.ownerPresence = effective_presence_locked(match.ownerSteamId, match.ownerLastSeenAt);
        }
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("lfmatch", own_request_header(), lines, errorOut)) {
        return false;
    }
    for (const auto& line : lines) {
        TradeWantMatchRow match;
        if (line.rfind("MATCH\t", 0) == 0 && parse_match_line(line, "MATCH", match)) {
            matchesOut.push_back(std::move(match));
        } else if (line.rfind("WANTED\t", 0) == 0 && parse_match_line(line, "WANTED", match)) {
            wantedOut.push_back(std::move(match));
        }
    }
    return true;
}

// Which of your items take no trade offers.
bool InventoryManager::list_no_offers(std::vector<unsigned long long>& itemIdsOut, std::string& errorOut)
{
    itemIdsOut.clear();
    errorOut.clear();
    const auto parse = [&itemIdsOut](const std::vector<std::string>& lines) {
        for (const auto& line : lines) {
            if (line.rfind("NF\t", 0) == 0) {
                const unsigned long long itemId = std::strtoull(line.c_str() + 3, nullptr, 10);
                if (itemId != 0) {
                    itemIdsOut.push_back(itemId);
                }
            }
        }
    };
    std::vector<std::string> fastLines;
    switch (remote_read("nflist", std::string(), fastLines, errorOut)) {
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
    if (status_.backendMode == BackendMode::HostDatabase) {
        if (!repository_->list_no_offers(status_.steamId64, itemIdsOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("nflist", own_request_header(), lines, errorOut)) {
        return false;
    }
    parse(lines);
    return true;
}

bool InventoryManager::set_no_offers(const std::vector<unsigned long long>& itemIds, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        return repository_->set_no_offers(status_.steamId64, itemIds, errorOut);
    }
    std::vector<long long> ids;
    ids.reserve(itemIds.size());
    for (const unsigned long long id : itemIds) {
        ids.push_back(static_cast<long long>(id));
    }
    std::vector<std::string> lines;
    return remote_call("nfset", own_request_header() + "items=" + join_id_list(ids) + "\n", lines, errorOut);
}

// The periodic half of offer expiry: flips every pending offer past its
// expires_at to "expired". Hosting instance only; a remote client has no
// repository and returns at once. Logs only when something flipped.
void InventoryManager::sweep_expired_trades()
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (!ready() || status_.backendMode != BackendMode::HostDatabase || !repository_) {
        return;
    }
    int flipped = 0;
    if (!repository_->expire_due_trades(std::time(nullptr), flipped)) {
        log_warn("trade", "Expiry sweep failed: " + repository_->last_error());
        return;
    }
    if (flipped > 0) {
        log_info("trade", "Expiry sweep: " + std::to_string(flipped) + " offer(s) expired.");
    }
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::admin_list_trades(unsigned long long targetSteamId, std::vector<TradeRow>& tradesOut,
                                         std::vector<TradeItemRow>& itemsOut, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    tradesOut.clear();
    itemsOut.clear();
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        // The admin launcher IS the host; its own admin row is re-read by the
        // hosted handler, and here by the same repository call.
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) || !isAdmin ||
            !perms.moderateReports) {
            errorOut = "You do not have permission to view trades.";
            return false;
        }
        if (!repository_->list_trades_for_admin(targetSteamId, tradesOut, itemsOut)) {
            errorOut = repository_->last_error();
            return false;
        }
        return true;
    }
    std::vector<std::string> lines;
    if (!remote_call("atrades", own_request_header() + "target=" + std::to_string(targetSteamId) + "\n", lines,
                     errorOut)) {
        return false;
    }
    for (const auto& line : lines) {
        if (line.rfind("TRADE\t", 0) == 0) {
            TradeRow trade;
            if (parse_trade_line(line, trade)) {
                tradesOut.push_back(std::move(trade));
            }
        } else if (line.rfind("TITEM\t", 0) == 0 || line.rfind("TUNIT\t", 0) == 0) {
            TradeItemRow entry;
            if (parse_trade_item_line(line, entry)) {
                itemsOut.push_back(std::move(entry));
            }
        }
    }
    return true;
}

// NOT CONNECTED: this works, but the staff screens that called it are not in
// this release. Call it from a staff screen of your own.
bool InventoryManager::admin_cancel_trade(long long tradeId, std::string& errorOut)
{
    std::lock_guard<std::mutex> lock(backendMutex_);
    errorOut.clear();
    if (!ready()) {
        errorOut = "Community backend is not connected.";
        return false;
    }
    if (status_.backendMode == BackendMode::HostDatabase) {
        AdminPermissions perms;
        bool isAdmin = false;
        if (!repository_->get_listed_admin_permissions(status_.steamId64, perms, isAdmin) || !isAdmin ||
            !perms.moderateReports) {
            errorOut = "You do not have permission to cancel trades.";
            return false;
        }
        if (!repository_->cancel_trade_as_admin(static_cast<unsigned long long>(tradeId), errorOut)) {
            return false;
        }
        static_cast<void>(repository_->audit_admin_action(status_.steamId64, "trade_cancel", 0,
                                                          "trade=" + std::to_string(tradeId)));
        return true;
    }
    std::vector<std::string> lines;
    return remote_call("atcancel", own_request_header() + "trade=" + std::to_string(tradeId) + "\n", lines, errorOut);
}

}  // namespace cs
