// What an item is worth: price sheet, wear, patterns, stickers, StatTrak. What
// other files may use from here is listed in inventory_pricing.hpp.

#include "csgo_project/inventory_pricing.hpp"

#include "csgo_project/client_state.hpp"

#include "doppler_phase_catalog.hpp"
#include "item_catalog.hpp"
#include "base_item_catalog.hpp"
#include "csgo_project/souvenir_price.hpp"
#include "csgo_project/souvenir_sticker_kits.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <atomic>
#include <mutex>
#include <unordered_set>
#include <sstream>
#include <unordered_map>

namespace cs {
namespace {

// Applied stickers contribute a FRACTION of their own standalone price rather
// than their full value: a scraped sticker is worth nothing on resale, and a
// stack of commons does not double a rifle's price.
constexpr double kStickerValuePercent = 0.05;

// Sticker kit id -> catalog entry, for resolving applied-sticker names and
// prices. Sticker entries are catalogued with their kit id as the def_index and
// paint kit 0. Built once on first use. (ClientState has its own copy used by
// the GC parser; this one belongs to the sticker uplift below.)
const std::unordered_map<int, const cs::ItemCatalogEntry*>& sticker_kit_catalog()
{
    static const std::unordered_map<int, const cs::ItemCatalogEntry*> map = [] {
        std::unordered_map<int, const cs::ItemCatalogEntry*> result;
        for (const auto& entry : all_catalog_entries()) {
            if (entry.collection != std::string_view("Stickers")) continue;
            if (entry.defIndex == 0) continue;
            result.emplace(entry.defIndex, &entry); // first occurrence wins
        }
        return result;
    }();
    return map;
}

}  // namespace

// Percent-encodes one URL path/query component.
std::string url_encode_component(const std::string& value)
{
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size() * 3);
    for (unsigned char ch : value) {
        const bool unreserved = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                                (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' || ch == '~';
        if (unreserved) {
            out.push_back(static_cast<char>(ch));
        } else {
            out.push_back('%');
            out.push_back(hex[ch >> 4]);
            out.push_back(hex[ch & 0x0F]);
        }
    }
    return out;
}

// Condition multiplier for souvenir skins, keyed by the tournament the package
// dropped from (attribute 137 / InventoryItem.tournamentEventId). Older majors
// carry a much larger premium over the plain skin price.
double souvenir_tournament_multiplier(int tournamentEventId)
{
    switch (tournamentEventId) {
        case 1:  return 14.0; // DreamHack 2013
        case 3:  return 12.0; // EMS One Katowice 2014
        case 4:  return 8.5;  // ESL One Cologne 2014
        case 5:  return 7.5;  // DreamHack Winter 2014
        case 6:  return 6.0;  // ESL One Katowice 2015
        case 7:  return 5.5;  // ESL One Cologne 2015
        case 8:  return 5.0;  // DreamHack Cluj-Napoca 2015
        case 9:  return 4.2;  // MLG Columbus 2016
        case 10: return 3.8;  // ESL One Cologne 2016
        case 11: return 3.2;  // ELEAGUE Atlanta 2017
        case 12: return 2.8;  // PGL Krakow 2017
        case 13: return 2.6;  // ELEAGUE Boston 2018
        case 14: return 2.2;  // FACEIT London 2018
        case 15: return 2.0;  // IEM Katowice 2019
        case 16: return 1.8;  // StarLadder Berlin 2019
        case 17:              // 2020 RMR
        case 18: return 1.4;  // PGL Stockholm 2021
        case 19: return 1.3;  // PGL Antwerp 2022
        case 20:              // IEM Rio 2022
        case 21: return 1.2;  // BLAST Paris 2023
        default: return 1.1;  // newer/unknown events
    }
}

// StatTrak (20 Dec 2026, the owner: "Just take the prices from the api we set up
// for csfloat"). A StatTrak used to be the normal price plus a flat 15%.
// Now, in this order:
//  1. CSFloat, through the host (live_price_first, as for every item since
//     20 Dec 2026): the host alone asks CSFloat (HostMarketPrices) and the
//     launchers take its prices.
//  2. While CSFloat has no price for it (no listing and no sale, or CSFloat
//     cannot be reached): its own "StatTrak(TM) <name>" row in the sheet,
//     taken from CSFloat's prices (tools/stattrak_rows_from_csfloat.py).
//  3. No row either (Doppler phases, a wear nobody lists): the normal price
//     times the market's middle premium, measured on those rows against the
//     normal rows (guns about 1.5, knives about 1.35).
// Whatever CSFloat says stands: a StatTrak knife can be cheaper than the
// normal one, and a rare StatTrak many times dearer. No cap and no floor.
constexpr double kStatTrakGunFallback = 1.50;
constexpr double kStatTrakKnifeFallback = 1.35;

// Pulls the price (in cents) of the first listing out of a CSFloat listings
// response. With limit=1 and sort_by=lowest_price, the first "price" field in
// the payload is the cheapest buy-now price.
long long parse_first_listing_price_cents(const std::string& json)
{
    const std::size_t pos = json.find("\"price\":");
    if (pos == std::string::npos) {
        return 0;
    }
    std::size_t cursor = pos + 8;
    while (cursor < json.size() && (json[cursor] == ' ' || json[cursor] == '\t')) {
        ++cursor;
    }
    long long value = 0;
    bool anyDigits = false;
    while (cursor < json.size() && json[cursor] >= '0' && json[cursor] <= '9') {
        value = value * 10 + (json[cursor] - '0');
        ++cursor;
        anyDigits = true;
    }
    return anyDigits ? value : 0;
}

// The CSFloat key (20 Dec 2026, the review: it used to be written here, in
// every launcher). Only the host has it now: set_csfloat_api_key from the
// "csfloat_api_key" line of its csgo_project_db.cfg. A launcher has none,
// asks the host for prices, and never calls CSFloat itself.
namespace {
std::mutex& csfloat_key_mutex()
{
    static std::mutex mutex;
    return mutex;
}
std::string& csfloat_key()
{
    static std::string key;
    return key;
}
}  // namespace

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void set_csfloat_api_key(const std::string& key)
{
    std::lock_guard<std::mutex> lock(csfloat_key_mutex());
    csfloat_key() = key;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool csfloat_configured()
{
    std::lock_guard<std::mutex> lock(csfloat_key_mutex());
    return !csfloat_key().empty();
}

namespace {
std::atomic<bool>& thin_market_flag()
{
    static std::atomic<bool> flag{false};
    return flag;
}
}  // namespace

void set_thin_market_rule(bool on)
{
    thin_market_flag().store(on);
}

bool thin_market_rule()
{
    return thin_market_flag().load();
}

// The "price" of each element of the response's first array (20 Dec 2026):
// the listings in {"data":[{...}]}, the sales in [{...}]. Prices deeper down
// (a sticker's reference price inside a listing) are not counted.
std::vector<long long> parse_element_prices_cents(const std::string& json)
{
    std::vector<long long> prices;
    std::vector<char> stack;  // '{' or '['
    int arrayDepth = -1;      // stack size at which the first array was opened
    bool inString = false;
    bool escaped = false;
    std::string lastString;
    std::string current;
    bool expectValueFor = false;
    for (std::size_t i = 0; i < json.size(); ++i) {
        const char c = json[i];
        if (inString) {
            if (escaped) {
                escaped = false;
                current += c;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                inString = false;
                lastString = current;
            } else {
                current += c;
            }
            continue;
        }
        if (c == '"') {
            inString = true;
            current.clear();
            expectValueFor = false;
        } else if (c == ':') {
            expectValueFor = lastString == "price";
            lastString.clear();
        } else if (c == '{' || c == '[') {
            stack.push_back(c);
            if (c == '[' && arrayDepth < 0) {
                arrayDepth = static_cast<int>(stack.size());
            }
            expectValueFor = false;
        } else if (c == '}' || c == ']') {
            if (!stack.empty()) {
                stack.pop_back();
            }
            if (arrayDepth >= 0 && static_cast<int>(stack.size()) < arrayDepth) {
                break;  // the first array is done
            }
            expectValueFor = false;
        } else if (expectValueFor && c >= '0' && c <= '9') {
            long long value = 0;
            while (i < json.size() && json[i] >= '0' && json[i] <= '9') {
                value = value * 10 + (json[i] - '0');
                ++i;
            }
            --i;
            // an object directly inside the first array
            if (arrayDepth >= 0 && static_cast<int>(stack.size()) == arrayDepth + 1 && stack.back() == '{' &&
                value > 0) {
                prices.push_back(value);
            }
            expectValueFor = false;
        } else if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
            expectValueFor = false;
        }
    }
    return prices;
}

// One CSFloat answer by the thin-market rule (20 Dec 2026, review; on by
// default on the host since the owner said yes): listings count only when 3 or more come back (then the
// lowest); sales give the middle of the last 5 (3 at least); else 0, and the
// next request or the sheet answers.
long long thin_market_cents(const std::string& json, bool sales)
{
    std::vector<long long> prices = parse_element_prices_cents(json);
    if (!sales) {
        return prices.size() >= 3 ? *std::min_element(prices.begin(), prices.end()) : 0;
    }
    if (prices.size() > 5) {
        prices.resize(5);  // the newest five
    }
    if (prices.size() < 3) {
        return 0;
    }
    std::sort(prices.begin(), prices.end());
    return prices[prices.size() / 2];
}

std::string csfloat_auth_header()
{
    std::lock_guard<std::mutex> lock(csfloat_key_mutex());
    return csfloat_key().empty() ? std::string() : std::string("Authorization: ") + csfloat_key() + "\r\n";
}

// Steam market wear bucket for a float value. Part of the market hash name,
// which is why it lives with the pricing rules rather than with the card that
// prints it.
const char* wear_name_for_float(float floatValue)
{
    if (floatValue < 0.07F) return "Factory New";
    if (floatValue < 0.15F) return "Minimal Wear";
    if (floatValue < 0.38F) return "Field-Tested";
    if (floatValue < 0.45F) return "Well-Worn";
    return "Battle-Scarred";
}

double wear_multiplier_for_float(float floatValue)
{
if (floatValue < 0.07F) return 1.0;   // Factory New
if (floatValue < 0.15F) return 0.94;  // Minimal Wear
if (floatValue < 0.38F) return 0.84;  // Field-Tested
if (floatValue < 0.45F) return 0.72;  // Well-Worn
return 0.6;                           // Battle-Scarred
}

std::string normalize_item_name_prefixes(std::string value)
{
if (value.rfind("\xE2\x98\x85 ", 0) == 0) {
    value.erase(0, 4);
} else if (value.rfind("* ", 0) == 0) {
    value.erase(0, 2);
}
const std::string kStatTrak = "StatTrak\xE2\x84\xA2 ";
if (value.rfind(kStatTrak, 0) == 0) {
    value.erase(0, kStatTrak.size());
}
const std::string kSouvenir = "Souvenir ";
if (value.rfind(kSouvenir, 0) == 0) {
    value.erase(0, kSouvenir.size());
}
return trim_copy(value);
}


// -- currencies -------------------------------------------------------------

const std::vector<CurrencyDefinition>& supported_currencies()
{
    // The launcher's own rates, not a live feed: they move slowly, and a
    // display currency is a convenience rather than a quote.
    static const std::vector<CurrencyDefinition> currencies = {
        {"USD", "US Dollar", "$", 1.00, 2},
        {"EUR", "Euro", "\xE2\x82\xAC", 0.93, 2},
        {"GBP", "British Pound", "\xC2\xA3", 0.80, 2},
        {"JPY", "Japanese Yen", "\xC2\xA5", 143.00, 0},
        {"CAD", "Canadian Dollar", "C$", 1.36, 2},
        {"AUD", "Australian Dollar", "A$", 1.50, 2},
        {"CNY", "Chinese Yuan", "\xC2\xA5", 7.25, 2},
    };
    return currencies;
}

const CurrencyDefinition* find_currency(const std::string& code)
{
    for (const auto& currency : supported_currencies()) {
        if (currency.code == code) {
            return &currency;
        }
    }
    return nullptr;
}


// `usdCents` rendered in `currency`, converted at its stored rate.
std::string format_currency_value(long long usdCents, const CurrencyDefinition& currency)
{
    if (usdCents < 0) {
        usdCents = 0;
    }

    const double units = (static_cast<double>(usdCents) / 100.0) * currency.rateFromUsd;
    const double scale = std::pow(10.0, static_cast<double>(currency.decimals));
    const long long scaled = static_cast<long long>(std::llround(units * scale));
    const long long integerPart = scaled / static_cast<long long>(scale);
    const long long fractionalPart = std::llabs(scaled % static_cast<long long>(scale));

    const std::string digits = std::to_string(integerPart);
    std::string grouped;
    grouped.reserve(digits.size() + digits.size() / 3);
    int count = 0;
    for (std::size_t i = digits.size(); i-- > 0;) {
        grouped.push_back(digits[i]);
        if (++count % 3 == 0 && i > 0) {
            grouped.push_back(',');
        }
    }
    std::reverse(grouped.begin(), grouped.end());

    if (currency.decimals == 0) {
        return currency.symbol + grouped;
    }

    char fractional[16];
    // snprintf rather than sprintf_s: this file is portable, and the two are
    // identical for a bounded width like this one.
    std::snprintf(fractional, sizeof(fractional), "%0*lld", currency.decimals, fractionalPart);
    return currency.symbol + grouped + "." + fractional;
}

// Plain USD, for when no currency has been chosen.
std::string format_usd_cents(long long cents)
{
    if (cents < 0) {
        cents = 0;
    }
    const std::string digits = std::to_string(cents / 100);
    std::string grouped;
    grouped.reserve(digits.size() + digits.size() / 3);
    int count = 0;
    for (std::size_t i = digits.size(); i-- > 0;) {
        grouped.push_back(digits[i]);
        if (++count % 3 == 0 && i > 0) {
            grouped.push_back(',');
        }
    }
    std::reverse(grouped.begin(), grouped.end());
    char fractional[8];
    std::snprintf(fractional, sizeof(fractional), "%02d", static_cast<int>(cents % 100));
    return std::string("$") + grouped + "." + fractional;
}

// -- the rules --------------------------------------------------------------


// Steam market hash name for a CSFloat listings query: strips the launcher's
// Doppler phase/gem suffix (CSFloat filters those by paint_index instead),
// adds the knife/glove star and StatTrak/Souvenir prefixes, and appends the
// wear bucket derived from the item's float.
int InventoryPricing::display_paint_index(const InventoryItem& item) const
{
const int fromItem = paint_index(item);
if (fromItem > 0) {
    return fromItem;
}
if (item.itemType != cs::InventoryItemType::Skin) {
    return 0;
}
// 7 Oct 2026: guarded. This remembered-answers table is filled in from a
// function every price lookup goes through, and prices are asked for by
// several bridge workers at once (and by the host's own pricer). Two of them
// reading and adding to one table at the same moment could corrupt it and
// crash the launcher. One lock, held only for the look-up and the add; the
// walk through the catalog in between runs outside it.
static std::mutex paintIndexMutex;
{
    std::lock_guard<std::mutex> lock(paintIndexMutex);
    const auto cached = paintIndexByName_.find(item.itemName);
    if (cached != paintIndexByName_.end()) {
        return cached->second;
    }
}
int paintIndex = 0;
for (const auto& entry : all_catalog_entries()) {
    if (entry.paintKitId != 0 && entry.name == std::string_view(item.itemName)) {
        paintIndex = entry.paintKitId;
        break;
    }
}
{
    std::lock_guard<std::mutex> lock(paintIndexMutex);
    paintIndexByName_.emplace(item.itemName, paintIndex);
}
return paintIndex;
}

// CS2 looks of a normal item (11 Nov 2026), see the header. The two
// spellings in the catalogs: "<knife> | Doppler (CS2) (Phase 2)" (the other
// developer's list) and "<knife> | Doppler Phase 2 (CS2)" (the rolled list).
// Both become the stock "<knife> | Doppler (Phase 2)", and the stock row's
// paint kit replaces the CS2 one (3000 and up), so Doppler phases are keyed
// the way the sheet keys them. Anything else with the marker just loses it.
bool cs2_item_priced_as(const InventoryItem& item, InventoryItem& out)
{
    static const std::string kTag = " (CS2)";
    const std::size_t tag = item.itemName.find(kTag);
    if (tag == std::string::npos) {
        return false;
    }
    std::string name = item.itemName;
    name.erase(tag, kTag.size());
    static constexpr const char* kPhases[] = {
        "Phase 1", "Phase 2", "Phase 3", "Phase 4", "Ruby", "Sapphire", "Black Pearl", "Emerald",
    };
    for (const char* phase : kPhases) {
        const std::string bare = std::string(" ") + phase;
        if (name.size() > bare.size() && name.compare(name.size() - bare.size(), bare.size(), bare) == 0) {
            name.erase(name.size() - bare.size());
            name += std::string(" (") + phase + ")";
            break;
        }
    }

    // Stock name -> stock paint kit, built once. The phase rows come first:
    // the main catalog only has the collapsed "<knife> | Doppler" row.
    static const std::unordered_map<std::string, int> stockPaintKits = [] {
        std::unordered_map<std::string, int> kits;
        for (const auto& entry : cs::DOPPLER_PHASE_CATALOG) {
            kits.emplace(std::string(entry.name), entry.paintKitId);
        }
        for (const auto& entry : all_catalog_entries()) {
            kits.emplace(std::string(entry.name), entry.paintKitId);
        }
        return kits;
    }();

    out = item;
    out.itemName = name;
    const auto stock = stockPaintKits.find(name);
    if (stock != stockPaintKits.end()) {
        out.paintKit = stock->second;
    } else if (out.paintKit >= 3000) {
        out.paintKit = 0;  // a CS2-only id the stock tables do not know
    }
    return true;
}

// The name the market uses for an item.
std::string InventoryPricing::market_hash_name(const InventoryItem& item) const
{
    std::string name = item.itemName;
    static constexpr const char* kPhaseSuffixes[] = {
        " (Phase 1)", " (Phase 2)", " (Phase 3)", " (Phase 4)",
        " (Ruby)", " (Sapphire)", " (Black Pearl)", " (Emerald)",
    };
    for (const char* suffix : kPhaseSuffixes) {
        const std::size_t suffixLength = std::string(suffix).size();
        if (name.size() > suffixLength && name.compare(name.size() - suffixLength, suffixLength, suffix) == 0) {
            name.erase(name.size() - suffixLength);
            break;
        }
    }

    std::string prefix;
    const cs::InventoryItemType type = effective_item_type(item);
    if (type == cs::InventoryItemType::Skin && item.rarity == cs::RarityTier::Extraordinary) {
        prefix += "\xE2\x98\x85 "; // Unicode star used by knife/glove hash names.
    }
    if (item.statTrakCount >= 0) {
        prefix += "StatTrak\xE2\x84\xA2 "; // trademark sign
    } else if (item.souvenir) {
        prefix = "Souvenir " + prefix;
    }

    std::string out = prefix + name;
    // A vanilla knife is "★ Karambit" on the market, with no wear: it has no
    // finish to wear. A base weapon has no listing at all and gets no price.
    // Patches (11 Nov 2026) are typed as skins but have no wear on the market
    // ("Patch | Howl"), so they get no wear bucket either.
    if (type == cs::InventoryItemType::Skin && !cs::is_vanilla_item_name(name) &&
        name.rfind("Patch | ", 0) != 0) {
        out += " (";
        out += wear_name_for_float(item.floatValue);
        out += ")";
    }
    return out;
}

// Paint index used for CSFloat pricing. Items unboxed in-game carry the
// real paint kit id in paintKit, but items added via the inventory search
// store 0 there — for those, recover the paint index by exact name match
// against the Doppler phase catalog so gems (Sapphire/Ruby/Emerald/Black
// Pearl) and phases are priced against the correct listings.
int InventoryPricing::paint_index(const InventoryItem& item) const
{
    if (item.paintKit > 0) {
        return item.paintKit;
    }
    if (effective_item_type(item) != cs::InventoryItemType::Skin) {
        return 0;
    }
    for (const auto& entry : cs::DOPPLER_PHASE_CATALOG) {
        if (entry.name == std::string_view(item.itemName)) {
            return entry.paintKitId;
        }
    }
    return 0;
}

// Paint index shown on inventory cards. Prefers the item's own paint kit
// (set for every item parsed back from the GC file), then the Doppler
// phase catalog, then an exact display-name match against the item
// catalog for search-added items that never round-tripped yet.


// Finishes whose look (and therefore market value) actually depends on the
// pattern ID. Only these get the seed-filtered listings query; everything
// else skips it so each ordinary item costs one request instead of three.
static bool is_pattern_priced_finish(const std::string& itemName)
{
    static constexpr const char* kPatternFinishes[] = {
        "Case Hardened",  // blue gems
        "Heat Treated",   // blue gems
        "Fade",           // fade percentage (also Marble/Amber/Acid Fade,
                          // e.g. Marble Fade "Fire & Ice")
        "Crimson Web",    // web count/placement
        "Slaughter",      // heart / diamond patterns
        "Kami",           // Five-SeveN | Kami face pattern
        "Doppler",        // within-phase patterns (also Gamma Doppler,
                          // e.g. Phase 2 pink galaxy / max pink)
    };
    for (const char* finish : kPatternFinishes) {
        if (itemName.find(finish) != std::string::npos) {
            return true;
        }
    }
    return false;
}

// Pattern ID (paint seed) used for CSFloat pricing. Only pattern-priced
// finishes return a seed; for everything else the pattern does not change
// the skin, so no seed-filtered request is made. Mirrors the GC file
// writer: an explicit seed wins, otherwise the seed the game derives from
// the item id is used, so pricing matches the pattern shown in-game.
int InventoryPricing::paint_seed(const InventoryItem& item) const
{
    if (effective_item_type(item) != cs::InventoryItemType::Skin) {
        return 0;
    }
    if (!is_pattern_priced_finish(item.itemName)) {
        return 0;
    }
    return item.paintSeed > 0 ? item.paintSeed : (item.itemId % 1000) + 1;
}

// Cache/dedupe key for a price lookup. The paint index distinguishes
// Doppler phases and gems (Sapphire/Ruby/Emerald/Black Pearl) sharing one
// market hash name; the paint seed distinguishes pattern-priced items.
std::string InventoryPricing::price_key(const InventoryItem& item) const
{
    if (InventoryItem stock; cs2_item_priced_as(item, stock)) {
        return price_key(stock);
    }
    // 20 Dec 2026 (review): the seed is part of the key only when we have a
    // pattern price for it, which is then the price and never asked of the
    // market. Every other copy of a finish shares one market price: one
    // seller's listing of one seed is never the price.
    const int seed = paint_seed(item) > 0 && pattern_cents(item) > 0 ? paint_seed(item) : 0;
    return market_hash_name(item) + "|p" + std::to_string(paint_index(item)) + "|s" + std::to_string(seed);
}

// 20 Dec 2026 (review): a name the host's own tables know, for the "prices"
// call: the market hash name itself is a sheet row, or with its "Souvenir ",
// star, "StatTrak(TM) " and wear taken off it is a catalog item. Made-up names
// are refused before anything is asked of CSFloat.
namespace {
// 20 Dec 2026 (third look): a catalog name as the market spells it, the way
// market_hash_name and cs2_item_priced_as do: no " (CS2)", and a Doppler's
// phase ending ("(Phase 2)", "Phase 2", "(Ruby)") taken off. Every phase of
// one knife shares the market name; the paint tells the phases apart.
std::string catalog_market_base(std::string_view catalogName)
{
    std::string name(catalogName);
    static const std::string kTag = " (CS2)";
    if (const std::size_t tag = name.find(kTag); tag != std::string::npos) {
        name.erase(tag, kTag.size());
    }
    if (name.find("Doppler") == std::string::npos) {
        return name;
    }
    static constexpr const char* kPhases[] = {
        "Phase 1", "Phase 2", "Phase 3", "Phase 4", "Ruby", "Sapphire", "Black Pearl", "Emerald",
    };
    for (const char* phase : kPhases) {
        for (const std::string& ending : {std::string(" (") + phase + ")", std::string(" ") + phase}) {
            if (name.size() > ending.size() &&
                name.compare(name.size() - ending.size(), ending.size(), ending) == 0) {
                name.erase(name.size() - ending.size());
                return name;
            }
        }
    }
    return name;
}

// Every catalog name (market spelling) and the paints the catalog has for it.
const std::unordered_map<std::string, std::unordered_set<int>>& catalog_market_paints()
{
    static const std::unordered_map<std::string, std::unordered_set<int>> paints = [] {
        std::unordered_map<std::string, std::unordered_set<int>> out;
        for (const auto& entry : all_catalog_entries()) {
            auto& set = out[catalog_market_base(entry.name)];
            if (entry.paintKitId > 0) {
                set.insert(entry.paintKitId);
            }
        }
        // A CS2 Doppler is priced as its stock phase (cs2_item_priced_as).
        for (const auto& entry : cs::DOPPLER_PHASE_CATALOG) {
            out[catalog_market_base(entry.name)].insert(entry.paintKitId);
        }
        return out;
    }();
    return paints;
}

// The market name with "Souvenir ", the star, "StatTrak(TM) " and the wear taken off.
std::string market_base_of(const std::string& marketHashName)
{
    std::string base = marketHashName;
    for (const char* prefix : {"Souvenir ", "\xE2\x98\x85 ", "StatTrak\xE2\x84\xA2 "}) {
        const std::string text(prefix);
        if (base.rfind(text, 0) == 0) {
            base.erase(0, text.size());
        }
    }
    for (const char* wear : {" (Factory New)", " (Minimal Wear)", " (Field-Tested)", " (Well-Worn)", " (Battle-Scarred)"}) {
        const std::string text(wear);
        if (base.size() > text.size() && base.compare(base.size() - text.size(), text.size(), text) == 0) {
            base.erase(base.size() - text.size());
            break;
        }
    }
    return base;
}
}  // namespace

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool InventoryPricing::known_market_key(const std::string& marketHashName, int paintIndex) const
{
    if (paintIndex < 0 || !known_market_name(marketHashName)) {
        return false;
    }
    if (paintIndex == 0) {
        return true;
    }
    const auto& paints = catalog_market_paints();
    auto found = paints.find(marketHashName);
    if (found == paints.end()) {
        found = paints.find(market_base_of(marketHashName));
    }
    if (found == paints.end()) {
        return true;  // known from the sheet alone: the catalog says nothing about its paints
    }
    return found->second.count(paintIndex) != 0;
}

// A market hash name this host's tables know (the "prices" call refuses others).
bool InventoryPricing::known_market_name(const std::string& marketHashName) const
{
    if (marketHashName.empty() || marketHashName.size() > 200) {
        return false;
    }
    if (priceSheet_.count(marketHashName) != 0) {
        return true;
    }
    // The name as it is first ("StatTrak(TM) Radicals Box" is itself a catalog
    // name), then with its prefixes and wear taken off.
    const auto& catalog = catalog_market_paints();
    if (catalog.count(marketHashName) != 0) {
        return true;
    }
    const std::string base = market_base_of(marketHashName);
    return catalog.count(base) != 0 || priceSheet_.count(base) != 0;
}


// A glove item ("<glove type> | <finish>" or "Hand Wraps | <finish>").
// Knives and weapon skins never contain either token, so a name test is
// enough. Gloves are priced by paint kit id (see price_sheet_key).
static bool is_glove(const std::string& name)
{
    return name.find("Gloves") != std::string::npos ||
           name.rfind("Hand Wraps", 0) == 0;
}

// StatTrak™ exists for weapon skins and knives only — never gloves,
// stickers, containers or other item types.
bool stattrak_eligible(const std::string& name)
{
    return cs::inventory_item_type_from_name(name) == cs::InventoryItemType::Skin && !is_glove(name);
}

// A Doppler / Gamma Doppler knife. Every phase and gem shares the one market
// hash name "<knife> | Doppler", so the price is keyed by the phase's paint
// kit id instead (see price_sheet_key).
static bool is_doppler(const std::string& name)
{
    return name.find("Doppler") != std::string::npos;
}

// Resolve (def_index, phase paint kit) for a Doppler item from the phase
// catalog. Phase paint kits are shared across knives (Bayonet and Karambit
// Phase 2 are both 419), so the def_index is needed to key a phase uniquely.
bool InventoryPricing::doppler_def_paint(const InventoryItem& item, int& defOut, int& paintOut) const
{
    const std::string normalizedName = normalize_item_name_prefixes(item.itemName);
    for (const auto& entry : cs::DOPPLER_PHASE_CATALOG) {
        if (entry.name == std::string_view(normalizedName)) {
            defOut = entry.defIndex;
            paintOut = item.paintKit > 0 ? item.paintKit : entry.paintKitId;
            return defOut > 0 && paintOut > 0;
        }
    }
    return false;
}

// Key into the backup price sheet: the item's market hash name with the
// StatTrak/Souvenir prefixes stripped (the sheet stores the base tradeable
// price) but the knife/glove star and wear bucket kept, so a fallback still
// distinguishes wears. Mirrors tools/generate_price_sheet.ps1.
std::string InventoryPricing::sheet_key(const InventoryItem& item) const
{
    // Gloves: the generated catalog stores internal finish names (e.g.
    // "Driver Gloves | Slick Black") that do not match the Steam market
    // hash names, so a name-based lookup always misses and gloves show no
    // price. Their paint kit id is unambiguous, so key gloves by paint kit
    // id + wear instead. The sheet generator emits the matching
    // "GLOVE|<paintKitId>|<wear>" rows, matched to SteamWebAPI by paintindex.
    if (is_glove(item.itemName)) {
        const int paintKit = display_paint_index(item);
        if (paintKit > 0) {
            return std::string("GLOVE|") + std::to_string(paintKit) + "|" +
                   wear_name_for_float(item.floatValue);
        }
    }
    // Doppler / Gamma Doppler: every phase & gem collapses into one market
    // hash name, so a name lookup gives all phases the same (wrong) price.
    // Key each phase by def_index + phase paint kit instead; the sheet has
    // "DOPPLER|<def>|<paintKit>" rows filled per phase from CSFloat.
    if (is_doppler(item.itemName)) {
        int def = 0;
        int paint = 0;
        if (doppler_def_paint(item, def, paint)) {
            return std::string("DOPPLER|") + std::to_string(def) + "|" + std::to_string(paint);
        }
    }
    // Not a skin (11 Nov 2026): the sheet keys cases, capsules, stickers,
    // agents, graffiti and music kits by their own plain name. Stripping
    // "Souvenir " and "StatTrak(TM) " below is only right for the prefixes a
    // skin's hash name gets, and it was cutting them out of real names: every
    // "<event> <map> Souvenir Package" and the "StatTrak(TM) Radicals Box" were
    // looked up under a name the sheet does not have, so they showed no value.
    if (effective_item_type(item) != cs::InventoryItemType::Skin) {
        return item.itemName;
    }
    std::string name = market_hash_name(item);
    static const std::string kStatTrak = "StatTrak\xE2\x84\xA2 ";
    static const std::string kSouvenir = "Souvenir ";
    for (std::size_t pos; (pos = name.find(kStatTrak)) != std::string::npos;) {
        name.erase(pos, kStatTrak.size());
    }
    for (std::size_t pos; (pos = name.find(kSouvenir)) != std::string::npos;) {
        name.erase(pos, kSouvenir.size());
    }
    return name;
}

// Whether an item is priced as a StatTrak (20 Dec 2026): it counts kills, it
// is a weapon skin or a knife, and not a souvenir (a souvenir is never one).
bool InventoryPricing::stattrak_priced(const InventoryItem& item) const
{
    return item.statTrakCount >= 0 && !item.souvenir &&
           effective_item_type(item) == cs::InventoryItemType::Skin && !is_glove(item.itemName);
}

// The sheet row of a StatTrak: its market hash name, StatTrak(TM) and all
// ("StatTrak(TM) AK-47 | Redline (Field-Tested)", "<star> StatTrak(TM)
// Karambit | Fade (Factory New)"). Empty for anything not priced as a
// StatTrak, and for Doppler phases, which the market does not price apart.
std::string InventoryPricing::stattrak_sheet_key(const InventoryItem& item) const
{
    if (!stattrak_priced(item) || is_doppler(item.itemName)) {
        return std::string();
    }
    return market_hash_name(item);
}

// A StatTrak's price when CSFloat's live one is not known: its own row as
// CSFloat priced it, cheaper than the normal skin or not; else the normal
// price times the market's middle premium (see the top of this file).
// 0 when neither is known.
long long InventoryPricing::stattrak_cents(const InventoryItem& item, long long normalCents) const
{
    const std::string key = stattrak_sheet_key(item);
    if (!key.empty()) {
        const auto found = priceSheet_.find(key);
        if (found != priceSheet_.end() && found->second > 0) {
            return found->second;
        }
    }
    if (normalCents <= 0) {
        return 0;
    }
    const double fallback = item.rarity == cs::RarityTier::Extraordinary || item.itemName.find("\xE2\x98\x85") == 0
                                ? kStatTrakKnifeFallback
                                : kStatTrakGunFallback;
    return std::llround(static_cast<double>(normalCents) * fallback);
}

// Ordered lookup chain for one item. Each URL is tried until a price is
// found:
//   1. cheapest buy-now listing with the same pattern ID (paint seed),
//   2. cheapest buy-now listing for the same finish/wear (pattern relaxed;
//      the sales-history endpoint cannot filter by seed, verified live),
//   3. most recent historic sale for the item.
// paint_index is kept on every request so Doppler gems/phases never mix.
std::vector<std::string> InventoryPricing::lookup_urls(const InventoryItem& item) const
{
    if (InventoryItem stock; cs2_item_priced_as(item, stock)) {
        return lookup_urls(stock);  // CSFloat has no "(CS2)" listings
    }
    return csfloat_urls(market_hash_name(item), paint_index(item));
}

// The same requests from a price_key ("<market hash name>|p<paint>|s<seed>"),
// for the host's "prices" call (20 Dec 2026): a launcher sends keys, not items.
// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::vector<std::string> InventoryPricing::csfloat_lookup_urls_for_key(const std::string& key)
{
    const std::size_t seedAt = key.rfind("|s");
    const std::size_t paintAt = seedAt == std::string::npos ? std::string::npos : key.rfind("|p", seedAt);
    if (paintAt == std::string::npos || paintAt == 0) {
        return {};
    }
    const std::string paintText = key.substr(paintAt + 2, seedAt - paintAt - 2);
    const std::string seedText = key.substr(seedAt + 2);
    const auto all_digits = [](const std::string& text) {
        return !text.empty() && text.size() < 10 &&
               std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; });
    };
    if (!all_digits(paintText) || !all_digits(seedText)) {
        return {};
    }
    return csfloat_urls(key.substr(0, paintAt), std::atoi(paintText.c_str()));
}

