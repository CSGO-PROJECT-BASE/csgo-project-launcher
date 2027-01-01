#pragma once

// ---------------------------------------------------------------------------
// Item pricing: the rules, and the two tables they read.
//
// Extracted from GraphicalClient, where ~350 lines of pricing lived as const
// member functions over three maps. None of it touched GDI, a window or any UI
// state -- it was only there because that is where the inventory grid was.
//
// What it decides:
//   * the market hash name and paint index a CSFloat query needs, which is how
//     Doppler phases and gems sharing one name are told apart;
//   * the key an item is cached and looked up under;
//   * the local price-sheet and pattern-premium tables, from assets/*.tsv;
//   * the sticker uplift applied on top of a base price;
//   * the blue-gem tier badge.
//
// What it does NOT do: network. Resolving a price the tables do not hold is a
// CSFloat request, and each front end runs its own worker for that -- the
// classic launcher's is on the UI thread's message pump, the web host's is on
// a bridge worker. `lookup_urls` builds the requests; nothing here sends one.
// ---------------------------------------------------------------------------

#include "csgo_project/models.hpp"

#include <filesystem>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace cs {

/** A display currency. Rates are the launcher's own, not a live feed. */
struct CurrencyDefinition {
    std::string code;
    std::string name;
    std::string symbol;
    double rateFromUsd;
    int decimals;
};

/** Every currency the launcher offers, USD first. */
const std::vector<CurrencyDefinition>& supported_currencies();

/** The definition for `code`, or null. */
const CurrencyDefinition* find_currency(const std::string& code);

/** `usdCents` rendered in `currency`, converted at its stored rate. */
std::string format_currency_value(long long usdCents, const CurrencyDefinition& currency);

/** Plain USD, for when no currency has been chosen. */
std::string format_usd_cents(long long cents);

// ---------------------------------------------------------------------------
// Offset pricing: what the shop charges for something the sheet already values.
//
// THE PRICE SHEET DECIDES, and an admin may lean on it. Before this, shop
// prices were hand-typed integers in an abstract currency, and they had drifted
// into being close to INVERTED against what the items are actually worth -- the
// shelf's dearest container, at 15, was Kilowatt Case, which the sheet values
// at 14 cents, the cheapest case in the entire catalog. A price nobody can
// check is a price that stops meaning anything, one typo at a time.
//
// So nothing stores a price any more; it stores an OFFSET, and the money is
// recomputed from the sheet on every read. Regenerate the sheet and every
// shelf follows it without anybody re-saving anything.
//
// Lives here rather than in bridge_commands.cpp because there are now two
// bands with two different widths, asked about in more than one place, and a
// second copy of "what does -35% of 14 cents round to" is exactly the kind of
// duplication that ends up disagreeing with itself.
// ---------------------------------------------------------------------------

/**
 * The shelf's band. Ten percent is enough to lean on a price and not enough to
 * invent one: a shelf is a merchandising decision as well as a valuation, and a
 * case can be nudged to move it or nudged up because it is the headline.
 */
constexpr int kShopMaxOffsetPercent = 10;

/**
 * A flash round's band, and deliberately far wider.
 *
 * BEING WELL UNDER THE SHEET IS THE ENTIRE POINT OF ONE. A limited round
 * priced within ten percent of the shelf is not an event, it is a rounding
 * error with a countdown on it. Thirty-five percent is a real discount a player
 * notices, and it is still anchored to what the thing is worth -- which is what
 * the old absolute typed-in price was not.
 */
constexpr int kFlashMaxOffsetPercent = 35;

/** `percent` clamped into [-maxPercent, +maxPercent]. */
int clamp_price_offset(long long percent, int maxPercent);

/**
 * `sheetCents` nudged by `offsetPercent`, rounded to the nearest cent.
 *
 * Never returns less than 1 for a priced item: a free case is not a discount,
 * it is a button that gives away inventory.
 *
 * That floor is BELT AND BRACES rather than load-bearing, and it is worth
 * saying so. Rounding half-up already carries the smallest real case (1 cent)
 * to 1 at -35%, so no legal input reaches it -- the suite sweeps every sheet
 * price up to 200c against every legal offset to prove that. It stays because
 * the guarantee is about the RESULT, not about today's rounding: a change to
 * truncation would break it at exactly those values, and this is where it
 * would be caught.
 *
 * Returns 0 for an item the sheet cannot value at all, which callers treat as
 * "not for sale" rather than as "free".
 */
