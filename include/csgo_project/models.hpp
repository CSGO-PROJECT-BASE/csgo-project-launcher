// The basic shapes used everywhere: an item, a player, a report, a lobby,
// rarity and sort types.

#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>

namespace cs {

enum class QueueType {
    Casual = 0,
    Competitive = 1
};

enum class RarityTier {
    Consumer = 0,
    Industrial,
    MilSpec,
    Restricted,
    Classified,
    Covert,
    Extraordinary,  // Knives and gloves ("Gold", game rarity 7)
    // Contraband (e.g. M4A4 | Howl): above Covert, below the gold specials. It
    // is APPENDED rather than inserted between Covert and Extraordinary so
    // Extraordinary keeps its enum value 6 and every rarity already written to
    // the database still means what it did. Visual order comes from
    // rarity_weight(), not from the enum's integer value.
    Contraband
};

enum class InventorySort {
    MostRecent = 0,
    FloatValue,
    Rarity,
    Collection
};

enum class InventoryItemType {
    Skin = 0,
    Sticker,
    Agent,
    Graffiti,
    Case,
    Key,
    MusicKit
};

inline std::string inventory_item_type_to_lower(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    return value;
}

// A gun, knife or glove skin: "<weapon> | <finish>" (11 Nov 2026). Some real
// finishes contain words the type guesser below looks for: "MP5-SD | Agent",
// "Specialist Gloves | Field Agent" and "Desert Eagle | Calligraffiti" were
// taken for an agent or a graffiti, so they could not be traded up, quick
// sold, given stickers or equipped. The weapon part decides it instead. A
// StatTrak, Souvenir or star prefix in front is allowed.
inline bool is_weapon_skin_name(const std::string& name)
{
    const std::size_t bar = name.find(" | ");
    if (bar == std::string::npos) {
        return false;
    }
    std::string weapon = name.substr(0, bar);
    for (const char* prefix : {"\xE2\x98\x85 ", "StatTrak\xE2\x84\xA2 ", "Souvenir "}) {
        const std::string p(prefix);
        if (weapon.rfind(p, 0) == 0) {
            weapon.erase(0, p.size());
        }
    }
    static const char* const kWeapons[] = {
        "AK-47", "AUG", "AWP", "CZ75-Auto", "Desert Eagle", "Dual Berettas", "FAMAS", "Five-SeveN",
        "G3SG1", "Galil AR", "Glock-18", "M249", "M4A1-S", "M4A4", "MAC-10", "MAG-7", "MP5-SD",
        "MP7", "MP9", "Negev", "Nova", "P2000", "P250", "P90", "PP-Bizon", "R8 Revolver", "SCAR-20",
        "SG 553", "SSG 08", "Sawed-Off", "Tec-9", "UMP-45", "USP-S", "XM1014", "Zeus x27",
        "Bayonet", "M9 Bayonet", "Karambit", "Shadow Daggers", "Hand Wraps",
    };
    for (const char* known : kWeapons) {
        if (weapon == known) {
            return true;
        }
    }
    const auto endsWith = [&weapon](const char* tail) {
        const std::string t(tail);
        return weapon.size() > t.size() && weapon.compare(weapon.size() - t.size(), t.size(), t) == 0;
    };
    return endsWith(" Knife") || endsWith(" Gloves");
}

// What kind of item this is, from its name.
inline InventoryItemType inventory_item_type_from_name(const std::string& name)
{
    if (name.empty()) {
        return InventoryItemType::Skin;
    }
    if (is_weapon_skin_name(name)) {
        return InventoryItemType::Skin;
    }

    const std::string normalized = inventory_item_type_to_lower(name);
    if (normalized.find("sticker") != std::string::npos) {
        return InventoryItemType::Sticker;
    }
    if (normalized.find("graffiti") != std::string::npos) {
        return InventoryItemType::Graffiti;
    }
    if (normalized.find("music") != std::string::npos && normalized.find("kit") != std::string::npos) {
        return InventoryItemType::MusicKit;
    }
    if (normalized.find("case key") != std::string::npos || normalized.find(" key") != std::string::npos) {
        return InventoryItemType::Key;
    }
    // Tools (Name Tag, Storage Unit) are container-like: no float wear or pattern.
    if (normalized == "name tag" || normalized == "storage unit") {
        return InventoryItemType::Case;
    }
    // Weapon skins are named "<weapon> | <finish>" and can legitimately contain
    // container-like words (e.g. "AK-47 | Case Hardened", "Karambit | Case
    // Hardened"). The " | " separator tells them apart from real containers,
    // whose names (cases, capsules, souvenir packages) never contain it. Without
    // this guard those skins were classified as Cases, which hid their float and
    // pattern id and disabled pattern-based CSFloat pricing.
    if (normalized.find(" | ") == std::string::npos &&
        (normalized.find("case") != std::string::npos || normalized.find("capsule") != std::string::npos || normalized.find("package") != std::string::npos)) {
        return InventoryItemType::Case;
    }
    if (normalized.find("agent") != std::string::npos || normalized.find("bloody darryl") != std::string::npos || normalized.find("the professionals") != std::string::npos) {
        return InventoryItemType::Agent;
    }
    return InventoryItemType::Skin;
}

inline std::string to_string(InventoryItemType itemType)
{
    switch (itemType) {
    case InventoryItemType::Sticker:
        return "Sticker";
    case InventoryItemType::Agent:
        return "Agent";
    case InventoryItemType::Graffiti:
        return "Graffiti";
    case InventoryItemType::Case:
        return "Case";
    case InventoryItemType::Key:
        return "Key";
    case InventoryItemType::MusicKit:
        return "Music Kit";
    default:
        return "Skin";
    }
}

// One equipped loadout slot on an item instance: which team (class) and
// loadout slot the item is equipped in. Mirrors csgo_gc's equipped_state.
struct EquippedSlot {
    int classId = 0;  // 0=noteam, 2=T, 3=CT
    int slotId = 0;   // game loadout slot index
};

// "Equip the stock item of definition X in slot Y" — csgo_gc's default_equips
// (e.g. choosing M4A1-S over M4A4). Belongs to the player, not to an item.
struct DefaultEquip {
    int itemDefinition = 0;
    int classId = 0;
    int slotId = 0;
};

// Where a sticker was placed on its weapon, when the player moved it off its
// slot's own spot in the game's apply-sticker view (csgo_gc's free sticker
// placement, client_stickers.cpp): a slide along the gun's surface (across,
// up: game units), a turn (degrees, clockwise) and a size (1 = the game's).
// Kept as the floats the GC keeps -- the "sticker_placements" block of the
// item's inventory.txt entry -- and carried to the host and back with the
// sticker itself (item_stickers.offset_x / offset_y / rotation / scale).
struct StickerPlacement {
    float across = 0.0F;
    float up = 0.0F;
    float rotate = 0.0F;
    float size = 1.0F;
    bool set = false;   // false: the sticker sits where the game puts it
};

inline bool sticker_placements_equal(const StickerPlacement& a, const StickerPlacement& b)
{
    if (a.set != b.set) {
        return false;
    }
    if (!a.set) {
        return true;
    }
    const auto same = [](float x, float y) { return x > y ? x - y < 0.0001F : y - x < 0.0001F; };
    return same(a.across, b.across) && same(a.up, b.up) && same(a.rotate, b.rotate) && same(a.size, b.size);
}

// How many sticker slots a weapon has in this project's game: the schema's
// six plus the four csgo_gc added (sticker_placement.h, StickerPlacement::Slots).
constexpr int kGcStickerSlots = 10;
// ... of which the schema's own: the slots a launcher from before csgo_gc's
// added ones (and before sticker placements) knows about.
constexpr int kLegacyStickerSlots = 6;

// The csgo_gc attribute of a sticker slot: its kit id, or (+1) its scrape
// wear. Slots 0-5 are the schema's own, 113 + 4N; slots 6-9 were added as
// 300 + 4(N - 6). Mirrors sticker_placement.h, StickerAttribute.
inline int gc_sticker_attribute(int slot, bool wear = false)
{
    return (slot < 6 ? 113 + slot * 4 : 300 + (slot - 6) * 4) + (wear ? 1 : 0);
}

// The sticker placements of an item as ONE text field, for the state file
// and the wire: "<slot>:<across>:<up>:<rotate>:<size>" per placed slot,
// joined with ';'. Empty when nothing is placed. No tabs, newlines or commas,
// so it travels through encode_field untouched.
inline std::string join_sticker_placements(const std::vector<StickerPlacement>& placements)
{
    std::string text;
    for (std::size_t slot = 0; slot < placements.size(); ++slot) {
        const StickerPlacement& p = placements[slot];
        if (!p.set) {
            continue;
        }
        char buffer[96];
        std::snprintf(buffer, sizeof(buffer), "%s%u:%.4f:%.4f:%.4f:%.4f", text.empty() ? "" : ";",
                      static_cast<unsigned>(slot), static_cast<double>(p.across), static_cast<double>(p.up),
                      static_cast<double>(p.rotate), static_cast<double>(p.size));
        text += buffer;
    }
    return text;
}

// A placement read back: clamped to the ranges csgo_gc stores (across +-32,
// up +-16, size 0.5..2, rotate 0..360), false for anything that is not four
// finite numbers.
inline bool parse_sticker_placement_values(const char* text, StickerPlacement& out)
{
    // four numbers separated by ':' (strtof, not sscanf: the launcher builds
    // without _CRT_SECURE_NO_WARNINGS)
    float values[4] = {0.0F, 0.0F, 0.0F, 1.0F};
    const char* cursor = text;
    for (int i = 0; i < 4; ++i) {
        if (!cursor || *cursor == '\0') {
            return false;
        }
        char* end = nullptr;
        values[i] = std::strtof(cursor, &end);
        if (end == cursor) {
            return false;
        }
        cursor = end;
        if (i < 3) {
            if (*cursor != ':') {
                return false;
            }
            ++cursor;
        }
    }
    const float across = values[0];
    const float up = values[1];
    float rotate = values[2];
    const float size = values[3];
    if (!std::isfinite(across) || !std::isfinite(up) || !std::isfinite(rotate) || !std::isfinite(size)) {
        return false;
    }
    out.across = std::clamp(across, -32.0F, 32.0F);
    out.up = std::clamp(up, -16.0F, 16.0F);
    rotate = std::fmod(rotate, 360.0F);
    out.rotate = rotate < 0.0F ? rotate + 360.0F : rotate;
    out.size = std::clamp(size, 0.5F, 2.0F);
    out.set = true;
    return true;
}

// Reads the exact sticker places of an item.
inline std::vector<StickerPlacement> parse_sticker_placements(const std::string& text)
{
    std::vector<StickerPlacement> placements;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find(';', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        const std::string entry = text.substr(start, end - start);
        start = end + 1;
        const std::size_t colon = entry.find(':');
        if (colon == std::string::npos || colon == 0 || colon > 2
            || !std::all_of(entry.begin(), entry.begin() + static_cast<std::ptrdiff_t>(colon),
                            [](char c) { return c >= '0' && c <= '9'; })) {
            continue;
        }
        const int slot = std::atoi(entry.substr(0, colon).c_str());
        StickerPlacement placement;
        if (slot < 0 || slot >= kGcStickerSlots || !parse_sticker_placement_values(entry.c_str() + colon + 1, placement)) {
            continue;
        }
        if (placements.size() <= static_cast<std::size_t>(slot)) {
            placements.resize(static_cast<std::size_t>(slot) + 1);
        }
        placements[static_cast<std::size_t>(slot)] = placement;
    }
    return placements;
}

inline bool sticker_placements_equal(const std::vector<StickerPlacement>& a, const std::vector<StickerPlacement>& b)
{
    const std::size_t count = std::max(a.size(), b.size());
    for (std::size_t i = 0; i < count; ++i) {
        const StickerPlacement left = i < a.size() ? a[i] : StickerPlacement{};
        const StickerPlacement right = i < b.size() ? b[i] : StickerPlacement{};
        if (!sticker_placements_equal(left, right)) {
            return false;
        }
    }
    return true;
}

struct InventoryItem {
    int itemId = 0;
    unsigned long long gcItemId = 0;  // raw csgo_gc/inventory.txt key this item was last seen under.
                                      // csgo_gc numbers items it creates in-game (unboxes, trade-ups)
                                      // with 64-bit ids that do not fit itemId, so it is the only
                                      // stable handle for them across game rewrites. 0 = never seen
                                      // in a game-authored file.
    std::string itemName;
    std::time_t acquiredAt = 0;
    float floatValue = 0.0F;
    RarityTier rarity = RarityTier::Consumer;
    std::string collectionName;
    InventoryItemType itemType = InventoryItemType::Skin;
    int paintSeed = 0;  // 0 = auto (derive from itemId)
    int paintKit = 0;   // 0 = use catalog default; carries the real paint kit id for
                        // finishes the catalog collapses (e.g. every Doppler phase/gem)
    // Player-set padlock. A locked item is skipped by Clear Inventory (and any
    // other bulk wipe) so a wipe cannot take the things somebody cares about.
    // Launcher-local, not a server-side permission: it is re-applied after a
    // backend adopt by matching on dbItemId/clientUid, and persisted in the TSV.
    bool locked = false;
    bool souvenir = false;          // gold Souvenir quality (12) applied in-game
    int tournamentEventId = 0;      // tournament event id (attribute 137) for souvenirs
    std::vector<int> stickerKits;   // sticker kit ids for slots 0..N (empty = none)
    std::vector<float> stickerWears; // scrape wear 0..1 per slot, parallel to stickerKits
                                     // (missing/short = 0). MUST round-trip to the GC file:
                                     // csgo_gc removes a sticker outright on first scrape
                                     // when its wear attribute is absent.
    std::vector<StickerPlacement> stickerPlacements; // where each sticker was placed, parallel to
                                     // stickerKits (missing/short = the slot's own spot). Round-trips
                                     // to the GC file, the state file, the host and the database.
    bool stickerPlacementsKnown = true; // false: the line that carried this item had no placement
                                     // field at all -- an older launcher or host (before 20 Oct 2026)
                                     // -- so whatever the other side already holds for it is kept
                                     // rather than taken as "nothing placed". In-memory only.

