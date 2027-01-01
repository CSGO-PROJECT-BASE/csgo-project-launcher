#pragma once

// ---------------------------------------------------------------------------
// File-local helpers (line formats, limits, small checks) shared by inventory_manager.cpp and the files in
// src/inventory_manager. Not for anyone else to include.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "csgo_project/inventory_manager.hpp"
#include "csgo_project/secret_compare.hpp"
#include "csgo_project/host_runtime.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/discord_link_tickets.hpp"
#include "csgo_project/identity_tickets.hpp"
#include "csgo_project/sha256.hpp"
#include "csgo_project/shop_tools.hpp"

#include "csgo_project/launcher_log.hpp"
#include "csgo_project/missions.hpp"
#include "csgo_project/player_socials.hpp"

#include "csgo_project/coordinator_api_client.hpp"
#include "csgo_project/coordinator_settings.hpp"
#include "csgo_project/elo_calculator.hpp"
#include "csgo_project/inventory_grants.hpp"
#include "csgo_project/inventory_pricing.hpp"
#include "csgo_project/charm_pattern_pricing.hpp"
#include "csgo_project/host_market_prices.hpp"
#include "csgo_project/host_shop_prices.hpp"
#include "csgo_project/item_limits.hpp"
#include "csgo_project/quick_sell.hpp"
#include "csgo_project/auction_config.hpp"
#include "csgo_project/mint_service.hpp"
#include "csgo_project/season.hpp"
#include "csgo_project/season_rewards.hpp"

#include "item_catalog.hpp"
#include "csgo_project/gc_item_mapping.hpp"
#include "csgo_project/text_encoding.hpp"
#include "csgo_project/team_logo.hpp"

// The GC's voucher signer, from the mint library the admin build links (see
// mint_service.cpp for the same guard and why it is a value test).
#ifndef CS_HAVE_GC_MINT
#define CS_HAVE_GC_MINT 0
#endif
#if CS_HAVE_GC_MINT
#include "voucher.h"
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <ctime>
#include <exception>
#include <fstream>
#include <atomic>
#include <map>
#include <memory>
#include <random>
#include <sstream>
#include <set>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace cs {
namespace inventory_manager_detail {

// The inventory limit's two small helpers (6 Dec 2026); the rest is at the
// end of this file.

// Keys never count towards the limit (the owner's rule). The same two tests
// the auction house uses: the key type, or a name ending " Key".
inline bool counts_towards_item_limit(const InventoryItem& item)
{
    const std::string& name = item.itemName;
    const bool namedKey = name.size() >= 4 && name.compare(name.size() - 4, 4, " Key") == 0;
    return item.itemType != InventoryItemType::Key && !namedKey;
}

inline std::string with_commas(long long value)
{
    std::string digits = std::to_string(value < 0 ? -value : value);
    for (int at = static_cast<int>(digits.size()) - 3; at > 0; at -= 3) {
        digits.insert(static_cast<std::size_t>(at), ",");
    }
    return value < 0 ? "-" + digits : digits;
}

// ---------------------------------------------------------------------------
// Wire protocol helpers (plain text, tab-separated — mirrors the launcher's
// TSV persistence so values round-trip byte-exact).
//
// Request bodies:   key=value lines, then optional ITEM lines (save).
// Response bodies:  "ok=1" / "ok=0" + "error=...", then payload lines.
// ITEM line fields: ITEM, localId, name, acquiredAt, float, rarity,
//                   collection, paintSeed, souvenir, tournamentEventId,
//                   stickerKits (comma list), paintKit, dbItemId,
//                   statTrakCount, nameTag, tradeLockUntil, itemType,
//                   equippedState, casketId, stickerWears (comma list),
//                   clientUid, origin, gcItemId, locked,
//                   stickerPlacements ("slot:across:up:rotate:size;..." --
//                   trailing, 20 Oct 2026, so an older peer ignores it)
// ---------------------------------------------------------------------------

inline std::string encode_field(std::string value)
{
    if (value.empty()) {
        return "<empty>";
    }
    std::replace(value.begin(), value.end(), '\t', ' ');
    std::replace(value.begin(), value.end(), '\n', ' ');
    std::replace(value.begin(), value.end(), '\r', ' ');
    return value;
}

inline std::string decode_field(const std::string& value)
{
    return value == "<empty>" ? std::string() : value;
}

// ---------------------------------------------------------------------------
// A field that is allowed to contain NEWLINES.
//
// The protocol above is line-based: every value lives on a `key=value` line,
// and encode_field flattens tabs and newlines to spaces precisely so a value
// can never invent a line and desynchronise the parser. That is the right rule
// for every field it guards -- and it is why a profile bio typed over three
// lines arrived as one.
//
// So a bio is escaped rather than flattened: backslash first, then newline, so
// the two cannot be confused on the way back. What crosses the wire is still a
// single physical line and the parser is untouched; only this pair of
// functions knows the value has structure.
//
// NOT the default for every field. A value that has no business containing a
// newline should keep having its newlines removed, because that is a
// correctness guard rather than a formatting one.
// ---------------------------------------------------------------------------

inline std::string encode_multiline_field(const std::string& value)
{
    std::string escaped;
    escaped.reserve(value.size());
    for (const char c : value) {
        if (c == '\\') {
            escaped += "\\\\";
        } else if (c == '\n') {
            escaped += "\\n";
        } else {
            escaped.push_back(c);
        }
    }
    // Through encode_field as well, for the empty sentinel and to sweep up
    // tabs and carriage returns -- there are no raw newlines left for it to
    // flatten by the time it runs.
    return encode_field(std::move(escaped));
}

// Reads a text with line ends that were sent as one line.
inline std::string decode_multiline_field(const std::string& value)
{
    const std::string raw = decode_field(value);
    std::string out;
    out.reserve(raw.size());
    for (std::size_t index = 0; index < raw.size(); ++index) {
        if (raw[index] == '\\' && index + 1 < raw.size()) {
            if (raw[index + 1] == 'n') {
                out.push_back('\n');
                ++index;
                continue;
            }
            if (raw[index + 1] == '\\') {
                out.push_back('\\');
                ++index;
                continue;
            }
        }
        // A lone backslash is kept as itself. An older host, or a hand-made
        // request, can produce one, and dropping it would silently edit
        // somebody's text.
        out.push_back(raw[index]);
    }
    return out;
}

// The ownership_history reason a `delete` is recorded under, from the one
// word the caller sends. Two are a player's own act on the launcher (M19);
// the rest are the game telling us it destroyed the item itself (M21,
// ClientGC::ReportConsumed): a sticker applied, a stock-weapon clone scraped
// clean, a name tag used or a name removed, an in-game delete, a spray
// unsealed. Anything unrecognised is a delete -- the row goes either way,
// and the reason column is for reading afterwards, not for gating.
inline std::string delete_history_reason(const std::string& why)
{
    if (why == "clear") return "player_clear";
    if (why == "clear_under") return "player_clear_under";  // Clear items under an amount
    if (why == "sticker") return "consumed_sticker";
    if (why == "scrape") return "consumed_scrape";
    if (why == "nametag") return "consumed_nametag";
    if (why == "remove_name") return "consumed_remove_name";
    if (why == "spray") return "consumed_spray";
    if (why == "delete_ingame") return "player_delete_ingame";
    return "player_delete";
}

inline std::vector<std::string> split_tabs(const std::string& line)
{
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t tab = line.find('\t', start);
        if (tab == std::string::npos) {
            parts.push_back(line.substr(start));
            break;
        }
        parts.push_back(line.substr(start, tab - start));
        start = tab + 1;
    }
    return parts;
}

