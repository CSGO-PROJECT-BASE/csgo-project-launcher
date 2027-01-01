#pragma once

// ---------------------------------------------------------------------------
// Admin item grants: turning "give them three Case Hardened at 0.07" into the
// InventoryItem rows the backend stores.
//
// Extracted from GraphicalClient::spawn_items_to_selected_target so the web
// host can grant items without a second copy of the rules. What was cut out is
// exactly the middle of that function -- catalog lookup, the key guard, and
// the per-item construction loop. What was deliberately left behind is
// everything either front end owns: choosing the target, calling
// InventoryManager::spawn_items_for, and saying what happened.
//
// The wear RNG is a parameter rather than a hidden static, because a function
// whose output cannot be reproduced cannot be differentially tested against
// the code it replaced. The no-RNG overload keeps the original behaviour for
// callers that do not care.
// ---------------------------------------------------------------------------

#include "csgo_project/models.hpp"

#include <random>
#include <string>
#include <vector>

namespace cs {

/** One grant request, in the operator's own words. */
struct GrantSpec {
    std::string catalogName;      // exact catalog entry name
    bool hasFloat = false;        // false = roll the wear
    float floatValue = 0.0F;
    int paintSeed = 0;
    int quantity = 1;
    bool statTrak = false;        // ignored for items that cannot carry it
};

/**
 * Builds the rows a grant would insert. Returns false with a message in
 * `errorOut` when the name matches no catalog entry, or matches a key.
 *
 * Keys are refused here rather than at the call site because this path bypasses
 * catalog_matches_for_query, which is where the launcher's other name lookups
 * get that guard. A key is not an ownable item: write_gc_inventory derives one
 * per case the player holds, so a granted key is an orphan the model cannot
 * express.
 */
bool build_grant_items(const GrantSpec& spec, std::mt19937& wearRng,
                       std::vector<InventoryItem>& itemsOut, std::string& errorOut);

/** Same, using the process-wide wear RNG the classic launcher used. */
bool build_grant_items(const GrantSpec& spec, std::vector<InventoryItem>& itemsOut,
                       std::string& errorOut);

}  // namespace cs
