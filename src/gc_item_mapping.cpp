#include "csgo_project/gc_item_mapping.hpp"

// all_catalog_entries() lives in client_state.hpp (it merges five generated
// arrays into one view on first use). That header is large and Windows-shaped,
// which is exactly why this file exists: the MAPPING is now available to
// callers -- the host's mint service among them -- through a small header that
// costs them none of that.
#include "csgo_project/client_state.hpp"
#include "csgo_project/text_encoding.hpp"

#include "item_catalog.hpp"
#include "base_item_catalog.hpp"
#include "music_kit_catalog.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <mutex>

namespace cs {

const std::unordered_map<std::uint64_t, const ItemCatalogEntry*>& gc_reverse_lookup()
{
    static const std::unordered_map<std::uint64_t, const ItemCatalogEntry*> map = [] {
        std::unordered_map<std::uint64_t, const ItemCatalogEntry*> result;
        result.reserve(all_catalog_entries().size());
        for (const auto& entry : all_catalog_entries()) {
            const bool isContainer = entry.collection == "Cases" || entry.collection == "Keys";
            const bool isCollectible = entry.collection == "Collectibles";
            // Tools (name tag 1200, storage unit 1201): two entries with their
            // own def indices, so nothing to collide with. Without them the
            // host's mint of a purchased name tag had no catalog name and was
            // refused, and one read back from the game file was dropped.
            const bool isTool = entry.collection == "Tools";
            // Agents (7 Nov 2026): one def per agent, no paint kit, so nothing
            // to collide with. Without them every agent dossier was refused.
            const bool isAgent = entry.collection == "Agents";
            // Base items -- a vanilla knife, a stock gun wearing a sticker --
            // are (def, 0) in the game and have a row of their own in
            // base_item_catalog.hpp. A knife finish is (def, kit != 0), so a
            // vanilla row never shadows one; a base weapon's def is shared
            // with its skins the same way and misses them the same way.
            const bool isBaseItem = is_base_weapon_collection(entry.collection)
                || (entry.collection == "Knives & Gloves" && entry.paintKitId == 0);
            if (entry.defIndex == 0) continue;
            // 29 Dec 2026: the Highlight packages share their number with the normal package and are not in our game.
            if (entry.name.find("Souvenir Highlight Package") != std::string_view::npos) continue;
            if (entry.paintKitId == 0 && !isContainer && !isCollectible && !isTool && !isBaseItem && !isAgent) continue;
            const std::uint64_t key =
                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(entry.defIndex)) << 32) |
                static_cast<std::uint32_t>(entry.paintKitId);
            result.emplace(key, &entry); // first occurrence wins
        }
        return result;
    }();
    return map;
}

// Every Doppler and Gamma Doppler finish shares a single display name in the
// generated catalog ("<weapon> | Doppler"), so the catalog only stores one paint
// kit id (415) per weapon. In-game each phase/gem uses its own paint kit id, so a
// knife unboxed as anything other than that one id fails the (def_index, paint kit)
// reverse lookup and is silently dropped. This table maps every Doppler-family
// paint kit id to its finish name and whether it belongs to the Gamma variant, so
// those items can be recognised and named correctly. Ids sourced from the CS paint
// kit definitions (see ByMykel/CSGO-API getDopplerPhase).
const std::unordered_map<int, DopplerFinish>& doppler_finish_table()
{
    static const std::unordered_map<int, DopplerFinish> map = {
        // Doppler (standard family)
        { 415, { "Ruby", false } },
        { 416, { "Sapphire", false } },
        { 417, { "Black Pearl", false } },
        { 418, { "Phase 1", false } },
        { 419, { "Phase 2", false } },
        { 420, { "Phase 3", false } },
        { 421, { "Phase 4", false } },
        // Gamma Doppler
        { 568, { "Emerald", true } },
        { 569, { "Phase 1", true } },
        { 570, { "Phase 2", true } },
        { 571, { "Phase 3", true } },
        { 572, { "Phase 4", true } },
        // Doppler (Butterfly Knife / Shadow Daggers special ids)
        { 617, { "Black Pearl", false } },
        { 618, { "Phase 2", false } },
        { 619, { "Sapphire", false } },
        // Doppler (Talon Knife special ids)
        { 852, { "Phase 1", false } },
        { 853, { "Phase 2", false } },
        { 854, { "Phase 3", false } },
        { 855, { "Phase 4", false } },
        // Gamma Doppler (Glock-18 special ids)
        { 1119, { "Emerald", true } },
        { 1120, { "Phase 1", true } },
        { 1121, { "Phase 2", true } },
        { 1122, { "Phase 3", true } },
        { 1123, { "Phase 4", true } },
    };
    return map;
}