// The requests for one finish (20 Dec 2026, review): never by seed. The
// cheapest buy-now listings (three of them with the thin-market rule on, see
// thin_market_rule), then the sales history.
std::vector<std::string> InventoryPricing::csfloat_urls(const std::string& marketHashName, int paintIndex)
{
    const std::string encodedName = url_encode_component(marketHashName);
    const std::string paintIndexParam = paintIndex > 0 ? "&paint_index=" + std::to_string(paintIndex) : std::string();

    const std::string listingsBase = std::string("https://csfloat.com/api/v1/listings?limit=") +
                                     (thin_market_rule() ? "3" : "1") +
                                     "&type=buy_now&sort_by=lowest_price&market_hash_name=" + encodedName +
                                     paintIndexParam;

    std::vector<std::string> urls;
    urls.push_back(listingsBase);

    std::string salesUrl = "https://csfloat.com/api/v1/history/" + encodedName + "/sales";
    if (paintIndex > 0) {
        salesUrl += "?paint_index=" + std::to_string(paintIndex);
    }
    urls.push_back(salesUrl);
    return urls;
}

// Display name of an applied sticker kit ("Sticker | <name> | <event>"),
// or an empty string when the kit id is not in the catalog.
std::string InventoryPricing::sticker_display_name(int kitId) const
{
    if (kitId <= 0) {
        return std::string();
    }
    const auto it = sticker_kit_catalog().find(kitId);
    return it != sticker_kit_catalog().end() ? std::string(it->second->name) : std::string();
}

