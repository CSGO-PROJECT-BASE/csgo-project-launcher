#pragma once

#include <string_view>

// ---------------------------------------------------------------------------
// The shop's TOOLS shelf: name tags and storage units, at fixed prices.
//
// A third row under the cases, the capsules and whatever flash round is
// running. Unlike those, it is neither curated per season nor priced off the
// sheet -- nothing on the price sheet values a name tag, and the host would
// refuse to sell what it cannot quote. So the two prices live HERE, once, in
// US cents, and both the launcher's shelf (bridge_commands: shop/catalog) and
// the host's charge (inventory_manager: mint_purchase, shop=1) read them from
// this file. Change a number here and the shelf and the receipt move together.
//
// The names are the item catalog's own ("Tools" collection, item_catalog.hpp);
// the def indices are csgo's (1200 = name tag, 1201 = storage unit).
// ---------------------------------------------------------------------------

namespace cs {

struct ShopToolRow {
    const char* name;
    int defIndex;
    long long priceCents;
};

inline constexpr ShopToolRow kShopTools[] = {
    { "Name Tag", 1200, 200 },       // $2.00
    { "Storage Unit", 1201, 1000 },  // $10.00
};

// The fixed price of a tool, or 0 for anything that is not one.
inline long long shop_tool_price_cents(std::string_view itemName)
{
    for (const ShopToolRow& row : kShopTools) {
        if (itemName == row.name) {
            return row.priceCents;
        }
    }
    return 0;
}

}  // namespace cs
