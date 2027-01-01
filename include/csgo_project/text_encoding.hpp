#pragma once

// ---------------------------------------------------------------------------
// Undoing UTF-8 "mojibake" in item names.
//
// Why this exists (2026-09-13): a player traded for a "Negev | Mjölnir" that
// the launcher listed and the game never showed. The host row's display name
// was "Negev | MjÃ¶lnir" -- the UTF-8 bytes C3 B6 ("ö") had been read once as
// Latin-1 / Windows-1252 and re-encoded, so the stored name was C3 83 C2 B6.
// That name matches no catalog entry, so the definition stayed at
// def_index 0 / paint_kit 0, write_gc_inventory could not derive a look for it
// and left it out of inventory.txt, and the voucher never carried it: "kept
// launcher item(s) the game never saw", every sync pass, forever. A "Desert
// Eagle | Sunset Storm 弐" on two accounts was in the same state. Every item
// whose name is pure ASCII was fine, which is what pinned it on the encoding.
//
// The bytes come in through a write path the launcher does not own (the game
// server's drop plugin talks to MySQL over its own connection); this header
// makes every reader tolerant of the damage and lets the host repair the rows.
//
// The transform is narrow on purpose: a string is only "healed" when EVERY
// non-ASCII code point in it is one that a single Latin-1 / Windows-1252 byte
// would have produced, AND the rebuilt byte string is itself valid UTF-8 with
// at least one multi-byte sequence. A real "ö" (one code point, U+00F6) fails
// the second test -- F6 alone is not valid UTF-8 -- so a correctly stored name
// is never touched. Header-only so the test binaries need no new link line.
// ---------------------------------------------------------------------------

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace cs {

// Decodes the UTF-8 sequence starting at text[pos]. On success writes the
// code point, advances pos past it and returns true. Overlong forms,
// surrogates and anything above U+10FFFF are rejected.
inline bool utf8_next_code_point(std::string_view text, std::size_t& pos, char32_t& codePoint)
{
    if (pos >= text.size()) {
        return false;
    }
    const auto byte = [&text](std::size_t index) -> unsigned {
        return static_cast<unsigned char>(text[index]);
    };
    const unsigned lead = byte(pos);
    std::size_t length = 0;
    char32_t value = 0;
    if (lead < 0x80U) {
        codePoint = lead;
        ++pos;
        return true;
    }
    if ((lead & 0xE0U) == 0xC0U) {
        length = 2;
        value = lead & 0x1FU;
    } else if ((lead & 0xF0U) == 0xE0U) {
        length = 3;
        value = lead & 0x0FU;
    } else if ((lead & 0xF8U) == 0xF0U) {
        length = 4;
        value = lead & 0x07U;
    } else {
        return false;
    }
    if (pos + length > text.size()) {
        return false;
    }
    for (std::size_t i = 1; i < length; ++i) {
        const unsigned continuation = byte(pos + i);
        if ((continuation & 0xC0U) != 0x80U) {
            return false;
        }
        value = (value << 6) | (continuation & 0x3FU);
    }
    // Overlong encodings, surrogates and out-of-range values are invalid.
    if ((length == 2 && value < 0x80U) || (length == 3 && value < 0x800U) ||
        (length == 4 && value < 0x10000U) || value > 0x10FFFFU ||
        (value >= 0xD800U && value <= 0xDFFFU)) {
        return false;
    }
    codePoint = value;
    pos += length;
    return true;
}

// True when the whole string is well-formed UTF-8. multiByteOut (optional)
// reports whether any sequence was longer than one byte.
inline bool is_valid_utf8(std::string_view text, bool* multiByteOut = nullptr)
{
    bool multiByte = false;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t before = pos;
        char32_t codePoint = 0;
        if (!utf8_next_code_point(text, pos, codePoint)) {
            return false;
        }
        if (pos - before > 1) {
            multiByte = true;
        }
    }
    if (multiByteOut) {
        *multiByteOut = multiByte;
    }
    return true;
}