// Item value including the applied-sticker uplift: each applied sticker adds
// kStickerValuePercent of the sticker's own standalone market price (not a
// flat fraction of the skin), so a skin wearing an expensive sticker is
// worth more than the same skin wearing a cheap one.
//
// Souvenirs (12 Nov 2026). A souvenir is worth the souvenir itself:
//  - The stickers its package put on the gun (the Katowice 2014 team foils,
//    the gold team stickers of later events and so on) add nothing. On the
//    market a souvenir is sold with them, so they are already in its price.
//    Their sheet prices are guesses, as nobody ever sold most of them on
//    their own, and those guesses stay for the sticker studio only. A sticker
//    a player adds to a souvenir afterwards still counts as normal.
//  - The tournament multiplier is for the gun only. It used to scale the
//    sticker value too, which made EMS One 2014 souvenirs worth silly money.
//  - 29 Dec 2026: and only on a sheet price (souvenir_price.hpp).
std::vector<std::string> InventoryPricing::counted_stickers(const InventoryItem& item) const
{
    std::vector<std::string> names;
    if (effective_item_type(item) != cs::InventoryItemType::Skin) {
        return names;
    }
    for (int kit : item.stickerKits) {
        if (kit <= 0) {
            continue;
        }
        if (item.souvenir && is_souvenir_package_sticker(kit, item.tournamentEventId)) {
            continue;  // came with the souvenir: part of its own price
        }
        if (std::string name = sticker_display_name(kit); !name.empty()) {
            names.push_back(std::move(name));
        }
    }
    return names;
}

