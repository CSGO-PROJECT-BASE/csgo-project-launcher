#pragma once

// Three loadouts a player can switch between (30 Nov 2026).
//
// How it is kept:
//   * The loadout that is ON is what it always was: the equip marks on the
//     player's items (player_loadouts on the host, equipped_state in the
//     game's inventory file) plus the stock weapon choices
//     (player_default_equips). Nothing about that changed, so the game, the
//     plugin and an older launcher see no difference.
//   * The loadouts that are OFF are each one short line of text on the host
//     (table player_loadout_sets): "team:slot:item id" pieces for the items,
//     and "definition:team:slot" pieces for the stock weapon choices.
//   * Switching hands the host what is on now (so it is kept under the
//     loadout being left) and gets back the text of the loadout being
//     switched to, which the launcher then puts on exactly the way an equip
//     from the Loadout page does.
//
// The text names items by their host id only. An item that has since been
// sold or traded is simply not found in the player's inventory when the
// loadout is put on, and that slot goes back to the stock weapon. So the text
// never has to be cleaned up when an item leaves, and it adds no work to any
// item delete on the host.
//
// This file is the one place both ends agree on the text, its limits and the
// number of loadouts.

#include "csgo_project/models.hpp"

#include <cstddef>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace cs {

constexpr int kLoadoutSetCount = 3;
// More than a full loadout for both sides with every extra the game can equip
// (agents, music kit, medal, graffiti), and small enough that the text always
// fits its column (see the sums beside the columns in inventory_repository.cpp).
constexpr std::size_t kLoadoutSetMaxEquips = 200;
constexpr std::size_t kLoadoutSetMaxDefaults = 60;
constexpr std::size_t kLoadoutSetEquipsTextMax = 6000;
constexpr std::size_t kLoadoutSetDefaultsTextMax = 1200;
// A name the player gives a loadout (30 Nov 2026): up to 24 characters. Only
// the player ever sees it. Empty means "not named", and the page then shows
// "Loadout 1" and so on.
constexpr std::size_t kLoadoutSetNameMaxChars = 24;

inline bool valid_loadout_set(int number)
{
    return number >= 1 && number <= kLoadoutSetCount;
}

// One equipped item: which side, which loadout slot, which item (host id).
struct LoadoutSetEquip {
    int classId = 0;
    int slotId = 0;
    unsigned long long dbItemId = 0;
};

// Everything a loadout is.
struct LoadoutSnapshot {
    std::vector<LoadoutSetEquip> equips;
    std::vector<DefaultEquip> defaults;
};

namespace detail {

// Reads "a:b:c,a:b:c" into triples. A piece that is not exactly three plain
// numbers is dropped, so text from anywhere can be read safely.
inline std::vector<std::vector<unsigned long long>> loadout_triples(const std::string& text)
{
    std::vector<std::vector<unsigned long long>> out;
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t end = text.find(',', at);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::vector<unsigned long long> numbers;
        bool good = end > at;
        unsigned long long value = 0;
        int digits = 0;
        for (std::size_t i = at; good && i <= end; ++i) {
            const char c = i < end ? text[i] : ':';
            if (c >= '0' && c <= '9') {
                value = value * 10 + static_cast<unsigned long long>(c - '0');
                if (++digits > 19) {
                    good = false;
                }
            } else if (c == ':') {
                if (digits == 0) {
                    good = false;
                }
                numbers.push_back(value);
                value = 0;
                digits = 0;
            } else {
                good = false;
            }
        }
        if (good && numbers.size() == 3) {
            out.push_back(std::move(numbers));
        }
        at = end + 1;
    }
    return out;
}

}  // namespace detail

// "team:slot:item,..." -- one side and slot only ever holds one item, so a
// second piece for the same side and slot is dropped.
inline std::vector<LoadoutSetEquip> decode_loadout_equips(const std::string& text)
{
    std::vector<LoadoutSetEquip> out;
    std::set<std::pair<int, int>> taken;
    for (const auto& numbers : detail::loadout_triples(text)) {
        if (out.size() >= kLoadoutSetMaxEquips) {
            break;
        }
        if (numbers[0] > 9 || numbers[1] > 999 || numbers[2] == 0) {
            continue;
        }
        LoadoutSetEquip equip;
        equip.classId = static_cast<int>(numbers[0]);
        equip.slotId = static_cast<int>(numbers[1]);
        equip.dbItemId = numbers[2];
        if (!taken.insert({equip.classId, equip.slotId}).second) {
            continue;
        }
        out.push_back(equip);
    }
    return out;
}