// The single byte a Windows-1252 (or MySQL "latin1", which is the same table
// with the five undefined slots mapped to C1 controls) decoder would have
// produced this code point from; 0 when no such byte exists.
inline unsigned char cp1252_byte_for_code_point(char32_t codePoint)
{
    if (codePoint >= 0x80U && codePoint <= 0xFFU) {
        // U+0080..U+00FF: Latin-1 proper, and the C1 controls MySQL's latin1
        // keeps for the bytes Windows-1252 leaves undefined (81 8D 8F 90 9D).
        return static_cast<unsigned char>(codePoint);
    }
    switch (codePoint) {
    case 0x20ACU: return 0x80;  // €
    case 0x201AU: return 0x82;  // ‚
    case 0x0192U: return 0x83;  // ƒ
    case 0x201EU: return 0x84;  // „
    case 0x2026U: return 0x85;  // …
    case 0x2020U: return 0x86;  // †
    case 0x2021U: return 0x87;  // ‡
    case 0x02C6U: return 0x88;  // ˆ
    case 0x2030U: return 0x89;  // ‰
    case 0x0160U: return 0x8A;  // Š
    case 0x2039U: return 0x8B;  // ‹
    case 0x0152U: return 0x8C;  // Œ
    case 0x017DU: return 0x8E;  // Ž
    case 0x2018U: return 0x91;  // ‘
    case 0x2019U: return 0x92;  // ’
    case 0x201CU: return 0x93;  // “
    case 0x201DU: return 0x94;  // ”
    case 0x2022U: return 0x95;  // •
    case 0x2013U: return 0x96;  // –
    case 0x2014U: return 0x97;  // —
    case 0x02DCU: return 0x98;  // ˜
    case 0x2122U: return 0x99;  // ™
    case 0x0161U: return 0x9A;  // š
    case 0x203AU: return 0x9B;  // ›
    case 0x0153U: return 0x9C;  // œ
    case 0x017EU: return 0x9E;  // ž
    case 0x0178U: return 0x9F;  // Ÿ
    default:      return 0;
    }
}

/**
 * If `text` is UTF-8 that was produced by reading UTF-8 bytes as
 * Windows-1252 / Latin-1 and encoding them again ("MjÃ¶lnir" for "Mjölnir",
 * "å¼\x90" for "弐", "â\x98\x85" for "★"), returns the original string.
 * Returns an empty string when `text` is not in that shape -- including when
 * it is plain ASCII, correctly encoded already, or not valid UTF-8 at all --
 * so callers can treat "empty" as "leave it alone".
 */
inline std::string undo_utf8_mojibake(std::string_view text)
{
    std::string rebuilt;
    rebuilt.reserve(text.size());
    bool sawNonAscii = false;
    std::size_t pos = 0;
    while (pos < text.size()) {
        char32_t codePoint = 0;
        if (!utf8_next_code_point(text, pos, codePoint)) {
            return std::string();
        }
        if (codePoint < 0x80U) {
            rebuilt.push_back(static_cast<char>(codePoint));
            continue;
        }
        const unsigned char byte = cp1252_byte_for_code_point(codePoint);
        if (byte == 0) {
            return std::string();  // a code point no single-byte decoder yields: not mojibake
        }
        rebuilt.push_back(static_cast<char>(byte));
        sawNonAscii = true;
    }
    if (!sawNonAscii) {
        return std::string();
    }
    bool multiByte = false;
    if (!is_valid_utf8(rebuilt, &multiByte) || !multiByte) {
        return std::string();  // the bytes do not spell UTF-8: the text was genuine Latin-1 characters
    }
    // One pass is the common case; a name that went through the round-trip
    // twice ("MjÃƒÂ¶lnir") unwinds a layer at a time.
    const std::string deeper = undo_utf8_mojibake(rebuilt);
    return deeper.empty() ? rebuilt : deeper;
}

/** In-place form: heals `text` and returns true, or leaves it and returns false. */
inline bool heal_utf8_mojibake(std::string& text)
{
    std::string healed = undo_utf8_mojibake(text);
    if (healed.empty() || healed == text) {
        return false;
    }
    text = std::move(healed);
    return true;
}

}  // namespace cs
