#pragma once

// Which loadout slot an item goes in, and for which team -- what the game
// client works out from items_game.txt before it sends the GC an
// AdjustItemEquippedState. The launcher needs the same answer to equip an
// item without the game (M38, 2026-09-11), and gets it from this table
// rather than from parsing items_game: the mapping is small, fixed, and the
// numbers below were read back from real equipped_state rows the game itself
// wrote into players' inventory files, not derived.
//
// Slot ids are CS:GO loadout positions: melee 0, secondary 2-7, smg 8-13,
// rifle 14-19, heavy 20-25, equipment 32-37, gloves 41. Team ids are 2 (T) and 3 (CT). The one
// project-specific rule is the CT rifle swap (csgo_gc inventory.cpp, 2026-08):
// CT rifle1 (15) belongs to the M4A1-S alone, and CT rifle5 (19) is shared by
// the M4A4 (default) and the SCAR-20 (alternate), so both of those skins equip
// into 19.

#include "csgo_project/models.hpp"

#include <string>
#include <string_view>

namespace cs {

constexpr int kLoadoutTeamT = 2;
constexpr int kLoadoutTeamCT = 3;
constexpr int kLoadoutSlotMelee = 0;
// The Zeus (21 Nov 2026). items_game gives it item_sub_position
// "equipment2", and the equipment positions start at 32 (the GC's
// LoadoutSlotFromName), so the game equips a Zeus skin into 34 for
// either side.
constexpr int kLoadoutSlotTaser = 34;
constexpr int kLoadoutSlotGloves = 41;

struct LoadoutSlotInfo {
    int slotId = -1;
    bool terrorist = false;
    bool counterTerrorist = false;
    bool valid() const { return slotId >= 0 && (terrorist || counterTerrorist); }
};

namespace detail {

struct WeaponSlotRow {
    std::string_view weapon;
    int slotId;
    bool t;
    bool ct;
};

// The weapon name is what precedes " | " in a skin's name (and the whole
// name of a stock weapon). Order does not matter; names are exact.
constexpr WeaponSlotRow kWeaponSlots[] = {
    // secondaries
    {"Glock-18", 2, true, false},
    {"USP-S", 2, false, true},
    {"P2000", 2, false, true},
    {"Dual Berettas", 3, true, true},
    {"P250", 4, true, true},
    {"Tec-9", 5, true, false},
    {"Five-SeveN", 5, false, true},
    {"CZ75-Auto", 5, true, true},
    {"Desert Eagle", 6, true, true},
    {"R8 Revolver", 6, true, true},
    // smgs
    {"MAC-10", 8, true, false},
    {"MP9", 8, false, true},
    {"MP7", 9, true, true},
    {"MP5-SD", 9, true, true},
    {"UMP-45", 10, true, true},
    {"P90", 11, true, true},
    {"PP-Bizon", 12, true, true},
    // rifles
    {"Galil AR", 14, true, false},
    {"FAMAS", 14, false, true},
    {"AK-47", 15, true, false},
    {"M4A1-S", 15, false, true},
    {"SSG 08", 16, true, true},
    {"SG 553", 17, true, false},
    {"AUG", 17, false, true},
    {"AWP", 18, true, true},
    {"G3SG1", 19, true, false},
    {"M4A4", 19, false, true},   // CT rifle swap: rifle5, shared with the SCAR-20
    {"SCAR-20", 19, false, true},
    // heavy
    {"Nova", 20, true, true},
    {"XM1014", 21, true, true},
    {"Sawed-Off", 22, true, false},
    {"MAG-7", 22, false, true},
    {"M249", 23, true, true},
    {"Negev", 24, true, true},
    // equipment
    {"Zeus x27", kLoadoutSlotTaser, true, true},
};

inline bool is_glove_name(std::string_view name)
{
    return name.find("Gloves") != std::string_view::npos || name.find("Hand Wraps") != std::string_view::npos;
}

}  // namespace detail

/**
 * The slot and teams an inventory item can be equipped in. False for anything
 * that is not a weapon (the Zeus included), knife or glove (stickers, cases, agents, music kits
 * are not covered by the launcher's equip -- the game handles those).
 */
inline bool loadout_slot_for_item(const InventoryItem& item, LoadoutSlotInfo& infoOut)
{
    infoOut = LoadoutSlotInfo{};
    // By name, the way the rest of the launcher classifies (a stock weapon
    // parsed back from the game file may carry the default type).
    if (inventory_item_type_from_name(item.itemName) != InventoryItemType::Skin) {
        return false;
    }
    const std::string_view name = item.itemName;
    if (detail::is_glove_name(name)) {
        infoOut.slotId = kLoadoutSlotGloves;
        infoOut.terrorist = infoOut.counterTerrorist = true;
        return true;
    }
    // Knives: every one is Extraordinary and every one is melee. The name
    // test above already excluded the other Extraordinary skins (gloves).
    if (item.rarity == RarityTier::Extraordinary) {
        infoOut.slotId = kLoadoutSlotMelee;
        infoOut.terrorist = infoOut.counterTerrorist = true;
        return true;
    }
    const std::size_t sep = name.find(" | ");
    const std::string_view weapon = sep == std::string_view::npos ? name : name.substr(0, sep);
    for (const auto& row : detail::kWeaponSlots) {
        if (row.weapon == weapon) {
            infoOut.slotId = row.slotId;
            infoOut.terrorist = row.t;
            infoOut.counterTerrorist = row.ct;
            return true;
        }
    }
    return false;
}

/** True when `item` is equipped for the given team (2 = T, 3 = CT). */
inline bool is_equipped_for_team(const InventoryItem& item, int teamId)
{
    for (const auto& slot : item.equippedState) {
        if (slot.classId == teamId) {
            return true;
        }
    }
    return false;
}

}  // namespace cs
