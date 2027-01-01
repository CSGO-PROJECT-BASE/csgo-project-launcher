#pragma once
// ---------------------------------------------------------------------------
// Team logo processing: bytes in, two PNGs out.
//
// The upload is DECODED, never trusted by extension: whatever the launcher
// says the file is, stb_image has to be able to read it, or it is refused.
// A real image is then resized to 256x256 (the team page) and 64x64 (rows,
// the leaderboard), re-encoded as PNG, and handed back base64-encoded --
// which is how the host stores and serves it (team_logos.png256/png64 as
// text, straight into an <img src="data:image/png;base64,...">). No file on
// disk and no unauthenticated URL, so the release gate covers logos too.
//
// PNG, JPEG, GIF (first frame), BMP, PSD, TGA: what stb_image decodes. WebP
// is NOT decodable here (stb has no WebP support) and is refused with a
// sentence that says so.
// ---------------------------------------------------------------------------

#include <cstddef>
#include <string>

namespace cs {
namespace team_logo {

constexpr int kFullSize = 256;
constexpr int kThumbSize = 64;

struct Result {
    std::string png256Base64;
    std::string png64Base64;
    int sourceWidth = 0;
    int sourceHeight = 0;
};

/**
 * Decodes `bytes` (raw upload), resizes, encodes. `maxBytes` is the upload
 * ceiling (team_logo_max_bytes). False with a player-facing `errorOut` on
 * anything that is not a usable image.
 */
bool process(const std::string& bytes, std::size_t maxBytes, Result& resultOut, std::string& errorOut);

/** Standard base64 (with padding). */
std::string base64_encode(const unsigned char* data, std::size_t length);
/** False on malformed input. Accepts a missing "data:...;base64," prefix or not. */
bool base64_decode(const std::string& text, std::string& bytesOut);

}  // namespace team_logo
}  // namespace cs