long long InventoryPricing::display_value_cents(const InventoryItem& item, long long baseCents) const
{
    return display_value_cents(item, baseCents, BasePrice::Sheet);
}

// `baseCents` plus the applied stickers' uplift (and a souvenir's event
// premium). For a StatTrak, `baseCents` is already its StatTrak price.
long long InventoryPricing::display_value_cents(const InventoryItem& item, long long baseCents, BasePrice from,
                                                const StickerPrice& stickerPrice) const
{
    if (effective_item_type(item) != cs::InventoryItemType::Skin) {
        return baseCents;
    }
    long long upliftCents = 0;
    for (const std::string& name : counted_stickers(item)) {
        // A sticker's sheet row is its bare name (no wear bucket).
        const long long alone = stickerPrice ? stickerPrice(name) : sheet_cents_for_key(name);
        upliftCents += std::llround(static_cast<double>(alone) * kStickerValuePercent);
    }
    // Condition multipliers: a souvenir's tournament premium scales the gun
    // only, then any added stickers come on top. A StatTrak's base is already
    // its StatTrak price (20 Dec 2026): sheet_cents gives the StatTrak row and
    // CSFloat is asked for the StatTrak name, so nothing is added here.
    return std::llround(static_cast<double>(baseCents) * souvenir_factor(item, from) + static_cast<double>(upliftCents));
}