// Writes the equipped items of a loadout as text.
inline std::string encode_loadout_equips(const std::vector<LoadoutSetEquip>& equips)
{
    std::string out;
    std::set<std::pair<int, int>> taken;
    std::size_t written = 0;
    for (const auto& equip : equips) {
        if (written >= kLoadoutSetMaxEquips) {
            break;
        }
        if (equip.classId < 0 || equip.classId > 9 || equip.slotId < 0 || equip.slotId > 999 || equip.dbItemId == 0) {
            continue;
        }
        if (!taken.insert({equip.classId, equip.slotId}).second) {
            continue;
        }
        if (!out.empty()) {
            out += ',';
        }
        out += std::to_string(equip.classId) + ':' + std::to_string(equip.slotId) + ':' +
               std::to_string(equip.dbItemId);
        ++written;
    }
    return out;
}

// "definition:team:slot,..." -- the stock weapon choices (M4A1-S over M4A4
// and the like).
inline std::vector<DefaultEquip> decode_loadout_defaults(const std::string& text)
{
    std::vector<DefaultEquip> out;
    std::set<std::pair<int, int>> taken;
    for (const auto& numbers : detail::loadout_triples(text)) {
        if (out.size() >= kLoadoutSetMaxDefaults) {
            break;
        }
        if (numbers[0] == 0 || numbers[0] > 999999 || numbers[1] > 9 || numbers[2] > 999) {
            continue;
        }
        DefaultEquip equip;
        equip.itemDefinition = static_cast<int>(numbers[0]);
        equip.classId = static_cast<int>(numbers[1]);
        equip.slotId = static_cast<int>(numbers[2]);
        if (!taken.insert({equip.classId, equip.slotId}).second) {
            continue;
        }
        out.push_back(equip);
    }
    return out;
}

// Writes the plain guns of a loadout as text.
inline std::string encode_loadout_defaults(const std::vector<DefaultEquip>& defaults)
{
    std::string out;
    std::set<std::pair<int, int>> taken;
    std::size_t written = 0;
    for (const auto& equip : defaults) {
        if (written >= kLoadoutSetMaxDefaults) {
            break;
        }
        if (equip.itemDefinition <= 0 || equip.itemDefinition > 999999 || equip.classId < 0 || equip.classId > 9 ||
            equip.slotId < 0 || equip.slotId > 999) {
            continue;
        }
        if (!taken.insert({equip.classId, equip.slotId}).second) {
            continue;
        }
        if (!out.empty()) {
            out += ',';
        }
        out += std::to_string(equip.itemDefinition) + ':' + std::to_string(equip.classId) + ':' +
               std::to_string(equip.slotId);
        ++written;
    }
    return out;
}

// What the host stores: the text read and written back, so nothing but
// well-formed pieces within the limits ever reaches the database.
inline std::string clean_loadout_equips_text(const std::string& text)
{
    return encode_loadout_equips(decode_loadout_equips(text));
}

inline std::string clean_loadout_defaults_text(const std::string& text)
{
    return encode_loadout_defaults(decode_loadout_defaults(text));
}

// A loadout's name as it is stored: line breaks, tabs and other control
// characters become spaces, runs of spaces become one, the ends are trimmed,
// and it is cut at 24 characters (whole characters, so an accented letter or
// an emoji is never cut in half). Bytes that are not valid UTF-8 are dropped.
inline std::string clean_loadout_set_name(const std::string& raw)
{
    std::string out;
    std::size_t characters = 0;
    bool spaceWaiting = false;
    std::size_t i = 0;
    while (i < raw.size()) {
        const unsigned char lead = static_cast<unsigned char>(raw[i]);
        std::size_t length = 1;
        if (lead >= 0xF8) {
            ++i;
            continue;
        } else if (lead >= 0xF0) {
            length = 4;
        } else if (lead >= 0xE0) {
            length = 3;
        } else if (lead >= 0xC0) {
            length = 2;
        } else if (lead >= 0x80) {
            ++i;  // a continuation byte with nothing before it
            continue;
        }
        bool whole = i + length <= raw.size();
        for (std::size_t k = 1; whole && k < length; ++k) {
            whole = (static_cast<unsigned char>(raw[i + k]) & 0xC0) == 0x80;
        }
        if (!whole) {
            ++i;
            continue;
        }
        if (lead <= 0x20 || lead == 0x7F) {
            spaceWaiting = !out.empty();
            ++i;
            continue;
        }
        if (characters + (spaceWaiting ? 1 : 0) + 1 > kLoadoutSetNameMaxChars) {
            break;
        }
        if (spaceWaiting) {
            out += ' ';
            ++characters;
            spaceWaiting = false;
        }
        out.append(raw, i, length);
        ++characters;
        i += length;
    }
    return out;
}

// How many different items a loadout's text names (an item on for both sides
// counts once), for the number shown on the Loadout page.
inline int loadout_equips_item_count(const std::string& text)
{
    std::set<unsigned long long> ids;
    for (const auto& equip : decode_loadout_equips(text)) {
        ids.insert(equip.dbItemId);
    }
    return static_cast<int>(ids.size());
}

}  // namespace cs
