#pragma once

// ---------------------------------------------------------------------------
// How the bridge prices and describes a shop row, a flash round and a season.
// Shared by the shop and the admin shop and season commands.
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

namespace cs {
namespace bridge {

/**
 * THE DEFAULT SHELF of the season-rotation editor: what a season nobody
 * curated showed, back when the shop sold four cases and four capsules.
 * No longer read by the shop (see above); admin/shop-state still offers
 * it as a starting point.
 *
 * THERE ARE NO PRICES HERE. This table used to carry a hand-typed figure
 * per container, in a currency with no exchange rate, and those figures
 * had drifted into being roughly INVERTED against what the items are
 * worth. Rows are priced from the sheet (see shop_price_cents), so this
 * is a list of WHAT is stocked and nothing about what it costs.
 *
 * Names are resolved against the real item catalog at request time and a
 * row that does not resolve is SKIPPED rather than sold -- so a shelf can
 * never offer something the grant path cannot then create.
 */
struct ShopEntry {
    const char* name;
    const char* kind;  // "case" | "capsule"
};
inline const ShopEntry kShopCatalog[] = {
    {"Community Sticker Capsule 1", "capsule"},
    {"Sticker Capsule",             "capsule"},
    {"Sticker Capsule 2",           "capsule"},
    {"Chroma 3 Case",               "case"},
    {"Prisma 2 Case",               "case"},
    {"Danger Zone Case",            "case"},
    {"Clutch Case",                 "case"},
    {"Fracture Case",               "case"},
    {"Snakebite Case",              "case"},
    {"Recoil Case",                 "case"},
    {"Revolution Case",             "case"},
    {"Dreams & Nightmares Case",    "case"},
    {"Kilowatt Case",               "case"},
};

/**
 * How many cases the shelf shows at once, curated or fallback alike.
 *
 * FOUR IS A DESIGN DECISION, not a limit of the storage: the rotation is
 * meant to be a choice an admin makes and a player can hold in their head,
 * and a wall of twelve cases is neither. It is enforced in both directions
 * -- the admin panel refuses a fifth, and the shelf truncates a rotation
 * that somehow arrived with more -- because the two run in different
 * processes and only one of them is trusted.
 */
inline constexpr std::size_t kShopCaseSlots = 4;

/**
 * ...and four capsules, for the same reason and enforced the same way.
 *
 * The capsule section used to be unbounded -- whatever the rotation
 * happened to hold -- which made the two halves of the shelf look like
 * different features. Four and four is one shelf.
 */
inline constexpr std::size_t kShopCapsuleSlots = 4;

// The default shelf as rotation rows: the first four cases, and every
// capsule. Used when a season has no curated rotation of its own.
// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
inline auto make_default_rotation()
{
    const auto default_rotation = []() {
        std::vector<ShopRotationRow> rows;
        int caseSlot = 0;
        int capsuleSlot = 0;
        for (const ShopEntry& entry : kShopCatalog) {
            const bool isCase = std::string(entry.kind) == "case";
            if (isCase && static_cast<std::size_t>(caseSlot) >= kShopCaseSlots) {
                continue;
            }
            if (!isCase && static_cast<std::size_t>(capsuleSlot) >= kShopCapsuleSlots) {
                continue;
            }
            ShopRotationRow row;
            row.kind = entry.kind;
            row.slot = isCase ? caseSlot++ : capsuleSlot++;
            row.itemName = entry.name;
            // Offset 0: the built-in shelf quotes the price sheet exactly. It
            // is a starting point, and a starting point should not also be an
            // opinion about what anything is worth.
            row.priceOffsetPercent = 0;
            rows.push_back(std::move(row));
        }
        return rows;
    };
    return default_rotation;
}

/**
 * The shelf price of one rotation row, in US cents.
 *
 * The sheet's valuation nudged by the row's offset, and the row's STORED
 * price only when the sheet has never heard of the item -- an unpriced
 * container (EMPTY1 in the sheet) still gets to be sold at whatever it was
 * last saved at, rather than silently vanishing off the shelf.
 */
// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
inline auto make_row_price_cents(InventoryPricing& pricing, AppHost& host)
{
    const auto row_price_cents = [&pricing, &host](const ShopRotationRow& row) -> long long {
        // 20 Dec 2026: this week's shop price first (host_shop_prices.hpp).
        const long long weekCents = host.inventory().shop_week_cents(row.itemName);
        const long long sheetCents = weekCents > 0 ? weekCents : pricing.sheet_cents_for_key(row.itemName);
        if (sheetCents > 0) {
            return shop_price_cents(sheetCents, row.priceOffsetPercent);
        }
        return row.price > 0 ? static_cast<long long>(row.price) : 0;
    };
    return row_price_cents;
}

/**
 * The price a flash round sells at, in US cents.
 *
 * The same shape as row_price_cents above, with the wider band: the
 * sheet's valuation nudged by the round's offset, and the row's STORED
 * price only when the sheet has never heard of the item -- which is also
 * what a round scheduled before the offset column existed keeps quoting,
 * because an offset of 0 on one of those rows would mean "full sheet
 * price" and that is emphatically not what it was scheduled at.
 */
inline auto make_flash_price_of_round(InventoryPricing& pricing, AppHost& host)
{
    const auto flash_price_of_round = [&pricing, &host](const FlashRoundRow& round) -> long long {
        // 20 Dec 2026: the round's fixed price from the host when it has one
        // (host_shop_prices.hpp), else this week's shop price, else the sheet.
        if (const long long fixedCents = host.inventory().shop_flash_cents(round); fixedCents > 0) {
            return fixedCents;
        }
        const long long weekCents = host.inventory().shop_week_cents(round.itemName);
        const long long sheetCents = weekCents > 0 ? weekCents : pricing.sheet_cents_for_key(round.itemName);
        if (sheetCents > 0) {
            return flash_price_cents(sheetCents, round.priceOffsetPercent);
        }
        return round.price > 0 ? static_cast<long long>(round.price) : 0;
    };
    return flash_price_of_round;
}

/**
 * One shelf row as the page draws it: the catalog's own name, the price,
 * the rarity edge, and the artwork key.
 *
 * Returns false when the name does not resolve against the item catalog,
 * and the caller SKIPS the row -- so the shop can never offer something
 * the grant path cannot then create.
 *
 * The artwork goes through the SAME path every other item picture in the
 * launcher uses (items/images by opaque key). The key is taken from the row
 * the grant would actually insert -- built here and thrown away -- so the
 * picture on the shelf is a picture of the thing that arrives, not of
 * something with a similar name.
 */
inline auto make_build_shop_row(AppHost& host, ItemImageResolver& images)
{
    const auto build_shop_row = [&host, &images](const std::string& name, long long priceCents,
                                                 const std::string& kind,
                                                 const CurrencyDefinition& currency,
                                                 json::Value& rowOut) {
        const cs::ItemCatalogEntry* resolved = host.state().find_catalog_entry_by_name(
            name, ClientState::CatalogFilter::ContainersOnly);
        if (resolved == nullptr) {
            return false;
        }
        rowOut = json::Value::object();
        // The CATALOG's name, not the table's: it is what the grant will look
        // up, and the two must be the same string or the shop is quoting for
        // one item and delivering another.
        rowOut.set("name", std::string(resolved->name));
        set_money(rowOut, "price", priceCents, currency);
        rowOut.set("kind", kind);
        rowOut.set("rarity", to_string(resolved->rarity));
        rowOut.set("collection", std::string(resolved->collection));
        // CS2-era containers (Kilowatt Case and later, Copenhagen 2024
        // packages and later) are sold too; the flag is what the page's
        // "CS:GO era only" switch reads.
        rowOut.set("csgoEra", is_csgo_era_container(resolved->defIndex));

        GrantSpec preview;
        preview.catalogName = std::string(resolved->name);
        preview.quantity = 1;
        std::vector<InventoryItem> previewItems;
        std::string previewError;
        if (build_grant_items(preview, previewItems, previewError) && !previewItems.empty()) {
            images.remember(previewItems.front());
            rowOut.set("artKey", ItemImageResolver::cache_key(previewItems.front()));
        } else {
            rowOut.set("artKey", std::string());
        }
        return true;
    };
    return build_shop_row;
}

// The season window as the page reads it. `now` travels with it because the
// countdown is drawn against the LAUNCHER's clock, and a page that used its
// own would drift from the launcher that will refuse a late purchase.
inline auto make_season_json()
{
    const auto season_json = [](const SeasonRow& season, std::time_t now) {
        json::Value value = json::Value::object();
        value.set("number", season.seasonNumber);
        value.set("startsAt", static_cast<long long>(season.startsAt));
        value.set("endsAt", static_cast<long long>(season.endsAt));
        value.set("now", static_cast<long long>(now));
        // The NAME travels with the window, because a season can now be named
        // by an operator and the number no longer tells you what it is called.
        // The page used to derive this itself from the number (ui/src/season.ts)
        // and would have gone on drawing "Season 4" over a season somebody had
        // renamed "Winter Cup" -- a rename nobody could see is not a rename.
        // Empty is impossible here: the launcher resolves the fallback, so the
        // page never has to.
        value.set("displayName", season.displayName.empty()
                                     ? season_name(season.seasonNumber)
                                     : season.displayName);
        return value;
    };
    return season_json;
}

}  // namespace bridge
}  // namespace cs