// Base market hash name used to key pattern (paint-seed) price overrides:
// the ordinary price sheet key with the trailing " (Wear)" bucket removed,
// since a pattern premium (blue gem, 100% fade, Fire & Ice, ...) is quoted
// per pattern rather than per wear. Mirrors assets/pattern_prices.tsv.
std::string InventoryPricing::pattern_base_name(const InventoryItem& item) const
{
    std::string name = sheet_key(item);
    if (!name.empty() && name.back() == ')') {
        const auto paren = name.rfind(" (");
        if (paren != std::string::npos) {
            name.erase(paren);
        }
    }
    return name;
}

// Pattern-premium tier for the badge shown on inventory cards. 0 = no
// premium pattern; 1-3 = tier. Only Case Hardened skins get a badge (blue
// gem tiers); other pattern-priced finishes are priced but not badged.
// Derived from the pattern price's premium over the item's normal per-wear
// sheet price, so it tracks the market instead of a hand-maintained table:
//   T1: >= 10x the normal price (or >= $10,000)  — e.g. #1 blue gems
//   T2: >=  4x the normal price (or >=  $3,000)
//   T3: any other pattern-priced seed (>= ~1.35x, the discovery threshold)
int InventoryPricing::price_pattern_tier(const InventoryItem& item) const
{
    if (item.itemName.find("Case Hardened") == std::string::npos) {
        return 0;
    }
    const int seed = paint_seed(item);
    if (seed <= 0) {
        return 0;
    }
    const auto patternIt = patternPrices_.find(
        pattern_base_name(item) + "|" + std::to_string(seed));
    if (patternIt == patternPrices_.end() || patternIt->second <= 0) {
        return 0;
    }
    const long long patternCents = patternIt->second;
    long long baseCents = 0;
    const auto sheetIt = priceSheet_.find(sheet_key(item));
    if (sheetIt != priceSheet_.end() && sheetIt->second > 0) {
        baseCents = sheetIt->second;
    }
    const double ratio = baseCents > 0
        ? static_cast<double>(patternCents) / static_cast<double>(baseCents)
        : 0.0;
    if (ratio >= 10.0 || patternCents >= 1000000) {
        return 1;
    }
    if (ratio >= 4.0 || patternCents >= 300000) {
        return 2;
    }
    return 3;
}