long long offset_price_cents(long long sheetCents, int offsetPercent, int maxPercent);

/**
 * The two prices a container actually sells at, each in US cents.
 *
 * `offset_price_cents` with the band already chosen, so a caller cannot pair
 * the shelf's row with the flash round's wider band by accident.
 *
 * THEY LIVE HERE, SHARED, BECAUSE TWO PROCESSES NEED THE SAME ANSWER. The
 * launcher's shop page quotes a price and the HOST charges one, and the two
 * being computed from one definition is what stops a quote and a charge coming
 * apart. (They used to be a lambda in bridge_commands.cpp, which was fine while
 * the launcher was also the thing taking the money -- it is not any more.)
 */
long long shop_price_cents(long long sheetCents, int offsetPercent);
long long flash_price_cents(long long sheetCents, int offsetPercent);

/**
 * What a sticker the sheet cannot value sells for, in US cents (6 Nov 2026).
 *
 * The studio sells every sticker in the catalog, and the sheet is the market's
 * figure, which has none for a few hundred of them: tournament stickers that
 * were never listed, kits the market has since dropped. The owner's call is to
 * sell those at a flat $5.00 rather than refuse them -- about what a mid-range
 * sticker fetches, so an unpriced one neither undercuts a priced copy nor
 * costs the earth. `sticker_sale_cents` is the one place that decision is
 * made, and it is shared for the same reason the container prices above are:
 * the launcher QUOTES it (studio/sticker-search, inventory/craft) and the host
 * CHARGES it (mint_sticker), and a quote and a charge computed from one
 * definition cannot come apart.
 */
constexpr long long kUnpricedStickerCents = 500;

/** The sheet's own figure for a sticker, or kUnpricedStickerCents when it has none. */
long long sticker_sale_cents(long long sheetCents);

// THERE IS NO KEY SURCHARGE ANY MORE (6 Nov 2026). From 12 Sep to 6 Nov 2026
// every weapon case sold with a fixed £1.50 on top of the sheet, on the
// grounds that the key is where the money is and a 14-cent case was a money
// printer. The owner has dropped it ahead of the CS2-skin and battle-pass
// work: a case now sells at the sheet's own figure, exactly as the in-game
// store and the old admin shelf always did. The key still arrives with the
// case (client_state.hpp injects it when the inventory is written); it is
// simply not priced. The two functions above are the whole of container
// pricing -- there is no named overload that adds anything by name.

/**
 * Condition multiplier for a pattern-premium price.
 *
 * The pattern sheet stores one wear-agnostic price per seed -- discovered from
 * the market's top listings, so typically the best wear -- and the item's own
 * wear scales it down from there.
 */
double wear_multiplier_for_float(float floatValue);

/** Strips the star, StatTrak and Souvenir prefixes from an item name. */
std::string normalize_item_name_prefixes(std::string value);

/** Steam market wear bucket ("Factory New", ...) -- part of the hash name. */
const char* wear_name_for_float(float floatValue);

/**
 * Whether a name can carry StatTrak at all: weapon skins and knives, never
 * gloves, stickers, containers or anything else. Asked when spawning an item
 * as well as when pricing one, which is why it is public.
 */
bool stattrak_eligible(const std::string& name);

bool cs2_item_priced_as(const InventoryItem& item, InventoryItem& out);

/** Percent-encodes one URL path/query component. */
std::string url_encode_component(const std::string& value);

/**
 * How much more a Souvenir is worth than its base skin.
 *
 * The multiple is the TOURNAMENT: a 2013 DreamHack souvenir and a 2023 one are
 * not comparable items even with the same skin and the same wear.
 */
double souvenir_tournament_multiplier(int tournamentEventId);

/**
 * Cheapest price in a CSFloat listings response, in cents; 0 when it holds
 * none. Both front ends make these requests, so both read them the same way.
 */
long long parse_first_listing_price_cents(const std::string& body);

/**
 * The CSFloat key (20 Dec 2026): set on the host only, from its
 * csgo_project_db.cfg. Never printed or logged.
 */