bool is_doppler_family_name(std::string_view name)
{
    const auto ends_with = [](std::string_view text, std::string_view suffix) {
        return text.size() >= suffix.size() &&
            text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
    };
    return ends_with(name, " | Doppler") || ends_with(name, " | Gamma Doppler");
}

// Maps a weapon def_index to a base Doppler-family catalog entry. The catalog
// collapses every phase/gem into a single entry per weapon, but the paint kit id it
// is stored under differs by weapon (knives use 415, the Glock-18 | Gamma Doppler
// uses 1123, ...). Recovering the entry by def_index — not by a fixed paint kit id —
// is what makes the lookup work for both knives and guns.
const std::unordered_map<int, const ItemCatalogEntry*>& doppler_base_by_def()
{
    static const std::unordered_map<int, const ItemCatalogEntry*> map = [] {
        std::unordered_map<int, const ItemCatalogEntry*> result;
        for (const auto& entry : all_catalog_entries()) {
            if (entry.defIndex == 0) continue;
            if (!is_doppler_family_name(entry.name)) continue;
            result.emplace(entry.defIndex, &entry); // first occurrence wins
        }
        return result;
    }();
    return map;
}

// Builds a display name that preserves the Doppler finish, e.g.
// "Karambit | Doppler" + Phase 3 -> "Karambit | Doppler (Phase 3)" and the Gamma
// variant -> "Karambit | Gamma Doppler (Emerald)".
std::string make_doppler_name(std::string_view baseName, const DopplerFinish& finish)
{
    std::string weapon(baseName);
    const auto sep = weapon.find(" | ");
    if (sep != std::string::npos) {
        weapon.erase(sep);
    }
    const std::string line = finish.gamma ? "Gamma Doppler" : "Doppler";
    return weapon + " | " + line + " (" + finish.finish + ")";
}

// Reverse of make_doppler_name(): recovers the catalog base name(s) so the write
// path can map a Doppler-phase item back to its weapon def_index. The finish is
// appended in parentheses, so stripping it yields the base; because knife Gamma
// Doppler phases are catalogued under the plain "| Doppler" entry, a
// "Gamma Doppler" -> "Doppler" fallback is also offered. Empty when not a Doppler
// name.
std::vector<std::string> doppler_base_name_candidates(const std::string& name)
{
    std::vector<std::string> candidates;
    const auto open = name.rfind(" (");
    if (open == std::string::npos || name.empty() || name.back() != ')') {
        return candidates;
    }
    const std::string base = name.substr(0, open);
    if (!is_doppler_family_name(base)) {
        return candidates;
    }
    candidates.push_back(base);
    const std::string gamma = " | Gamma Doppler";
    if (base.size() >= gamma.size() &&
        base.compare(base.size() - gamma.size(), gamma.size(), gamma) == 0) {
        candidates.push_back(base.substr(0, base.size() - gamma.size()) + " | Doppler");
    }
    return candidates;
}

// ---------------------------------------------------------------------------
// The items whose IDENTITY is a sticker kit, not a paint kit.
//
// A sticker in CS:GO is not an item per sticker. It is ONE item -- def_index
// 1209, "sticker" -- carrying attribute 113 (AttributeStickerId0) whose value
// is the sticker KIT id. The same shape covers sealed graffiti (1348), an
// unsealed spray (1349) and a patch (4609); csgo_gc's loot lists build all four
// that way (item_schema.cpp, LootListItemSticker / Spray / Patch).
//
// The launcher's catalog files them the other way round: `defIndex` holds the
// KIT id (6026 = "Sticker | 00 Nation (Glitter) | Rio 2022") and `paintKitId`
// is 0. That is a perfectly good key -- kit ids are unique -- but it means the
// (def_index, paint_kit) lookup every other item uses cannot find a sticker,
// because the game says (1209, 0) and the catalog is keyed on (6026, 0).
//
// Nothing noticed until the host started minting: unbox a sticker capsule and
// the roll produced a real (1209, kit) sticker that the catalog could not name,
// so the mint refused with "no catalog entry for def_index=1209 paint_kit=0"
// and the capsule would not open at all.
//
// Verified against the shipped schema (assets/gc/items_game.txt) rather than
// assumed: 1209 = "sticker", 1348 = "spray", 1349 = "spraypaint",
// 4609 = "patch".
bool is_kit_identity_def(int defIndex)
{
    return defIndex == 1209    // sticker
        || defIndex == 1348    // sealed graffiti
        || defIndex == 4609;   // patch
}

