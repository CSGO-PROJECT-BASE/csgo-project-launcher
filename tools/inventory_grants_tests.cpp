// ---------------------------------------------------------------------------
// Tests for the shared grant rules (csgo_project/inventory_grants.hpp).
//
// Two halves:
//
//  1. A DIFFERENTIAL harness. `reference_build_grant_items` below is the body
//     of GraphicalClient::spawn_items_to_selected_target as it stood before the
//     extraction, cut verbatim, with the two calls the extraction could not
//     take with it (set_status, spawn_items_for) replaced by an error string.
//     Both sides are driven from the same seeded generator over the real
//     catalog, and every field of every produced item is compared.
//
//  2. Property tests for the things a differential test can only call
//     "unchanged": the key guard, the paintless collapse, StatTrak eligibility
//     and the wear range.
//
// Build: cmake -DBUILD_BRIDGE_TESTS=ON, then run InventoryGrantsTests.
// ---------------------------------------------------------------------------
#include "csgo_project/inventory_grants.hpp"

#include "csgo_project/client_state.hpp"
#include "csgo_project/inventory_pricing.hpp"

#include "item_catalog.hpp"

#include <cstdio>
#include <ctime>
#include <random>
#include <string>
#include <vector>

static int failures = 0;
static void check(bool ok, const char* what)
{
    if (!ok) { std::printf("FAIL: %s\n", what); ++failures; }
}

// --- the pre-extraction code, verbatim -------------------------------------
//
// The only edits are the two the extraction forced: `set_status(...); return
// false;` became `errorOut = ...; return false;`, and the trailing
// spawn_items_for call is gone because it was never part of what moved.
static bool reference_build_grant_items(const cs::GrantSpec& spec, std::mt19937& spawnRng,
                                        std::vector<cs::InventoryItem>& itemsOut,
                                        std::string& errorOut)
{
    const std::string& catalogName = spec.catalogName;
    const bool hasFloat = spec.hasFloat;
    const float floatValue = spec.floatValue;
    const int paintSeed = spec.paintSeed;
    const int quantity = spec.quantity;
    const bool statTrak = spec.statTrak;

    const cs::ItemCatalogEntry* entry = nullptr;
    for (const auto& candidate : cs::all_catalog_entries()) {
        if (candidate.name == catalogName) {
            entry = &candidate;
            break;
        }
    }
    if (!entry) {
        errorOut = "No exact catalog entry matches that name.";
        return false;
    }
    if (cs::ClientState::is_key_entry(*entry)) {
        errorOut = "Keys are granted automatically with the case they open.";
        return false;
    }

    std::uniform_real_distribution<float> wearDistribution(0.01F, 0.95F);

    std::vector<cs::InventoryItem> items;
    items.reserve(static_cast<std::size_t>(quantity));
    for (int i = 0; i < quantity; ++i) {
        cs::InventoryItem item;
        item.itemName = std::string(entry->name);
        item.rarity = entry->rarity;
        item.collectionName = std::string(entry->collection);
        item.itemType = cs::inventory_item_type_from_name(item.itemName);
        item.floatValue = hasFloat ? floatValue : wearDistribution(spawnRng);
        item.paintSeed = paintSeed;
        item.statTrakCount = statTrak && cs::stattrak_eligible(item.itemName) ? 0 : -1;
        item.acquiredAt = std::time(nullptr);
        if (item.itemType == cs::InventoryItemType::Skin &&
            cs::effective_item_type(item) != cs::InventoryItemType::Skin) {
            item.itemType = cs::effective_item_type(item);
            item.floatValue = 0.0F;
            item.paintSeed = 0;
            item.statTrakCount = -1;
        }
        items.push_back(std::move(item));
    }
    itemsOut = std::move(items);
    errorOut.clear();
    return true;
}

// --- differential ----------------------------------------------------------

static bool same_item(const cs::InventoryItem& a, const cs::InventoryItem& b)
{
    return a.itemName == b.itemName
        && a.rarity == b.rarity
        && a.collectionName == b.collectionName
        && a.itemType == b.itemType
        && a.floatValue == b.floatValue
        && a.paintSeed == b.paintSeed
        && a.statTrakCount == b.statTrakCount;
}