void set_csfloat_api_key(const std::string& key);
/** True when this process holds a CSFloat key (the host). */
bool csfloat_configured();
/**
 * The thin-market rule (20 Dec 2026, review; host setting
 * csfloat_thin_market_rule, ON by default since the owner said yes; the host sets
 * it when its list starts): a listing price only when
 * 3 listings come back, else the middle of the last 5 sales, else the sheet.
 */
void set_thin_market_rule(bool on);
bool thin_market_rule();
/** The "price" of each element of a CSFloat response's first array, in order. */
std::vector<long long> parse_element_prices_cents(const std::string& json);
/** One listings or sales answer by the thin-market rule; 0 when it gives none. */
long long thin_market_cents(const std::string& json, bool sales);
/** The Authorization header a CSFloat request needs; empty without a key. */
std::string csfloat_auth_header();

/** Where a base price came from (29 Dec 2026): our own tables, or the market (CSFloat). See souvenir_price.hpp. */
enum class BasePrice { Sheet, Market };

class InventoryPricing {
public:
    /**
     * Reads assets/price_sheet.tsv and assets/pattern_prices.tsv.
     *
     * Safe to call with a directory that has neither: the tables stay empty and
     * every price falls through to the network path, which is what a fresh
     * checkout does today.
     */
    void load(const std::filesystem::path& assetDir,
              const std::function<void(const std::string&)>& log = {});

    // -- keys ---------------------------------------------------------------

    std::string market_hash_name(const InventoryItem& item) const;
    int paint_index(const InventoryItem& item) const;
    /**
     * The paint index to DISPLAY, which falls back to a catalog lookup by name
     * when the item carries none. Distinct from paint_index, which answers
     * strictly what the item itself says -- a price query must not guess.
     */
    int display_paint_index(const InventoryItem& item) const;
    /** 0 unless the finish is one whose exact seed is priced separately. */
    int paint_seed(const InventoryItem& item) const;
    /** The cache/dedupe key: hash name, paint index and seed together. */
    std::string price_key(const InventoryItem& item) const;
    /** Key into the local sheet: prefixes stripped, star and wear kept. */
    std::string sheet_key(const InventoryItem& item) const;
    /**
     * A StatTrak's own sheet row (20 Dec 2026): the market hash name with
     * "StatTrak(TM) " kept. Empty when the item is not priced as a StatTrak
     * or is a Doppler phase. sheet_cents looks here first.
     */
    std::string stattrak_sheet_key(const InventoryItem& item) const;
    /** Counts kills and is a weapon skin or knife, not a souvenir or gloves. */
    bool stattrak_priced(const InventoryItem& item) const;
    std::string pattern_base_name(const InventoryItem& item) const;
    /** The CSFloat requests that would price this item, best first. */
    std::vector<std::string> lookup_urls(const InventoryItem& item) const;
    /** The same requests from a price_key alone; empty for a key that is not one. */
    static std::vector<std::string> csfloat_lookup_urls_for_key(const std::string& key);
    static std::vector<std::string> csfloat_urls(const std::string& marketHashName, int paintIndex);
    /** A market hash name this host's tables know (the "prices" call refuses others). */
    bool known_market_name(const std::string& marketHashName) const;
    /**
     * 20 Dec 2026 (third look): a whole price key's name and paint. The name
     * as known_market_name, and the paint 0 or one the catalog has for that
     * name -- so each Doppler phase (its own paint) passes and made-up paint
     * numbers do not. A name known only from the sheet takes any paint.
     */
    bool known_market_key(const std::string& marketHashName, int paintIndex) const;

    // -- the tables ---------------------------------------------------------

    /**
     * Price from the local sheet, or 0. For a StatTrak, its StatTrak price:
     * its own row, else the normal row times 1.50 (guns) or 1.35 (knives).
     */
    long long sheet_cents(const InventoryItem& item) const;
    /**
     * Pattern-premium price for this exact seed, already scaled by the item's
     * wear, or 0. The sheet stores one wear-agnostic price per seed. A seed
     * with no usable row but a tier in pattern_tiers.tsv is priced from its
     * tier (6 Dec 2026); see the .cpp.
     */
    long long pattern_cents(const InventoryItem& item) const;
    /** sheet_cents / pattern_cents, whichever applies; 0 when neither does. */
    long long local_cents(const InventoryItem& item) const;

