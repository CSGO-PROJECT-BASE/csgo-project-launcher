#include "csgo_project/team_logo.hpp"

// The three stb headers, implemented in THIS translation unit only. They are
// public domain single-file libraries (third_party/stb/); nothing else in the
// launcher decodes images, so they are compiled once here and reached only
// through team_logo::process.
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_HDR
#define STBI_NO_PIC
#define STBI_NO_PNM
#define STBI_NO_LINEAR
#define STBI_NO_STDIO
#include "stb/stb_image.h"

#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include "stb/stb_image_resize2.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb/stb_image_write.h"

#include <cstring>
#include <vector>

namespace cs {
namespace team_logo {

namespace {

constexpr int kMinSourceSize = 32;
constexpr int kMaxSourceSize = 4096;

bool looks_like_webp(const std::string& bytes)
{
    return bytes.size() >= 12 && bytes.compare(0, 4, "RIFF") == 0 && bytes.compare(8, 4, "WEBP") == 0;
}

void append_png_chunk(void* context, void* data, int size)
{
    auto* out = static_cast<std::string*>(context);
    out->append(static_cast<const char*>(data), static_cast<std::size_t>(size));
}

/** Resizes RGBA `source` to size x size (premultiplied-alpha aware) and encodes PNG. */
bool resize_and_encode(const unsigned char* source, int width, int height, int size, std::string& pngOut,
                       std::string& errorOut)
{
    std::vector<unsigned char> resized(static_cast<std::size_t>(size) * size * 4);
    // STBIR_RGBA: alpha is respected (premultiplied internally) so a
    // transparent logo does not grow a dark fringe when it shrinks.
    const unsigned char* result = stbir_resize_uint8_srgb(source, width, height, 0, resized.data(), size, size, 0,
                                                          STBIR_RGBA);
    if (result == nullptr) {
        errorOut = "The logo could not be resized.";
        return false;
    }
    pngOut.clear();
    if (stbi_write_png_to_func(&append_png_chunk, &pngOut, size, size, 4, resized.data(), size * 4) == 0 ||
        pngOut.empty()) {
        errorOut = "The logo could not be encoded.";
        return false;
    }
    return true;
}

}  // namespace

// Standard base64 (with padding).
std::string base64_encode(const unsigned char* data, std::size_t length)
{
    static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string output;
    output.reserve(((length + 2) / 3) * 4);
    std::size_t i = 0;
    while (i + 2 < length) {
        const unsigned int triple = (static_cast<unsigned int>(data[i]) << 16) |
                                    (static_cast<unsigned int>(data[i + 1]) << 8) | data[i + 2];
        output.push_back(kTable[(triple >> 18) & 0x3F]);
        output.push_back(kTable[(triple >> 12) & 0x3F]);
        output.push_back(kTable[(triple >> 6) & 0x3F]);
        output.push_back(kTable[triple & 0x3F]);
        i += 3;
    }
    if (i < length) {
        unsigned int triple = static_cast<unsigned int>(data[i]) << 16;
        if (i + 1 < length) {
            triple |= static_cast<unsigned int>(data[i + 1]) << 8;
        }
        output.push_back(kTable[(triple >> 18) & 0x3F]);
        output.push_back(kTable[(triple >> 12) & 0x3F]);
        output.push_back(i + 1 < length ? kTable[(triple >> 6) & 0x3F] : '=');
        output.push_back('=');
    }
    return output;
}

// False on malformed input. Accepts a missing "data:...;base64," prefix or not.
bool base64_decode(const std::string& textIn, std::string& bytesOut)
{
    bytesOut.clear();
    std::string text = textIn;
    // A data URL prefix from the page ("data:image/png;base64,") is fine.
    const std::size_t comma = text.find(',');
    if (text.rfind("data:", 0) == 0 && comma != std::string::npos) {
        text.erase(0, comma + 1);
    }
    auto value = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+' || c == '-') return 62;
        if (c == '/' || c == '_') return 63;
        return -1;
    };
    unsigned int buffer = 0;
    int bits = 0;
    bytesOut.reserve(text.size() * 3 / 4);
    for (char c : text) {
        if (c == '=' || c == '\n' || c == '\r' || c == ' ') {
            continue;
        }
        const int v = value(c);
        if (v < 0) {
            bytesOut.clear();
            return false;
        }
        buffer = (buffer << 6) | static_cast<unsigned int>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            bytesOut.push_back(static_cast<char>((buffer >> bits) & 0xFF));
        }
    }
    return true;
}

