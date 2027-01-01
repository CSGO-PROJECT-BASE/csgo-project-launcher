#pragma once

// The CS2 charms in CS:GO Project (6 December 2026). Made by a
// converter from CS2's own items_game, do not edit by hand:
// change the price list there and run it again.
//
// Charm ids are CS2's own plus 100 (CharmPlacement::FirstCs2), so CS2's
// Lil' Ava (1) is 101 here. The game draws each from
// csgo\models\weapons\charms\charm_<id>.csch and the launcher's Sticker
// studio from assets\ui\charms\<id>.csch, with the picture in
// assets\ui\charms\icons\<id>.png.
//
// Prices are in US cents, from the cheapest listings on the CS2 markets on 6
// December 2026 where one was found (SteamDB, SteamAnalyst), otherwise by
// grade: High Grade 15, Remarkable 60, Exotic 600, Extraordinary 3000.
// The Major "Highlight" charms (videos) are left out.

#include <cstddef>

namespace cs {

struct Cs2Charm {
    int id;              // ours (CS2's + 100)
    int cs2Id;           // CS2's keychain definition number
    const char* code;    // CS2's name for it, kc_...
    const char* name;    // its English name
    const char* grade;   // High Grade, Remarkable, Exotic or Extraordinary
    long long priceCents;
};

inline constexpr Cs2Charm kCs2Charms[] = {
    {101, 1, "kc_missinglink_ava", "Lil' Ava", "High Grade", 7},
    {102, 2, "kc_missinglink_banana", "That's Bananas", "Remarkable", 63},
    {103, 3, "kc_missinglink_cat", "Lil' Whiskers", "Remarkable", 186},
    {104, 4, "kc_missinglink_catbeach", "Lil' Sandy", "Remarkable", 60},
    {105, 5, "kc_missinglink_chicken", "Chicken Lil'", "Remarkable", 193},
    {106, 6, "kc_missinglink_guerilla", "Lil' Crass", "High Grade", 15},
    {107, 7, "kc_missinglink_howl", "Hot Howl", "Extraordinary", 5079},
    {108, 8, "kc_missinglink_kev", "Big Kev", "High Grade", 15},
    {109, 9, "kc_missinglink_monster", "Lil' Monster", "Exotic", 431},
    {110, 10, "kc_missinglink_sam_catchup", "Hot Sauce", "High Grade", 11},
    {111, 11, "kc_missinglink_sam_diamond", "Diamond Dog", "Exotic", 366},
    {112, 12, "kc_missinglink_sam_salty", "Pinch O' Salt", "High Grade", 12},
    {113, 13, "kc_missinglink_sam_shape", "Diner Dog", "Exotic", 600},
    {114, 14, "kc_missinglink_sam_toile", "Lil' Teacup", "Remarkable", 58},
    {115, 15, "kc_missinglink_sas", "Lil' SAS", "High Grade", 12},
    {116, 16, "kc_missinglink_wurst", "Hot Wurst", "Extraordinary", 1616},
    {117, 17, "kc_wpn_ak_base", "Baby's AK", "High Grade", 12},
    {118, 18, "kc_wpn_ak_jelly", "Die-cast AK", "Remarkable", 164},
    {119, 19, "kc_wpn_awp_plastic", "Pocket AWP", "High Grade", 8},
    {120, 20, "kc_wpn_awp_spoon", "Titeenium AWP", "Exotic", 305},
    {121, 21, "kc_wpn_ctknife_gold", "Baby Karat CT", "Extraordinary", 2185},
    {122, 22, "kc_wpn_ctknife_wood", "Whittle Knife", "High Grade", 8},
    {123, 23, "kc_wpn_m4a1s_comic", "POP Art", "Remarkable", 35},
    {124, 24, "kc_wpn_m4a1s_ss", "Lil' Squirt", "Exotic", 600},
    {125, 25, "kc_wpn_mac10_glitter", "Disco MAC", "Remarkable", 60},
    {126, 26, "kc_wpn_mac10_tile", "Backsplash", "High Grade", 5},
    {127, 27, "kc_wpn_tec9_cap", "Lil' Cap Gun", "High Grade", 5},
    {128, 28, "kc_wpn_tec9_magma", "Hot Hands", "Remarkable", 30},
    {129, 29, "kc_wpn_tknife_crystal", "Semi-Precious", "Exotic", 581},
    {130, 30, "kc_wpn_tknife_gold", "Baby Karat T", "Extraordinary", 1845},
    {131, 31, "kc_wpn_usp_jewel", "Glamour Shot", "Remarkable", 45},
    {132, 32, "kc_wpn_usp_yarn", "Stitch-Loaded", "High Grade", 5},
    {133, 33, "kc_missinglink_bigfoot", "Lil' Squatch", "Remarkable", 31},
    {138, 38, "kc_missinglink_ancientcurse", "Lil' Curse", "High Grade", 15},
    {139, 39, "kc_missinglink_babyserpent", "Lil' Serpent", "Extraordinary", 1405},
    {140, 40, "kc_missinglink_basketball", "Lil' Baller", "High Grade", 8},
    {141, 41, "kc_missinglink_bodybag", "Dead Weight", "High Grade", 15},
    {142, 42, "kc_missinglink_cactus", "Lil' Prick", "Exotic", 600},
    {143, 43, "kc_missinglink_charmburger", "Lil' Buns", "Remarkable", 50},
    {144, 44, "kc_missinglink_cigar", "Lil' Smokey", "High Grade", 15},
    {145, 45, "kc_missinglink_cthulhu", "Lil' Eldritch", "Extraordinary", 3000},
    {146, 46, "kc_missinglink_happy", "Lil' Happy", "Exotic", 600},
    {147, 47, "kc_missinglink_lilhothead", "Magmatude", "Remarkable", 140},
    {148, 48, "kc_missinglink_lillol", "Lil' Cackle", "High Grade", 15},
    {149, 49, "kc_missinglink_melted", "Quick Silver", "Extraordinary", 3000},
    {150, 50, "kc_missinglink_pencil", "Lil' No. 2", "High Grade", 15},
    {151, 51, "kc_missinglink_pinata", "Pi\xc3\xb1" "atita", "Exotic", 600},
    {152, 52, "kc_missinglink_popsicle", "Pocket Pop", "Remarkable", 60},
    {153, 53, "kc_missinglink_sentai", "Lil' Hero", "Exotic", 600},
    {154, 54, "kc_missinglink_sillyelephant", "Lil' Tusk", "High Grade", 15},
    {155, 55, "kc_missinglink_slime", "Lil' Goop", "Remarkable", 60},
    {156, 56, "kc_missinglink_surfsup", "Hang Loose", "Remarkable", 60},
    {157, 57, "kc_missinglink_winemaker", "Lil' Vino", "High Grade", 15},
    {158, 58, "kc_missinglink_retrovision", "Lil' Moments", "Remarkable", 122},
    {159, 59, "kc_missinglink_muteghost", "Lil' Boo", "Extraordinary", 6003},
    {160, 60, "kc_missinglink_lilhatchling", "Lil' Chirp", "Exotic", 600},
    {161, 61, "kc_db_200iq", "Big Brain", "Remarkable", 60},
    {162, 62, "kc_db_biomech", "Biomech", "High Grade", 15},
    {163, 63, "kc_db_hellcat", "Splatter Cat", "High Grade", 15},
    {164, 64, "kc_db_terror", "Gritty", "High Grade", 15},
    {165, 65, "kc_db_ugly", "Fluffy", "High Grade", 15},
    {166, 66, "kc_db_wood", "Whittle Guy", "High Grade", 15},
    {167, 67, "kc_db_yinyang", "Lil' Zen", "High Grade", 19},
    {168, 68, "kc_db_aztec", "Lil' Facelift", "Remarkable", 60},
    {169, 69, "kc_db_bombacat", "Lil' Chomper", "Remarkable", 60},
    {170, 70, "kc_db_clown", "Lil' Bloody", "Remarkable", 60},
    {171, 71, "kc_db_dimsum", "Lil' Dumplin'", "Remarkable", 60},
    {172, 72, "kc_db_eviscerate", "Bomb Tag", "Remarkable", 60},
    {173, 73, "kc_db_dripfade", "Glitter Bomb", "Extraordinary", 3000},
    {174, 74, "kc_db_eco", "Lil' Eco", "Exotic", 600},
    {175, 75, "kc_db_eyecritter", "Hungry Eyes", "Exotic", 388},
    {176, 76, "kc_db_occult", "Eye of Ball", "Exotic", 600},
    {177, 77, "kc_db_yeti", "Lil' Yeti", "Exotic", 600},
    {178, 78, "kc_db_8ball", "8 Ball IGL", "Extraordinary", 4215},
    {179, 79, "kc_db_flash", "Flash Bomb", "Exotic", 600},
    {180, 80, "kc_db_incendiary", "Lil' Ferno", "Extraordinary", 4289},
    {181, 81, "kc_db_lighter", "Butane Buddy", "Extraordinary", 9417},
    {182, 82, "kc_db_drbrian", "Dr. Brian", "Remarkable", 60},
};

inline const Cs2Charm* cs2_charm(int id)
{
    for (const Cs2Charm& charm : kCs2Charms) {
        if (charm.id == id) {
            return &charm;
        }
    }
    return nullptr;
}

}  // namespace cs
