#pragma once

// ---------------------------------------------------------------------------
// File-local helpers (row reading, limits, text checks) shared by inventory_repository.cpp and the files in
// src/inventory_repository. Not for anyone else to include.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "csgo_project/inventory_repository.hpp"
#include "csgo_project/season_pass.hpp"
#include "csgo_project/item_limits.hpp"
#include "csgo_project/sha256.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/launcher_log.hpp"
#include "csgo_project/loadout_sets.hpp"
#include "csgo_project/player_socials.hpp"
#include "csgo_project/report_chat.hpp"
#include "csgo_project/text_encoding.hpp"

#include <atomic>

#include "csgo_project/season.hpp"

#include "item_catalog.hpp"
#include "base_item_catalog.hpp"
#include "collectible_catalog.hpp"
#include "music_kit_catalog.hpp"
#include "doppler_phase_catalog.hpp"
#include "rolled_items_catalog.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <limits>
#include <random>
#include <map>
#include <set>
#include <unordered_set>
#include <tuple>
#include <unordered_map>

namespace cs {
namespace inventory_repository_detail {

// 10 Nov 2026 sweep: the text cut to at most maxBytes, never in the middle of
// a UTF-8 character. A plain byte cut could split a letter such as the star of
// a knife's name or the TM of StatTrak in a purchase note, and the database
// (strict mode, utf8mb4) then refused the whole row -- inside a purchase that
// meant the whole purchase failed, every time it was tried.
inline std::string cut_utf8_bytes(const std::string& text, std::size_t maxBytes)
{
    if (text.size() <= maxBytes) {
        return text;
    }
    std::size_t end = maxBytes;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) {
        --end;
    }
    return text.substr(0, end);
}

// item_stickers (slot, sticker_def, wear, rotation, offset_x, offset_y, scale):
// the last four are a free sticker placement (models.hpp StickerPlacement),
// present when scale > 0. The parameter list an INSERT needs, and the read.
inline void append_sticker_params(std::vector<DbValue>& params, const InventoryItem& item, std::size_t slot)
{
    const double wear = slot < item.stickerWears.size() ? static_cast<double>(item.stickerWears[slot]) : 0.0;
    const StickerPlacement placement =
        slot < item.stickerPlacements.size() ? item.stickerPlacements[slot] : StickerPlacement{};
    params.emplace_back(wear);
    params.emplace_back(placement.set ? static_cast<double>(placement.rotate) : 0.0);
    params.emplace_back(placement.set ? static_cast<double>(placement.across) : 0.0);
    params.emplace_back(placement.set ? static_cast<double>(placement.up) : 0.0);
    params.emplace_back(placement.set ? static_cast<double>(placement.size) : 0.0);
}

// The most a wallet can hold, in US cents: $1,000,000,000. Raised from
// $1,000,000 on 6 Dec 2026 -- players were passing $1,000,000 through quick
// sells and auction sales (which never had a ceiling), and the next credit
// through credit_wallet_cents pulled the whole balance back DOWN to
// $1,000,000, so the money above it vanished. It is only a guard rail
// against nonsense, not an economic limit.
inline constexpr long long kMaxWalletCents = 100000000000LL;

inline constexpr const char* kStickerInsertColumns = "(item_id, slot, sticker_def, wear, rotation, offset_x, offset_y, scale)";
inline constexpr const char* kStickerInsertValues = "(?,?,?,?,?,?,?,?)";

// The placement in a row read as "..., rotation, offset_x, offset_y, scale"
// starting at `first`; not set when scale is 0 (or the columns are absent).
inline StickerPlacement sticker_placement_of(const DbRow& row, std::size_t first)
{
    StickerPlacement placement;
    if (row.columns.size() < first + 4) {
        return placement;
    }
    const double scale = std::atof(row.columns[first + 3].value_or("0").c_str());
    if (!(scale > 0.0)) {
        return placement;
    }
    placement.rotate = static_cast<float>(std::atof(row.columns[first].value_or("0").c_str()));
    placement.across = static_cast<float>(std::atof(row.columns[first + 1].value_or("0").c_str()));
    placement.up = static_cast<float>(std::atof(row.columns[first + 2].value_or("0").c_str()));
    placement.size = static_cast<float>(scale);
    placement.set = true;
    return placement;
}

// Grows an item's sticker vectors to hold `slot`.
inline void reserve_sticker_slot(InventoryItem& item, int slot)
{
    const std::size_t needed = static_cast<std::size_t>(slot) + 1;
    if (item.stickerKits.size() < needed) {
        item.stickerKits.resize(needed, 0);
    }
    if (item.stickerWears.size() < needed) {
        item.stickerWears.resize(needed, 0.0F);
    }
    if (item.stickerPlacements.size() < needed) {
        item.stickerPlacements.resize(needed);
    }
}

// ---------------------------------------------------------------------------
// DDL — kept in exact sync with sql/csgo_project_schema.sql (minus the
// CREATE DATABASE statement; DatabaseManager already selected the database).
// ---------------------------------------------------------------------------
// The name a player is SHOWN as, in SQL: the name they chose when they have
// chosen one, the Steam persona otherwise. One expression, spliced into every
// query that reads a name for display, so a chosen name appears in friends
// lists, trade history, bans, reports and the ladder alike -- and never in
// the persona_name column, which keeps following Steam so that clearing the
// chosen name gets the Steam one back.
#define CS_SHOWN_NAME(alias) "COALESCE(NULLIF(" alias ".display_name, ''), " alias ".persona_name)"

// ---------------------------------------------------------------------------
// The rules around a trade offer (trades overhaul, 2026-09-14). Owner's
// numbers; all enforced in create_trade so a hand-rolled client meets the
// same door as the launcher.
// ---------------------------------------------------------------------------
// How long an offer waits for an answer before it expires (status 4).
inline constexpr long long kTradeOfferTtlSeconds = 7LL * 24 * 60 * 60;

// csgo_gc CSOEconItem origin -> the provenance vocabulary used by
// item_instances.origin and ownership_history.reason (see the comment in
// sql/csgo_project_schema.sql). Anything unrecognised, including 0
// (unknown) and 24 (the launcher's own placeholder), stays "launcher".
// Origin ints 1/2/3/4/8 are the GC's real CSOEconItem origins. 24 and 25 are
// launcher-synthetic (outside the GC enum): 24 = launcher-minted before
// provenance tracking existed ("unknown, ours"), 25 = admin spawn.
inline std::string origin_reason(int origin)
{
    switch (origin) {
    case 1:  return "drop";
    case 2:  return "purchased";
    case 3:  return "trade";
    case 4:  return "trade_up";
    case 8:  return "case_opening";
    // 22 = ItemOriginBaseItem: the game made this item out of a stock weapon
    // (a sticker or a name tag on a stock AK). Kept distinct so the launcher
    // writes it back as what it is and the GC leaves its quality alone.
    case 22: return "base_item";
    case 25: return "admin_spawn";
    // 26 = end-of-season rank reward. Its own origin rather than a reuse of
    // admin_spawn: nobody spawned it, and "where did this case come from?"
    // has a real answer that a support conversation depends on.
    case 26: return "season_reward";
    // 27 = a case given as the friend-code reward (a friend finished five
    // matches). Its own origin so support can tell where it came from.
    case 27: return "referral_reward";
    default: return "launcher";
    }
}

inline long long to_ll(const std::optional<std::string>& cell)
{
    return cell ? std::strtoll(cell->c_str(), nullptr, 10) : 0;
}

inline unsigned long long to_ull(const std::optional<std::string>& cell)
{
    return cell ? std::strtoull(cell->c_str(), nullptr, 10) : 0;
}

inline int to_int(const std::optional<std::string>& cell)
{
    return cell ? std::atoi(cell->c_str()) : 0;
}

inline double to_double(const std::optional<std::string>& cell)
{
    return cell ? std::strtod(cell->c_str(), nullptr) : 0.0;
}

// Exact display-name lookup across ALL SIX generated catalog arrays, used to
// fill static definition data (def_index, default paint kit).
//
// M24 (Phase 3.1): it used to search three. The launcher's own merged view
// (all_catalog_entries, client_state.hpp) has six -- the Doppler phases, the
// collectibles and the vanilla knives / base weapons were added there over
// time and never here -- so a "★ Karambit | Doppler (Ruby)" or a "★ Bayonet"
// the launcher could name was written into item_definitions with def_index 0
// and paint_kit 0, and every mint path that read the definition back (the
// contract library above all) refused it as an item it could not build.
// That is the "trade-up refuses my knife" complaint.
//
// Alias heal (Phase 3.3): a name that misses is retried without the "★ " and
// "StatTrak™ " prefixes an older build stored, so the definition heals to
// the catalog's numbers even before the stored name is corrected.
// 20 Dec 2026: the two terminals are cases now. The database keeps an item by
// its name, so the old name has to lead to the new one: an owned terminal IS
// the new case and keeps its number. Empty for every other name.
inline std::string renamed_container(std::string_view name)
{
    if (name == "Sealed Genesis Terminal") {
        return "Genesis Case";
    }
    if (name == "Sealed Dead Hand Terminal") {
        return "Dead Hand Case";
    }
    return std::string();
}

// Finds the place in the catalog of a skin with this name.
inline const ItemCatalogEntry* find_catalog_entry(const std::string& displayName)
{
    static const std::unordered_map<std::string_view, const ItemCatalogEntry*> lookup = [] {
        std::unordered_map<std::string_view, const ItemCatalogEntry*> map;
        map.reserve(ITEM_CATALOG.size() + EXTRA_ITEM_CATALOG.size() + MISSING_SKINS_CATALOG.size() +
                    DOPPLER_PHASE_CATALOG.size() + COLLECTIBLE_CATALOG.size() + MUSIC_KIT_CATALOG.size() +
                    BASE_ITEM_CATALOG.size() + ROLLED_ITEMS_CATALOG.size());
        // First one wins, so the order is the same precedence the launcher's
        // merged view uses: the main dump, then the hand-added specials, then
        // the rest. emplace does not overwrite.
        for (const auto& entry : ITEM_CATALOG) {
            map.emplace(entry.name, &entry);
        }
        for (const auto& entry : EXTRA_ITEM_CATALOG) {
            map.emplace(entry.name, &entry);
        }
        for (const auto& entry : MISSING_SKINS_CATALOG) {
            map.emplace(entry.name, &entry);
        }
        for (const auto& entry : DOPPLER_PHASE_CATALOG) {
            map.emplace(entry.name, &entry);
        }
        for (const auto& entry : COLLECTIBLE_CATALOG) {
            map.emplace(entry.name, &entry);
        }
        for (const auto& entry : MUSIC_KIT_CATALOG) {
            map.emplace(entry.name, &entry);
        }
        for (const auto& entry : BASE_ITEM_CATALOG) {
            map.emplace(entry.name, &entry);
        }
        for (const auto& entry : ROLLED_ITEMS_CATALOG) {
            map.emplace(entry.name, &entry);
        }
        return map;
    }();

    const auto resolve = [](std::string_view name) -> const ItemCatalogEntry* {
        const auto found = lookup.find(name);
        if (found != lookup.end()) {
            return found->second;
        }
        // Alias heal: the two prefixes older builds baked into the stored name.
        static constexpr std::string_view kPrefixes[] = {"StatTrak\xE2\x84\xA2 ", "\xE2\x98\x85 StatTrak\xE2\x84\xA2 ",
                                                          "\xE2\x98\x85 ", "Souvenir "};
        for (const std::string_view prefix : kPrefixes) {
            if (name.size() > prefix.size() && name.compare(0, prefix.size(), prefix) == 0) {
                const auto healed = lookup.find(name.substr(prefix.size()));
                if (healed != lookup.end()) {
                    return healed->second;
                }
            }
        }
        return nullptr;
    };
    if (const ItemCatalogEntry* entry = resolve(displayName)) {
        return entry;
    }
    if (const std::string renamed = renamed_container(displayName); !renamed.empty()) {
        return resolve(renamed);
    }
    // Mojibake heal (2026-09-13): "Negev | MjÃ¶lnir" is "Negev | Mjölnir"
    // whose UTF-8 was read as Latin-1 once and encoded again -- the shape the
    // drop plugin's database connection produces for every non-ASCII name.
    // See text_encoding.hpp. Resolving the decoded name here is what lets
    // upsert_definition, the load-time rarity refresh and the startup repair
    // all agree the row is a real skin.
    const std::string decoded = undo_utf8_mojibake(displayName);
    if (!decoded.empty()) {
        return resolve(decoded);
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Missions
// ---------------------------------------------------------------------------

// 25 Oct 2026: the season the season missions are counted in. The stored
// window wins (an admin may have moved it), else the calendar's.
inline void mission_season_window(InventoryRepository& repository, long long now, int& numberOut,
                                  long long& startsOut, long long& endsOut)
{
    SeasonRow stored;
    bool found = false;
    if (repository.resolve_season_at(static_cast<std::time_t>(now), stored, found) && found) {
        numberOut = stored.seasonNumber;
        startsOut = static_cast<long long>(stored.startsAt);
        endsOut = static_cast<long long>(stored.endsAt);
    } else {
        const SeasonWindow window = season_for(static_cast<std::time_t>(now));
        numberOut = window.number;
        startsOut = static_cast<long long>(window.startsAt);
        endsOut = static_cast<long long>(window.endsAt);
    }
    // The season that was running when the change went in keeps the old
    // rule: every match so far counts and each mission is claimed once
    // (season number 0). The board still says when this season ends,
    // because that is when the missions first start again.
    if (!mission_seasons_apply(startsOut)) {
        numberOut = 0;
        startsOut = 0;
    }
}

}  // namespace inventory_repository_detail

using namespace inventory_repository_detail;

}  // namespace cs