// Splits text into lines.
inline std::vector<std::string> split_lines(const std::string& text)
{
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string line = text.substr(start, end - start);
        while (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (!line.empty()) {
            lines.push_back(std::move(line));
        }
        start = end + 1;
    }
    return lines;
}

// key=value lookup across header lines; empty when absent.
inline std::string line_value(const std::vector<std::string>& lines, const std::string& key)
{
    const std::string prefix = key + "=";
    for (const auto& line : lines) {
        if (line.rfind(prefix, 0) == 0) {
            return line.substr(prefix.size());
        }
    }
    return {};
}

inline std::string join_kits(const std::vector<int>& kits)
{
    std::ostringstream out;
    for (std::size_t i = 0; i < kits.size(); ++i) {
        if (i != 0) {
            out << ',';
        }
        out << kits[i];
    }
    return out.str();
}

inline std::vector<int> parse_kits(const std::string& text)
{
    std::vector<int> kits;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find(',', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        kits.push_back(std::atoi(text.substr(start, end - start).c_str()));
        start = end + 1;
    }
    return kits;
}

inline std::string join_wears(const std::vector<float>& wears)
{
    std::ostringstream out;
    for (std::size_t i = 0; i < wears.size(); ++i) {
        if (i != 0) {
            out << ',';
        }
        char text[32];
        std::snprintf(text, sizeof(text), "%.6f", wears[i]);
        out << text;
    }
    return out.str();
}

inline std::vector<float> parse_wears(const std::string& text)
{
    std::vector<float> wears;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find(',', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        wears.push_back(std::strtof(text.substr(start, end - start).c_str(), nullptr));
        start = end + 1;
    }
    return wears;
}

// Equip-state encoding: "class:slot,class:slot" (matches the TSV encoding).
inline std::string join_equips(const std::vector<EquippedSlot>& slots)
{
    std::ostringstream out;
    for (std::size_t i = 0; i < slots.size(); ++i) {
        if (i != 0) {
            out << ',';
        }
        out << slots[i].classId << ':' << slots[i].slotId;
    }
    return out.str();
}

// Reads which places an item is equipped in.
inline std::vector<EquippedSlot> parse_equips(const std::string& text)
{
    std::vector<EquippedSlot> slots;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find(',', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        const std::string pair = text.substr(start, end - start);
        const std::size_t colon = pair.find(':');
        if (colon != std::string::npos) {
            EquippedSlot slot;
            slot.classId = std::atoi(pair.substr(0, colon).c_str());
            slot.slotId = std::atoi(pair.substr(colon + 1).c_str());
            slots.push_back(slot);
        }
        start = end + 1;
    }
    return slots;
}

