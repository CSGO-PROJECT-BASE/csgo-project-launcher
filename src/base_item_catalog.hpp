// Hand-written, unlike item_catalog.hpp: the base items the generator has no
// row for because they have no paint kit.
#pragma once

#include <array>
#include "csgo_project/models.hpp"
#include "item_catalog.hpp"

namespace cs {

// ---------------------------------------------------------------------------
// BASE ITEMS: things the game can hold as an econ item WITHOUT a finish.
//
// Two kinds, and the game creates them two different ways:
//
//   * A VANILLA KNIFE -- "★ Bowie Knife" with no paint kit. Rolled out of a
//     case exactly like a finished one (the loot lists carry them), so the
//     host mints it and the launcher owns it. It is (def, 0) in the game.
//
//   * A BASE WEAPON -- a stock AK-47 the player put a sticker or a name tag
//     on. The game has no item for a stock gun until that moment; csgo_gc's
//     ApplySticker / NameBaseItem then CreateItem()s one (origin 22,
//     ItemOriginBaseItem) carrying the sticker or the name and nothing else.
//     It is (def, 0) in the game too.
//
// Both used to be dropped on the way in: the catalog had no (def, 0) row for
// either, gc_item_from_attributes answered "no catalog entry", and the
// launcher's next rewrite of inventory.txt erased them from the game -- a
// vanilla knife could not be minted at all ("the host rolled an item its
// catalog does not know"), and a stickered stock weapon lost its stickers on
// the next launcher tick. These rows are what let them resolve; the reverse
// lookup admits them by collection (gc_item_mapping.cpp).
//
// Base weapons are their own collection so the rest of the launcher can tell
// them apart from everything else with a name -- they are never priced, never
// on a shelf, and a client save may create one (inventory_repository.cpp),
// which is true of nothing else.
// ---------------------------------------------------------------------------
inline constexpr std::array<ItemCatalogEntry, 20 + 35> BASE_ITEM_CATALOG = {{
    // vanilla knives
    { "Bayonet", RarityTier::Extraordinary, "Knives & Gloves", 500, 0 },
    { "Classic Knife", RarityTier::Extraordinary, "Knives & Gloves", 503, 0 },
    { "Flip Knife", RarityTier::Extraordinary, "Knives & Gloves", 505, 0 },
    { "Gut Knife", RarityTier::Extraordinary, "Knives & Gloves", 506, 0 },
    { "Karambit", RarityTier::Extraordinary, "Knives & Gloves", 507, 0 },
    { "M9 Bayonet", RarityTier::Extraordinary, "Knives & Gloves", 508, 0 },
    { "Huntsman Knife", RarityTier::Extraordinary, "Knives & Gloves", 509, 0 },
    { "Falchion Knife", RarityTier::Extraordinary, "Knives & Gloves", 512, 0 },
    { "Bowie Knife", RarityTier::Extraordinary, "Knives & Gloves", 514, 0 },
    { "Butterfly Knife", RarityTier::Extraordinary, "Knives & Gloves", 515, 0 },
    { "Shadow Daggers", RarityTier::Extraordinary, "Knives & Gloves", 516, 0 },
    { "Paracord Knife", RarityTier::Extraordinary, "Knives & Gloves", 517, 0 },
    { "Survival Knife", RarityTier::Extraordinary, "Knives & Gloves", 518, 0 },
    { "Ursus Knife", RarityTier::Extraordinary, "Knives & Gloves", 519, 0 },
    { "Navaja Knife", RarityTier::Extraordinary, "Knives & Gloves", 520, 0 },
    { "Nomad Knife", RarityTier::Extraordinary, "Knives & Gloves", 521, 0 },
    { "Stiletto Knife", RarityTier::Extraordinary, "Knives & Gloves", 522, 0 },
    { "Talon Knife", RarityTier::Extraordinary, "Knives & Gloves", 523, 0 },
    { "Skeleton Knife", RarityTier::Extraordinary, "Knives & Gloves", 525, 0 },
    { "Kukri Knife", RarityTier::Extraordinary, "Knives & Gloves", 526, 0 },  // 16 Dec 2026, from CS2
    // base weapons (a stock gun with a sticker or a name tag on it)
    { "Desert Eagle", RarityTier::Consumer, "Base Weapons", 1, 0 },
    { "Dual Berettas", RarityTier::Consumer, "Base Weapons", 2, 0 },
    { "Five-SeveN", RarityTier::Consumer, "Base Weapons", 3, 0 },
    { "Glock-18", RarityTier::Consumer, "Base Weapons", 4, 0 },
    { "AK-47", RarityTier::Consumer, "Base Weapons", 7, 0 },
    { "AUG", RarityTier::Consumer, "Base Weapons", 8, 0 },
    { "AWP", RarityTier::Consumer, "Base Weapons", 9, 0 },
    { "FAMAS", RarityTier::Consumer, "Base Weapons", 10, 0 },
    { "G3SG1", RarityTier::Consumer, "Base Weapons", 11, 0 },
    { "Galil AR", RarityTier::Consumer, "Base Weapons", 13, 0 },
    { "M249", RarityTier::Consumer, "Base Weapons", 14, 0 },
    { "M4A4", RarityTier::Consumer, "Base Weapons", 16, 0 },
    { "MAC-10", RarityTier::Consumer, "Base Weapons", 17, 0 },
    { "P90", RarityTier::Consumer, "Base Weapons", 19, 0 },
    { "MP5-SD", RarityTier::Consumer, "Base Weapons", 23, 0 },
    { "UMP-45", RarityTier::Consumer, "Base Weapons", 24, 0 },
    { "XM1014", RarityTier::Consumer, "Base Weapons", 25, 0 },
    { "PP-Bizon", RarityTier::Consumer, "Base Weapons", 26, 0 },
    { "MAG-7", RarityTier::Consumer, "Base Weapons", 27, 0 },
    { "Negev", RarityTier::Consumer, "Base Weapons", 28, 0 },
    { "Sawed-Off", RarityTier::Consumer, "Base Weapons", 29, 0 },
    { "Tec-9", RarityTier::Consumer, "Base Weapons", 30, 0 },
    { "Zeus x27", RarityTier::Consumer, "Base Weapons", 31, 0 },
    { "P2000", RarityTier::Consumer, "Base Weapons", 32, 0 },
    { "MP7", RarityTier::Consumer, "Base Weapons", 33, 0 },
    { "MP9", RarityTier::Consumer, "Base Weapons", 34, 0 },
    { "Nova", RarityTier::Consumer, "Base Weapons", 35, 0 },
    { "P250", RarityTier::Consumer, "Base Weapons", 36, 0 },
    { "SCAR-20", RarityTier::Consumer, "Base Weapons", 38, 0 },
    { "SG 553", RarityTier::Consumer, "Base Weapons", 39, 0 },
    { "SSG 08", RarityTier::Consumer, "Base Weapons", 40, 0 },
    { "M4A1-S", RarityTier::Consumer, "Base Weapons", 60, 0 },
    { "USP-S", RarityTier::Consumer, "Base Weapons", 61, 0 },
    { "CZ75-Auto", RarityTier::Consumer, "Base Weapons", 63, 0 },
    { "R8 Revolver", RarityTier::Consumer, "Base Weapons", 64, 0 },
}};

// A base weapon: the "Base Weapons" collection above. The one kind of item a
// player's save may CREATE -- the game makes it, and it is worth nothing on
// its own; what is on it (the stickers, the name) was already client-writable
// on every other item.
inline bool is_base_weapon_collection(std::string_view collection)
{
    return collection == "Base Weapons";
}

// A vanilla item has a name and no finish: no " | ", so no paint kit, no seed
// and no wear. A vanilla knife and a base weapon are both this shape.
inline bool is_vanilla_item_name(std::string_view name)
{
    return name.find(" | ") == std::string_view::npos;
}

// A vanilla knife (11 Nov 2026): a knife with no finish, "Karambit" or
// "M9 Bayonet", with or without StatTrak or the star in front. Unlike a base
// weapon it is a real item with a market price, so it can be quick sold.
inline bool is_vanilla_knife_name(std::string_view name)
{
    const auto drop = [&name](std::string_view prefix) {
        if (name.substr(0, prefix.size()) == prefix) {
            name.remove_prefix(prefix.size());
        }
    };
    drop("StatTrak\xE2\x84\xA2 ");
    drop("\xE2\x98\x85 ");
    drop("StatTrak\xE2\x84\xA2 ");
    for (const ItemCatalogEntry& entry : BASE_ITEM_CATALOG) {
        if (entry.collection == "Knives & Gloves" && entry.name == name) {
            return true;
        }
    }
    return false;
}

}  // namespace cs
