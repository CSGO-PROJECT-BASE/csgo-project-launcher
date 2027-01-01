#pragma once

// Copy of GC\charm_placement.h (6 Dec 2026): the launcher, host and GC pack
// a charm's placement the same way. Change both together.

// Charms and sticker slabs on a gun, placed anywhere (6 December 2026).
//
// One charm OR one sticker slab per gun. Three item attributes carry it
// (defined in items_game.txt):
//
//   299 "keychain slot 0 id"         which charm (CharmId below; 0 = none)
//   321 "keychain slot 0 sticker"    for a sticker slab: the sticker kit inside it
//   322 "keychain slot 0 placement"  where it hangs, packed into 32 bits:
//
//   bit  31     set (0 = not placed yet: the default spot below)
//   bits 0-8    across, signed, eighths of a unit    -32 .. +31.875
//   bits 9-16   up, signed, eighths of a unit        -16 .. +15.875
//   bits 17-23  rotate, 128 steps of 2.8125 degrees  0 .. 357.1875
//   bits 24-26  how far it stands off the gun, 0.2 + 0.1 a step (0.2 .. 0.9)
//   bits 27-30  the sticker slot whose spot the numbers are measured from (0-9)
//
// The numbers mean exactly what a sticker's placement means (sticker_placement.h):
// across and up slide it over the gun from that sticker slot's own spot, so the
// same values put it in the same place in first person, third person, the
// inspect view and the launcher's Sticker Studio, whatever model each of them
// draws. Every sticker slot spot is a frame laid over the whole gun, so any
// spot on the gun can be reached from any of them; the studio picks the slot
// nearest to where the player clicked.
//
// The charm hangs from where it is placed, its loop on the gun's surface,
// down along the sticker's "up" turned by rotate.
//
// No dependencies: shared by csgo_gc (client and server), the host and the launcher.

#include <cmath>
#include <cstdint>

namespace CharmPlacement
{

constexpr uint32_t AttributeId = 299;
constexpr uint32_t AttributeSticker = 321;
constexpr uint32_t AttributePlacement = 322;

// The charms that exist. Numbers above 100 are the CS2 charm definitions
// (their keychain definition index + 100), drawn from models/weapons/charms/<name>.charm
// once those files are in the game.
enum CharmId : uint32_t
{
    None = 0,
    DogTag = 1,      // a metal tag on a short chain (built into the game, for testing and as a starter)
    StickerSlab = 2, // a clear slab with a sticker inside (attribute 321 says which)
    FirstCs2 = 100,
};

constexpr uint32_t SetBit = 0x80000000u;
constexpr float AcrossMax = 32.0f;
constexpr float UpMax = 16.0f;
constexpr float RotateStep = 360.0f / 128.0f;
constexpr float OutMin = 0.2f;
constexpr float OutStep = 0.1f;
constexpr int OutSteps = 7;
constexpr int AnchorSlots = 10;

struct Value
{
    int anchor = 0;       // the sticker slot measured from
    float across = 0.0f;
    float up = 0.0f;
    float rotate = 0.0f;
    float out = 0.4f;
};

// Where a charm hangs before the player has moved it: slot 1's own spot,
// a little forward and below (the side of the receiver on most guns).
inline Value Default()
{
    Value value;
    value.anchor = 0;
    value.across = 0.0f;
    value.up = -1.0f;
    value.rotate = 0.0f;
    value.out = 0.4f;
    return value;
}

inline int ClampInt(int value, int low, int high)
{
    return value < low ? low : (value > high ? high : value);
}

inline uint32_t Encode(const Value &value)
{
    const int across = ClampInt(static_cast<int>(std::lround(value.across * 8.0f)), -256, 255);
    const int up = ClampInt(static_cast<int>(std::lround(value.up * 8.0f)), -128, 127);
    float degrees = std::fmod(value.rotate, 360.0f);
    if (degrees < 0.0f)
    {
        degrees += 360.0f;
    }
    const int rotate = static_cast<int>(std::lround(degrees / RotateStep)) & 0x7F;
    const int out = ClampInt(static_cast<int>(std::lround((value.out - OutMin) / OutStep)), 0, OutSteps);
    const int anchor = ClampInt(value.anchor, 0, AnchorSlots - 1);
    return SetBit | (static_cast<uint32_t>(across) & 0x1FF) | ((static_cast<uint32_t>(up) & 0xFF) << 9)
        | (static_cast<uint32_t>(rotate) << 17) | (static_cast<uint32_t>(out) << 24)
        | (static_cast<uint32_t>(anchor) << 27);
}

// Every 32-bit value decodes to something inside the ranges above, so a
// tampered item can only put its charm somewhere the studio could have.
inline bool Decode(uint32_t packed, Value &out)
{
    if (!(packed & SetBit))
    {
        out = Default();
        return false;
    }
    int across = static_cast<int>(packed & 0x1FF);
    if (across & 0x100)
    {
        across -= 0x200;
    }
    int up = static_cast<int>((packed >> 9) & 0xFF);
    if (up & 0x80)
    {
        up -= 0x100;
    }
    out.across = static_cast<float>(across) / 8.0f;
    out.up = static_cast<float>(up) / 8.0f;
    out.rotate = static_cast<float>((packed >> 17) & 0x7F) * RotateStep;
    out.out = OutMin + static_cast<float>((packed >> 24) & 0x7) * OutStep;
    out.anchor = ClampInt(static_cast<int>((packed >> 27) & 0xF), 0, AnchorSlots - 1);
    return true;
}

} // namespace CharmPlacement