// NOT 1349 ("spraypaint", an UNSEALED spray), deliberately.
//
// The launcher has no representation for a part-used graffiti: the catalog
// knows "Sealed Graffiti | X" and nothing else, and csgo_gc creates the
// unsealed one itself when a player uses the sealed item (Inventory's graffiti
// path, which tracks the remaining charges). Resolving 1349 here would import
// a half-used spray as a sealed one and hand the charges back on the next
// write -- a small duplication, but a duplication. Refusing it leaves the
// behaviour exactly as it was before kit identity existed.

// The catalog collections whose entries are keyed by kit id. Used to confirm a
// kit lookup landed on something kit-shaped before trusting it -- see the guard
// at the call site for why that matters.
bool is_kit_identity_collection(std::string_view collection)
{
    return collection == "Stickers" || collection == "Graffiti" || collection == "Patches";
}

// The carrier item def for a catalog entry that is a kit. The inverse of the
// read path: the launcher stores "Sticker | ..." with the kit id in defIndex,
// and the game has to be handed def 1209 with that id in attribute 113.
//
// Sealed, not unsealed, for graffiti: the catalog names them "Sealed Graffiti |
// X", and an unsealed spray is what the game turns one INTO (csgo_gc's
// UseItem/graffiti path), never what the launcher hands it.
int kit_carrier_def_for_collection(std::string_view collection)
{
    if (collection == "Stickers") return 1209;
    if (collection == "Graffiti") return 1348;
    if (collection == "Patches")  return 4609;
    return 0;
}

// kit id -> catalog entry, for the kit-identity collections ONLY.
//
// A SEPARATE map rather than widening gc_reverse_lookup(), and that is the
// point. That map deliberately drops every entry with paintKitId == 0 unless it
// is a container:
//
//     if (entry.paintKitId == 0 && !isContainer && !isCollectible) continue;
//
// which is why the kit fallback found nothing on the first attempt -- all 10554
// sticker entries are excluded from it by that line. Relaxing the exclusion
// would pull thousands of paint-kit-0 entries into the map every weapon lookup
// shares, where a def_index collision would quietly rename somebody's rifle.
// Kit ids live in their own space, so they get their own index.
const std::unordered_map<int, const ItemCatalogEntry*>& kit_identity_lookup()
{
    static const std::unordered_map<int, const ItemCatalogEntry*> map = [] {
        std::unordered_map<int, const ItemCatalogEntry*> result;
        for (const auto& entry : all_catalog_entries()) {
            if (entry.defIndex == 0 || !is_kit_identity_collection(entry.collection)) {
                continue;
            }
            result.emplace(entry.defIndex, &entry);  // first occurrence wins
        }
        return result;
    }();
    return map;
}

// ---------------------------------------------------------------------------
// Music kits (10 Oct 2026).
//
// The same shape as a sticker, with a different attribute. In the game every
// music kit is ONE item, def_index 1314 ("musickit"), and attribute 166 (the
// music id) says which kit it is. The catalog keeps the music id in defIndex
// under the "Music Kits" collection. Music ids are their own number space, so
// they get their own index, like kit ids above, and never share the
// (def_index, paint_kit) map every weapon uses.
// ---------------------------------------------------------------------------
constexpr int kMusicKitItemDefIndex = 1314;

static const std::unordered_map<int, const ItemCatalogEntry*>& music_kit_lookup()
{
    static const std::unordered_map<int, const ItemCatalogEntry*> map = [] {
        std::unordered_map<int, const ItemCatalogEntry*> result;
        for (const auto& entry : all_catalog_entries()) {
            if (entry.defIndex == 0 || entry.collection != "Music Kits") {
                continue;
            }
            result.emplace(entry.defIndex, &entry);  // first occurrence wins
        }
        return result;
    }();
    return map;
}