// Writes one item as a line for the launcher.
inline void append_item_line(std::ostringstream& out, const InventoryItem& item)
{
    char floatText[32];
    std::snprintf(floatText, sizeof(floatText), "%.6f", item.floatValue);
    out << "ITEM\t" << item.itemId
        << '\t' << encode_field(item.itemName)
        << '\t' << static_cast<long long>(item.acquiredAt)
        << '\t' << floatText
        << '\t' << static_cast<int>(item.rarity)
        << '\t' << encode_field(item.collectionName)
        << '\t' << item.paintSeed
        << '\t' << (item.souvenir ? 1 : 0)
        << '\t' << item.tournamentEventId
        << '\t' << encode_field(join_kits(item.stickerKits))
        << '\t' << item.paintKit
        << '\t' << item.dbItemId
        << '\t' << item.statTrakCount
        << '\t' << encode_field(item.nameTag)
        << '\t' << static_cast<long long>(item.tradeLockUntil)
        << '\t' << static_cast<int>(item.itemType)
        << '\t' << encode_field(join_equips(item.equippedState))
        << '\t' << item.casketId
        << '\t' << encode_field(join_wears(item.stickerWears))
        << '\t' << encode_field(item.clientUid)
        << '\t' << item.origin
        << '\t' << item.gcItemId
        // M23: the padlock, trailing so an older peer ignores it.
        << '\t' << (item.locked ? 1 : 0);
    // Where each sticker was placed (csgo_gc free sticker placement);
    // trailing too. An older host drops it, and the launcher's next adopt
    // from that host comes back without placements -- which the launcher
    // notices as a change and saves again, so run matching builds.
    // Left off when the launcher does not know them (an item from a state
    // file of a launcher before placements): the host then keeps the
    // placements and the added-slot stickers it holds for the item.
    if (item.stickerPlacementsKnown) {
        out << '\t' << encode_field(join_sticker_placements(item.stickerPlacements));
    }
    out << '\n';
}

// FRIEND line: one friends-tab relationship row.
inline bool parse_item_line(const std::string& line, InventoryItem& item);  // defined below

inline bool parse_friend_line(const std::string& line, FriendLinkRow& link)
{
    const std::vector<std::string> parts = split_tabs(line);
    if (parts.size() < 6 || parts[0] != "FRIEND") {
        return false;
    }
    link.steamId = std::strtoull(parts[1].c_str(), nullptr, 10);
    link.persona = decode_field(parts[2]);
    link.state = std::atoi(parts[3].c_str());
    link.addedAt = static_cast<std::time_t>(std::strtoll(parts[4].c_str(), nullptr, 10));
    link.lastSeenAt = static_cast<std::time_t>(std::strtoll(parts[5].c_str(), nullptr, 10));
    link.presence = parts.size() > 6 ? std::atoi(parts[6].c_str()) : -1;
    return link.steamId != 0;
}

// TRADE line: one trade offer header row.
inline void append_trade_line(std::ostringstream& out, const TradeRow& trade)
{
    out << "TRADE\t" << trade.tradeId
        << '\t' << trade.senderSteamId
        << '\t' << trade.receiverSteamId
        << '\t' << encode_field(trade.senderPersona)
        << '\t' << encode_field(trade.receiverPersona)
        << '\t' << trade.status
        << '\t' << static_cast<long long>(trade.createdAt)
        << '\t' << static_cast<long long>(trade.resolvedAt)
        // Money, APPENDED. A launcher built before this existed reads eight
        // fields and stops, which is exactly right for it: it will show the
        // items and know nothing of the cash. Inserting these anywhere but the
        // end would have made it read a persona as a status.
        << '\t' << trade.senderCents
        << '\t' << trade.receiverCents
        // Why a trade cancelled itself, APPENDED for the same reason. Empty
        // for every trade a person resolved; an older launcher never reads
        // this far and shows a plain "Cancelled", which is still true.
        << '\t' << encode_field(trade.cancelReason)
        // Trades overhaul (2026-09-14), APPENDED again: when the offer
        // expires (0 = never, on a host without the column), the sender's
        // note, and the offer this one countered (0 = none). An older
        // launcher stops before these and shows an offer with no countdown.
        << '\t' << static_cast<long long>(trade.expiresAt)
        << '\t' << encode_field(trade.note)
        << '\t' << trade.counterOfTradeId
        << '\n';
}