    // MariaDB backend fields (see include/csgo_project/inventory_manager.hpp).
    long long dbItemId = 0;         // item_instances.item_id — permanent unique id (0 = not stored yet)
    std::string clientUid;          // 32 hex chars generated once by the launcher and never reused:
                                    // the database idempotency key. dbItemId alone cannot prevent
                                    // duplicates because a save whose response is lost (host dropout)
                                    // commits the INSERT server-side while the client keeps dbItemId==0
                                    // and re-sends the item. Matching on client_uid makes the re-send
                                    // resolve to the existing row instead of inserting another copy.
    int statTrakCount = -1;         // -1 = not StatTrak
    std::string nameTag;            // empty = no nametag
    std::time_t tradeLockUntil = 0; // 0 = not trade locked
    std::vector<EquippedSlot> equippedState;  // where this item is equipped (empty = not equipped)
    long long casketId = 0;         // local itemId of the storage unit holding this item (0 = main inventory)
    int origin = 0;                 // csgo_gc CSOEconItem origin: 8 = found in a crate, 4 = crafted
                                    // (trade-up), 2 = purchased, 24 = launcher-minted placeholder.
                                    // 0 = unknown; the GC file writer substitutes 24 in that case so
                                    // launcher-created items keep their historical value.
    /**
     * The backpack SLOT the game has this item in, or 0 when it has never
     * positioned it.
     *
     * The client orders the in-game grid by this number, ascending, and the
     * player changes it by dragging an item. It comes back out of
     * csgo_gc/inventory.txt, so it is the game's answer and not the launcher's.
     *
     * WHY IT IS HERE AT ALL: write_gc_inventory used to number every slot from
     * acquiredAt on every write, which meant no arrangement the player made in
     * game outlived the next launcher write -- the item went straight back to
     * where its acquisition time put it. An item that had just been traded for
     * carried the newest acquisition time of anything owned, so it went back to
     * the very top, every time, and looked pinned there.
     *
     * 0 is a real state and the common one for a new item: unboxed, traded for
     * or spawned a moment ago and not yet seen by the game. Those still sort by
     * acquiredAt, which is what puts a new item at the top to begin with.
     */
    unsigned int gcSlot = 0;