// M24 (Phase 3.6, F23): every key def the game can hand us, not only the
// one (1203) the catalog files under "Keys". The other forty-odd key defs in
// case_keys.hpp used to fall into the "no catalog entry" branch below and
// log "DROPPING unknown item def_index=1323" thousands of times a session --
// noise that buried the real coverage gaps. The set is the table's VALUES,
// collected by asking it about every case the catalog sells, so it follows
// the generated file without anyone editing it by hand.
static bool is_case_key_def(int defIndex)
{
    static const std::unordered_set<int> keyDefs = [] {
        std::unordered_set<int> defs;
        defs.insert(1203);
        const auto collect = [&defs](const auto& entries) {
            for (const auto& entry : entries) {
                if (entry.collection == "Cases" || entry.itemType == InventoryItemType::Case) {
                    if (const int key = case_key_def_index(entry.defIndex)) {
                        defs.insert(key);
                    }
                }
            }
        };
        collect(ITEM_CATALOG);
        collect(EXTRA_ITEM_CATALOG);
        collect(MISSING_SKINS_CATALOG);
        collect(ROLLED_ITEMS_CATALOG);
        return defs;
    }();
    return keyDefs.count(defIndex) != 0;
}

// Builds an InventoryItem from what csgo_gc says about an item.
bool gc_item_from_attributes(const GcItemAttributes& attributes,
                             InventoryItem& itemOut,
                             std::string* dropReasonOut)
{
    if (dropReasonOut) {
        dropReasonOut->clear();
    }

    const auto& reverse = gc_reverse_lookup();
    const std::uint64_t key =
        (static_cast<std::uint64_t>(static_cast<std::uint32_t>(attributes.defIndex)) << 32) |
        static_cast<std::uint32_t>(attributes.paintKit);
    const auto reverseIt = reverse.find(key);
    const ItemCatalogEntry* entry = reverseIt != reverse.end() ? reverseIt->second : nullptr;

    // Doppler / Gamma Doppler: the catalog collapses every phase and gem into a
    // single "<weapon> | Doppler" entry stored under paint kit 415, so any other
    // phase's paint kit id misses the lookup above and the knife would be lost.
    // Recover the weapon's base entry via def_index and rebuild a name that keeps
    // the real finish (e.g. "Phase 3", "Emerald").
    std::string dopplerName;
    const auto finishIt = doppler_finish_table().find(attributes.paintKit);
    if (finishIt != doppler_finish_table().end()) {
        const auto baseIt = doppler_base_by_def().find(attributes.defIndex);
        if (baseIt != doppler_base_by_def().end()) {
            entry = baseIt->second;
            dopplerName = make_doppler_name(entry->name, finishIt->second);
        }
    }

    // The kit IS the item, for a sticker / graffiti / patch. Tried only after
    // the ordinary lookup has missed, so a weapon can never be resolved to the
    // sticker stuck on it: a painted weapon matches on (def, kit) and never
    // reaches this. The three guards together -- the primary lookup missed,
    // the def is a known kit carrier, and the kit resolves to a kit-shaped
    // collection -- are what keep a catalog coverage gap from being renamed
    // after whatever happens to be in its first sticker slot.
    if (entry == nullptr && is_kit_identity_def(attributes.defIndex) &&
        attributes.stickerSlots[0] != 0) {
        const auto& kits = kit_identity_lookup();
        const auto kitIt = kits.find(attributes.stickerSlots[0]);
        // The carrier and the kit have to agree about what kind of thing this
        // is. Without this a patch carrying a sticker kit id would resolve to
        // the sticker -- the game cannot produce that, but a mapping that only
        // holds while its inputs are well formed is one bad loot list away from
        // naming an item after something else entirely.
        if (kitIt != kits.end() &&
            kit_carrier_def_for_collection(kitIt->second->collection) == attributes.defIndex) {
            entry = kitIt->second;
        }
    }

    // A music kit: def 1314, named by its music id. Tried only after the
    // ordinary lookup missed, like the kit fallback above.
    if (entry == nullptr && attributes.defIndex == kMusicKitItemDefIndex && attributes.musicId != 0) {
        const auto musicIt = music_kit_lookup().find(attributes.musicId);
        if (musicIt != music_kit_lookup().end()) {
            entry = musicIt->second;
        } else if (dropReasonOut) {
            *dropReasonOut = "no catalog entry for music kit with music id " + std::to_string(attributes.musicId);
            return false;
        } else {
            return false;
        }
    }

    if (entry == nullptr && is_case_key_def(attributes.defIndex)) {
        // M24 (Phase 3.6): a key under any of its defs takes the quiet
        // branch, the same one the catalogued key def takes below.
        if (dropReasonOut) {
            *dropReasonOut = "keys are derived per case and are never owned";
        }
        return false;
    }
    if (entry == nullptr) {
        // Never silent at the CALL SITE: an unresolvable (def_index, paint_kit)
        // is a catalog coverage gap, and on the file path the next launcher
        // rewrite erases the item from the game -- exactly how unboxed
        // Bloodhound/Hydra/Broken Fang gloves used to vanish. On the MINT path
        // it is worse: the host rolled something it cannot store, so the mint
        // has to fail rather than hand the player a hole.
        if (dropReasonOut) {
            *dropReasonOut = "no catalog entry for def_index=" + std::to_string(attributes.defIndex) +
                             " paint_kit=" + std::to_string(attributes.paintKit);
        }
        return false;
    }
    if (entry->collection == "Keys") {
        if (dropReasonOut) {
            *dropReasonOut = "keys are derived per case and are never owned";
        }
        return false; // keys are auto-injected per case; never stored in the inventory
    }

    InventoryItem item;
    // Items created by csgo_gc in-game carry 64-bit ids; the caller assigns a
    // fresh local id when the value does not fit.
    item.gcItemId = attributes.gcItemId;
    item.itemId = attributes.gcItemId <= 0x7FFFFFFFULL
        ? static_cast<int>(attributes.gcItemId) : 0;
    item.itemName = dopplerName.empty() ? std::string(entry->name) : dopplerName;
    item.acquiredAt = std::time(nullptr);
    item.gcSlot = attributes.gcSlot;
    item.floatValue = attributes.wear;
    item.rarity = entry->rarity;
    item.collectionName = std::string(entry->collection);
    item.itemType = cs::inventory_item_type_from_name(item.itemName);
    item.paintSeed = attributes.paintSeed;
    // Preserve the exact paint kit id so the finish round-trips back to the game
    // on the next save (the catalog only knows the collapsed base id).
    item.paintKit = attributes.paintKit;
    // A weapon is a souvenir if it carries the tournament (gold) quality or
    // a tournament event id (attribute 137). csgo_gc marks souvenirs with the
    // event id, so detecting it here ensures the tag and stickers are written
    // back on the next save instead of being dropped.
    item.souvenir = (attributes.quality == 12) || (attributes.tournamentEventId > 0);
    item.tournamentEventId = attributes.tournamentEventId;
    // StatTrak: attribute 80 carries the kill count; Strange quality (9)
    // without the attribute still marks the weapon StatTrak (0 kills).
    item.statTrakCount = attributes.killEaterCount >= 0
        ? attributes.killEaterCount
        : (attributes.quality == 9 ? 0 : -1);
    item.nameTag = attributes.customName;
    // Restored: see GcItemAttributes::equippedState for what dropping this did.
    item.equippedState = attributes.equippedState;
    item.casketId = attributes.casketId;
    item.origin = attributes.origin;
    item.fileSourced = attributes.fileSourced;

    // A sticker is not stickered WITH itself.
    //
    // For a kit-identity item, attribute 113 is the item's own name, not an
    // applied decoration -- copying it into stickerKits would draw a sticker
    // wearing a picture of itself, price it as a stickered item, and write it
    // back to the game as def 1209 carrying the same id twice.
    const bool kitIsIdentity =
        is_kit_identity_def(attributes.defIndex) && is_kit_identity_collection(entry->collection);

    // Preserve slot positions (a sticker on slot 3 must stay on slot 3):
    // keep zeros for empty slots up to the last occupied one. The write
    // path skips zero kits, so the attribute numbers stay correct.
    int lastOccupiedSlot = -1;
    for (int slotIndex = 0; !kitIsIdentity && slotIndex < kGcStickerSlots; ++slotIndex) {
        if (attributes.stickerSlots[slotIndex] > 0) {
            lastOccupiedSlot = slotIndex;
        }
    }
    for (int slotIndex = 0; slotIndex <= lastOccupiedSlot; ++slotIndex) {
        item.stickerKits.push_back(attributes.stickerSlots[slotIndex]);
        item.stickerWears.push_back(attributes.stickerWearSlots[slotIndex]);
        // a placement only means something on a slot with a sticker in it
        StickerPlacement placement = attributes.stickerPlacements[slotIndex];
        placement.set = placement.set && attributes.stickerSlots[slotIndex] > 0;
        item.stickerPlacements.push_back(placement);
    }

    itemOut = std::move(item);
    return true;
}

