// See include/csgo_project/montage_hold_after_film.hpp.
#include "csgo_project/montage_hold_after_film.hpp"

#include <algorithm>
#include <cmath>

namespace cs::clips::montage_hold {

// The tick the montage's pieces must end on at the latest: filmTick plus
// kHoldSeconds, or one tick before filmMoveTick if that is sooner. filmTick 0
// (no film) gives 0, which end_before_film takes as "change nothing".
long long montage_end_tick(long long filmTick, long long filmMoveTick, double tickRate)
{
    if (filmTick <= 0) {
        return 0;
    }
    // Without the reader saying where the picture changes, holding is a guess
    // that can run into the film on a recording made on the player's PC (the
    // film moment can be up to 1 second after the win there, and the film's
    // first death about 2 seconds after it). So nothing is held.
    if (filmMoveTick <= filmTick || !(tickRate > 0.0)) {
        return filmTick;
    }
    const long long hold = static_cast<long long>(std::llround(kHoldSeconds * tickRate));
    return std::min(filmTick + hold, filmMoveTick - 1);
}

}  // namespace cs::clips::montage_hold
