#pragma once

// A clip or montage piece ends before the end-of-match film (25 Dec 2026).
//
// On our own servers the film starts on the tick the match is won. A piece
// whose last kill wins the match used to run on for the usual 2 seconds after
// that kill, into the film. The reader (from version 11, clip_end_before_film.go)
// says where the film starts; these cut the pieces to end on that tick and say
// how long the last clean picture should be held instead, so the clip does not
// feel cut off. A filmTick of 0 (no film, or an older reader) changes nothing.

#include "csgo_project/clip_maker.hpp"

#include <filesystem>
#include <vector>

namespace cs::clips::clip_end {

// Longest hold of the last clean picture, in seconds (the usual run-on after a kill).
constexpr double kLongestHoldSeconds = 2.0;

// Ends every piece on `filmTick` at the latest; a piece that would start there
// or later is dropped. Returns the seconds the last picture should be held for:
// the time cut off the end, at most kLongestHoldSeconds (0 if nothing was cut).
double end_before_film(std::vector<Piece>& pieces, long long filmTick, double tickRate);

// Whether `recording` was made by the player's own game: it lies in the game's
// csgo\cs_recordings folder. The reader is then told so (--our-game), because
// such a recording names the server by address, not as ours (review, 25 Dec 2026).
// Asked of the recording as found, before any filled copy is made of it.
bool made_by_our_game(const std::filesystem::path& gameRoot, const std::filesystem::path& recording);

// The word the reader takes for that.
inline const char* kOurGameWord = "--our-game";

}  // namespace cs::clips::clip_end