    /**
     * True when the market price (CSFloat, asked by the host) comes before
     * local_cents (20 Dec 2026): every item without a pattern price of its
     * own. local_cents is then the price only when the market has none.
     */
    bool live_price_first(const InventoryItem& item) const;

    /**
     * Sheet price for a key already built by sheet_key().
     *
     * The CSFloat worker carries a key rather than an item -- by the time a
     * lookup comes back the item may be gone -- and falls back to the sheet
     * when no source had a price.
     */
    long long sheet_cents_for_key(const std::string& sheetKey) const;

    /** Display name of an applied sticker kit, or empty when unknown. */
    std::string sticker_display_name(int kitId) const;

    // -- display ------------------------------------------------------------

    /**
     * `baseCents` plus the applied stickers' uplift (and a souvenir's event
     * premium). For a StatTrak, `baseCents` is already its StatTrak price.
     */
    long long display_value_cents(const InventoryItem& item, long long baseCents) const;
    /**
     * 29 Dec 2026: the same, told where the base price came from (a market
     * price of a souvenir already holds its tournament) and what one applied
     * sticker is worth on its own. Without stickerPrice: the sheet's price.
     */
    using StickerPrice = std::function<long long(const std::string& name)>;
    long long display_value_cents(const InventoryItem& item, long long baseCents, BasePrice from,
                                  const StickerPrice& stickerPrice = {}) const;
    /** The applied stickers that add to an item's value, by name (not the ones a souvenir came with). */
    std::vector<std::string> counted_stickers(const InventoryItem& item) const;
    /**
     * The pattern badge (8 Nov 2026): a tier for that one skin (1 = the best
     * placement it can get, down to 4, or 5 on the Crimson Kimono gloves) and
     * what the special version is called ("Blue gem", "Gold cat", "Fire and
     * Ice 1st max"). Tier 0 and an empty name for everything else.
     *
     * Skins in assets/pattern_tiers.tsv take their tier from that file only.
     * Case Hardened skins that are not in it keep the old price based tier.
     */
    struct PatternTier {
        int tier = 0;
        std::string label;
    };
    PatternTier pattern_tier_info(const InventoryItem& item) const;
    /** pattern_tier_info(item).tier. */
    int pattern_tier(const InventoryItem& item) const;

    bool loaded() const { return !priceSheet_.empty() || !patternPrices_.empty(); }

private:
    /** A StatTrak's price given the normal one; see sheet_cents. */
    long long stattrak_cents(const InventoryItem& item, long long normalCents) const;
    void load_price_sheet(const std::filesystem::path& assetDir,
                          const std::function<void(const std::string&)>& log);
    void load_pattern_prices(const std::filesystem::path& assetDir,
                             const std::function<void(const std::string&)>& log);
    void load_pattern_tiers(const std::filesystem::path& assetDir,
                            const std::function<void(const std::string&)>& log);
    /** The old Case Hardened tier, from the pattern price's premium. */
    int price_pattern_tier(const InventoryItem& item) const;
    /** The tier pattern_tiers.tsv gives this item's pattern number, or 0. */
    int seed_pattern_tier(const InventoryItem& item) const;

    bool doppler_def_paint(const InventoryItem& item, int& defOut, int& paintOut) const;

    mutable std::unordered_map<std::string, int> paintIndexByName_;
    std::unordered_map<std::string, long long> priceSheet_;
    std::unordered_map<std::string, long long> patternPrices_;

    // assets/pattern_tiers.tsv. Index into patternTierGroups_ by "<skin>|<seed>".
    struct WearTier {
        std::string skin;
        PatternTier tier;
        float lowest = 0.0F;
        float highest = 0.0F;  // not included, except 1.00
    };
    std::vector<PatternTier> patternTierGroups_;
    std::unordered_map<std::string, std::size_t> patternTierBySeed_;
    std::unordered_map<std::string, bool> patternTierSkins_;      // skins the file lists by number
    std::unordered_map<std::string, PatternTier> patternTierByPhase_;  // "Sapphire", "Phase 2", ...
    std::vector<WearTier> patternTierByWear_;
};

}  // namespace cs