namespace {

const std::unordered_map<std::string, const ItemCatalogEntry*>& catalog_by_name()
{
    static const std::unordered_map<std::string, const ItemCatalogEntry*> map = [] {
        std::unordered_map<std::string, const ItemCatalogEntry*> result;
        result.reserve(all_catalog_entries().size());
        for (const auto& entry : all_catalog_entries()) {
            result.emplace(std::string(entry.name), &entry); // first occurrence wins
        }
        return result;
    }();
    return map;
}

}  // namespace

// The other direction: what csgo_gc would call this item.
bool gc_attributes_from_item(const InventoryItem& item,
                             GcItemAttributes& attributesOut,
                             std::string* reasonOut)
{
    if (reasonOut) {
        reasonOut->clear();
    }

    const auto& byName = catalog_by_name();
    const auto resolve = [&byName](const std::string& name) -> const ItemCatalogEntry* {
        const auto found = byName.find(name);
        if (found != byName.end()) {
            return found->second;
        }
        // "Karambit | Doppler (Phase 3)" is stored under "Karambit | Doppler".
        for (const std::string& candidate : doppler_base_name_candidates(name)) {
            const auto base = byName.find(candidate);
            if (base != byName.end()) {
                return base->second;
            }
        }
        return nullptr;
    };
    const ItemCatalogEntry* entry = resolve(item.itemName);
    if (entry == nullptr) {
        // Mojibake heal (2026-09-13): a double-encoded name ("Negev |
        // MjÃ¶lnir") resolves as the name it spells. See text_encoding.hpp.
        const std::string decoded = undo_utf8_mojibake(item.itemName);
        if (!decoded.empty()) {
            entry = resolve(decoded);
        }
    }

    if (entry == nullptr || entry->defIndex == 0) {
        if (reasonOut) {
            *reasonOut = "no catalog entry with a def index for '" + item.itemName + "'";
        }
        return false;
    }

    attributesOut = GcItemAttributes{};
    attributesOut.gcItemId = item.gcItemId;
    attributesOut.defIndex = entry->defIndex;
    // A music kit is item 1314 in the game; the catalog's defIndex is the
    // music id, which travels in attribute 166 (see music_kit_lookup).
    if (entry->collection == "Music Kits") {
        attributesOut.defIndex = kMusicKitItemDefIndex;
        attributesOut.musicId = entry->defIndex;
    }

    // The inverse of the kit-identity rule on the read path. The catalog holds
    // a sticker's KIT id in defIndex; the game wants the carrier item (1209)
    // with that id in attribute 113. Writing 6026 as a def_index -- which is
    // what this did -- hands the game an item definition that does not exist,
    // so a loose sticker in the launcher could never render in game either.
    // Set BEFORE the sticker-slot copy below, which then leaves slot 0 alone
    // because a kit-identity item carries no applied stickers of its own.
    const int kitCarrier = is_kit_identity_collection(entry->collection)
        ? kit_carrier_def_for_collection(entry->collection)
        : 0;
    const bool kitIsIdentity = kitCarrier != 0;
    if (kitIsIdentity) {
        attributesOut.defIndex = kitCarrier;
        attributesOut.stickerSlots[0] = entry->defIndex;  // the kit id IS the name
    }
    // The stored kit is the real finish; the catalog's is the collapsed one.
    attributesOut.paintKit = item.paintKit != 0 ? item.paintKit : entry->paintKitId;
    attributesOut.paintSeed = item.paintSeed;
    attributesOut.wear = item.floatValue;
    attributesOut.tournamentEventId = item.tournamentEventId;
    attributesOut.killEaterCount = item.statTrakCount;
    attributesOut.origin = item.origin;
    attributesOut.gcSlot = item.gcSlot;
    attributesOut.customName = item.nameTag;
    // Symmetric on purpose. Nothing on the mint path equips anything, so this
    // is not load-bearing today -- but a conversion that carries a field one
    // way and drops it the other is exactly the shape that lost it last time.
    attributesOut.equippedState = item.equippedState;
    attributesOut.casketId = item.casketId;
    // Quality is derived, not stored: souvenir (tournament gold) beats StatTrak
    // (strange), and everything else is unique. Same order csgo_gc applies.
    attributesOut.quality = item.souvenir ? 12 : (item.statTrakCount >= 0 ? 9 : 4);
    for (std::size_t slot = 0; !kitIsIdentity && slot < item.stickerKits.size() && slot < kGcStickerSlots; ++slot) {
        attributesOut.stickerSlots[slot] = item.stickerKits[slot];
        attributesOut.stickerWearSlots[slot] =
            slot < item.stickerWears.size() ? item.stickerWears[slot] : 0.0F;
        attributesOut.stickerPlacements[slot] =
            slot < item.stickerPlacements.size() ? item.stickerPlacements[slot] : StickerPlacement{};
    }
    return true;
}