// Reads one trade from such a line.
inline bool parse_trade_line(const std::string& line, TradeRow& trade)
{
    const std::vector<std::string> parts = split_tabs(line);
    if (parts.size() < 8 || parts[0] != "TRADE") {
        return false;
    }
    trade.tradeId = std::strtoull(parts[1].c_str(), nullptr, 10);
    trade.senderSteamId = std::strtoull(parts[2].c_str(), nullptr, 10);
    trade.receiverSteamId = std::strtoull(parts[3].c_str(), nullptr, 10);
    trade.senderPersona = decode_field(parts[4]);
    trade.receiverPersona = decode_field(parts[5]);
    trade.status = std::atoi(parts[6].c_str());
    trade.createdAt = static_cast<std::time_t>(std::strtoll(parts[7].c_str(), nullptr, 10));
    trade.resolvedAt = parts.size() > 8 ? static_cast<std::time_t>(std::strtoll(parts[8].c_str(), nullptr, 10)) : 0;
    // Absent on an older host, and absent means zero -- which is the truth
    // about every trade such a host has ever recorded.
    trade.senderCents = parts.size() > 9 ? std::strtoll(parts[9].c_str(), nullptr, 10) : 0;
    trade.receiverCents = parts.size() > 10 ? std::strtoll(parts[10].c_str(), nullptr, 10) : 0;
    trade.cancelReason = parts.size() > 11 ? decode_field(parts[11]) : std::string();
    trade.expiresAt = parts.size() > 12 ? static_cast<std::time_t>(std::strtoll(parts[12].c_str(), nullptr, 10)) : 0;
    trade.note = parts.size() > 13 ? decode_field(parts[13]) : std::string();
    trade.counterOfTradeId = parts.size() > 14 ? std::strtoull(parts[14].c_str(), nullptr, 10) : 0;
    return trade.tradeId != 0;
}

// TITEM line: one item attached to a trade offer. The trailing fields reuse
// the ITEM encoding so the same parser handles both.
inline void append_trade_item_line(std::ostringstream& out, const TradeItemRow& entry)
{
    std::ostringstream itemLine;
    append_item_line(itemLine, entry.item);
    std::string encoded = itemLine.str();  // "ITEM\t...\n"
    encoded.erase(0, 5);                   // strip "ITEM\t"
    if (!encoded.empty() && encoded.back() == '\n') {
        encoded.pop_back();
    }
    // A CARRIED item -- one inside a storage unit that is in the trade -- goes
    // out as its own line type, TUNIT, with the unit's item id in front. NOT
    // as a field appended to TITEM: the tail of a TITEM line is the ITEM
    // encoding, whose own field count varies, so anything appended there
    // would be read as an item field by a launcher that predates it. A line
    // type an older launcher has never heard of is simply skipped by its
    // list loop, which is the compatibility the appended-field rule is for.
    if (entry.insideUnitItemId != 0) {
        out << "TUNIT\t" << entry.insideUnitItemId
            << '\t' << entry.tradeId
            << '\t' << entry.originalOwner
            << '\t' << entry.newOwner
            << '\t' << encoded
            << '\n';
        return;
    }
    out << "TITEM\t" << entry.tradeId
        << '\t' << entry.originalOwner
        << '\t' << entry.newOwner
        << '\t' << encoded
        << '\n';
}

// Reads one item of a trade.
inline bool parse_trade_item_line(const std::string& line, TradeItemRow& entry)
{
    const std::vector<std::string> parts = split_tabs(line);
    if (parts.size() < 5 || (parts[0] != "TITEM" && parts[0] != "TUNIT")) {
        return false;
    }
    std::size_t next = 1;
    entry.insideUnitItemId = 0;
    if (parts[0] == "TUNIT") {
        if (parts.size() < 6) {
            return false;
        }
        entry.insideUnitItemId = std::strtoull(parts[next++].c_str(), nullptr, 10);
        if (entry.insideUnitItemId == 0) {
            return false;
        }
    }
    entry.tradeId = std::strtoull(parts[next++].c_str(), nullptr, 10);
    entry.originalOwner = std::strtoull(parts[next++].c_str(), nullptr, 10);
    entry.newOwner = std::strtoull(parts[next++].c_str(), nullptr, 10);
    std::string itemLine = "ITEM";
    for (std::size_t i = next; i < parts.size(); ++i) {
        itemLine += '\t';
        itemLine += parts[i];
    }
    return entry.tradeId != 0 && parse_item_line(itemLine, entry.item);
}