namespace {

// The skin a pattern tier row names: no star, StatTrak or Souvenir, and no
// Doppler phase or "(CS2)" marker on the end. "★ StatTrak™ Bayonet | Doppler
// (CS2) (Phase 2)" -> "Bayonet | Doppler".
std::string pattern_tier_skin(const std::string& itemName, std::string* phaseOut)
{
    std::string name = normalize_item_name_prefixes(itemName);
    static constexpr const char* kPhases[] = {
        "Phase 1", "Phase 2", "Phase 3", "Phase 4", "Ruby", "Sapphire", "Black Pearl", "Emerald",
    };
    for (const char* phase : kPhases) {
        const std::string suffix = std::string(" (") + phase + ")";
        if (name.size() > suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0) {
            name.erase(name.size() - suffix.size());
            if (phaseOut != nullptr) {
                *phaseOut = phase;
            }
            break;
        }
    }
    const std::string cs2 = " (CS2)";
    if (name.size() > cs2.size() && name.compare(name.size() - cs2.size(), cs2.size(), cs2) == 0) {
        name.erase(name.size() - cs2.size());
    }
    return name;
}

// The Doppler phase a paint kit id stands for, for items named just
// "<knife> | Doppler" (the phase is in the paint kit, not the name). The same
// ids as doppler_finish_table() in gc_item_mapping.cpp.
const char* doppler_phase_for_paint_kit(int paintKit)
{
    switch (paintKit) {
    case 415: return "Ruby";
    case 416: case 619: return "Sapphire";
    case 417: case 617: return "Black Pearl";
    case 568: case 1119: return "Emerald";
    case 418: case 569: case 852: case 1120: return "Phase 1";
    case 419: case 570: case 618: case 853: case 1121: return "Phase 2";
    case 420: case 571: case 854: case 1122: return "Phase 3";
    case 421: case 572: case 855: case 1123: return "Phase 4";
    default: return nullptr;
    }
}

}  // namespace