// Decodes `bytes` (raw upload), resizes, encodes. `maxBytes` is the upload
// ceiling (team_logo_max_bytes). False with a player-facing `errorOut` on
// anything that is not a usable image.
bool process(const std::string& bytes, std::size_t maxBytes, Result& resultOut, std::string& errorOut)
{
    errorOut.clear();
    resultOut = Result{};
    if (bytes.empty()) {
        errorOut = "No image was sent.";
        return false;
    }
    if (bytes.size() > maxBytes) {
        errorOut = "The logo is too large (" + std::to_string(bytes.size() / 1024) + " KB; the limit is " +
                   std::to_string(maxBytes / 1024) + " KB).";
        return false;
    }
    if (looks_like_webp(bytes)) {
        errorOut = "WebP logos are not supported yet; please upload a PNG or JPG.";
        return false;
    }

    // 7 Oct 2026: the picture's size is read from its header BEFORE it is
    // unpacked. The size limit used to be checked only afterwards, so a small
    // file that claims to be tens of thousands of pixels each way was unpacked
    // in full first -- several gigabytes of memory on the host for one upload.
    {
        int headerWidth = 0;
        int headerHeight = 0;
        int headerChannels = 0;
        if (stbi_info_from_memory(reinterpret_cast<const unsigned char*>(bytes.data()),
                                  static_cast<int>(bytes.size()), &headerWidth, &headerHeight,
                                  &headerChannels) != 0 &&
            (headerWidth > kMaxSourceSize || headerHeight > kMaxSourceSize)) {
            errorOut = "The logo is too big; " + std::to_string(kMaxSourceSize) + " pixels each way at most.";
            return false;
        }
    }
    int width = 0;
    int height = 0;
    int channels = 0;
    unsigned char* pixels = stbi_load_from_memory(reinterpret_cast<const unsigned char*>(bytes.data()),
                                                  static_cast<int>(bytes.size()), &width, &height, &channels, 4);
    if (pixels == nullptr) {
        errorOut = "That file is not an image this host can read (PNG or JPG, please).";
        return false;
    }
    struct Free {
        unsigned char* p;
        ~Free() { stbi_image_free(p); }
    } guard{pixels};

    if (width < kMinSourceSize || height < kMinSourceSize) {
        errorOut = "The logo is too small; it needs to be at least " + std::to_string(kMinSourceSize) + " pixels each way.";
        return false;
    }
    if (width > kMaxSourceSize || height > kMaxSourceSize) {
        errorOut = "The logo is too big; " + std::to_string(kMaxSourceSize) + " pixels each way at most.";
        return false;
    }
    resultOut.sourceWidth = width;
    resultOut.sourceHeight = height;

    // A non-square upload is centre-cropped to a square before resizing, so
    // the logo is never squashed: crop to the shorter side.
    const int side = width < height ? width : height;
    const int offsetX = (width - side) / 2;
    const int offsetY = (height - side) / 2;
    std::vector<unsigned char> square(static_cast<std::size_t>(side) * side * 4);
    for (int y = 0; y < side; ++y) {
        std::memcpy(square.data() + static_cast<std::size_t>(y) * side * 4,
                    pixels + (static_cast<std::size_t>(y + offsetY) * width + offsetX) * 4,
                    static_cast<std::size_t>(side) * 4);
    }

    std::string png256;
    std::string png64;
    if (!resize_and_encode(square.data(), side, side, kFullSize, png256, errorOut) ||
        !resize_and_encode(square.data(), side, side, kThumbSize, png64, errorOut)) {
        return false;
    }
    resultOut.png256Base64 = base64_encode(reinterpret_cast<const unsigned char*>(png256.data()), png256.size());
    resultOut.png64Base64 = base64_encode(reinterpret_cast<const unsigned char*>(png64.data()), png64.size());
    return true;
}

}  // namespace team_logo
}  // namespace cs