// Reads one item from such a line.
inline bool parse_item_line(const std::string& line, InventoryItem& item)
{
    const std::vector<std::string> parts = split_tabs(line);
    if (parts.size() < 17 || parts[0] != "ITEM") {
        return false;
    }
    item.itemId = std::atoi(parts[1].c_str());
    item.itemName = decode_field(parts[2]);
    // Mojibake heal (2026-09-13): a host that has not run the definition
    // repair yet still serves "Negev | MjÃ¶lnir"; decode it here so the
    // launcher lists, prices, images and writes the item under the name it
    // spells. A correctly encoded name is never changed (text_encoding.hpp).
    heal_utf8_mojibake(item.itemName);
    item.acquiredAt = static_cast<std::time_t>(std::strtoll(parts[3].c_str(), nullptr, 10));
    item.floatValue = static_cast<float>(std::strtod(parts[4].c_str(), nullptr));
    item.rarity = static_cast<RarityTier>(std::atoi(parts[5].c_str()));
    item.collectionName = decode_field(parts[6]);
    item.paintSeed = std::atoi(parts[7].c_str());
    item.souvenir = std::atoi(parts[8].c_str()) != 0;
    item.tournamentEventId = std::atoi(parts[9].c_str());
    item.stickerKits = parse_kits(decode_field(parts[10]));
    item.paintKit = std::atoi(parts[11].c_str());
    item.dbItemId = std::strtoll(parts[12].c_str(), nullptr, 10);
    item.statTrakCount = std::atoi(parts[13].c_str());
    item.nameTag = decode_field(parts[14]);
    item.tradeLockUntil = static_cast<std::time_t>(std::strtoll(parts[15].c_str(), nullptr, 10));
    item.itemType = static_cast<InventoryItemType>(std::atoi(parts[16].c_str()));
    if (parts.size() > 17) {
        item.equippedState = parse_equips(decode_field(parts[17]));
    }
    if (parts.size() > 18) {
        item.casketId = std::strtoll(parts[18].c_str(), nullptr, 10);
    }
    if (parts.size() > 19) {
        item.stickerWears = parse_wears(decode_field(parts[19]));
    }
    if (parts.size() > 20) {
        item.clientUid = decode_field(parts[20]);
    }
    // Trailing field: peers running an older build omit it, which reads back as
    // 0 = unknown origin rather than a wrong one.
    if (parts.size() > 21) {
        item.origin = std::atoi(parts[21].c_str());
    }
    // Trailing field (C2): the csgo_gc file key; absent from older peers -> 0.
    if (parts.size() > 22) {
        item.gcItemId = std::strtoull(parts[22].c_str(), nullptr, 10);
    }
    // Trailing field (M23): the padlock. Absent from older peers -> unlocked
    // here, which is why the host only APPLIES locks from a save that says
    // `locks=1` (see the save action) -- an absence is not an unlock.
    if (parts.size() > 23) {
        item.locked = std::atoi(parts[23].c_str()) != 0;
    }
    // Trailing field: the sticker placements. Absent from an older peer: not
    // "nothing placed" but "does not know" -- the receiving side keeps what it
    // already holds for the item (stickerPlacementsKnown).
    item.stickerPlacementsKnown = parts.size() > 24;
    if (item.stickerPlacementsKnown) {
        item.stickerPlacements = parse_sticker_placements(decode_field(parts[24]));
    }
    if (item.itemName.empty()) {
        return false;
    }

    // D3: this parser is also the host's ingest for peer saves — every field a
    // peer controls is ranged here. A NaN float is not cosmetic: it breaks the
    // strict-weak-ordering precondition of the inventory sort (UB in std::sort).
    if (item.itemName.size() > 190 || item.clientUid.size() > 32) {
        return false; // no legitimate writer produces these; tampered line
    }
    if (!std::isfinite(item.floatValue)) {
        item.floatValue = 0.0F;
    }
    item.floatValue = std::clamp(item.floatValue, 0.0F, 1.0F);
    item.rarity = static_cast<RarityTier>(
        std::clamp(static_cast<int>(item.rarity), 0, static_cast<int>(RarityTier::Contraband)));
    item.itemType = static_cast<InventoryItemType>(
        std::clamp(static_cast<int>(item.itemType), 0, static_cast<int>(InventoryItemType::MusicKit)));
    item.paintSeed = std::clamp(item.paintSeed, 0, 1000);
    item.paintKit = std::clamp(item.paintKit, 0, 100000);
    item.tournamentEventId = std::clamp(item.tournamentEventId, 0, 100000);
    item.statTrakCount = std::clamp(item.statTrakCount, -1, 1000000);
    item.origin = std::clamp(item.origin, 0, 64);
    if (item.casketId < 0) {
        item.casketId = 0;
    }
    if (item.nameTag.size() > 64) {
        item.nameTag.resize(64); // DB column width; keep the item, trim the tag
    }
    if (item.stickerKits.size() > kGcStickerSlots) {
        item.stickerKits.resize(kGcStickerSlots);
    }
    if (item.stickerWears.size() > kGcStickerSlots) {
        item.stickerWears.resize(kGcStickerSlots);
    }
    for (float& wear : item.stickerWears) {
        wear = std::isfinite(wear) ? std::clamp(wear, 0.0F, 1.0F) : 0.0F;
    }
    // (placements were ranged as they were parsed; one per slot at most)
    if (item.stickerPlacements.size() > kGcStickerSlots) {
        item.stickerPlacements.resize(kGcStickerSlots);
    }
    if (item.equippedState.size() > 8) {
        item.equippedState.resize(8);
    }
    return true;
}

inline void append_default_equip_lines(std::ostringstream& out, const std::vector<DefaultEquip>& defaultEquips)
{
    for (const auto& defaultEquip : defaultEquips) {
        out << "DEFEQ\t" << defaultEquip.itemDefinition << '\t' << defaultEquip.classId
            << '\t' << defaultEquip.slotId << '\n';
    }
}

inline std::string error_response(const std::string& message)
{
    return "ok=0\nerror=" + encode_field(message) + "\n";
}

// Human-friendly invitation code: 12 chars from an unambiguous alphabet
// (no 0/O/1/I), grouped like XXXX-XXXX-XXXX.
inline std::string generate_invite_code()
{
    static const char alphabet[] = "23456789ABCDEFGHJKLMNPQRSTUVWXYZ";
    std::random_device device;
    std::string code;
    for (int i = 0; i < 12; ++i) {
        if (i > 0 && i % 4 == 0) {
            code.push_back('-');
        }
        code.push_back(alphabet[device() % (sizeof(alphabet) - 1)]);
    }
    // 23 Dec 2026: always at least one digit. The launcher only takes a code
    // out of a longer copied text when it has one, so ordinary words in
    // capitals ("KEEP-CALM-PLAY") are never mistaken for a code
    // (invite_code_text.hpp).
    if (code.find_first_of("23456789") == std::string::npos) {
        const std::size_t spot = device() % 12;
        code[spot + spot / 4] = "23456789"[device() % 8];
    }
    return code;
}

