#pragma once

// ---------------------------------------------------------------------------
// How the bridge describes an item to the page: its stickers, a match drop, and an item in a trade.
// Shared by the inventory, trading, auction, trade-up, profile and pass commands.
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

namespace cs {
namespace bridge {

/**
 * The stickers applied to one item, as the page needs to draw them.
 *
 * WHY THIS EXISTS AT ALL: the kit ids were already on the wire, as bare
 * integers, and nothing could be done with them. A page cannot turn 4521
 * into a picture -- the artwork lives behind the same item sheet every
 * other image comes from, and the NAME needed to find it is in the price
 * catalog on this side. So an id-only payload was a field that looked
 * present and was, in practice, undrawable, which is why applied stickers
 * silently stopped appearing.
 *
 * Each sticker therefore crosses the way every other picture on this
 * bridge does: registered with the image resolver, and named by the opaque
 * key `items/images` accepts. The page asks for sticker art with exactly
 * the call it already uses for item art.
 *
 * A kit the catalog does not know still crosses, with an empty name and no
 * art key. It is a sticker that is really there and the launcher cannot
 * name -- rendering nothing would be a quieter lie than the one this
 * whole change is fixing.
 */
inline auto make_stickers_json(InventoryPricing& pricing, ItemImageResolver& images)
{
    const auto stickers_json = [&pricing, &images](const InventoryItem& item) {
        json::Value stickers = json::Value::array();
        for (std::size_t slot = 0; slot < item.stickerKits.size(); ++slot) {
            const int kit = item.stickerKits[slot];
            if (kit == 0) {
                // An empty slot is not a sticker. Slots are positional in the
                // database (slot 2 stays slot 2 when slot 1 is scraped off),
                // so the gap is real -- but the page draws a strip, not a
                // grid, and a hole in it would read as a missing image.
                continue;
            }
            json::Value entry = json::Value::object();
            entry.set("kit", kit);
            entry.set("slot", static_cast<long long>(slot));
            const std::string name = pricing.sticker_display_name(kit);
            entry.set("name", name);
            if (name.empty()) {
                entry.set("artKey", std::string());
            } else {
                InventoryItem art;
                // itemId stays 0 so two of the same sticker, on any two items,
                // share one key and resolve once between them -- the same
                // dedupe cache_key already gives identical skins.
                art.itemName = name;
                art.collectionName = "Stickers";
                art.itemType = InventoryItemType::Sticker;
                images.remember(art);
                entry.set("artKey", ItemImageResolver::cache_key(art));
            }
            // Scrape wear, 0 (pristine) to 1. csgo_gc removes a sticker
            // outright on its first scrape, so in practice this is 0 -- but it
            // is stored per slot and the tooltip is the only place it has ever
            // been visible.
            const float wear = slot < item.stickerWears.size() ? item.stickerWears[slot] : 0.0F;
            entry.set("wear", static_cast<double>(wear));
            // Where the player put it, when it was moved off its slot's own
            // spot (free sticker placement, 20 Oct 2026); absent otherwise.
            // The 3D viewer draws it there.
            if (slot < item.stickerPlacements.size() && item.stickerPlacements[slot].set) {
                const StickerPlacement& placement = item.stickerPlacements[slot];
                json::Value where = json::Value::object();
                where.set("across", static_cast<double>(placement.across));
                where.set("up", static_cast<double>(placement.up));
                where.set("rotate", static_cast<double>(placement.rotate));
                where.set("size", static_cast<double>(placement.size));
                entry.set("placement", std::move(where));
            }
            stickers.push_back(std::move(entry));
        }
        return stickers;
    };
    return stickers_json;
}

// MATCH DROPS (28 Sep 2026). One row per drop, for the Home page's big
// drops feed and the after-match screen. The item's art key is handed
// out here, like every other item the page is shown, so items/images
// will serve its picture. The price is the HOST's sheet price, the same
// number that decided whether a drop is big enough for the feed, turned
// into the player's display currency.
inline auto make_drop_json(ItemImageResolver& images)
{
    const auto drop_json = [&images](const InventoryRepository::RecentDrop& drop,
                                     const CurrencyDefinition& currency) {
        images.remember(drop.item);
        json::Value row = json::Value::object();
        row.set("id", static_cast<long long>(drop.item.dbItemId));
        row.set("artKey", ItemImageResolver::cache_key(drop.item));
        row.set("name", drop.item.itemName);
        row.set("rarity", to_string(drop.item.rarity));
        row.set("statTrak", drop.item.statTrakCount >= 0);
        row.set("souvenir", drop.item.souvenir);
        const bool isSkin = effective_item_type(drop.item) == InventoryItemType::Skin
            && !cs::is_vanilla_item_name(drop.item.itemName);
        row.set("wear", isSkin ? json::Value(wear_name_for_float(drop.item.floatValue)) : json::Value());
        row.set("floatValue", isSkin ? json::Value(static_cast<double>(drop.item.floatValue)) : json::Value());
        // 18 Oct 2026: the pattern (paint seed) beside the float, for the quick
        // open's live screen and results.
        row.set("pattern", isSkin ? json::Value(static_cast<long long>(drop.item.paintSeed)) : json::Value());
        row.set("owner", drop.ownerName);
        row.set("ownerSteamId", std::to_string(drop.ownerSteamId));
        row.set("at", static_cast<long long>(drop.droppedAt));
        row.set("priceCents", drop.priceCents > 0 ? json::Value(drop.priceCents) : json::Value());
        row.set("price", drop.priceCents > 0 ? json::Value(format_currency_value(drop.priceCents, currency))
                                             : json::Value());
        return row;
    };
    return drop_json;
}

// `currency` is the caller's display currency, resolved ONCE per command
// rather than per item: display_currency() reads the launcher config off
// disk, and an inventory is hundreds of rows.
inline auto make_trade_item_json(InventoryPricing& pricing, InventoryPriceCache& prices, ItemImageResolver& images)
{
    const auto stickers_json = make_stickers_json(pricing, images);
    const auto trade_item_json = [&pricing, &prices, &images, stickers_json](
                                     const InventoryItem& item, const CurrencyDefinition& currency) {
        images.remember(item);
        json::Value row = json::Value::object();
        row.set("dbItemId", static_cast<long long>(item.dbItemId));
        row.set("artKey", ItemImageResolver::cache_key(item));
        row.set("name", item.itemName);
        row.set("rarity", to_string(item.rarity));
        // M39: what the public inventory page and the trade composer sort and
        // filter on, beyond the name.
        row.set("collection", item.collectionName);
        row.set("acquiredAt", static_cast<long long>(item.acquiredAt));
        row.set("itemType", to_string(effective_item_type(item)));
        row.set("statTrak", item.statTrakCount >= 0);
        // The count itself, for the counter on the 3D preview.
        row.set("statTrakKills", static_cast<long long>(std::max(0, item.statTrakCount)));
        row.set("souvenir", item.souvenir);
        const bool isSkin = effective_item_type(item) == InventoryItemType::Skin
            && !cs::is_vanilla_item_name(item.itemName);
        row.set("isSkin", isSkin);
        row.set("wear", isSkin ? json::Value(wear_name_for_float(item.floatValue)) : json::Value());
        row.set("floatValue", isSkin ? json::Value(static_cast<double>(item.floatValue))
                                     : json::Value());
        // 4 Oct 2026: the paint seed, so a trade or profile card can open the
        // 3D preview of somebody else's item with the pattern the game gives
        // it. Null when the host never recorded one (the owner's launcher
        // derives it from a local id this launcher cannot know).
        row.set("pattern", isSkin && item.paintSeed > 0 ? json::Value(static_cast<long long>(item.paintSeed))
                                                        : json::Value());
        const InventoryPriceCache::Price price = prices.lookup(item);
        row.set("priceCents", price.known && price.cents > 0 ? json::Value(price.cents)
                                                             : json::Value());
        // The formatted price travels with the cents, as it does on
        // inventory/list: a trade card used to fall back to printing the cents
        // as dollars, so a launcher set to pounds showed "£" in the backpack
        // and "$" on the very same item in a trade.
        row.set("price", price.known && price.cents > 0
                             ? json::Value(format_currency_value(price.cents, currency))
                             : json::Value());
        row.set("priceKnown", price.known);
        // The same sticker payload the inventory grid gets. An item wearing
        // four stickers must look like the same item on the trade screen as it
        // does in the backpack, or a player cannot tell it is the one they
        // meant.
        row.set("stickers", stickers_json(item));
        (void)pricing;
        return row;
    };
    return trade_item_json;
}

}  // namespace bridge
}  // namespace cs