// What is special about an item's pattern, such as the phase of a Doppler or how
// blue a case hardened is.
InventoryPricing::PatternTier InventoryPricing::pattern_tier_info(const InventoryItem& item) const
{
    if (InventoryItem stock; cs2_item_priced_as(item, stock)) {
        return pattern_tier_info(stock);
    }
    if (effective_item_type(item) != cs::InventoryItemType::Skin) {
        return {};
    }
    std::string phase;
    const std::string skin = pattern_tier_skin(item.itemName, &phase);

    // Doppler and Gamma Doppler: the phase, not the pattern number.
    if (skin.find("Doppler") != std::string::npos && !patternTierByPhase_.empty()) {
        if (phase.empty()) {
            const char* fromKit = doppler_phase_for_paint_kit(display_paint_index(item));
            if (fromKit != nullptr) {
                phase = fromKit;
            }
        }
        const auto found = patternTierByPhase_.find(phase);
        return found != patternTierByPhase_.end() ? found->second : PatternTier{};
    }

    // Wear based (the Blackiimov).
    for (const WearTier& wear : patternTierByWear_) {
        if (wear.skin == skin && item.floatValue >= wear.lowest &&
            (item.floatValue < wear.highest || (wear.highest >= 1.0F && item.floatValue <= 1.0F))) {
            return wear.tier;
        }
    }

    // By pattern number. The same seed the card shows: an explicit seed, or
    // the one the game derives from the item id.
    if (patternTierSkins_.count(skin) != 0) {
        const int seed = item.paintSeed > 0 ? item.paintSeed : (item.itemId % 1000) + 1;
        const auto found = patternTierBySeed_.find(skin + "|" + std::to_string(seed));
        if (found != patternTierBySeed_.end() && found->second < patternTierGroups_.size()) {
            return patternTierGroups_[found->second];
        }
        return {};  // listed skin, ordinary pattern: no badge
    }

    // Not in the file: Case Hardened keeps the price based tier.
    PatternTier fromPrice;
    fromPrice.tier = price_pattern_tier(item);
    if (fromPrice.tier > 0) {
        fromPrice.label = "Blue gem";
    }
    return fromPrice;
}

int InventoryPricing::pattern_tier(const InventoryItem& item) const
{
    return pattern_tier_info(item).tier;
}


// -- the tables -------------------------------------------------------------


// Reads the price list from its file.
void InventoryPricing::load_price_sheet(const std::filesystem::path& assetDir,
                      const std::function<void(const std::string&)>& log)
{
    const std::filesystem::path path = assetDir / "price_sheet.tsv";
    std::ifstream input(path);
    if (!input) {
        if (log) log("price sheet not found at " + path.string());
        return;
    }
    std::size_t skipped = 0;
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const std::size_t tab = line.find('\t');
        if (tab == std::string::npos) {
            continue;
        }
        std::string key = line.substr(0, tab);
        std::string value = line.substr(tab + 1);
        while (!key.empty() && (key.front() == ' ' || key.front() == '\t')) {
            key.erase(key.begin());
        }
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) {
            key.pop_back();
        }
        while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
            value.erase(value.begin());
        }
        while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) {
            value.pop_back();
        }
        if (key.empty() || value.empty() || value == "EMPTY1") {
            ++skipped;
            continue;
        }
        char* endp = nullptr;
        const long long cents = std::strtoll(value.c_str(), &endp, 10);
        if (endp != value.c_str() && cents > 0) {
            priceSheet_[key] = cents;
        } else {
            ++skipped;
        }
    }
    if (log) log("price sheet loaded entries=" + std::to_string(priceSheet_.size()) +
              " unfilled=" + std::to_string(skipped));
}

// Reads the list of prices for rare patterns.
void InventoryPricing::load_pattern_prices(const std::filesystem::path& assetDir,
                         const std::function<void(const std::string&)>& log)
{
    const std::filesystem::path path = assetDir / "pattern_prices.tsv";
    std::ifstream input(path);
    if (!input) {
        if (log) log("pattern price sheet not found at " + path.string());
        return;
    }
    std::size_t skipped = 0;
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const std::size_t tab1 = line.find('\t');
        if (tab1 == std::string::npos) {
            continue;
        }
        const std::size_t tab2 = line.find('\t', tab1 + 1);
        if (tab2 == std::string::npos) {
            continue;
        }
        std::string name = line.substr(0, tab1);
        std::string seed = line.substr(tab1 + 1, tab2 - tab1 - 1);
        std::string value = line.substr(tab2 + 1);
        auto trim = [](std::string& s) {
            while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
            while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
        };
        trim(name);
        trim(seed);
        trim(value);
        if (name.empty() || seed.empty() || value.empty() || value == "EMPTY1") {
            ++skipped;
            continue;
        }
        char* seedEnd = nullptr;
        const long long seedNum = std::strtoll(seed.c_str(), &seedEnd, 10);
        char* endp = nullptr;
        const long long cents = std::strtoll(value.c_str(), &endp, 10);
        if (seedEnd != seed.c_str() && seedNum >= 0 && endp != value.c_str() && cents > 0) {
            patternPrices_[name + "|" + std::to_string(seedNum)] = cents;
        } else {
            ++skipped;
        }
    }
    if (log) log("pattern price sheet loaded entries=" + std::to_string(patternPrices_.size()) +
              " unfilled=" + std::to_string(skipped));
}

// assets/pattern_tiers.tsv (8 Nov 2026), built from the "Rare Skin Patterns
// and Tiers" doc by tools/make_pattern_tiers.py. Format in the file's header.
void InventoryPricing::load_pattern_tiers(const std::filesystem::path& assetDir,
                                          const std::function<void(const std::string&)>& log)
{
    const std::filesystem::path path = assetDir / "pattern_tiers.tsv";
    std::ifstream input(path);
    if (!input) {
        if (log) log("pattern tiers not found at " + path.string() + " - only Case Hardened gets a badge");
        return;
    }
    const auto split = [](const std::string& text, char separator) {
        std::vector<std::string> parts;
        std::string part;
        std::istringstream stream(text);
        while (std::getline(stream, part, separator)) {
            while (!part.empty() && (part.front() == ' ' || part.front() == '\t')) part.erase(part.begin());
            while (!part.empty() && (part.back() == ' ' || part.back() == '\t')) part.pop_back();
            parts.push_back(part);
        }
        return parts;
    };
    std::size_t skipped = 0;
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const std::vector<std::string> cells = split(line, '\t');
        if (cells.size() < 5 || cells[1].empty()) {
            ++skipped;
            continue;
        }
        PatternTier tier;
        tier.tier = std::atoi(cells[2].c_str());
        tier.label = cells[3];
        if (tier.tier < 1 || tier.tier > 9) {
            ++skipped;
            continue;
        }
        const std::string& kind = cells[0];
        if (kind == "seed") {
            const std::size_t group = patternTierGroups_.size();
            patternTierGroups_.push_back(tier);
            patternTierSkins_[cells[1]] = true;
            for (const std::string& seedText : split(cells[4], ',')) {
                char* end = nullptr;
                const long seed = std::strtol(seedText.c_str(), &end, 10);
                if (end == seedText.c_str() || seed < 0 || seed > 1000) {
                    ++skipped;
                    continue;
                }
                const std::string key = cells[1] + "|" + std::to_string(seed);
                const auto existing = patternTierBySeed_.find(key);
                // A number in two groups of one skin keeps the better tier.
                if (existing == patternTierBySeed_.end() || patternTierGroups_[existing->second].tier > tier.tier) {
                    patternTierBySeed_[key] = group;
                }
            }
        } else if (kind == "phase") {
            for (const std::string& phase : split(cells[4], ',')) {
                if (!phase.empty()) {
                    patternTierByPhase_[phase] = tier;
                }
            }
        } else if (kind == "wear") {
            const std::size_t dash = cells[4].find('-');
            if (dash == std::string::npos) {
                ++skipped;
                continue;
            }
            WearTier wear;
            wear.skin = cells[1];
            wear.tier = tier;
            wear.lowest = std::strtof(cells[4].substr(0, dash).c_str(), nullptr);
            wear.highest = std::strtof(cells[4].substr(dash + 1).c_str(), nullptr);
            if (wear.highest <= wear.lowest) {
                ++skipped;
                continue;
            }
            patternTierByWear_.push_back(wear);
        } else {
            ++skipped;
        }
    }
    if (log) log("pattern tiers loaded skins=" + std::to_string(patternTierSkins_.size()) +
              " patterns=" + std::to_string(patternTierBySeed_.size()) +
              " phases=" + std::to_string(patternTierByPhase_.size()) +
              " wear=" + std::to_string(patternTierByWear_.size()) +
              " skipped=" + std::to_string(skipped));
}