inline std::string format_timestamp_utc(std::time_t at)
{
    if (at == 0) {
        return "?";
    }
    std::tm parts{};
    gmtime_s(&parts, &at);
    char buffer[32];
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M UTC", &parts);
    return buffer;
}

// The rejection every service entry point returns for a banned steam id.
// GUIs detect the fixed prefix to route the player to the ban screen.
inline constexpr const char* kBannedErrorPrefix = "You are banned from this community";

inline std::string format_ban_message(const BanRow& ban)
{
    std::string message = std::string(kBannedErrorPrefix);
    // Naming the door matters here: a player told "you are banned" who can
    // still open the launcher and see their inventory assumes the message is
    // wrong. A matchmaking ban says so, and says the rest still works.
    if (ban.scope == BanScope::Matchmaking) {
        message += "'s matchmaking";
    } else if (ban.scope == BanScope::Launcher) {
        message += "'s launcher";
    }
    message += ": " + (ban.reason.empty() ? std::string("No reason specified.") : ban.reason);
    message += ban.expiresAt == 0 ? " (permanent)" : " (until " + format_timestamp_utc(ban.expiresAt) + ")";
    return message;
}

// M33 (4.4): paired with local_coordinator.cpp's kMaxRequestBodyBytes (4 MB):
// 5,000 of the widest ITEM lines is ~1.5 MB, so the body cap is never the one
// a legitimate save hits first, and this one answers with a sentence.
inline constexpr std::size_t kMaxServiceItems = 5000;

// Every value for a repeated key ("uid", "input", "recipient"), in the order
// the sender wrote them. line_value() answers only the first, which is right
// for a header field and wrong for a list.
inline std::vector<std::string> line_values(const std::vector<std::string>& lines, const std::string& key)
{
    const std::string prefix = key + "=";
    std::vector<std::string> values;
    for (const auto& line : lines) {
        if (line.rfind(prefix, 0) == 0) {
            values.push_back(line.substr(prefix.size()));
        }
    }
    return values;
}

#ifdef CS_ADMIN_BUILD

// The folder the host program is in, where its settings files are.
inline std::filesystem::path host_folder()
{
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
    return std::filesystem::path(path).parent_path();
}

inline std::string read_whole_file(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    std::ostringstream text;
    if (file) {
        text << file.rdbuf();
    }
    return text.str();
}

// Match recording downloads straight off the game servers (15 Nov 2026).
//
// csgo_project_demo_downloads.cfg next to the host (made on the owner's
// PC by plugin\Install-Demo-Downloads.bat, put in place by "Turn on demo
// downloads - run on the host VPS.bat") holds the download service's address
// on the game server box and the password it shares with this host. The host
// never sends a recording itself: it only signs a link that the service on
// the box checks (plugin\tools\demo-share.py, the same signature), so only an
// admin who asked the host can download, and only for 30 minutes. Read on
// every use, so turning it on needs no restart.
struct DemoDownloadSettings {
    std::string address;
    std::string secret;
};

// Where recordings are downloaded from, and the key for it.
inline DemoDownloadSettings demo_download_settings()
{
    DemoDownloadSettings out;
    std::istringstream lines(read_whole_file(host_folder() / L"csgo_project_demo_downloads.cfg"));
    std::string line;
    while (std::getline(lines, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
            line.pop_back();
        }
        const std::size_t equals = line.find('=');
        if (line.empty() || line[0] == '#' || equals == std::string::npos) {
            continue;
        }
        std::string name = line.substr(0, equals);
        while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) {
            name.pop_back();
        }
        std::string value = line.substr(equals + 1);
        while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
            value.erase(value.begin());
        }
        if (name == "address") {
            while (!value.empty() && value.back() == '/') {
                value.pop_back();
            }
            out.address = value;
        } else if (name == "secret") {
            out.secret = value;
        }
    }
    return out;
}

// What the box will accept: "demos/<name>" or a bare
// name, where the name is letters, digits, dot, dash and underscore only.
// The box checks again; this just turns a bad name away early and clearly.
inline bool plain_server_demo_name(const std::string& file)
{
    std::string leaf = file;
    const std::size_t slash = file.find('/');
    if (slash != std::string::npos) {
        const std::string folder = file.substr(0, slash);
        if (folder != "demos") {
            return false;
        }
        leaf = file.substr(slash + 1);
    }
    if (leaf.empty() || leaf.size() > 200 || leaf.find("..") != std::string::npos) {
        return false;
    }
    if (!std::isalnum(static_cast<unsigned char>(leaf[0]))) {
        return false;
    }
    for (const char c : leaf) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (!std::isalnum(u) && c != '.' && c != '-' && c != '_') {
            return false;
        }
    }
    return true;
}

#endif