// Returns false for an item write_gc_inventory does not expose to the game at
// all (agents, anything off-catalog) -- there is nothing to vouch for.
bool gc_look_of(const InventoryItem& item, GcLook& out)
{
    out = GcLook{};
    const ClientState::GcIds* ids = ClientState::gc_ids_for(item.itemName);
    if (!ids) {
        return false;  // not written to the game: nothing to vouch for
    }

    // The branches below mirror write_gc_inventory's, in its order.
    if (ids->isCollectible) {
        out.defIndex = ids->defIndex;
        out.seed = 0;
        return true;
    }
    if (ids->isMusicKit) {
        // Written as item 1314 with the music id in attribute 166. The game
        // server's side of the voucher (csgo_gc voucher.cpp EntryFromItem)
        // does not read attribute 166, so the look is "a music kit": def
        // 1314, no finish, seed 0, StatTrak when the MVP counter is written.
        out.defIndex = kMusicKitItemDefIndex;
        out.seed = 0;
        out.statTrak = item.statTrakCount >= 0;
        if (!item.nameTag.empty()) {
            out.customName = ClientState::gc_sanitized_name(item.nameTag);
        }
        return true;
    }
    if (ids->isTool && ids->defIndex != 1201) {   // a name tag
        out.defIndex = ids->defIndex;
        out.seed = 0;
        return true;
    }
    if (ids->isSticker) {
        // a standalone sticker: the generic sticker item with the kit in slot 0
        constexpr int kStickerItemDefIndex = 1209;
        out.defIndex = kStickerItemDefIndex;
        out.seed = 0;
        out.stickers[0] = ids->defIndex;
        return true;
    }
    if (ids->isContainer) {
        out.defIndex = ids->defIndex;
        out.seed = 0;
        return true;
    }
    if (ids->isTool) {   // a storage unit
        out.defIndex = ids->defIndex;
        out.seed = 0;
        return true;
    }

    // a weapon, knife, glove or base item
    out.defIndex = ids->defIndex;
    const int paintKitId = item.paintKit > 0 ? item.paintKit : ids->paintKitId;
    if (paintKitId != 0) {
        out.paintKit = paintKitId;
        // The writer prints "%d.000000" for the seed and "%.6f" for the wear
        // and the GC parses both back as floats. The seed survives that
        // exactly; the wear is re-read here through the same text so the
        // float the host signs is the float the game holds.
        out.seed = item.paintSeed > 0 ? item.paintSeed : -1;
        char text[64];
        std::snprintf(text, sizeof(text), "%.6f", item.floatValue);
        out.hasWear = true;
        out.wear = std::strtof(text, nullptr);
    } else {
        out.seed = 0;   // no pattern attribute at all
    }
    out.statTrak = item.statTrakCount >= 0 && !item.souvenir;
    if (!item.nameTag.empty()) {
        out.customName = ClientState::gc_sanitized_name(item.nameTag);
    }
    for (std::size_t slot = 0; slot < item.stickerKits.size() && slot < 5; ++slot) {
        if (item.stickerKits[slot] > 0) {
            out.stickers[slot] = item.stickerKits[slot];
        }
    }
    return true;
}

const std::vector<CatalogContainer>& catalog_containers()
{
    static const std::vector<CatalogContainer> containers = [] {
        std::vector<CatalogContainer> result;
        for (const auto& entry : all_catalog_entries()) {
            if (entry.collection == "Cases" && entry.defIndex != 0) {
                result.push_back(CatalogContainer{entry.name, entry.defIndex});
            }
        }
        return result;
    }();
    return containers;
}

}  // namespace cs
