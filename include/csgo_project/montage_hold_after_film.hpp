#pragma once

// The montage holds 1 second past the film moment (25 Dec 2026, the lead's word).
//
// Since clip_end_before_film, a montage piece whose kill wins the match ends
// right on the film moment (filmTick), which felt cut off: the kill line had
// not even shown yet. Now it runs on for up to 1 second of real footage after
// that, but never into the end-of-match film: it stops just before the
// tick the picture first changes after the film moment (the reader's
// "filmMoveTick", film_camera_move.go), whichever comes sooner. When the
// reader does not say where the picture changes (0, or an older reader),
// nothing is held past the film moment, exactly as before.

namespace cs::clips::montage_hold {

// How long past the film moment the montage may run on.
constexpr double kHoldSeconds = 1.0;

// The tick the montage's pieces must end on at the latest: filmTick plus
// kHoldSeconds, or one tick before filmMoveTick if that is sooner. filmTick 0
// (no film) gives 0, which end_before_film takes as "change nothing".
long long montage_end_tick(long long filmTick, long long filmMoveTick, double tickRate);

}  // namespace cs::clips::montage_hold