// ---------------------------------------------------------------------------
// Shop: season, rotation, flash rounds.
//
// Same shape as friends and trading -- one interface, two backends -- and for
// the same reason: the shop is shared state. What a rotation is and how much
// stock a flash round has left are facts about the BACKEND, not about the
// launcher asking, so both paths end at the same rows.
//
// The season WINDOW is the exception, and deliberately so: it is computed from
// the calendar by cs::season_for() on whichever machine needs it, because a
// countdown that ticks once a second must not be a query. The stored row exists
// to key season-scoped data, and is written on first sight of a new season by
// whoever gets there first.
// ---------------------------------------------------------------------------

// One flash round, one line on the wire. Order matches parse_flash_line below;
// both are here so a field added to one is obviously missing from the other.
// FIELDS ARE ONLY EVER APPENDED, and every parser below checks a MINIMUM
// length rather than an exact one. A host and a launcher are separate
// downloads on separate machines and they are routinely different builds; a
// line that gained a field in the middle would be silently misread by the
// older side of that pair, which is the worst failure this protocol can have.
[[maybe_unused]] inline void append_flash_line(std::ostringstream& out, const FlashRoundRow& round)
{
    out << "FLASH\t" << round.flashId << '\t' << round.seasonNumber << '\t'
        << encode_field(round.itemName) << '\t' << round.price << '\t'
        << round.stockTotal << '\t' << round.stockSold << '\t'
        << static_cast<long long>(round.startsAt) << '\t'
        << static_cast<long long>(round.endsAt) << '\t'
        << round.createdBy << '\t'
        << static_cast<long long>(round.createdAt) << '\t'
        << static_cast<long long>(round.cancelledAt) << '\t'
        << round.priceOffsetPercent << '\n';
}

// The offset was missing from this line until the flash rounds gained one of
// their own and the two were read side by side.
//
// It is a real bug and it was invisible: a REMOTE launcher parsed a rotation
// row with priceOffsetPercent left at 0, so every player not sitting at the
// host saw the sheet price exactly while the host saw the nudged one. Nothing
// errored, nothing logged, and the only symptom was two machines quoting the
// same case a few cents apart -- which reads as a rounding difference rather
// than as a dropped field.
[[maybe_unused]] inline void append_rotation_line(std::ostringstream& out, const char* tag, const ShopRotationRow& row)
{
    out << tag << '\t' << row.seasonNumber << '\t' << encode_field(row.kind) << '\t' << row.slot
        << '\t' << encode_field(row.itemName) << '\t' << row.price << '\t'
        << row.priceOffsetPercent << '\n';
}

inline bool parse_rotation_line(const std::string& line, ShopRotationRow& rowOut)
{
    const std::vector<std::string> parts = split_tabs(line);
    if (parts.size() < 6) {
        return false;
    }
    rowOut.seasonNumber = std::atoi(parts[1].c_str());
    rowOut.kind = decode_field(parts[2]);
    rowOut.slot = std::atoi(parts[3].c_str());
    rowOut.itemName = decode_field(parts[4]);
    rowOut.price = std::atoi(parts[5].c_str());
    // Absent from a host built before this line carried it. 0 reads as "the
    // sheet price exactly", which is what those launchers were already
    // computing -- so an old host paired with a new launcher behaves exactly as
    // it did, rather than differently and wrongly.
    rowOut.priceOffsetPercent = parts.size() > 6 ? std::atoi(parts[6].c_str()) : 0;
    return true;
}

// --- wire encoding for the hosted service --------------------------------

inline void append_tier_line(std::ostringstream& stream, const char* tag, const SeasonRewardTier& tier)
{
    stream << tag << '\t' << encode_field(tier.tier) << '\t' << tier.expensive << '\t'
           << tier.medium << '\t' << tier.cheap << '\t' << tier.moneyCents << '\t'
           << tier.updatedBy << '\t' << static_cast<long long>(tier.updatedAt) << '\n';
}

inline bool parse_tier_line(const std::string& line, SeasonRewardTier& tierOut)
{
    const std::vector<std::string> parts = split_tabs(line);
    if (parts.size() < 8) {
        return false;
    }
    tierOut.tier = decode_field(parts[1]);
    tierOut.expensive = std::atoi(parts[2].c_str());
    tierOut.medium = std::atoi(parts[3].c_str());
    tierOut.cheap = std::atoi(parts[4].c_str());
    tierOut.moneyCents = std::strtoll(parts[5].c_str(), nullptr, 10);
    tierOut.updatedBy = std::strtoull(parts[6].c_str(), nullptr, 10);
    tierOut.updatedAt = static_cast<std::time_t>(std::strtoll(parts[7].c_str(), nullptr, 10));
    return true;
}

inline void append_band_line(std::ostringstream& stream, const char* tag, const SeasonRewardBand& band)
{
    stream << tag << '\t' << encode_field(band.band) << '\t' << band.sortOrder << '\t'
           << band.minCents << '\t' << band.maxCents << '\t' << band.updatedBy << '\t'
           << static_cast<long long>(band.updatedAt) << '\n';
}