    bool fileSourced = false;       // in-memory only, never persisted: true when this entry came
                                    // from csgo_gc/inventory.txt rather than the launcher's own
                                    // state. The database adopt path uses it to refuse to keep an
                                    // unbacked item that only ever existed in that file.
};

struct InviteCode {
    std::string code;
    int ownerPlayerId = 0;
    bool redeemed = false;
    int redeemedByPlayerId = 0;
    std::time_t createdAt = 0;
    std::time_t redeemedAt = 0;
};

struct PlayerProfile {
    int playerId = 0;
    std::string email;
    std::string password;
    std::string username;
    int strikeRating = 1000;
    int wins = 0;
    int losses = 0;
    int totalMvpStars = 0;
    /**
     * The wallet, in US cents.
     *
     * Money, not an abstract counter. It is denominated in the same unit the
     * price sheet is -- USD cents as a whole number -- so a case that the
     * sheet values at 298 costs 298, and no rate sits between the shop and
     * what an item is actually worth. What the player SEES is converted at
     * display time into whichever currency they picked, by exactly the code
     * that converts skin prices (format_currency_value); the stored value
     * never changes when they change that setting.
     *
     * long long rather than int for the reason every money field is: cents
     * are 100x the numbers credits were, and a balance that silently wraps is
     * the one arithmetic bug nobody forgives.
     *
     * 2500 = $25.00 is the starting balance, and matches the old default of
     * 2500 credits at the 1 credit = 1 cent rate the conversion used.
     */
    long long walletBalanceCents = 2500;
    bool premiumTier = false;
    bool supporterBadge = false;
    int invitedByPlayerId = 0;
    bool isAdmin = false;
    bool banned = false;
    std::string banReason;
    std::time_t banExpiresAt = 0;
    int inviteAllowance = 0;
    std::vector<int> friendIds;
    std::vector<int> invitedPlayerIds;
    std::vector<InventoryItem> inventory;
    std::vector<DefaultEquip> defaultEquips;  // csgo_gc default_equips (stock-weapon loadout choices)
    std::vector<int> completedMissionIds;  // mission ids whose credit reward has already been granted
    int displayStatus = 0;  // FriendPresence enum value (0=Online, 4=Offline, 3=Away)
    std::time_t lastActivityTime = 0;  // Timestamp of last user activity (for auto-away timer)
};

struct PlayerReport {
    int reportId = 0;
    int reporterPlayerId = 0;
    int subjectPlayerId = 0;
    std::string reason;
    bool resolved = false;
    std::time_t createdAt = 0;
    std::time_t resolvedAt = 0;
};

struct FriendRequest {
    int fromPlayerId = 0;
    int toPlayerId = 0;
    std::time_t createdAt = 0;
};

struct DirectMessage {
    int fromPlayerId = 0;
    int toPlayerId = 0;
    std::string text;
    std::time_t sentAt = 0;
};

struct Lobby {
    int lobbyId = 0;
    int leaderId = 0;
    QueueType queueType = QueueType::Casual;
    std::vector<int> memberIds;
    std::vector<int> readyMemberIds;
};

std::string to_string(QueueType queueType);
std::string to_string(RarityTier rarityTier);

}  // namespace cs