static void differential()
{
    const auto& catalog = cs::all_catalog_entries();
    check(!catalog.empty(), "catalog is not empty (an empty one makes this suite vacuous)");

    std::mt19937 driver(20260823u);
    std::uniform_int_distribution<std::size_t> pick(0, catalog.size() - 1);
    std::uniform_int_distribution<int> seedPick(0, 1000);
    std::uniform_int_distribution<int> qtyPick(1, 4);
    std::uniform_int_distribution<int> coin(0, 1);
    std::uniform_real_distribution<float> wearPick(0.0F, 1.0F);

    int mismatches = 0;
    int compared = 0;
    int granted = 0;
    int refused = 0;
    constexpr int kCases = 20000;

    for (int index = 0; index < kCases; ++index) {
        cs::GrantSpec spec;
        // Mostly real names; one in sixteen is a name no entry has, so the
        // "unknown item" branch is exercised rather than assumed.
        spec.catalogName = (index % 16 == 3)
            ? ("Not A Real Item #" + std::to_string(index))
            : std::string(catalog[pick(driver)].name);
        spec.hasFloat = coin(driver) == 1;
        spec.floatValue = wearPick(driver);
        spec.paintSeed = seedPick(driver);
        spec.quantity = qtyPick(driver);
        spec.statTrak = coin(driver) == 1;

        // Same seed on both sides, so the rolled wear is comparable.
        const std::uint32_t seed = static_cast<std::uint32_t>(index) * 2654435761u + 17u;
        std::mt19937 rngA(seed);
        std::mt19937 rngB(seed);

        std::vector<cs::InventoryItem> mine;
        std::vector<cs::InventoryItem> theirs;
        std::string errorA;
        std::string errorB;
        const bool okA = cs::build_grant_items(spec, rngA, mine, errorA);
        const bool okB = reference_build_grant_items(spec, rngB, theirs, errorB);

        if (okA != okB || errorA != errorB) {
            if (++mismatches <= 5) {
                std::printf("FAIL: outcome differs for '%s' -- %d/'%s' vs %d/'%s'\n",
                            spec.catalogName.c_str(), okA ? 1 : 0, errorA.c_str(),
                            okB ? 1 : 0, errorB.c_str());
            }
            continue;
        }
        if (!okA) { ++refused; continue; }
        ++granted;

        if (mine.size() != theirs.size()) {
            if (++mismatches <= 5) {
                std::printf("FAIL: count differs for '%s' -- %zu vs %zu\n",
                            spec.catalogName.c_str(), mine.size(), theirs.size());
            }
            continue;
        }
        for (std::size_t i = 0; i < mine.size(); ++i) {
            ++compared;
            if (!same_item(mine[i], theirs[i])) {
                if (++mismatches <= 5) {
                    std::printf("FAIL: item %zu differs for '%s' -- float %.6f/%.6f, seed %d/%d, "
                                "stattrak %d/%d, type %d/%d\n",
                                i, spec.catalogName.c_str(),
                                static_cast<double>(mine[i].floatValue),
                                static_cast<double>(theirs[i].floatValue),
                                mine[i].paintSeed, theirs[i].paintSeed,
                                mine[i].statTrakCount, theirs[i].statTrakCount,
                                static_cast<int>(mine[i].itemType),
                                static_cast<int>(theirs[i].itemType));
                }
            }
        }
    }

    std::printf("differential: %d cases, %d granted, %d refused, %d items compared, %d mismatches\n",
                kCases, granted, refused, compared, mismatches);
    check(mismatches == 0, "extraction matches the pre-extraction code");
    // A harness that never granted anything would report zero mismatches while
    // testing nothing, which is how the pricing suite was once vacuous.
    check(granted > 1000, "the differential actually built items");
    check(refused > 100, "the differential actually exercised the refusal path");
    check(compared > 3000, "the differential actually compared items");
}

// --- properties ------------------------------------------------------------

template <typename Predicate>
static const cs::ItemCatalogEntry* find_entry(Predicate predicate)
{
    for (const auto& entry : cs::all_catalog_entries()) {
        if (predicate(entry)) return &entry;
    }
    return nullptr;
}

/** True when the catalog entry ends up as a real weapon skin after the collapse. */
static bool is_real_skin(const cs::ItemCatalogEntry& entry)
{
    cs::InventoryItem probe;
    probe.itemName = std::string(entry.name);
    probe.collectionName = std::string(entry.collection);
    probe.itemType = cs::inventory_item_type_from_name(probe.itemName);
    return probe.itemType == cs::InventoryItemType::Skin
        && cs::effective_item_type(probe) == cs::InventoryItemType::Skin;
}

