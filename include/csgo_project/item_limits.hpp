#pragma once

// THE INVENTORY LIMIT (6 December 2026).
//
// One player held 229,409 items and the game crashed every time it took them
// in (project doc crash-findings-2026-12-06-player-with-229409-items.md). The
// owner's rules, in his words: the whole inventory is capped at 10,000; only
// the MAIN inventory counts (not what is inside storage units); a player can
// have at most 10 storage units, so about 19,000 items in all; and keys never
// count.
//
// Shared by the host (which refuses new items past the limit, or pays for a
// drop instead) and the launcher (which warns at sign-in and will not search
// or start the game while over). One number, written down once.

namespace cs {

/** The most items one player's main inventory may hold. */
inline constexpr long long kMainInventoryLimit = 10000;

/** The most storage units one player may own. */
inline constexpr int kStorageUnitLimit = 10;

}  // namespace cs