inline bool parse_band_line(const std::string& line, SeasonRewardBand& bandOut)
{
    const std::vector<std::string> parts = split_tabs(line);
    if (parts.size() < 7) {
        return false;
    }
    bandOut.band = decode_field(parts[1]);
    bandOut.sortOrder = std::atoi(parts[2].c_str());
    bandOut.minCents = std::strtoll(parts[3].c_str(), nullptr, 10);
    bandOut.maxCents = std::strtoll(parts[4].c_str(), nullptr, 10);
    bandOut.updatedBy = std::strtoull(parts[5].c_str(), nullptr, 10);
    bandOut.updatedAt = static_cast<std::time_t>(std::strtoll(parts[6].c_str(), nullptr, 10));
    return true;
}

// One admin-set mission reward on the wire:
// MREWARD<TAB>id<TAB>cents<TAB>by<TAB>at<TAB>stars. The sixth field (6 Nov
// 2026) is the Stars override, -1 for "the catalog's"; an older peer reads
// the first five and ignores it, and a line without it parses as -1.
inline void append_mission_reward_line(std::ostringstream& stream, const MissionRewardRow& row)
{
    stream << "MREWARD\t" << row.missionId << '\t' << row.rewardCents << '\t' << row.updatedBy
           << '\t' << static_cast<long long>(row.updatedAt) << '\t' << row.rewardStars << '\n';
}

#ifdef CS_ADMIN_BUILD

// A fresh idempotency key for one admin top-up.
//
// RANDOM ON PURPOSE, which is the opposite of the season rollover's key and
// (7 Oct 2026) The reference a sender may give with an admin spawn or an admin
// wallet credit so that a retry of the same request is not carried out twice.
// 8 to 40 letters, digits, '-' or '_'; anything else reads as "none given".
inline std::string clean_request_ref(const std::string& raw)
{
    if (raw.size() < 8 || raw.size() > 40) {
        return std::string();
    }
    for (const unsigned char c : raw) {
        if (!std::isalnum(c) && c != '-' && c != '_') {
            return std::string();
        }
    }
    return raw;
}

#endif

// for the opposite reason: a retried rollover must collide with itself and be
// refused, and two presses of a top-up button are two top-ups that must both
// land. The randomness is only there to make the key unique; nothing depends
// on it being unguessable.
inline std::string generate_wallet_ref()
{
    static std::mutex mutex;
    static std::mt19937_64 rng{std::random_device{}()};
    std::lock_guard<std::mutex> lock(mutex);
    char buffer[41];
    std::snprintf(buffer, sizeof(buffer), "%016llx%016llx%08x",
                  static_cast<unsigned long long>(rng()),
                  static_cast<unsigned long long>(rng()),
                  static_cast<unsigned int>(rng()));
    return std::string(buffer, 40);
}

// The wire form of a craft sticker, both ways:
//   sticker=<slot>|<item or kit>|<kit or wear>|<across>:<up>:<rotate>:<size>
// The last field is empty when the sticker sits at its slot's own spot.
inline std::string craft_placement_text(const StickerPlacement& placement)
{
    if (!placement.set) {
        return std::string();
    }
    char buffer[80];
    std::snprintf(buffer, sizeof(buffer), "%.4f:%.4f:%.4f:%.4f", static_cast<double>(placement.across),
                  static_cast<double>(placement.up), static_cast<double>(placement.rotate),
                  static_cast<double>(placement.size));
    return buffer;
}

inline std::vector<std::string> split_pipes(const std::string& text)
{
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t bar = text.find('|', start);
        parts.push_back(text.substr(start, bar == std::string::npos ? std::string::npos : bar - start));
        if (bar == std::string::npos) {
            break;
        }
        start = bar + 1;
    }
    return parts;
}

// The host's price for a CS2 charm going on in its pattern (8 Dec 2026); -1
// leaves the list price to the repository (not a CS2 charm, or none asked for).
inline long long host_charm_price(const InventoryRepository::CharmApply& request)
{
    if (request.charmId == 0 || !weapon_charm_has_pattern(request.charmId)) {
        return -1;
    }
    const CharmPatternPrice price = CharmPatternPricing::instance().price(request.charmId, request.pattern);
    return price.cents > 0 ? price.cents : -1;
}

// ---------------------------------------------------------------------------
// End-of-season rank rewards
//
// Three pieces live here and nowhere else:
//
//   * the ADAPTER that gives season_rewards.cpp a database, an inventory and a
//     wallet without letting it know what any of those are;
//   * the POOL builder, which is the only place the item catalog and the price
//     sheet meet the reward table;
//   * the TRIGGER, which is a lazy observation rather than a schedule.
//
// The reads and writes below follow the shop's shape exactly: host mode goes
// to the repository with a server-side permission check, remote mode goes over
// the line protocol to a host that performs the same check again. A launcher
// build is never an authorisation.
// ---------------------------------------------------------------------------

// item_instances.origin for a case that arrived as a season reward. Its own
// value rather than a reuse of 25 (admin_spawn): nobody spawned it, and "where
// did this case come from?" is a question support actually gets asked.
inline constexpr int kSeasonRewardOriginCode = 26;
}  // namespace inventory_manager_detail

using namespace inventory_manager_detail;

}  // namespace cs
