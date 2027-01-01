#pragma once

// What quick sell says about an item nobody has a price for yet (29 Dec 2026): not
// on our list, and CSFloat has not answered. It is worth nothing until then, so
// nothing can be paid on a guess. Every other item has a settled price.

namespace cs {

struct PriceWait {
    static constexpr const char* kReason = "Its price is still being looked up. Try again in a few minutes.";
};

}  // namespace cs
