#pragma once

// What a souvenir's tournament adds to its price (29 Dec 2026).
//
// The sheet holds the plain skin's price, so a souvenir is that price times its
// tournament's factor (1.1 to 14). CSFloat is asked for the "Souvenir ..." item
// itself: the tournament is already in that price. The factor used to go on both,
// so a 50,000 dollar Dragon Lore showed 425,000 and quick sold for 63,750.

#include "csgo_project/inventory_pricing.hpp"

namespace cs {

inline double souvenir_factor(const InventoryItem& item, BasePrice from)
{
    return item.souvenir && from == BasePrice::Sheet ? souvenir_tournament_multiplier(item.tournamentEventId) : 1.0;
}

}  // namespace cs