void InventoryPricing::load(const std::filesystem::path& assetDir,
                            const std::function<void(const std::string&)>& log)
{
    load_price_sheet(assetDir, log);
    load_pattern_prices(assetDir, log);
    load_pattern_tiers(assetDir, log);
}

long long InventoryPricing::sheet_cents(const InventoryItem& item) const
{
    if (InventoryItem stock; cs2_item_priced_as(item, stock)) {
        return sheet_cents(stock);
    }
    const auto found = priceSheet_.find(sheet_key(item));
    const long long normalCents = found != priceSheet_.end() && found->second > 0 ? found->second : 0;
    return stattrak_priced(item) ? stattrak_cents(item, normalCents) : normalCents;
}

// The tier a skin's pattern number has in assets/pattern_tiers.tsv, 0 when
// it has none. Pattern numbers only: Doppler phases are priced by the sheet
// already, and the Blackiimov's wear is in its float.
int InventoryPricing::seed_pattern_tier(const InventoryItem& item) const
{
    if (effective_item_type(item) != cs::InventoryItemType::Skin) {
        return 0;
    }
    const std::string skin = pattern_tier_skin(item.itemName, nullptr);
    if (patternTierSkins_.count(skin) == 0) {
        return 0;
    }
    const int seed = item.paintSeed > 0 ? item.paintSeed : (item.itemId % 1000) + 1;
    const auto found = patternTierBySeed_.find(skin + "|" + std::to_string(seed));
    if (found == patternTierBySeed_.end() || found->second >= patternTierGroups_.size()) {
        return 0;
    }
    return patternTierGroups_[found->second].tier;
}

// Pattern price (6 Dec 2026). Before this, a pattern only got a premium when
// it had its own row in pattern_prices.tsv. The badges come from the much
// bigger pattern_tiers.tsv, so a skin could show T1 and still be priced as a
// normal one: every blue gem Nomad (88 tiered patterns, no price rows), AK
// 387 and the gold gem 219, and AK 179, whose row was there twice and the
// second copy said 225 dollars.
//
// Now:
//  1. A row in pattern_prices.tsv is the price, scaled by wear as before,
//     unless it is less than the normal skin. A special pattern is never worth
//     less than an ordinary one, so a row like that is a mistake and is not
//     used.
//  2. Otherwise a pattern with a tier is the normal price for its wear times
//     the tier's multiplier below (T1 8x, T2 4x, T3 2x, T4 1.3x, T5 1.15x).
//     These sit at the low end of what the market pays for each tier, so a
//     guess never runs ahead of a real price. Put a row in pattern_prices.tsv
//     to set a pattern's exact price.
//  3. Otherwise 0, and the normal price is used.
long long InventoryPricing::pattern_cents(const InventoryItem& item) const
{
    if (InventoryItem stock; cs2_item_priced_as(item, stock)) {
        return pattern_cents(stock);
    }
    // For a StatTrak this is its StatTrak price (20 Dec 2026).
    const long long normalCents = sheet_cents(item);
    const int seed = paint_seed(item);
    if (seed > 0) {
        const auto found = patternPrices_.find(pattern_base_name(item) + "|" + std::to_string(seed));
        if (found != patternPrices_.end() && found->second > 0) {
            long long rowCents = static_cast<long long>(
                std::llround(static_cast<double>(found->second) * wear_multiplier_for_float(item.floatValue)));
            // The pattern rows are quoted for the normal skin. A StatTrak one
            // gets the same StatTrak premium as its plain sheet price.
            if (stattrak_priced(item)) {
                const long long plainCents = sheet_cents_for_key(sheet_key(item));
                rowCents = plainCents > 0 && normalCents > 0
                               ? std::llround(static_cast<double>(rowCents) * static_cast<double>(normalCents) /
                                              static_cast<double>(plainCents))
                               : stattrak_cents(item, rowCents);
            }
            if (normalCents <= 0 || rowCents >= normalCents) {
                return rowCents;
            }
        }
    }
    const int tier = seed_pattern_tier(item);
    if (tier <= 0 || normalCents <= 0) {
        return 0;
    }
    static constexpr double kTierMultiplier[] = {1.0, 8.0, 4.0, 2.0, 1.3, 1.15};
    const double multiplier = tier < 6 ? kTierMultiplier[tier] : 1.0;
    return static_cast<long long>(std::llround(static_cast<double>(normalCents) * multiplier));
}

int clamp_price_offset(long long percent, int maxPercent)
{
    if (percent < -maxPercent) return -maxPercent;
    if (percent > maxPercent) return maxPercent;
    return static_cast<int>(percent);
}

// `sheetCents` nudged by `offsetPercent`, rounded to the nearest cent. Never
// returns less than 1 for a priced item: a free case is not a discount, it is a
// button that gives away inventory.
long long offset_price_cents(long long sheetCents, int offsetPercent, int maxPercent)
{
    if (sheetCents <= 0) {
        return 0;
    }
    // + 50 before the divide is round-half-up, and it is doing the work the
    // floor below looks like it is doing: it is why the cheapest real case
    // survives the deepest legal discount as 1 cent rather than as 0.
    const long long scaled =
        (sheetCents * (100 + clamp_price_offset(offsetPercent, maxPercent)) + 50) / 100;
    return scaled < 1 ? 1 : scaled;
}

long long shop_price_cents(long long sheetCents, int offsetPercent)
{
    return offset_price_cents(sheetCents, offsetPercent, kShopMaxOffsetPercent);
}

long long flash_price_cents(long long sheetCents, int offsetPercent)
{
    return offset_price_cents(sheetCents, offsetPercent, kFlashMaxOffsetPercent);
}

long long sticker_sale_cents(long long sheetCents)
{
    return sheetCents > 0 ? sheetCents : kUnpricedStickerCents;
}

long long InventoryPricing::sheet_cents_for_key(const std::string& sheetKey) const
{
    const auto found = priceSheet_.find(sheetKey);
    return found != priceSheet_.end() && found->second > 0 ? found->second : 0;
}

// Whether the market price (CSFloat, through the host) comes before the
// local tables (20 Dec 2026, the owner: everything, "and ones it cant find are
// just taken from the current price sheet"): every item, unless a pattern
// price of its own (pattern_prices.tsv or a pattern tier) sets it, which a
// CSFloat listing of the same finish would not know.
bool InventoryPricing::live_price_first(const InventoryItem& item) const
{
    if (InventoryItem stock; cs2_item_priced_as(item, stock)) {
        return live_price_first(stock);
    }
    return pattern_cents(item) <= 0;
}

long long InventoryPricing::local_cents(const InventoryItem& item) const
{
    // A CS2 look is worth what the stock item is worth (11 Nov 2026).
    if (InventoryItem stock; cs2_item_priced_as(item, stock)) {
        return local_cents(stock);
    }
    // Pattern premium first. A seed the sheet prices separately is worth more
    // than the base skin, and checking the base first would hide that -- which
    // is the order request_inventory_prices uses.
    const long long pattern = pattern_cents(item);
    return pattern > 0 ? pattern : sheet_cents(item);
}

}  // namespace cs
