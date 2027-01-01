#pragma once

// ---------------------------------------------------------------------------
// The (def_index, paint_kit) -> catalog mapping, in ONE place.
//
// It has always existed, inside ClientState::parse_gc_inventory_file: the
// launcher reads csgo_gc's inventory.txt, and every item in that file is a
// def_index and a paint kit id that has to become a catalog name, a rarity and
// a collection before the launcher (or the database) can do anything with it.
//
// The mint work needs the SAME mapping on a second path. The host rolls in the
// GC's terms (GcMint::Item: def index, paint kit, wear, seed, quality,
// stickers) and has to store the result as an InventoryItem. Writing a second
// converter for that would have meant two answers to "what is def 507 paint
// 415", and the interesting cases -- the Doppler family, where the catalog
// collapses every phase into one entry -- are exactly where two answers
// diverge and items start vanishing.
//
// So the tables and the conversion moved here, and the file parser calls this
// too. There is one definition; a gap in it shows up on both paths at once,
// which is the property that makes a coverage gap findable.
// ---------------------------------------------------------------------------

#include "csgo_project/models.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace cs {

struct ItemCatalogEntry;  // item_catalog.hpp

// Everything csgo_gc says about one item, in the GC's own vocabulary. The file
// parser fills this from inventory.txt attributes; the host's mint service
// fills it from the roll's own output. Neither has to know how the other got
// there.
struct GcItemAttributes {
    unsigned long long gcItemId = 0;  // inventory.txt file key (0 = not from a file)
    int defIndex = 0;
    int paintKit = 0;
    int paintSeed = 0;
    float wear = 0.0F;
    int quality = 0;                  // 3 unusual/gold, 9 strange, 12 tournament
    int origin = 0;
    unsigned int gcSlot = 0;
    int tournamentEventId = 0;
    int killEaterCount = -1;          // -1 = no kill-eater attribute
    // Attribute 166, the music id. Every music kit in the game is item def
    // 1314; this number says which kit it is (the catalog keeps it in
    // defIndex). 0 = not a music kit.
    int musicId = 0;
    // Ten slots (kGcStickerSlots): the schema's six (attributes 113 + 4N, N
    // 0-5) and csgo_gc's four more (300 + 4(N - 6), N 6-9). Slots 5-9 only
    // go through the GC file, the state file, the host and the database;
    // the voucher (gc_look_of) still covers the first five, exactly as the
    // game server checks them.
    int stickerSlots[kGcStickerSlots] = {};
    float stickerWearSlots[kGcStickerSlots] = {};
    StickerPlacement stickerPlacements[kGcStickerSlots] = {};  // the "sticker_placements" block
    std::string customName;
    long long casketId = 0;
    bool fileSourced = false;

    /**
     * Where this item is equipped: csgo_gc's `equipped_state` block, one entry
     * per (class, slot).
     *
     * THIS FIELD IS WHY EQUIPS STOPPED SURVIVING A GAME RESTART. The file
     * parser has always read the block, but when the conversion moved out of
     * ClientState into this file the line that carried it -- a plain
     * `item.equippedState = std::move(equippedState);` -- had nowhere to land,
     * because this struct did not model it. The parser went on filling a local
     * vector that nothing then read: every import silently unequipped
     * everything, the launcher's next rewrite wrote the empty state back, and
     * the game came up bare.
     *
     * The dangling-definition sweep could not catch it: nothing was deleted, a
     * local simply stopped being read. So the fix is to model it here rather
     * than to re-add an assignment -- a field that exists on both sides of the
     * conversion cannot be dropped by the next person who moves this code.
     */
    std::vector<EquippedSlot> equippedState;
};

// The reverse of the catalog lookup the GC file writer uses: (def_index,
// paint_kit) -> catalog entry.
const std::unordered_map<std::uint64_t, const ItemCatalogEntry*>& gc_reverse_lookup();

struct DopplerFinish {
    const char* finish;
    bool gamma;
};

