#pragma once

// The sticker modeller (22 Oct 2026): a placed sticker's model, made in the
// launcher by the game's own code.
//
// csgo_gc makes a model for every sticker the player has moved off its
// slot's spot (client_stickers.cpp: the gun's own triangles under the
// sticker, cut and laid out). Until now the launcher only had that model
// once the game had made it; before then the viewer projected the art from
// a frame, which is close on flat parts of a gun and off where the game
// wraps the sticker over an edge or a curve -- and it showed stickers the
// game draws nowhere (one pushed past the end of a Five-SeveN's slide).
// This runs the very same code (src/sticker_modeller_core.inc, copied out
// of the game file by tools/extract_sticker_modeller.py) on the same files,
// in the gun's bind pose as the game's apply view and its ahead-of-time
// models use, so the launcher shows what the game will.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace cs {

struct StickerModelRequest {
    std::string gunModel;  // the first-person model: "models/weapons/v_rif_ak47.mdl"
    int slot = 0;          // 0-9
    // the placement, as the item keeps it: in the slot's own frame
    float across = 0.0F;
    float up = 0.0F;
    float rotate = 0.0F;
    float size = 1.0F;
    // every slot's viewmodel_geometry, from the schema the game reads (the
    // gun's largest stock sticker caps a placed one's size)
    std::vector<std::string> slotGeometry;
};

struct StickerModel {
    bool built = false;
    // Nothing of the gun is under the sticker: the game draws no model there,
    // and its fallback decal lands on nothing either.
    bool offGun = false;
    std::string why;
    std::string hash;  // the game's name for the model (gen_<hash>, kept as m_<hash>)
    float half = 0.0F; // the sticker's half-size on the gun, as the game works it out
    std::vector<std::uint8_t> mdl, vvd, vtx; // the model, as the game writes it
    std::vector<std::uint8_t> ao;            // its shading, a DXT1 VTF
    std::size_t vertices = 0;
    std::size_t triangles = 0;
};

// Reads a game file by its path ("models/weapons/v_rif_ak47.mdl"), as the
// game would find it. False when there is no such file.
using StickerModelFileReader = std::function<bool(const std::string& path, std::vector<std::uint8_t>& data)>;

// Makes the model. Thread-safe (one at a time). The game's files read for it
// are kept between calls, so a second sticker on the same gun is quick.
StickerModel make_sticker_model(const StickerModelRequest& request, const StickerModelFileReader& read);

// The game's model generator version (kGeneratorVersion): what a model the
// game kept was made with. Models made by another version may differ.
int sticker_model_generator_version();

}  // namespace cs