static void properties()
{
    std::mt19937 rng(7u);
    std::vector<cs::InventoryItem> items;
    std::string error;

    // Unknown name.
    cs::GrantSpec unknown;
    unknown.catalogName = "Definitely Not In The Catalog";
    check(!cs::build_grant_items(unknown, rng, items, error), "an unknown name is refused");
    check(error == "No exact catalog entry matches that name.", "and says why");

    // Keys. The catalog may legitimately contain none -- say so rather than
    // reporting a pass for a branch nothing reached.
    if (const cs::ItemCatalogEntry* key =
            find_entry([](const cs::ItemCatalogEntry& e) { return cs::ClientState::is_key_entry(e); })) {
        cs::GrantSpec spec;
        spec.catalogName = std::string(key->name);
        check(!cs::build_grant_items(spec, rng, items, error), "a key is refused");
        check(error == "Keys are granted automatically with the case they open.", "and says why");
    } else {
        std::printf("note: no key entries in the catalog, key guard not exercised here\n");
    }

    // A real weapon skin: keeps its wear, pattern and StatTrak.
    //
    // "Real" has to be tested for, not assumed from the name. The first
    // catalog entry that merely LOOKS like a skin -- a " | " in the name and
    // stattrak_eligible() true -- is "Autograph Capsule | Astralis | Atlanta
    // 2017", which is a container. See the capsule case below.
    const cs::ItemCatalogEntry* skin = find_entry([](const cs::ItemCatalogEntry& e) {
        return is_real_skin(e) && cs::stattrak_eligible(std::string(e.name));
    });
    check(skin != nullptr, "the catalog has a StatTrak-eligible weapon skin");
    if (skin) {
        cs::GrantSpec spec;
        spec.catalogName = std::string(skin->name);
        spec.hasFloat = true;
        spec.floatValue = 0.0731F;
        spec.paintSeed = 661;
        spec.quantity = 3;
        spec.statTrak = true;
        check(cs::build_grant_items(spec, rng, items, error), "a skin grant succeeds");
        check(items.size() == 3, "quantity is honoured");
        for (const cs::InventoryItem& item : items) {
            check(item.floatValue == 0.0731F, "an explicit float is used exactly");
            check(item.paintSeed == 661, "the pattern seed is carried");
            check(item.statTrakCount == 0, "StatTrak starts at zero, not at -1");
            check(item.collectionName == std::string(skin->collection), "the collection is carried");
        }

        spec.statTrak = false;
        check(cs::build_grant_items(spec, rng, items, error), "a non-StatTrak grant succeeds");
        check(!items.empty() && items.front().statTrakCount == -1, "StatTrak off means -1");

        // Rolled wear stays inside the distribution the launcher has always used.
        cs::GrantSpec rolled = spec;
        rolled.hasFloat = false;
        rolled.quantity = 200;
        std::mt19937 wearRng(99u);
        check(cs::build_grant_items(rolled, wearRng, items, error), "a rolled-wear grant succeeds");
        bool inRange = true;
        bool varied = false;
        for (const cs::InventoryItem& item : items) {
            if (item.floatValue < 0.01F || item.floatValue > 0.95F) inRange = false;
            if (item.floatValue != items.front().floatValue) varied = true;
        }
        check(inRange, "rolled wear stays within [0.01, 0.95]");
        check(varied, "rolled wear actually varies (the RNG is being advanced)");
    }

    // The capsule case, pinned because it is the one that looks like a bug.
    //
    // stattrak_eligible() is prefix-based and answers true for "Autograph
    // Capsule | ...", and inventory_item_type_from_name() calls it a Skin. It
    // is the COLLAPSE that saves it: the collection says Cases, so the row
    // comes out as a container with no wear, no pattern and no StatTrak. Both
    // halves are load-bearing, and a future tidy-up of either would break this
    // without breaking anything that names capsules.
    if (const cs::ItemCatalogEntry* capsule = find_entry([](const cs::ItemCatalogEntry& e) {
            return std::string(e.name).rfind("Autograph Capsule | ", 0) == 0;
        })) {
        cs::GrantSpec spec;
        spec.catalogName = std::string(capsule->name);
        spec.hasFloat = true;
        spec.floatValue = 0.42F;
        spec.paintSeed = 500;
        spec.statTrak = true;
        spec.quantity = 1;
        check(cs::build_grant_items(spec, rng, items, error), "a capsule grant succeeds");
        check(!items.empty(), "a capsule row was produced");
        if (!items.empty()) {
            check(items.front().itemType == cs::InventoryItemType::Case, "a capsule is typed as a container");
            check(items.front().floatValue == 0.0F, "a capsule has no wear");
            check(items.front().paintSeed == 0, "a capsule has no pattern");
            check(items.front().statTrakCount == -1, "a capsule has no StatTrak");
        }
    } else {
        std::printf("note: no autograph capsules in the catalog, collapse not exercised here\n");
    }

    // A sticker. The collapse does NOT run for these -- the name classifier
    // already says Sticker, so the `itemType == Skin` guard is false and the
    // float and pattern an operator typed are stored as typed. That is the
    // classic launcher's behaviour and is recorded rather than corrected here:
    // stickers have no wear in game, so the fields are inert, and changing
    // what gets written is a data change, not a UI migration.
    if (const cs::ItemCatalogEntry* sticker = find_entry([](const cs::ItemCatalogEntry& e) {
            return e.collection == std::string_view("Stickers");
        })) {
        cs::GrantSpec spec;
        spec.catalogName = std::string(sticker->name);
        spec.hasFloat = true;
        spec.floatValue = 0.5F;
        spec.paintSeed = 400;
        spec.statTrak = true;
        spec.quantity = 1;
        check(cs::build_grant_items(spec, rng, items, error), "a sticker grant succeeds");
        check(!items.empty(), "a sticker row was produced");
        if (!items.empty()) {
            check(items.front().itemType == cs::InventoryItemType::Sticker, "typed as a sticker");
            check(items.front().statTrakCount == -1, "a sticker never carries StatTrak");
            check(items.front().floatValue == 0.5F, "the typed float is stored as typed (inert)");
            check(items.front().paintSeed == 400, "the typed pattern is stored as typed (inert)");
        }
    } else {
        std::printf("note: no sticker entries in the catalog\n");
    }
}

int main()
{
    differential();
    properties();
    if (failures == 0) {
        std::printf("ALL OK\n");
        return 0;
    }
    std::printf("%d FAILURE(S)\n", failures);
    return 1;
}