const std::unordered_map<int, DopplerFinish>& doppler_finish_table();
const std::unordered_map<int, const ItemCatalogEntry*>& doppler_base_by_def();

bool is_doppler_family_name(std::string_view name);
std::string make_doppler_name(std::string_view baseName, const DopplerFinish& finish);
std::vector<std::string> doppler_base_name_candidates(const std::string& name);

/**
 * Builds an InventoryItem from what csgo_gc says about an item.
 *
 * Returns false when the (def_index, paint_kit) pair resolves to nothing --
 * a catalog coverage gap, which is never silent: the caller logs it, because
 * the next launcher rewrite would otherwise erase the item from the game and
 * nobody would know why. Also returns false for a KEY, which is not an ownable
 * item (keys are derived per case at write time).
 *
 * `dropReasonOut` is filled on a refusal so the two callers can log the same
 * sentence.
 */
bool gc_item_from_attributes(const GcItemAttributes& attributes,
                             InventoryItem& itemOut,
                             std::string* dropReasonOut = nullptr);

/**
 * The other direction: what csgo_gc would call this item.
 *
 * The launcher's GC file writer has always needed this (it emits def_index and
 * paint kit), and so does the HOST when it hands a trade-up's inputs to the
 * roll -- the roll works in def indices and the database works in catalog
 * names, and something has to be the bridge.
 *
 * `item.paintKit` wins when it is set, because the catalog collapses the whole
 * Doppler family onto one kit id and the stored value is the real finish.
 * Returns false when the name is not in the catalog at all.
 */
bool gc_attributes_from_item(const InventoryItem& item,
                             GcItemAttributes& attributesOut,
                             std::string* reasonOut = nullptr);

/**
 * Every container the catalog can name -- the "Cases" collection, which is
 * where cases, sticker capsules, souvenir packages and gift packages all
 * live -- with the def index the host would ask the schema to open.
 *
 * Exists for one audit: MintService::load checks each of these against the
 * schema it just parsed and names the ones that schema cannot open. A
 * container the catalog sells and the schema refuses used to surface as
 * "That item is not a container" to the player, hours later, with nothing in
 * the host log to say which def or which items_game.txt was involved.
 */
struct CatalogContainer {
    std::string_view name;
    int defIndex = 0;
};
const std::vector<CatalogContainer>& catalog_containers();

/**
 * What the game will SHOW for an item: the fields of the inventory.txt entry
 * write_gc_inventory writes for it that decide how other players see it.
 *
 * This is the launcher's side of the inventory voucher (csgo_gc/voucher.h).
 * The host signs one of these per item it serves; the game server rebuilds
 * the same fields from every equipped item a client shows it and checks them
 * against the signature. So this MUST agree with write_gc_inventory, field
 * for field, which is why it is derived from the same catalog lookup and the
 * same seed/name helpers rather than written twice.
 *
 * Only appearance: no rarity or quality (the GC normalises those from the
 * paint kit), no origin (the writer maps it per quality), no kill count or
 * sticker wear (they change in play), no storage-unit link.
 */
struct GcLook {
    int defIndex = 0;
    int paintKit = 0;             // 0: no finish (base item, collectible, tool, container, sticker item)
    int seed = -1;                // -1: not pinned by the host (a legacy item whose
                                  //     pattern the launcher derives from its local id)
    bool hasWear = false;
    float wear = 0.0F;            // the value as the GC will parse it from "%.6f"
    bool statTrak = false;
    std::string customName;       // as written to the file (sanitized), empty for none
    int stickers[5] = {0, 0, 0, 0, 0};  // the FIRST five only: what the voucher
                                  // (csgo_gc/voucher.h, VoucherEntry::StickerSlots)
                                  // covers; slots 5-9 and placements are cosmetic
};

/**
 * Returns false for an item write_gc_inventory does not expose to the game
 * at all (agents, anything off-catalog) -- there is nothing to vouch for.
 */
bool gc_look_of(const InventoryItem& item, GcLook& out);

}  // namespace cs
