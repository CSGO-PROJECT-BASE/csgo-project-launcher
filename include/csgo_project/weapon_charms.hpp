#pragma once

// Charms and sticker slabs on guns (6 December 2026).
//
// One charm or one sticker slab per gun, placed anywhere on it in the Sticker
// Studio. The host keeps them in the item_charms table, one row per gun,
// keyed by the gun's permanent item id, so a charm stays with its gun through
// trades. The launcher writes them into csgo_gc\inventory.txt as attributes
// 299, 321 and 322 (charm_placement.hpp), which the GC hands to the game.
//
// A charm is bought as it is put on, and a sticker slab is made from one of
// the player's own stickers for a flat price (7 Dec 2026: 5 pounds, the
// sticker is used up in the slab, and it must be one they opened or traded
// for, not one bought from the shop). The Dog Tag is no longer sold. Taking
// a charm off, or putting another on, destroys the old one. Moving a charm
// that is already on costs nothing.
//
// The CS2 charms (6 December 2026): the real ones, taken from CS2's own files,
// ids 101 and up (cs2_charms.hpp). Each is bought at its price as it goes on.
//
// Patterns (8 December 2026): a CS2 charm has a pattern, 0 to 100000, its
// "Charm Template" in CS2, which changes its colours the way CS2's own
// material does (GC\charm_patterns.h). The player picks it in the Sticker
// studio and it is kept with the charm (item_charms.pattern). The price is the
// host's, from CSFloat listings of that charm near that pattern
// (charm_pattern_pricing.hpp). The game gets the pattern in attribute 321,
// which for a sticker slab is its sticker kit: a CS2 charm has no sticker.

#include "csgo_project/charm_placement.hpp"
#include "csgo_project/cs2_charms.hpp"

#include <cstdint>
#include <string>

namespace cs {

struct WeaponCharm {
    long long itemId = 0;       // the gun's permanent (database) item id
    int charmId = 0;            // CharmPlacement::CharmId; 0 = none
    int stickerKit = 0;         // for a sticker slab: the sticker kit inside it
    std::uint32_t placement = 0; // CharmPlacement::Encode (0 = the default spot)
    int pattern = 0;            // a CS2 charm's pattern, 0 to 100000 (8 Dec 2026)
};

constexpr int kCharmPatternMax = 100000; // CS2's patterns run 0 to 100000

inline int clamp_charm_pattern(long long pattern)
{
    return static_cast<int>(pattern < 0 ? 0 : (pattern > kCharmPatternMax ? kCharmPatternMax : pattern));
}

// Whether this charm has a pattern to pick (the CS2 charms do; the slab and the Dog Tag do not).
inline bool weapon_charm_has_pattern(int charmId)
{
    return cs2_charm(charmId) != nullptr;
}

// What goes in attribute 321 for this charm: a slab's sticker kit, a CS2 charm's pattern.
inline int weapon_charm_attribute_321(const WeaponCharm& charm)
{
    return weapon_charm_has_pattern(charm.charmId) ? charm.pattern : charm.stickerKit;
}

// Prices, in US cents like every wallet figure on the host.
constexpr long long kCharmDogTagPriceCents = 250;   // a Dog Tag charm (no longer sold, 7 Dec 2026)
constexpr long long kCharmSlabFeeCents = 625;       // a sticker slab: 5.00 pounds at the GBP rate 0.80 (the sticker is used up too)

// Whether this charm can be put on new (the Dog Tag cannot since 7 Dec 2026; one already on a gun stays).
inline bool weapon_charm_sold(int charmId)
{
    return charmId == CharmPlacement::StickerSlab || cs2_charm(charmId) != nullptr;
}

inline const char* weapon_charm_name(int charmId)
{
    switch (charmId) {
    case CharmPlacement::DogTag:
        return "Dog Tag";
    case CharmPlacement::StickerSlab:
        return "Sticker Slab";
    default: {
        const Cs2Charm* cs2 = cs2_charm(charmId);
        return cs2 ? cs2->name : "";
    }
    }
}

inline bool weapon_charm_known(int charmId)
{
    return charmId == CharmPlacement::DogTag || charmId == CharmPlacement::StickerSlab || cs2_charm(charmId) != nullptr;
}

// What putting this charm on costs (a sticker slab: the fee; its sticker is used up too).
// For a CS2 charm this is its list price; the host charges the price for its
// pattern instead (CharmPatternPricing), and falls back to this one.
inline long long weapon_charm_price_cents(int charmId)
{
    if (charmId == CharmPlacement::DogTag) {
        return kCharmDogTagPriceCents;
    }
    if (charmId == CharmPlacement::StickerSlab) {
        return kCharmSlabFeeCents;
    }
    const Cs2Charm* cs2 = cs2_charm(charmId);
    return cs2 ? (cs2->priceCents > 0 ? cs2->priceCents : 1) : 0;
}

}  // namespace cs
