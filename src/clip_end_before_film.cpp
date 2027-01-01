// See include/csgo_project/clip_end_before_film.hpp.
#include "csgo_project/clip_end_before_film.hpp"

#include <algorithm>

namespace cs::clips::clip_end {

// Ends every piece on `filmTick` at the latest; a piece that would start there
// or later is dropped.
double end_before_film(std::vector<Piece>& pieces, long long filmTick, double tickRate)
{
    if (filmTick <= 0 || pieces.empty() || !(tickRate > 0.0)) {
        return 0.0;
    }
    const long long endedAt = pieces.back().toTick;
    std::vector<Piece> kept;
    kept.reserve(pieces.size());
    for (Piece piece : pieces) {
        if (piece.fromTick >= filmTick) {
            continue;
        }
        piece.toTick = std::min(piece.toTick, filmTick);
        kept.push_back(piece);
    }
    if (kept.empty()) {
        // Everything is after the win: nothing to film before it. Left as it
        // was rather than filming nothing; the reader never picks kills after
        // the win, so this is only a recording that makes no sense.
        return 0.0;
    }
    pieces.swap(kept);
    const long long cut = endedAt - pieces.back().toTick;
    if (cut <= 0) {
        return 0.0;
    }
    return std::min(kLongestHoldSeconds, static_cast<double>(cut) / tickRate);
}

bool made_by_our_game(const std::filesystem::path& gameRoot, const std::filesystem::path& recording)
{
    if (gameRoot.empty() || recording.empty()) {
        return false;
    }
    std::error_code ec;
    const bool same = std::filesystem::equivalent(recording.parent_path(), gameRoot / "csgo" / "cs_recordings", ec);
    return !ec && same;
}

}  // namespace cs::clips::clip_end
