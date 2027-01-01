// Turns "give them three of these" into real items for an admin. What other
// files may use from here is listed in inventory_grants.hpp.

#include "csgo_project/inventory_grants.hpp"

#include "csgo_project/client_state.hpp"
#include "csgo_project/inventory_pricing.hpp"

#include "item_catalog.hpp"

#include <ctime>
#include <mutex>

namespace cs {

bool build_grant_items(const GrantSpec& spec, std::mt19937& wearRng,
                       std::vector<InventoryItem>& itemsOut, std::string& errorOut)
{
    // --- moved verbatim from spawn_items_to_selected_target -----------------
    // Exact name, first entry wins: the prebuilt index gives the same answer
    // as walking the whole catalog did (the shop calls this once per shelf row).
    const cs::ItemCatalogEntry* entry = nullptr;
    {
        const auto& byName = catalog_by_exact_name();
        const auto found = byName.find(spec.catalogName);
        if (found != byName.end()) {
            entry = found->second;
        }
    }
    if (!entry) {
        errorOut = "No exact catalog entry matches that name.";
        return false;
    }
    // This path bypasses catalog_matches_for_query, so it needs its own key
    // guard: keys are derived from the cases a player owns, never granted.
    if (ClientState::is_key_entry(*entry)) {
        errorOut = "Keys are granted automatically with the case they open.";
        return false;
    }

    std::uniform_real_distribution<float> wearDistribution(0.01F, 0.95F);

    std::vector<InventoryItem> items;
    items.reserve(static_cast<std::size_t>(spec.quantity));
    for (int i = 0; i < spec.quantity; ++i) {
        InventoryItem item;
        item.itemName = std::string(entry->name);
        item.rarity = entry->rarity;
        item.collectionName = std::string(entry->collection);
        item.itemType = cs::inventory_item_type_from_name(item.itemName);
        item.floatValue = spec.hasFloat ? spec.floatValue : wearDistribution(wearRng);
        item.paintSeed = spec.paintSeed;
        // The catalog's kit, so a granted skin's row carries its paint kit
        // the way a host-minted one does (paint_kit_override). It was left at
        // 0 here and inherited the definition's kit on every read -- correct
        // for drawing, but anything grouping rows by the override column
        // (the float medals) saw a granted copy and a minted copy of one
        // skin as two different skins.
        item.paintKit = entry->paintKitId;
        item.statTrakCount = spec.statTrak && stattrak_eligible(item.itemName) ? 0 : -1;
        item.acquiredAt = std::time(nullptr);
        // Collectibles/tools are paintless: no wear float, pattern or StatTrak
        // (the name-based classifier cannot recognize them).
        if (item.itemType == cs::InventoryItemType::Skin &&
            effective_item_type(item) != cs::InventoryItemType::Skin) {
            item.itemType = effective_item_type(item);
            item.floatValue = 0.0F;
            item.paintSeed = 0;
            item.statTrakCount = -1;
        }
        items.push_back(std::move(item));
    }
    // --- end verbatim -------------------------------------------------------

    itemsOut = std::move(items);
    errorOut.clear();
    return true;
}

bool build_grant_items(const GrantSpec& spec, std::vector<InventoryItem>& itemsOut,
                       std::string& errorOut)
{
    // The classic launcher's own generator, kept process-wide so repeated
    // grants do not repeat a wear sequence. Guarded because grants now arrive
    // from a worker pool rather than only from the UI thread; std::mt19937 is
    // not internally synchronised, and two threads advancing one is undefined
    // rather than merely unlucky.
    static std::mutex mutex;
    static std::mt19937 spawnRng{std::random_device{}()};
    std::lock_guard<std::mutex> lock(mutex);
    return build_grant_items(spec, spawnRng, itemsOut, errorOut);
}

}  // namespace cs
