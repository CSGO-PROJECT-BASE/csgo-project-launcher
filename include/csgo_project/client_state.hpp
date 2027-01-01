#pragma once

// ---------------------------------------------------------------------------
// ClientState — the launcher's local data model.
//
// Extracted verbatim from gui_app.cpp (Stage 2 of the React/WebView2
// migration). It was previously a private member of the GDI window class,
// which meant the application's entire data model, its TSV persistence and the
// csgo_gc inventory.txt seam could not outlive the renderer. Nothing here
// touches Win32 drawing, GDI+, the message loop or any UI state — that was
// verified before the move — so it is now owned by AppHost and shared by
// whichever front end is presenting it.
//
// This header is intentionally header-only for now: the move is a pure cut and
// paste so it can be reviewed as one, and splitting the ~4,400 lines of inline
// method bodies into a .cpp is a separate, mechanical follow-up that is far
// easier once the class is isolated.
// ---------------------------------------------------------------------------

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "csgo_project/item_limits.hpp"
#include "csgo_project/gc_item_mapping.hpp"
#include "csgo_project/loadout_sets.hpp"
#include "csgo_project/loadout_slots.hpp"
#include "csgo_project/models.hpp"
#include "csgo_project/weapon_charms.hpp"
#include "csgo_project/text_encoding.hpp"

// Only for debug_log's sink hook below. A small, dependency-free header: it
// declares no class this file uses and adds no link dependency, so the test
// targets that compile against client_state.hpp with an explicit source list
// keep building unchanged.
#include "csgo_project/launcher_log.hpp"
#include "csgo_project/profile.hpp" // Tracy zones, profiling build only (CS_TRACY)

// Catalog data ClientState reads directly. item_catalog.hpp is the big one;
// the other three supply doppler phases, collectibles and tournament sticker
// kits, all of which the GC inventory writer and the unbox paths consult.
#include "item_catalog.hpp"
#include "doppler_phase_catalog.hpp"
#include "collectible_catalog.hpp"
#include "music_kit_catalog.hpp"
#include "base_item_catalog.hpp"
#include "rolled_items_catalog.hpp"
#include "tournament_stickers.hpp"
#include "case_keys.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cs {

using cs::DirectMessage;
using cs::FriendRequest;
using cs::InventoryItem;
using cs::InventorySort;
using cs::InviteCode;
using cs::Lobby;
using cs::PlayerProfile;
using cs::PlayerReport;
using cs::QueueType;
using cs::RarityTier;

// ---------------------------------------------------------------------------
// Support types and helpers ClientState depends on.
//
// This is the transitive closure of what the class actually referenced from
// gui_app.cpp's anonymous namespace — computed mechanically, not by eye. They
// are inline here because gui_app.cpp still uses 18 of them directly.
// ---------------------------------------------------------------------------

// The generated item_catalog.hpp splits entries across three arrays:
// ITEM_CATALOG (main), EXTRA_ITEM_CATALOG (hand-added specials) and
// MISSING_SKINS_CATALOG (skins absent from the main dump, e.g. every
// collection from Chroma 3 onwards). The launcher needs to treat them as a
// single catalog, so this returns a merged view built once on first use.
inline const std::vector<cs::ItemCatalogEntry>& all_catalog_entries()
{
    static const std::vector<cs::ItemCatalogEntry> combined = [] {
        std::vector<cs::ItemCatalogEntry> merged;
        merged.reserve(cs::ITEM_CATALOG.size() + cs::EXTRA_ITEM_CATALOG.size() + cs::MISSING_SKINS_CATALOG.size() + cs::DOPPLER_PHASE_CATALOG.size()
                       + cs::COLLECTIBLE_CATALOG.size() + cs::MUSIC_KIT_CATALOG.size() + cs::BASE_ITEM_CATALOG.size()
                       + cs::ROLLED_ITEMS_CATALOG.size());
        merged.insert(merged.end(), cs::ITEM_CATALOG.begin(), cs::ITEM_CATALOG.end());
        merged.insert(merged.end(), cs::EXTRA_ITEM_CATALOG.begin(), cs::EXTRA_ITEM_CATALOG.end());
        merged.insert(merged.end(), cs::MISSING_SKINS_CATALOG.begin(), cs::MISSING_SKINS_CATALOG.end());
        // Per-phase Doppler / Gamma Doppler entries so the inventory search can find
        // specific phases and gems (the base catalog collapses them into one entry).
        merged.insert(merged.end(), cs::DOPPLER_PHASE_CATALOG.begin(), cs::DOPPLER_PHASE_CATALOG.end());
        // Tournament trophies, pick'em trophies, map pins, coins and medals.
        merged.insert(merged.end(), cs::COLLECTIBLE_CATALOG.begin(), cs::COLLECTIBLE_CATALOG.end());
        // Music kits (10 Oct 2026): defIndex is the music id, see music_kit_catalog.hpp.
        merged.insert(merged.end(), cs::MUSIC_KIT_CATALOG.begin(), cs::MUSIC_KIT_CATALOG.end());
        // Vanilla knives and base weapons: (def, 0) items -- see the header.
        merged.insert(merged.end(), cs::BASE_ITEM_CATALOG.begin(), cs::BASE_ITEM_CATALOG.end());
        // Everything a container can roll that the lists above had no row for
        // (7 Nov 2026): plain Bayonet finishes, Night Stripe, CS2 Dopplers and
        // gloves, patches, graffiti, agents. See rolled_items_catalog.hpp.
        merged.insert(merged.end(), cs::ROLLED_ITEMS_CATALOG.begin(), cs::ROLLED_ITEMS_CATALOG.end());

        // NOTE: this used to synthesize a searchable "<Case> Key" entry for every
        // real weapon case (all sharing def_index 1203). They are gone on purpose.
        // A key is not an ownable item in this launcher: keys are derived at write
        // time in write_gc_inventory from the cases the player actually holds, so
        // every case ships with the key that opens it. A key that can be searched
        // for is a key that can be added, spawned and persisted independently of
        // any case, which is exactly the orphaned-key state this catalog must not
        // be able to express.
        return merged;
    }();
    return combined;
}

enum class FriendPresence {
    Online,
    InMatch,
    Queueing,
    Away,
    Offline,
    InParty
};

struct ActionResult {
    bool success = false;
    std::string message;
};

struct TradeRequest {
    int fromPlayerId = 0;
    int toPlayerId = 0;
    std::time_t createdAt = 0;
};

/**
 * The launcher's oldest logging call, kept as-is at several hundred call sites.
 *
 * It now has somewhere better to go. LauncherLog installs itself as the sink in
 * launcher_log.cpp, and from that moment every message below lands in this
 * run's own file under logs/ with a level, a thread and a timestamp, instead of
 * being appended to one shared csgo_project_debug.log that interleaves
 * every run the player has ever done.
 *
 * The path below the sink check is NOT dead code and must stay working. It runs
 * for anything logged before WinMain opens the session file, for a build where
 * the log directory cannot be created, and for the unit-test binaries that
 * compile this header without linking launcher_log.cpp. The rule is that a
 * message is never lost because the nicer logger was not available.
 */
inline void debug_log(const std::string& message)
{
    OutputDebugStringA((message + "\n").c_str());

    // Acquired once. Re-reading the atomic after the call would let close() land
    // in between and send the same message to both files.
    if (const DebugLogSink sink = debug_log_sink().load()) {
        sink(message);
        return;
    }

    try {
        // Keep one open handle for the process lifetime instead of
        // opening/closing the file on every call; the log is written from
        // multiple threads, so serialize appends with a mutex.
        static std::mutex logMutex;
        std::lock_guard<std::mutex> lock(logMutex);
        static std::ofstream out = [] {
            const std::filesystem::path logPath =
                std::filesystem::current_path() / "csgo_project_debug.log";
            // F1: rotate at startup — the log reached 80+ MB in the field
            // (append-only, flushed per call, no cap).
            std::error_code sizeEc;
            if (std::filesystem::exists(logPath, sizeEc) && !sizeEc &&
                std::filesystem::file_size(logPath, sizeEc) > (10u << 20) && !sizeEc) {
                const std::wstring rotatedPath = logPath.wstring() + L".1";
                MoveFileExW(logPath.c_str(), rotatedPath.c_str(), MOVEFILE_REPLACE_EXISTING);
            }
            std::ofstream stream(logPath, std::ios::app);
            if (stream) {
                // G3: first line of every session identifies the build.
                stream << "=== CsgoProject launcher build " CS_BUILD_STAMP " ===\n";
            }
            return stream;
        }();
        // F1: a runaway session cannot fill the disk either.
        static std::size_t sessionLogBytes = 0;
        constexpr std::size_t kMaxSessionLogBytes = 50u << 20;
        if (out && sessionLogBytes < kMaxSessionLogBytes) {
            SYSTEMTIME t{};
            GetLocalTime(&t);
            char buf[64];
            sprintf_s(buf, "%04u-%02u-%02u %02u:%02u:%02u.%03u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
            out << "[" << buf << "] " << message << "\n";
            out.flush();
            sessionLogBytes += message.size() + 32;
            if (sessionLogBytes >= kMaxSessionLogBytes) {
                out << "=== session log cap reached, further messages suppressed ===\n";
                out.flush();
            }
        }
    } catch (...) {
    }
}

// B1: finish writing `file` (opened on tmpPath) and atomically replace
// finalPath with it. A crash at any point leaves the previous file intact;
// the caller must treat `false` as "nothing changed on disk".
inline bool commit_file_atomically(std::FILE* file, const std::filesystem::path& tmpPath,
                            const std::filesystem::path& finalPath)
{
    bool ok = (std::ferror(file) == 0);
    if (std::fclose(file) != 0) {
        ok = false;
    }
    if (!ok) {
        _wremove(tmpPath.c_str());
        debug_log("commit_file_atomically: write/close failed, temp file discarded");
        return false;
    }
    if (!MoveFileExW(tmpPath.c_str(), finalPath.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        debug_log("commit_file_atomically: MoveFileExW failed (error " +
                  std::to_string(GetLastError()) + "), temp file discarded");
        _wremove(tmpPath.c_str());
        return false;
    }
    return true;
}

// A2: the whole contents of a file, or an empty optional if it could not be
// read. Used to compare a freshly written inventory.txt against the one already
// on disk before deciding whether replacing it is worth waking the game for.
inline std::optional<std::string> read_file_bytes(const std::filesystem::path& path)
{
    std::FILE* file = _wfopen(path.c_str(), L"rb");
    if (!file) {
        return std::nullopt;
    }
    std::string contents;
    char buffer[8192];
    std::size_t got = 0;
    while ((got = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        contents.append(buffer, got);
    }
    const bool ok = (std::ferror(file) == 0);
    std::fclose(file);
    if (!ok) {
        return std::nullopt;
    }
    return contents;
}

// A2: the part of an inventory.txt that carries MEANING. The trailing cs_meta
// block is a writer stamp and a nonce that changes on every write by
// construction, so comparing whole documents would never find two alike.
// cs_meta must therefore be the LAST block the launcher writes: anything
// after it (the cs_voucher block once was) is invisible to this comparison,
// and a write that changes only that is elided as "nothing changed".
inline std::string gc_document_body(const std::string& document)
{
    const std::size_t meta = document.find("\"cs_meta\"");
    return meta == std::string::npos ? document : document.substr(0, meta);
}

// B6/G5: replace `destination` with a copy of `source` without ever leaving a
// truncated destination behind. std::filesystem::copy_file(overwrite_existing)
// truncates in place, which is exactly the window this closes.
inline bool mirror_file_atomically(const std::filesystem::path& source,
                                   const std::filesystem::path& destination)
{
    std::error_code ec;
    const std::filesystem::path tmpPath = destination.wstring() + L".tmp";
    std::filesystem::copy_file(source, tmpPath,
        std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        debug_log("mirror_file_atomically: copy to temp failed (" + ec.message() + ")");
        std::error_code cleanupEc;
        std::filesystem::remove(tmpPath, cleanupEc);
        return false;
    }
    std::filesystem::rename(tmpPath, destination, ec);
    if (ec) {
        debug_log("mirror_file_atomically: rename failed (" + ec.message() +
                  "), destination left intact");
        std::error_code cleanupEc;
        std::filesystem::remove(tmpPath, cleanupEc);
        return false;
    }
    return true;
}

// Storage units (csgo_gc def_index 1201). One predicate rather than the name
// comparison this used to be spelled out as, so a caller can never accidentally
// test it a slightly different way: the unit's DISPLAY name is always
// "Storage Unit" -- the player's own label lives in nameTag, and both the
// parser and add_storage_unit() keep it that way.
inline bool is_storage_unit(const InventoryItem& item)
{
    return item.itemName == "Storage Unit";
}

// True when this item is INSIDE a storage unit. Stored items are deliberately
// absent from the in-game backpack (csgo_gc leaves them out of the cache
// subscription and the client streams them on demand), and they are absent
// from the launcher's grid for the same reason: a storage unit that shows its
// contents twice is not a storage unit.
inline bool is_stored_in_unit(const InventoryItem& item)
{
    return item.casketId > 0;
}

// THE INVENTORY LIMIT (6 Dec 2026, item_limits.hpp). The most items a main
// inventory may hold. A player with 229,409 items crashed twice in 33 seconds:
// the game froze taking in the inventory and never drew another frame
// (project doc crash-findings-2026-12-06-player-with-229409-items.md). The
// host refuses new items past it; this launcher warns at sign-in and will not
// search for a match or start the game while a player is over it.
//
// What counts (the owner's rules): everything in the main inventory. Items
// inside a storage unit do not count, and keys never count.
inline constexpr std::size_t kGameItemLimit = static_cast<std::size_t>(kMainInventoryLimit);

// 229409 as "229,409", for the sentences below.
inline std::string game_item_count_text(std::size_t count)
{
    std::string digits = std::to_string(count);
    for (int at = static_cast<int>(digits.size()) - 3; at > 0; at -= 3) {
        digits.insert(static_cast<std::size_t>(at), ",");
    }
    return digits;
}

// The sentence a player is refused with when their inventory is over the
// limit. Says what to do about it, in plain words.
inline std::string game_item_limit_refusal(std::size_t count)
{
    return "Your inventory has " + game_item_count_text(count) + " items. The game can only load "
           + game_item_count_text(kGameItemLimit) + ", so you cannot search for a match or start the game "
           "until you have " + game_item_count_text(kGameItemLimit) + " or fewer. Quick sell items or cases on "
           "the Inventory page, or put items into a storage unit (items in a storage unit do not count).";
}

// A stock weapon the game made an item out of (a sticker or a name tag on a
// default gun): the "Base Weapons" catalog collection. Persisted, never drawn
// in the backpack, never traded -- it is the gun everybody already has.
inline bool is_base_weapon(const InventoryItem& item)
{
    return cs::is_base_weapon_collection(item.collectionName);
}

// Exact display name -> catalog entry. The fuzzy search
// (find_catalog_entry_by_name) is for what a PERSON typed; this is for code
// that already holds a canonical name and must not be given a near miss.
// all_catalog_entries() returns a function-local static, so these pointers are
// stable for the life of the process. First occurrence wins, matching the
// precedence the merged catalog itself is built with.
inline const std::unordered_map<std::string, const cs::ItemCatalogEntry*>& catalog_by_exact_name()
{
    static const std::unordered_map<std::string, const cs::ItemCatalogEntry*> index = [] {
        std::unordered_map<std::string, const cs::ItemCatalogEntry*> result;
        result.reserve(all_catalog_entries().size() * 2);
        for (const cs::ItemCatalogEntry& entry : all_catalog_entries()) {
            result.emplace(std::string(entry.name), &entry);
        }
        return result;
    }();
    return index;
}

// True item type for an inventory entry. Older saves and most generated
// catalog entries store non-skins with the default Skin type, so the
// collection and name prefix are used to recover the real type (stickers,
// cases/capsules, graffiti, agents, keys, music kits). Non-skins have no
// float wear or pattern ID.
inline cs::InventoryItemType effective_item_type(const InventoryItem& item)
{
    // Weapon skins are named "<weapon> | <finish>" and can carry container-like
    // words (e.g. "AK-47 | Case Hardened"). Older TSV/service saves and DB rows
    // may have stored a stale Case type for them (the classifier once matched
    // the bare substring "case"). The " | " separator — which real containers
    // never contain — proves it is a skin, so its float, pattern and
    // pattern-based pricing survive a launcher reopen instead of vanishing.
    if (item.itemType == cs::InventoryItemType::Case &&
        item.itemName.find(" | ") != std::string::npos) {
        return cs::InventoryItemType::Skin;
    }
    // The same for a gun, knife or glove skin saved as an agent or graffiti
    // ("MP5-SD | Agent", "Desert Eagle | Calligraffiti"), 11 Nov 2026.
    if (item.itemType != cs::InventoryItemType::Skin && cs::is_weapon_skin_name(item.itemName)) {
        return cs::InventoryItemType::Skin;
    }
    if (item.itemType != cs::InventoryItemType::Skin) {
        return item.itemType;
    }
    const std::string& collection = item.collectionName;
    if (collection == "Stickers") return cs::InventoryItemType::Sticker;
    if (collection == "Cases") return cs::InventoryItemType::Case;
    if (collection == "Graffiti") return cs::InventoryItemType::Graffiti;
    if (collection == "Agents") return cs::InventoryItemType::Agent;
    if (collection == "Keys") return cs::InventoryItemType::Key;
    if (collection == "Music Kits") return cs::InventoryItemType::MusicKit;
    if (collection == "Tools") return cs::InventoryItemType::Case;
    if (collection == "Collectibles") return cs::InventoryItemType::Case;
    if (item.itemName.rfind("Sticker | ", 0) == 0) return cs::InventoryItemType::Sticker;
    if (item.itemName.rfind("Sealed Graffiti | ", 0) == 0) return cs::InventoryItemType::Graffiti;
    if (item.itemName.rfind("Music Kit | ", 0) == 0) return cs::InventoryItemType::MusicKit;
    return cs::InventoryItemType::Skin;
}

inline std::time_t now_epoch()
{
    return std::time(nullptr);
}

inline std::wstring utf8_to_wide(const std::string& text)
{
    if (text.empty()) {
        return std::wstring();
    }

    const int requiredSize = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    if (requiredSize <= 0) {
        return std::wstring();
    }

    std::wstring converted(static_cast<std::size_t>(requiredSize), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, converted.data(), requiredSize);
    converted.pop_back();
    return converted;
}

inline std::string wide_to_utf8(const std::wstring& text)
{
    if (text.empty()) {
        return std::string();
    }

    const int requiredSize = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (requiredSize <= 0) {
        return std::string();
    }

    std::string converted(static_cast<std::size_t>(requiredSize), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, converted.data(), requiredSize, nullptr, nullptr);
    converted.pop_back();
    return converted;
}

inline std::string trim_copy(const std::string& value)
{
    std::size_t start = 0;
    while (start < value.size() && std::isspace(static_cast<unsigned char>(value[start])) != 0) {
        ++start;
    }

    std::size_t end = value.size();
    while (end > start && std::isspace(static_cast<unsigned char>(value[end - 1])) != 0) {
        --end;
    }

    return value.substr(start, end - start);
}

inline std::wstring widen(const std::string& value)
{
    if (value.empty()) {
        return std::wstring();
    }
    // Decode UTF-8 so non-ASCII text renders correctly instead of as garbage
    // characters. Falls back to a raw byte copy for non-UTF-8 input.
    const int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.c_str(), static_cast<int>(value.size()), nullptr, 0);
    if (needed <= 0) {
        return std::wstring(value.begin(), value.end());
    }
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), wide.data(), needed);
    return wide;
}

inline std::string lower_copy(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

inline std::string normalize_skin_name(std::string value)
{
    std::string result;
    result.reserve(value.size());
    for (unsigned char c : value) {
        if (std::isalnum(c)) {
            result.push_back(static_cast<char>(std::tolower(c)));
        } else if (std::isspace(c) || c == '|' || c == '-' || c == '_' || c == '/') {
            if (result.empty() || result.back() != ' ') {
                result.push_back(' ');
            }
        }
    }
    while (!result.empty() && result.back() == ' ') {
        result.pop_back();
    }
    return result;
}

inline std::string normalize_skin_token(std::string token)
{
    if (token.size() > 3 && token.back() == 's') {
        token.pop_back();
    }
    return token;
}

// Cuts a skin's name into words to compare it with others.
inline std::vector<std::string> tokenize_skin_name(const std::string& value)
{
    const std::string normalized = normalize_skin_name(value);
    std::vector<std::string> tokens;
    std::string token;
    for (char c : normalized) {
        if (c == ' ') {
            if (!token.empty()) {
                tokens.push_back(normalize_skin_token(std::move(token)));
                token.clear();
            }
        } else {
            token.push_back(c);
        }
    }
    if (!token.empty()) {
        tokens.push_back(normalize_skin_token(std::move(token)));
    }
    return tokens;
}

// normalize_skin_name() of every merged catalog entry's name and collection,
// in all_catalog_entries() order. Built once: the image resolver and the
// catalog search used to redo all ~13,000 of them on every single lookup.
struct NormalizedCatalogName {
    std::string name;
    std::string collection;
};

inline const std::vector<NormalizedCatalogName>& normalized_catalog_names()
{
    static const std::vector<NormalizedCatalogName> table = [] {
        std::vector<NormalizedCatalogName> result;
        result.reserve(all_catalog_entries().size());
        for (const cs::ItemCatalogEntry& entry : all_catalog_entries()) {
            result.push_back({normalize_skin_name(std::string(entry.name)),
                              normalize_skin_name(std::string(entry.collection))});
        }
        return result;
    }();
    return table;
}

// tokenize_skin_name() of each normalised name above, same order. Its own
// table so only a launcher that actually searches the catalog pays for it.
inline const std::vector<std::vector<std::string>>& normalized_catalog_name_tokens()
{
    static const std::vector<std::vector<std::string>> table = [] {
        std::vector<std::vector<std::string>> result;
        result.reserve(normalized_catalog_names().size());
        for (const NormalizedCatalogName& entry : normalized_catalog_names()) {
            result.push_back(tokenize_skin_name(entry.name));
        }
        return result;
    }();
    return table;
}

inline bool vector_contains(const std::vector<int>& values, int target)
{
    return std::find(values.begin(), values.end(), target) != values.end();
}

inline std::vector<std::string> split_string(const std::string& value, char delimiter)
{
    std::vector<std::string> parts;
    std::stringstream stream(value);
    std::string item;
    while (std::getline(stream, item, delimiter)) {
        parts.push_back(item);
    }
    return parts;
}

// 32 hex chars of OS entropy: an inventory item's permanent client-side
// identity. It is the idempotency key the database matches on, so a save whose
// response never made it back to the launcher cannot insert the item twice.
inline std::string generate_client_uid()
{
    std::random_device device;
    std::ostringstream builder;
    for (int chunk = 0; chunk < 4; ++chunk) {
        char text[16];
        std::snprintf(text, sizeof(text), "%08x", static_cast<unsigned int>(device()));
        builder << text;
    }
    return builder.str();
}

inline std::string join_int_vector(const std::vector<int>& values)
{
    if (values.empty()) {
        return "<empty>";
    }

    std::ostringstream builder;
    for (std::size_t index = 0; index < values.size(); ++index) {
        if (index > 0) {
            builder << ',';
        }
        builder << values[index];
    }
    return builder.str();
}

inline std::vector<int> parse_int_vector(const std::string& value)
{
    std::vector<int> parsed;
    if (value.empty() || value == "<empty>") {
        return parsed;
    }

    for (const std::string& token : split_string(value, ',')) {
        if (token.empty()) {
            continue;
        }
        parsed.push_back(std::stoi(token));
    }
    return parsed;
}

inline std::string join_float_vector(const std::vector<float>& values)
{
    if (values.empty()) {
        return "<empty>";
    }

    std::ostringstream builder;
    for (std::size_t index = 0; index < values.size(); ++index) {
        if (index > 0) {
            builder << ',';
        }
        char text[32];
        std::snprintf(text, sizeof(text), "%.6f", values[index]);
        builder << text;
    }
    return builder.str();
}

inline std::vector<float> parse_float_vector(const std::string& value)
{
    std::vector<float> parsed;
    if (value.empty() || value == "<empty>") {
        return parsed;
    }

    for (const std::string& token : split_string(value, ',')) {
        if (token.empty()) {
            continue;
        }
        parsed.push_back(std::strtof(token.c_str(), nullptr));
    }
    return parsed;
}

inline bool string_to_bool(const std::string& value)
{
    return value == "1" || lower_copy(value) == "true";
}

// The mission catalog and its arithmetic live in missions.hpp, shared with the
// host: progress is counted from elo_history there and a claim is a
// wallet_ledger row. PlayerProfile keeps its `wins` / `losses` counters and
// `completedMissionIds` only because the local inventory file format stores
// them; nothing reads them for the board any more.

inline std::string encode_storage_field(std::string value)
{
    if (value.empty()) {
        return "<empty>";
    }

    std::replace(value.begin(), value.end(), '\t', ' ');
    std::replace(value.begin(), value.end(), '\n', ' ');
    std::replace(value.begin(), value.end(), '\r', ' ');
    return value;
}

inline std::string decode_storage_field(const std::string& value)
{
    return value == "<empty>" ? std::string() : value;
}

// Equip-state encoding for TSV/wire storage: "class:slot,class:slot".
inline std::string join_equipped_state(const std::vector<cs::EquippedSlot>& slots)
{
    std::ostringstream out;
    for (std::size_t i = 0; i < slots.size(); ++i) {
        if (i != 0) {
            out << ',';
        }
        out << slots[i].classId << ':' << slots[i].slotId;
    }
    return out.str();
}

// Reads which places an item is equipped in.
inline std::vector<cs::EquippedSlot> parse_equipped_state(const std::string& text)
{
    std::vector<cs::EquippedSlot> slots;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find(',', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        const std::string pair = text.substr(start, end - start);
        const std::size_t colon = pair.find(':');
        if (colon != std::string::npos) {
            cs::EquippedSlot slot;
            slot.classId = std::atoi(pair.substr(0, colon).c_str());
            slot.slotId = std::atoi(pair.substr(colon + 1).c_str());
            slots.push_back(slot);
        }
        start = end + 1;
    }
    return slots;
}

inline std::string strip_inventory_star_prefix(const std::string& value)
{
    if (value.rfind("\xE2\x98\x85 ", 0) == 0) {
        return value.substr(4);
    }
    if (value.rfind("* ", 0) == 0) {
        return value.substr(2);
    }
    return value;
}

// Non-throwing std::filesystem::exists. The single-argument overload throws
// filesystem_error on any error other than "not found" - a disconnected network
// drive, an unreadable reparse point, a cloud-backed placeholder - and several
// call sites run on worker threads where a throw kills the whole process.
inline bool path_exists(const std::filesystem::path& target)
{
    std::error_code error;
    return std::filesystem::exists(target, error) && !error;
}

// Converts a path to UTF-8 without throwing. path::string() runs a UTF-16 ->
// UTF-8 conversion that throws on unpaired surrogates, which real NTFS volumes
// do contain.
inline std::string path_to_utf8(const std::filesystem::path& target)
{
    const std::wstring native = target.wstring();
    if (native.empty()) {
        return std::string();
    }
    const int required = WideCharToMultiByte(CP_UTF8, 0, native.c_str(), static_cast<int>(native.size()), nullptr, 0, nullptr, nullptr);
    if (required <= 0) {
        return std::string();
    }
    std::string converted(static_cast<std::size_t>(required), '\0');
    WideCharToMultiByte(CP_UTF8, 0, native.c_str(), static_cast<int>(native.size()), converted.data(), required, nullptr, nullptr);
    return converted;
}

inline std::filesystem::path module_directory()
{
    wchar_t buffer[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (length == 0) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(buffer).parent_path();
}

inline std::string format_timestamp(std::time_t value)
{
    std::tm localTm{};
#ifdef _WIN32
    localtime_s(&localTm, &value);
#else
    localtime_r(&value, &localTm);
#endif

    std::ostringstream builder;
    builder << std::put_time(&localTm, "%Y-%m-%d %H:%M");
    return builder.str();
}

// Rank used by the Rarity inventory sort. The weights must stay dense and
// ordered because the sort compares them directly; a tier missing from this
// switch falls through to 0 and ties with Consumer, which is how Extraordinary
// (knives and gloves) once sorted below Mil-Spec rifles. The static_assert
// turns adding a tier into a compile error here instead of a silent mis-sort
// (MSVC does not warn on a non-exhaustive enum switch by default).
inline int rarity_weight(RarityTier rarity)
{
    static_assert(static_cast<int>(RarityTier::Contraband) == 7,
                  "RarityTier gained a tier: extend rarity_weight()");
    switch (rarity) {
    case RarityTier::Consumer:
        return 0;
    case RarityTier::Industrial:
        return 1;
    case RarityTier::MilSpec:
        return 2;
    case RarityTier::Restricted:
        return 3;
    case RarityTier::Classified:
        return 4;
    case RarityTier::Covert:
        return 5;
    // Contraband outranks Covert but sits below the gold specials. Its enum
    // value (7) is higher than Extraordinary's (6) only because it was
    // appended; the sort reads these weights, not the enum, so the order is
    // Covert < Contraband < Extraordinary as intended.
    case RarityTier::Contraband:
        return 6;
    case RarityTier::Extraordinary:
        return 7;
    }
    return 0;
}

// Display bucket for the inventory grid. The sort orders on this before it
// applies the user's sort key, so containers and tools can never lead the list
// no matter which key is selected. Previously "Cases" and "Keys" won the
// Collection sort alphabetically and — having no float and no rarity — also led
// the FloatValue and Rarity sorts.
//
// `sortMode` matters for one case: under the RARITY sort, knives and gloves
// share the skins' bucket. They are the top tier, and the sub-bucket that puts
// them after ordinary weapon skins (so a Float or Collection sort reads as
// "the guns, then the specials") had them sorting BELOW every Consumer skin
// on the one sort whose whole point is that gold comes first.
inline int inventory_sort_bucket(const InventoryItem& item, InventorySort sortMode)
{
    if (item.collectionName == "Tools") {
        return 7;
    }
    switch (effective_item_type(item)) {
    case cs::InventoryItemType::Skin:
        // knives and gloves after ordinary weapon skins -- except by rarity,
        // where the tier itself decides and puts them first.
        if (sortMode == InventorySort::Rarity) {
            return 0;
        }
        return item.rarity == RarityTier::Extraordinary ? 1 : 0;
    case cs::InventoryItemType::Sticker:
        return 2;
    case cs::InventoryItemType::Agent:
        return 3;
    case cs::InventoryItemType::Graffiti:
        return 4;
    case cs::InventoryItemType::MusicKit:
        return 5;
    case cs::InventoryItemType::Case:
    case cs::InventoryItemType::Key:
        return 6;
    }
    return 0;
}

inline std::pair<int, int> dm_key(int first, int second)
{
    if (first < second) {
        return {first, second};
    }
    return {second, first};
}

inline std::string presence_label(FriendPresence presence)
{
    switch (presence) {
    case FriendPresence::Online:
        return "Online";
    case FriendPresence::InMatch:
        return "In Match";
    case FriendPresence::Queueing:
        return "Queueing";
    case FriendPresence::InParty:
        return "In Party";
    case FriendPresence::Away:
        return "Away";
    case FriendPresence::Offline:
        return "Offline";
    }
    return "Offline";
}

// Presence derived from the backend heartbeat (players.last_seen_at is
// touched by every launcher's 10s version poll).
// Friendly display name for a raw plugin map token ("de_mirage" -> "Mirage").
//
// The returned names deliberately match the keys used by matchmakingMaps_ and
// the mapImages_ cache, so a match row can look a thumbnail up with the same
// string it prints. Unknown maps (community/workshop content) fall back to the
// token with its prefix stripped and words capitalised, which reads acceptably
// for anything following the de_/cs_ convention.
inline std::string pretty_map_name(const std::string& rawMap)
{
    if (rawMap.empty()) {
        return std::string();
    }

    static const std::unordered_map<std::string, std::string> kKnownMaps = {
        {"de_mirage", "Mirage"},   {"de_dust2", "Dust 2"},    {"de_ancient", "Ancient"},
        {"de_anubis", "Anubis"},   {"de_inferno", "Inferno"}, {"de_overpass", "Overpass"},
        {"de_nuke", "Nuke"},       {"de_cache", "Cache"},     {"de_train", "Train"},
        {"de_vertigo", "Vertigo"}, {"de_cbble", "Cobblestone"},
        {"de_shortdust", "Shortdust"}, {"de_lake", "Lake"}, {"de_shortnuke", "Shortnuke"},
    };

    std::string key = rawMap;
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    // Workshop maps arrive as "workshop/123456/de_foo"; only the leaf matters.
    const std::size_t lastSlash = key.find_last_of('/');
    if (lastSlash != std::string::npos) {
        key = key.substr(lastSlash + 1);
    }

    const auto known = kKnownMaps.find(key);
    if (known != kKnownMaps.end()) {
        return known->second;
    }

    // Unknown map: strip a leading de_/cs_/ar_/gd_ prefix and title-case the
    // rest so "de_some_map" reads as "Some Map".
    std::string body = key;
    if (body.size() > 3 && body[2] == '_') {
        const std::string prefix = body.substr(0, 2);
        if (prefix == "de" || prefix == "cs" || prefix == "ar" || prefix == "gd" || prefix == "dz") {
            body = body.substr(3);
        }
    }
    std::string display;
    bool startOfWord = true;
    for (const char c : body) {
        if (c == '_' || c == '-') {
            display.push_back(' ');
            startOfWord = true;
            continue;
        }
        display.push_back(startOfWord ? static_cast<char>(std::toupper(static_cast<unsigned char>(c)))
                                      : c);
        startOfWord = false;
    }
    return display.empty() ? rawMap : display;
}

// ---------------------------------------------------------------------------
// Bundled map art.
//
// Keyed by the FRIENDLY name, because that is what both callers have: the veto
// receives a pool of friendly names from the coordinator, and a match row's raw
// plugin token becomes one through pretty_map_name.
//
// This table was inline in the GDI image loader, which meant the web front end
// had to guess a filename from a display name. It guessed "Dust 2.jpg" and got
// a blank tile -- and only for that one map, because Windows resolved every
// other name case-insensitively and hid the bug.
// ---------------------------------------------------------------------------

// The picture and the name of each map.
inline const std::vector<std::pair<std::string, std::string>>& map_art_catalog()
{
    static const std::vector<std::pair<std::string, std::string>> files = {
        {"Mirage", "mirage.jpg"},
        {"Dust 2", "dust2.jpg"},
        {"Ancient", "ancient.jpg"},
        {"Anubis", "anubis.jpg"},
        {"Inferno", "inferno.jpg"},
        {"Overpass", "overpass.jpg"},
        {"Nuke", "nuke.jpg"},
        {"Cache", "cache.jpg"},
        {"Train", "train.jpg"},
        // Wingman pool (matchmaking_service.hpp wingmanMapPool_). Same art as
        // the game: lake.jpg is csgo/maps/de_lake.jpg; Shortdust has no loading
        // picture, so shortdust.jpg is its 1080p Panorama screenshot from pak01.
        // cobblestone.jpg and shortnuke.jpg (added 8 Oct 2026) are the game's own
        // csgo/maps/de_cbble.jpg and de_shortnuke.jpg.
        {"Vertigo", "vertigo.jpg"},
        {"Shortdust", "shortdust.jpg"},
        {"Lake", "lake.jpg"},
        {"Cobblestone", "cobblestone.jpg"},
        {"Shortnuke", "shortnuke.jpg"},
    };
    return files;
}

/**
 * The art file for a map, or empty when none is bundled.
 *
 * Accepts either form -- "de_dust2" or "Dust 2" -- because pretty_map_name is
 * the identity on a name that is already friendly. A community map has no art
 * and gets an empty string, which is the caller's cue to draw its own plate
 * rather than request a file that is not there.
 */
inline std::string map_art_file(const std::string& map)
{
    const std::string display = pretty_map_name(map);
    if (display.empty()) {
        return std::string();
    }
    for (const auto& entry : map_art_catalog()) {
        if (entry.first == display) {
            return entry.second;
        }
    }
    return std::string();
}

// A Steam-registered account stores its steam64 in the email field as
// "steam:<id64>". The game server whitelists by that id, which is why it
// stays an identity even when the Steam bridge itself is down.
inline unsigned long long steamid_from_email(const std::string& email)
{
    const std::string prefix = "steam:";
    if (email.rfind(prefix, 0) != 0) return 0ULL;
    try {
        return std::strtoull(email.substr(prefix.size()).c_str(), nullptr, 10);
    } catch (...) {
        return 0ULL;
    }
}

inline FriendPresence presence_from_last_seen(std::time_t lastSeen)
{
    if (lastSeen == 0) {
        return FriendPresence::Offline;
    }
    const std::time_t age = std::time(nullptr) - lastSeen;
    return age <= 45 ? FriendPresence::Online : FriendPresence::Offline;
}

// Wire codes used by the inventory-service presence protocol:
// 0 = offline, 1 = online, 2 = away, 3 = queuing, 4 = in game.
inline FriendPresence presence_from_wire(int code)
{
    switch (code) {
    case 1: return FriendPresence::Online;
    case 2: return FriendPresence::Away;
    case 3: return FriendPresence::Queueing;
    case 4: return FriendPresence::InMatch;
    case 5: return FriendPresence::InParty;
    default: return FriendPresence::Offline;
    }
}

// ---------------------------------------------------------------------------
// ClientState
// ---------------------------------------------------------------------------

class ClientState {
public:
    ClientState()
        : randomEngine_(static_cast<unsigned int>(std::time(nullptr)))
    {
        if (!load_state()) {
        }
        ensure_demo_account();
        persist_state();
    }

    const char* demo_email() const
    {
        return "demo@example.com";
    }

    const char* demo_password() const
    {
        return "demo123";
    }

    ActionResult quick_demo_login()
    {
        ensure_demo_account();
        persist_state();
        return login(demo_email(), demo_password());
    }

    // Creates a launcher account bound to the local Steam identity. In
    // invite-only (closed) mode a valid invitation code is mandatory; in
    // public mode the code is optional but still redeemed when provided.
    ActionResult register_steam(unsigned long long steamId64, const std::string& personaName, const std::string& inviteCode, bool backendValidatesInvite = false)
    {
        if (steamId64 == 0) {
            return {false, "No Steam user detected on this machine."};
        }
        if (!backendValidatesInvite && inviteOnlyModeEnabled_ && inviteCode.empty()) {
            return {false, "Registration is invite-only. Enter a valid invitation code."};
        }

        const std::string email = "steam:" + std::to_string(steamId64);
        if (playerIdByEmail_.count(lower_copy(email)) > 0) {
            if (backendValidatesInvite) {
                // A backend-rejected sign-up leaves the local profile behind;
                // sign back into it so the invitation code reaches the server.
                return login_steam(steamId64, personaName);
            }
            return {false, "This Steam account is already registered. Use Sign In instead."};
        }

        int inviterId = 0;
        InviteCode* invitation = nullptr;
        if (!inviteCode.empty()) {
            invitation = find_mutable_invite_code(inviteCode);
            if (!invitation) {
                return {false, "That invitation code is invalid."};
            }
            if (invitation->redeemed) {
                return {false, "That invitation code has already been redeemed."};
            }
            inviterId = invitation->ownerPlayerId;
            if (!find_mutable_player_by_id(inviterId)) {
                return {false, "That invitation code is no longer attached to a valid player."};
            }
        }

        const std::string base = personaName.empty()
            ? ("Player" + std::to_string(steamId64 % 1000000ULL))
            : personaName;
        std::string uniqueUsername = base;
        int suffix = 2;
        while (playerIdByUsername_.count(lower_copy(uniqueUsername)) > 0) {
            uniqueUsername = base + "_" + std::to_string(suffix++);
        }

        PlayerProfile profile = make_player(email, uniqueUsername, "steam-authenticated", 1000);
        profile.invitedByPlayerId = inviterId;
        const int profileId = profile.playerId;
        players_.push_back(profile);
        presenceByPlayerId_[profileId] = FriendPresence::Online;

        if (inviterId != 0) {
            PlayerProfile* inviter = find_mutable_player_by_id(inviterId);
            if (inviter && !vector_contains(inviter->invitedPlayerIds, profileId)) {
                inviter->invitedPlayerIds.push_back(profileId);
            }

            invitation = find_mutable_invite_code(inviteCode);
            if (invitation) {
                invitation->redeemed = true;
                invitation->redeemedByPlayerId = profileId;
                invitation->redeemedAt = now_epoch();
            }

            add_friend_request_if_missing(inviterId, profileId);
        }

        add_auto_friend_request(profileId);
        activePlayerId_ = profileId;
        publish_identity();
        if (PlayerProfile* player = find_mutable_player_by_id(profileId)) {
            ensure_player_has_activity(*player);
        }
        persist_state();

        return {true, "Account created via Steam as " + uniqueUsername + (inviterId != 0 ? ". Invite linked." : ".")};
    }

    ActionResult login(const std::string& email, const std::string& password)
    {
        const auto search = playerIdByEmail_.find(lower_copy(email));
        if (search == playerIdByEmail_.end()) {
            return {false, "No account matches that email."};
        }

        PlayerProfile* player = find_mutable_player_by_id(search->second);
        if (!player || player->password != password) {
            return {false, "Invalid credentials."};
        }

        if (player->banned && !is_ban_active(*player)) {
            player->banned = false;
            player->banReason.clear();
            player->banExpiresAt = 0;
            persist_state();
        }

        if (player->banned) {
            std::string message = "This account has been suspended";
            if (!player->banReason.empty()) {
                message += ": " + player->banReason;
            }
            message += player->banExpiresAt == 0 ? " (permanent)." : (" (until " + format_timestamp(player->banExpiresAt) + ").");
            return {false, message};
        }

        activePlayerId_ = player->playerId;
        publish_identity();
        ensure_player_has_activity(*player);
        return {true, "Welcome back, " + player->username + "."};
    }

    void logout()
    {
        activePlayerId_.reset();
        activeLobby_.reset();
        publish_identity();
    }

    // --- Steam / MariaDB backend bridge ------------------------------------

    // Signs in the existing local profile bound to a Steam64 id. The profile
    // is keyed by a synthetic "steam:<id64>" email so the TSV state file
    // keeps working as the offline fallback store. Accounts are only created
    // through register_steam (Sign Up), never implicitly here.
    ActionResult login_steam(unsigned long long steamId64, const std::string& /*personaName*/)
    {
        const std::string email = "steam:" + std::to_string(steamId64);
        PlayerProfile* player = nullptr;
        const auto found = playerIdByEmail_.find(lower_copy(email));
        if (found != playerIdByEmail_.end()) {
            player = find_mutable_player_by_id(found->second);
        }

        if (!player) {
            return {false, "No account is linked to this Steam profile yet. Switch to Sign Up to create one."};
        }

        if (player->banned && is_ban_active(*player)) {
            return {false, "This account has been suspended."};
        }

        activePlayerId_ = player->playerId;
        publish_identity();
        ensure_player_has_activity(*player);
        persist_state();
        return {true, "Signed in via Steam as " + player->username + "."};
    }

    std::string active_player_email() const
    {
        if (!activePlayerId_.has_value()) {
            return {};
        }
        for (const auto& player : players_) {
            if (player.playerId == *activePlayerId_) {
                return player.email;
            }
        }
        return {};
    }

    std::vector<InventoryItem> active_inventory_snapshot() const
    {
        if (!activePlayerId_.has_value()) {
            return {};
        }
        for (const auto& player : players_) {
            if (player.playerId == *activePlayerId_) {
                return player.inventory;
            }
        }
        return {};
    }

    std::vector<cs::DefaultEquip> active_default_equips_snapshot() const
    {
        if (!activePlayerId_.has_value()) {
            return {};
        }
        for (const auto& player : players_) {
            if (player.playerId == *activePlayerId_) {
                return player.defaultEquips;
            }
        }
        return {};
    }

    // Replaces the signed-in player's inventory with the authoritative
    // database copy. Items whose database id does not fit a local int get a
    // fresh local id; the allocator is kept ahead of every id seen.
    void adopt_db_inventory(std::vector<InventoryItem> items, std::vector<cs::DefaultEquip> defaultEquips)
    {
        if (apply_db_inventory(std::move(items), std::move(defaultEquips))) {
            persist_state();
        }
    }

    // B3: the two halves of a backend sync, adopted together and persisted
    // ONCE. Called separately they persisted twice back to back for one logical
    // change — and each persist rewrote csgo_gc/inventory.txt, so the game
    // re-parsed 42KB twice and the coordinator's subscribers were dropped
    // twice.
    void adopt_backend_snapshot(long long walletBalanceCents,
                                std::vector<InventoryItem> items,
                                std::vector<cs::DefaultEquip> defaultEquips)
    {
        const bool walletChanged = apply_wallet_balance(walletBalanceCents);
        const bool inventoryChanged = apply_db_inventory(std::move(items), std::move(defaultEquips));
        if (walletChanged || inventoryChanged) {
            persist_state();
        }
    }

private:
    // The body of adopt_db_inventory, without the persist. Returns false when
    // there is nobody to adopt for.
    bool apply_db_inventory(std::vector<InventoryItem> items, std::vector<cs::DefaultEquip> defaultEquips)
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return false;
        }
        // 14 Nov 2026: rows the host told THIS launcher it consumed (sold,
        // opened, used in a craft) in the last kRecentConsumeGraceSeconds. A
        // load that still lists one was answered before that consume
        // committed -- the quick open's insta filter sells while the
        // ten-second poll is loading -- and adopting it brought sold skins
        // back. The host never hands a consumed row back, so dropping them is
        // safe; a later load settles anything else.
        if (!recentlyConsumedAt_.empty()) {
            const auto now = std::chrono::steady_clock::now();
            for (auto it = recentlyConsumedAt_.begin(); it != recentlyConsumedAt_.end();) {
                it = (now - it->second > std::chrono::seconds(kRecentConsumeGraceSeconds))
                    ? recentlyConsumedAt_.erase(it)
                    : ++it;
            }
            const std::size_t before = items.size();
            items.erase(std::remove_if(items.begin(), items.end(),
                                       [this](const InventoryItem& incoming) {
                                           return incoming.dbItemId != 0 &&
                                                  recentlyConsumedAt_.count(incoming.dbItemId) != 0;
                                       }),
                        items.end());
            if (items.size() != before) {
                debug_log("Backend adopt: the load still listed " + std::to_string(before - items.size()) +
                          " row(s) the host consumed moments ago (sold or opened); left out");
            }
        }
        // M24 (1.4): the keys the adopted list itself carries. A tombstone on
        // one of these would drop, at the next import, an item the host has
        // just said is live -- so no site below may write one. Bound rows
        // carry their game key here; unbound rows get their local id further
        // down, and the retire pass after the replace covers those.
        std::unordered_set<unsigned long long> liveAdoptedKeys;
        liveAdoptedKeys.reserve(items.size());
        for (const auto& item : items) {
            if (item.dbItemId != 0 && item.gcItemId != 0) {
                liveAdoptedKeys.insert(item.gcItemId);
            }
        }
        // Server-side removals (traded away, admin-deleted): the running
        // game's refresh adopts additions only, so its memory keeps listing
        // the item and its next write would re-import it here — tombstone the
        // key so the echo is dropped instead of resurrecting the item.
        //
        // M24 (1.4), the recent-adopt exemption: a row adopt_host_minted_items
        // put here in the last kRecentAdoptGraceSeconds is the host's OWN
        // insert, answered moments ago. A load that lacks it is a load that
        // was answered before the mint committed (the stale-version refusal in
        // load_player_inventory catches the ordered case; this catches the
        // rest ❓ -- a load and a mint racing through two connections). Such a
        // row is carried over, not dropped and not tombstoned; a later load
        // that still lacks it, past the grace, removes it the normal way.
        std::vector<InventoryItem> recentlyMintedCarryOver;
        {
            std::unordered_set<long long> adoptedDbIds;
            adoptedDbIds.reserve(items.size());
            for (const auto& item : items) {
                if (item.dbItemId != 0) {
                    adoptedDbIds.insert(item.dbItemId);
                }
            }
            const auto now = std::chrono::steady_clock::now();
            for (auto it = recentlyAdoptedAt_.begin(); it != recentlyAdoptedAt_.end();) {
                it = (now - it->second > std::chrono::seconds(kRecentAdoptGraceSeconds))
                    ? recentlyAdoptedAt_.erase(it)
                    : ++it;
            }
            for (const auto& existing : player->inventory) {
                if (existing.dbItemId == 0 || adoptedDbIds.count(existing.dbItemId) != 0) {
                    continue;
                }
                if (!existing.clientUid.empty() && recentlyAdoptedAt_.count(existing.clientUid) != 0) {
                    debug_log("Backend adopt: the load lacks " + existing.itemName + " (row " +
                              std::to_string(existing.dbItemId) +
                              ") minted moments ago; keeping it until a later load settles it");
                    recentlyMintedCarryOver.push_back(existing);
                    continue;
                }
                if (liveAdoptedKeys.count(gc_file_key(existing)) != 0) {
                    continue;  // the key is live in the adopted list; never tombstone it
                }
                gcRemovedTombstones_.insert(gc_file_key(existing));
            }
        }
        // Backend rows can still carry the old internal glove names.
        for (auto& incoming : items) {
            heal_legacy_item_name(incoming.itemName);
        }
        // C1b: the LOCAL id must survive an adopt as well. For every item the
        // game has not bound yet (gcItemId == 0) the local id IS the
        // inventory.txt file key (write_gc_inventory: gcItemId ?: itemId), and
        // csgo_gc's mid-session refresh adopts an unknown key as a BRAND NEW
        // item. Minting fresh ids here therefore re-keyed every GC-unbound item
        // on every adopt: the game ended up holding the item under both keys,
        // wrote both back, and the echo was imported as a second item. That is
        // the "spawning items duplicates the last ones I added" report — each
        // spawn triggers reload_inventory_from_backend() -> adopt, and the
        // items too fresh to have round-tripped through the game (gcItemId
        // still 0) were exactly the ones whose key moved.
        // The padlock is launcher-local, so a wholesale replace by backend rows
        // would quietly unlock everything. Remember it against the permanent
        // identities and put it back below.
        std::unordered_map<long long, bool> lockedByDbId;
        std::unordered_map<std::string, bool> lockedByUid;
        for (const auto& existing : player->inventory) {
            if (!existing.locked) {
                continue;
            }
            if (existing.dbItemId != 0) {
                lockedByDbId[existing.dbItemId] = true;
            }
            if (!existing.clientUid.empty()) {
                lockedByUid[existing.clientUid] = true;
            }
        }

        // Sticker placements, the same way: a host from before placements
        // (20 Oct 2026) answers without the field, and those rows say "does
        // not know" (stickerPlacementsKnown false), not "nothing placed" --
        // the local placements go back on, matched by slot and kit.
        std::unordered_map<long long, std::vector<cs::StickerPlacement>> placementsByDbId;
        std::unordered_map<std::string, std::vector<cs::StickerPlacement>> placementsByUid;
        for (const auto& existing : player->inventory) {
            const bool anyPlaced = std::any_of(existing.stickerPlacements.begin(), existing.stickerPlacements.end(),
                                               [](const cs::StickerPlacement& p) { return p.set; });
            if (!anyPlaced) {
                continue;
            }
            if (existing.dbItemId != 0) {
                placementsByDbId[existing.dbItemId] = existing.stickerPlacements;
            }
            if (!existing.clientUid.empty()) {
                placementsByUid[existing.clientUid] = existing.stickerPlacements;
            }
        }

        std::unordered_map<long long, int> priorLocalIdByDbId;
        std::unordered_map<std::string, int> priorLocalIdByUid;
        std::unordered_map<unsigned long long, int> priorLocalIdByGcId;
        for (const auto& existing : player->inventory) {
            if (existing.itemId <= 0) {
                continue;
            }
            if (existing.dbItemId != 0) {
                priorLocalIdByDbId.emplace(existing.dbItemId, existing.itemId);
            }
            if (!existing.clientUid.empty()) {
                priorLocalIdByUid.emplace(existing.clientUid, existing.itemId);
            }
            if (existing.gcItemId != 0) {
                priorLocalIdByGcId.emplace(existing.gcItemId, existing.itemId);
            }
        }
        // The database does not store the csgo_gc file key, so a wholesale
        // replace would drop the only stable handle on items csgo_gc created
        // in-game and the next GC sync would import them a second time.
        std::unordered_map<long long, unsigned long long> gcIdByDbId;
        std::unordered_map<std::string, unsigned long long> gcIdByClientUid;
        for (const auto& existing : player->inventory) {
            if (existing.gcItemId == 0) {
                continue;
            }
            if (existing.dbItemId != 0) {
                gcIdByDbId[existing.dbItemId] = existing.gcItemId;
            }
            if (!existing.clientUid.empty()) {
                gcIdByClientUid[existing.clientUid] = existing.gcItemId;
            }
        }
        // Never discard local items the backend has not stored yet
        // (dbItemId == 0) — with one exception, added with task 3: an item that
        // came straight out of csgo_gc/inventory.txt and has no database row is
        // dropped (see below). Before that, first try to RE-UNITE each one with
        // the adopted server row that is the same physical item: that row is the
        // item's own insert whose response was lost. Keeping both put a copy
        // next to the original, the copy was re-inserted on the next push,
        // and the pair compounded into hundreds of duplicates.
        std::unordered_set<long long> locallyLinkedDbIds;
        std::unordered_set<std::size_t> keptLocalIndices;
        for (const auto& existing : player->inventory) {
            if (existing.dbItemId != 0) {
                locallyLinkedDbIds.insert(existing.dbItemId);
            }
        }
        // M24 (1.4): the rows the recent-adopt exemption kept ride along as
        // carried-over rows, so pass 1 below keeps their local id (which is
        // their inventory.txt key while the game has not bound them).
        for (auto& carried : recentlyMintedCarryOver) {
            keptLocalIndices.insert(items.size());
            items.push_back(std::move(carried));
        }
        const auto samePhysicalItem = [](const InventoryItem& a, const InventoryItem& b) {
            return a.itemName == b.itemName
                && a.paintSeed == b.paintSeed
                && a.paintKit == b.paintKit
                && a.souvenir == b.souvenir
                && (a.statTrakCount >= 0) == (b.statTrakCount >= 0)
                && std::fabs(a.floatValue - b.floatValue) < 0.0001F;
        };
        for (auto& existing : player->inventory) {
            if (existing.dbItemId != 0) {
                continue;
            }
            InventoryItem* match = nullptr;
            for (auto& row : items) {
                if (row.dbItemId == 0 || locallyLinkedDbIds.count(row.dbItemId) != 0) {
                    continue;
                }
                if (!existing.clientUid.empty() && row.clientUid == existing.clientUid) {
                    match = &row;
                    break;
                }
                if (match == nullptr && samePhysicalItem(row, existing)) {
                    match = &row;
                }
            }
            if (match != nullptr) {
                locallyLinkedDbIds.insert(match->dbItemId);
                if (match->clientUid.empty()) {
                    match->clientUid = existing.clientUid;
                }
                if (match->gcItemId == 0) {
                    match->gcItemId = existing.gcItemId;
                }
                // The padlock is launcher-local -- the ITEM wire line has no
                // field for it -- so this adopted row arrives unlocked even
                // though it IS this locked local item. The lockedByDbId /
                // lockedByUid restore below only covers items whose identity
                // has already round-tripped through the backend; a fresh unbox
                // or trade-up result (dbItemId 0, uid not yet pushed) and any
                // item the GC re-keyed (uid deliberately not inherited) have
                // neither key, which is exactly how locks were coming undone
                // right after unboxing: the very next adopt swapped the locked
                // local item for its server row and the padlock went with it.
                // The row IS the item, so it inherits the lock directly.
                if (existing.locked) {
                    match->locked = true;
                }
                // C1b: the server row IS this local item, so it must also keep
                // the local id — that id is the item's inventory.txt file key
                // while gcItemId is still 0.
                if (existing.itemId > 0) {
                    priorLocalIdByDbId[match->dbItemId] = existing.itemId;
                }
                continue;
            }
            // THE ECONOMY EPOCH, launcher side.
            //
            // An unbacked item is DROPPED. Not "an unbacked item that came out
            // of inventory.txt" -- any of them, whatever wrote it.
            //
            // Before the host minted, this branch had to keep locally-created
            // items, because the launcher creating an item and pushing it was
            // a legitimate way for one to exist. It no longer is. Every path
            // that can now produce an item inserts it on the HOST first --
            // mint_items for unbox, trade-up, purchase and gift; spawn_items
            // for admin grants, shop stock and season rewards -- and both hand
            // the row's dbItemId back before the launcher ever stores it
            // (mint: the ITEM line in the bridge answer, parse_item_line field
            // 12). A save whose response was lost is not this case either: it
            // has a clientUid, and the re-unite pass above matches on it.
            //
            // So by the time an item reaches here with dbItemId == 0, the host
            // has said, authoritatively, that it does not exist. Keeping it
            // produced exactly two things: an item the player can see and can
            // never use -- db_item_ids_for_gc_keys refuses to name it in a
            // mint request because there is no row to consume -- and an
            // integrity alert on every push, as the hardened save_inventory
            // refused to create it again and again.
            //
            // The tombstone is what makes the drop stick. csgo_gc's mid-session
            // refresh adopts ADDITIONS only, so the running game keeps listing
            // the item and its next write would re-import it as a brand-new
            // acquisition -- the same resurrection clear_inventory learned
            // about in 4.3.
            //
            // M24 (1.4): unless a live adopted row carries that very key, in
            // which case the tombstone would take the live row down with the
            // ghost at the next import. The ghost is still dropped.
            if (liveAdoptedKeys.count(gc_file_key(existing)) == 0) {
                gcRemovedTombstones_.insert(gc_file_key(existing));
            }
            continue;
            // C1b, kept deliberately though the set above is now always empty:
            // if a future change ever restores a legitimate unbacked item, the
            // pass-1 rule it feeds (a carried-over row keeps its local id,
            // because that id IS its inventory.txt file key while gcItemId is
            // 0) is what stops that change re-keying items in the running game
            // and duplicating them.
            // keptLocalIndices.insert(items.size());
            // items.push_back(std::move(existing));
        }
        for (auto& item : items) {
            if (item.gcItemId != 0) {
                continue;
            }
            const auto byDbId = gcIdByDbId.find(item.dbItemId);
            if (item.dbItemId != 0 && byDbId != gcIdByDbId.end()) {
                item.gcItemId = byDbId->second;
                continue;
            }
            const auto byUid = gcIdByClientUid.find(item.clientUid);
            if (!item.clientUid.empty() && byUid != gcIdByClientUid.end()) {
                item.gcItemId = byUid->second;
            }
        }
        // C1/C1b: local ids are assigned in three passes, most-stable first.
        // A fresh id is only ever handed to a row this launcher has never seen,
        // because for every GC-unbound item the local id doubles as its
        // inventory.txt file key and moving that key duplicates the item in the
        // running game (see the C1b note above).
        std::unordered_set<int> seenItemIds;
        seenItemIds.reserve(items.size());

        // Pass 1 — rows carried over from local state keep their id. These are
        // the ones most likely to be sitting in the file the game holds right
        // now, so they get first claim on their id.
        for (const std::size_t index : keptLocalIndices) {
            InventoryItem& item = items[index];
            if (item.itemId <= 0 || !seenItemIds.insert(item.itemId).second) {
                item.itemId = 0;  // decided in pass 3
            }
        }

        // Pass 2 — adopted rows recover the local id this launcher last used
        // for them (matched on the permanent identities, never on dbItemId
        // arithmetic). An unmatched row falls through to a fresh id.
        for (std::size_t index = 0; index < items.size(); ++index) {
            if (keptLocalIndices.count(index) != 0) {
                continue;
            }
            InventoryItem& item = items[index];
            int priorLocalId = 0;
            if (item.dbItemId != 0) {
                const auto byDbId = priorLocalIdByDbId.find(item.dbItemId);
                if (byDbId != priorLocalIdByDbId.end()) {
                    priorLocalId = byDbId->second;
                }
            }
            if (priorLocalId <= 0 && !item.clientUid.empty()) {
                const auto byUid = priorLocalIdByUid.find(item.clientUid);
                if (byUid != priorLocalIdByUid.end()) {
                    priorLocalId = byUid->second;
                }
            }
            if (priorLocalId <= 0 && item.gcItemId != 0) {
                const auto byGcId = priorLocalIdByGcId.find(item.gcItemId);
                if (byGcId != priorLocalIdByGcId.end()) {
                    priorLocalId = byGcId->second;
                }
            }
            item.itemId = (priorLocalId > 0 && seenItemIds.insert(priorLocalId).second)
                ? priorLocalId
                : 0;
        }

        // Pass 3 — everything still unresolved is genuinely new here. Fresh ids
        // come from the launcher band and ONLY the band decides where the
        // counter stands: a game key seen here (every bound item carries one
        // as its id) must never raise it, or the next fresh id is a key the
        // game is about to allocate to something else (M18).
        int maxItemId = in_launcher_band(nextItemId_ - 1) ? nextItemId_ - 1 : kLauncherLocalIdBase;
        for (const auto& item : items) {
            raise_band_max(maxItemId, item.itemId);
        }
        raise_band_max(maxItemId, highest_band_id_in_use());
        for (auto& item : items) {
            if (item.itemId > 0) {
                continue;
            }
            do {
                ++maxItemId;
            } while (!seenItemIds.insert(maxItemId).second);
            item.itemId = maxItemId;
        }
        nextItemId_ = maxItemId + 1;

        for (auto& item : items) {
            if (item.locked) {
                continue;
            }
            if (item.dbItemId != 0 && lockedByDbId.count(item.dbItemId) != 0) {
                item.locked = true;
            } else if (!item.clientUid.empty() && lockedByUid.count(item.clientUid) != 0) {
                item.locked = true;
            }
        }
        for (auto& item : items) {
            if (item.stickerPlacementsKnown) {
                continue;
            }
            const std::vector<cs::StickerPlacement>* kept = nullptr;
            if (item.dbItemId != 0 && placementsByDbId.count(item.dbItemId) != 0) {
                kept = &placementsByDbId[item.dbItemId];
            } else if (!item.clientUid.empty() && placementsByUid.count(item.clientUid) != 0) {
                kept = &placementsByUid[item.clientUid];
            }
            item.stickerPlacementsKnown = true;
            if (!kept) {
                continue;
            }
            // only where the same sticker still sits in the slot
            const auto previous = std::find_if(player->inventory.begin(), player->inventory.end(),
                                               [&](const InventoryItem& existing) {
                                                   return (item.dbItemId != 0 && existing.dbItemId == item.dbItemId)
                                                       || (!item.clientUid.empty() && existing.clientUid == item.clientUid);
                                               });
            item.stickerPlacements.assign(item.stickerKits.size(), cs::StickerPlacement{});
            for (std::size_t slot = 0; slot < kept->size() && slot < item.stickerKits.size(); ++slot) {
                const bool sameKit = previous != player->inventory.end() && slot < previous->stickerKits.size()
                    && previous->stickerKits[slot] == item.stickerKits[slot];
                if ((*kept)[slot].set && sameKit) {
                    item.stickerPlacements[slot] = (*kept)[slot];
                }
            }
        }

        // C1: DB rows carry casket refs in dbItemId space; that used to resolve
        // implicitly because adopted ids WERE dbItemIds. Translate explicitly
        // (kept-local items, dbItemId == 0, already use local-id refs).
        {
            // Units only, for the same reason the import's translation is
            // unit-only: a ref that resolves to something that is not a storage
            // unit is a ref that has landed on the wrong item.
            std::unordered_map<long long, int> localIdByDbId;
            localIdByDbId.reserve(items.size());
            for (const auto& item : items) {
                if (item.dbItemId != 0 && is_storage_unit(item)) {
                    localIdByDbId[item.dbItemId] = item.itemId;
                }
            }
            std::string strandedNames;
            for (std::size_t index = 0; index < items.size(); ++index) {
                // 29 Nov 2026: a row carried over from this launcher's own
                // inventory (recentlyMintedCarryOver) is already in LOCAL id
                // space -- its casketId is the unit's local id, not a database
                // id -- so translating it again found no unit and released it.
                if (keptLocalIndices.count(index) != 0) {
                    continue;
                }
                InventoryItem& item = items[index];
                if (item.dbItemId != 0 && item.casketId > 0) {
                    const auto mapped = localIdByDbId.find(item.casketId);
                    if (mapped == localIdByDbId.end()) {
                        // Left in DATABASE id space this would be written into
                        // inventory.txt verbatim and file the item under a unit
                        // the game has never heard of: invisible in the
                        // backpack, and not in any unit either.
                        strandedNames += (strandedNames.empty() ? "" : ", ") + item.itemName;
                        item.casketId = 0;
                        continue;
                    }
                    if (mapped != localIdByDbId.end()) {
                        item.casketId = mapped->second;
                    }
                }
            }
            if (!strandedNames.empty()) {
                debug_log("Backend adopt: released item(s) whose storage unit was not in the "
                          "adopted inventory: " + strandedNames);
            }
        }
        player->inventory = std::move(items);
        player->defaultEquips = std::move(defaultEquips);
        // M24 (1.4): a load that returns a live, backed row under a key retires
        // any tombstone on that key. The tombstone's job was to keep a removed
        // item from echoing back out of the running game; the host now says
        // the key is an item it holds, so the echo would be the truth.
        if (!gcRemovedTombstones_.empty()) {
            int retired = 0;
            for (const auto& item : player->inventory) {
                if (item.dbItemId != 0 && gcRemovedTombstones_.erase(gc_file_key(item)) != 0) {
                    ++retired;
                }
            }
            if (retired > 0) {
                debug_log("Backend adopt: retired " + std::to_string(retired) +
                          " tombstone(s) on keys the host now lists as live items");
            }
        }
        // A1: backend rows carry whatever the database holds, which for an item
        // minted by an older build is still a zero seed or kit.
        normalize_gc_derived_fields(*player);
        return true;
    }

public:

    // Records the permanent database ids the last sync assigned to newly
    // inserted items ({local itemId, dbItemId} pairs).
    void update_db_item_ids(const std::vector<std::pair<int, long long>>& assignedIds)
    {
        PlayerProfile* player = current_player();
        if (!player || assignedIds.empty()) {
            return;
        }
        for (auto& item : player->inventory) {
            for (const auto& assigned : assignedIds) {
                if (item.itemId == assigned.first) {
                    item.dbItemId = assigned.second;
                }
            }
        }
        persist_state();
    }

    /**
     * M27 (F18): adopts rows the host still holds that the last save did not
     * name (M19's MISSING list) onto the CURRENT inventory, one by one.
     *
     * The rows are in the host's id space: `casketId` is the storage unit's
     * DATABASE id. Each ref is translated against the units this launcher
     * holds right now, by dbItemId. This replaces the old repair, which
     * appended the rows to the pushed snapshot and re-adopted the whole list
     * through apply_db_inventory -- a list whose own refs were LOCAL ids, so
     * the adopt's database-space translation found no unit for any of them
     * and released every stored sticker into the backpack (2026-09-08, 200+
     * of them, then saved that way). A row already held (by dbItemId or uid)
     * is skipped: the save that reported it missing may have raced an adopt
     * that already brought it back.
     */
    void adopt_host_rows(const std::vector<InventoryItem>& rows)
    {
        PlayerProfile* player = current_player();
        if (!player || rows.empty()) {
            return;
        }
        std::unordered_map<long long, int> unitLocalIdByDbId;
        std::unordered_set<long long> heldDbIds;
        std::unordered_set<std::string> heldUids;
        for (const auto& item : player->inventory) {
            if (item.dbItemId != 0) {
                heldDbIds.insert(item.dbItemId);
                if (is_storage_unit(item)) {
                    unitLocalIdByDbId[item.dbItemId] = item.itemId;
                }
            }
            if (!item.clientUid.empty()) {
                heldUids.insert(item.clientUid);
            }
        }
        // Units among the restored rows first, so a restored sticker whose
        // restored unit is in the same batch still finds it.
        std::vector<const InventoryItem*> ordered;
        ordered.reserve(rows.size());
        for (const auto& row : rows) {
            if (is_storage_unit(row)) {
                ordered.push_back(&row);
            }
        }
        for (const auto& row : rows) {
            if (!is_storage_unit(row)) {
                ordered.push_back(&row);
            }
        }
        int adopted = 0;
        std::string stranded;
        for (const InventoryItem* rowPtr : ordered) {
            const InventoryItem& row = *rowPtr;
            if (row.dbItemId == 0 || heldDbIds.count(row.dbItemId) != 0 ||
                (!row.clientUid.empty() && heldUids.count(row.clientUid) != 0)) {
                continue;
            }
            InventoryItem item = row;
            heal_legacy_item_name(item.itemName);
            item.itemId = allocate_local_item_id();
            item.fileSourced = false;
            if (item.casketId != 0) {
                const auto unit = unitLocalIdByDbId.find(item.casketId);
                if (unit != unitLocalIdByDbId.end()) {
                    item.casketId = unit->second;
                } else {
                    stranded += (stranded.empty() ? "" : ", ") + item.itemName;
                    item.casketId = 0;
                }
            }
            if (is_storage_unit(item)) {
                unitLocalIdByDbId[item.dbItemId] = item.itemId;
            }
            heldDbIds.insert(item.dbItemId);
            if (!item.clientUid.empty()) {
                heldUids.insert(item.clientUid);
            }
            player->inventory.push_back(std::move(item));
            ++adopted;
        }
        if (adopted == 0) {
            return;
        }
        debug_log("Backend repair: adopted " + std::to_string(adopted) +
                  " row(s) the host kept that the last save did not name" +
                  (stranded.empty() ? std::string() : " (released, unit not held: " + stranded + ")"));
        normalize_gc_derived_fields(*player);
        persist_state();
    }

    /**
     * M31: drops rows the host has just said are no longer this player's
     * (a save's DEAD lines: deleted, traded away, consumed server-side while
     * this launcher still held a copy). Matched by local id AND the uid-
     * resolved database id the host named, so a row re-keyed between the
     * snapshot and the answer is not dropped by mistake -- if the local id
     * is gone, the dbItemId alone still finds the copy. Tombstoned by file
     * key so the running game's re-listing is not re-imported (4.3).
     */
    void remove_dead_rows(const std::vector<std::pair<int, long long>>& deadRows)
    {
        PlayerProfile* player = current_player();
        if (!player || deadRows.empty()) {
            return;
        }
        std::unordered_set<int> deadLocalIds;
        std::unordered_set<long long> deadDbIds;
        for (const auto& dead : deadRows) {
            if (dead.first > 0) {
                deadLocalIds.insert(dead.first);
            }
            if (dead.second != 0) {
                deadDbIds.insert(dead.second);
            }
        }
        std::string names;
        int removed = 0;
        for (const InventoryItem& item : player->inventory) {
            const bool byLocal = deadLocalIds.count(item.itemId) != 0;
            const bool byDb = item.dbItemId != 0 && deadDbIds.count(item.dbItemId) != 0;
            if (!byLocal && !byDb) {
                continue;
            }
            gcRemovedTombstones_.insert(gc_file_key(item));
            absentFromGameFile_.erase(item.dbItemId);
            if (names.size() < 300) {
                names += (names.empty() ? "" : ", ") + item.itemName;
            }
            ++removed;
        }
        if (removed == 0) {
            return;
        }
        player->inventory.erase(
            std::remove_if(player->inventory.begin(), player->inventory.end(),
                [&](const InventoryItem& item) {
                    return deadLocalIds.count(item.itemId) != 0 ||
                           (item.dbItemId != 0 && deadDbIds.count(item.dbItemId) != 0);
                }),
            player->inventory.end());
        debug_log("Backend: dropped " + std::to_string(removed) +
                  " row(s) the host says are no longer ours (deleted, traded or consumed there): " + names);
        persist_state();
    }

    /**
     * csgo_gc file keys -> permanent database ids, for the mint bridge.
     *
     * THIS TRANSLATION HAS TO HAPPEN HERE, and getting that wrong was a real
     * bug. The game speaks inventory.txt FILE KEYS and has never known a
     * database id. The host knows database ids and has an `item_instances.
     * gc_item_id` column -- but that column is only filled once the GAME has
     * written the item to its file and the launcher has imported that write.
     * A case the launcher granted, or one the backend delivered, has
     * `gc_item_id = 0` on the server while its file key is the launcher's own
     * local id. Resolving on the host therefore found nothing for exactly the
     * commonest case, and every unbox was refused with "not in your inventory
     * on the server".
     *
     * The launcher is the only party holding all three ids at once
     * (`itemId`, `gcItemId`, `dbItemId`), so it is the only party that can do
     * this. The host still proves OWNERSHIP of whatever ids it is handed --
     * every mint statement is scoped `WHERE owner_steam_id = ?` -- so a
     * launcher naming ids it does not own gets refused there, which is where
     * that check belongs.
     *
     * Returns false and fills `errorOut` with something a player can act on.
     */
    bool db_item_ids_for_gc_keys(const std::vector<unsigned long long>& fileKeys,
                                 std::vector<long long>& dbItemIdsOut,
                                 std::string& errorOut,
                                 const std::vector<std::string>* uids = nullptr,
                                 std::vector<std::string>* namesOut = nullptr) const
    {
        dbItemIdsOut.clear();
        errorOut.clear();
        if (namesOut) {
            namesOut->clear();
        }

        const PlayerProfile* player = current_player();
        if (!player) {
            errorOut = "no player is signed in";
            return false;
        }

        for (std::size_t index = 0; index < fileKeys.size(); ++index) {
            const unsigned long long fileKey = fileKeys[index];
            const std::string uid = uids && index < uids->size() ? (*uids)[index] : std::string();

            // M24: IDENTITY FIRST, and no positional guessing.
            //
            // 1. The game's uid for the item (it carries every uid it was
            //    given, by the mint answer or by our own file) -- exact.
            // 2. The game's file key against a row BOUND to it (gcItemId).
            // 3. A row the game can only know under its LOCAL id: unbound
            //    (gcItemId == 0) and in the launcher's own band. This is the
            //    launcher-written entry the game adopted at boot before any
            //    game write has bound it. The old fallback matched ANY item
            //    whose local id equalled the key, and backend rows carry
            //    small local ids, so a game key could resolve to a sticker
            //    or a case row -- "has no paint kit", "not a container",
            //    and once, a consume that deleted the wrong item.
            //
            // Two rows matching one key is refused outright, naming both:
            // guessing between them is how the wrong item got consumed.
            const InventoryItem* found = nullptr;
            const InventoryItem* second = nullptr;
            if (!uid.empty()) {
                for (const auto& item : player->inventory) {
                    if (item.clientUid == uid) {
                        found = &item;
                        break;
                    }
                }
            }
            if (found == nullptr) {
                for (const auto& item : player->inventory) {
                    if (item.gcItemId != 0 && item.gcItemId == fileKey) {
                        if (found == nullptr) {
                            found = &item;
                        } else {
                            second = &item;
                            break;
                        }
                    }
                }
            }
            if (found == nullptr && fileKey <= static_cast<unsigned long long>(std::numeric_limits<int>::max()) &&
                in_launcher_band(static_cast<int>(fileKey))) {
                for (const auto& item : player->inventory) {
                    if (item.gcItemId == 0 && static_cast<unsigned long long>(item.itemId) == fileKey) {
                        found = &item;
                        break;
                    }
                }
            }
            if (second != nullptr) {
                errorOut = "two items in your launcher share the game's key " + std::to_string(fileKey) +
                           " ('" + found->itemName + "' and '" + second->itemName +
                           "') - restart the launcher so it can re-read the game's inventory";
                return false;
            }
            if (found == nullptr) {
                errorOut = "one of those items is not in your inventory";
                return false;
            }
            if (found->dbItemId <= 0) {
                // No row on the host, so there is nothing to consume: minting
                // with this would ask the host to destroy an item it has never
                // heard of, and the correct answer is no.
                //
                // The wording changed with the economy epoch. It used to say
                // "has not finished syncing yet - try again in a moment",
                // which was true when a launcher could still create items and
                // push them. It is not true now: the host is the only thing
                // that creates items, so an item without a row is not early,
                // it is from before the cutover, and waiting will not help. It
                // disappears on the next backend sync (apply_db_inventory), so
                // the honest message is what it is and when it goes.
                errorOut = "'" + found->itemName +
                           "' is from before the host started minting and no longer exists on the "
                           "server - it will disappear from your inventory on the next sync";
                return false;
            }
            dbItemIdsOut.push_back(found->dbItemId);
            if (namesOut) {
                namesOut->push_back(found->itemName);
            }
        }

        return true;
    }

    /**
     * Takes items the HOST has already minted into the launcher's own state.
     *
     * Called from the mint bridge, on the state thread, the moment the host's
     * answer comes back -- BEFORE the game writes its inventory.txt. That
     * ordering is the whole reason this exists. Without it the sequence is:
     * the host mints, the game writes the item into its file, the 1s import
     * finds an entry the launcher has never seen, calls it a new local item,
     * and pushes it -- at which point the hardened `save` refuses it as a
     * client-created instance and writes an integrity event. Every legitimate
     * unbox would produce an alert about itself.
     *
     * So the launcher learns about the item from the party that asked for it.
     * The GC's file entry then binds to this row through the physical match in
     * sync_inventory_from_gc (same name, kit, seed and float, and the local
     * row has a dbItemId but no gc binding yet), and the push that follows is
     * an UPDATE of a row that already exists rather than an insert of one that
     * does not.
     *
     * `gcItemId` is deliberately left at 0: the game has not written the item
     * yet, so it has no file key, and inventing one here would collide with
     * whatever the GC actually allocates.
     */
    bool adopt_host_minted_items(const std::vector<InventoryItem>& minted,
                                bool persistNow = true)
    {
        PlayerProfile* player = current_player();
        if (!player || minted.empty()) {
            return false;
        }

        bool changed = false;
        // 18 Oct 2026: the held uids once, as a set -- a 1,000-case order
        // against a few thousand held items was millions of string compares
        // on the window thread.
        std::unordered_set<std::string> heldUids;
        heldUids.reserve(player->inventory.size() + minted.size());
        for (const auto& existing : player->inventory) {
            if (!existing.clientUid.empty()) {
                heldUids.insert(existing.clientUid);
            }
        }
        for (const InventoryItem& incoming : minted) {
            if (incoming.clientUid.empty()) {
                debug_log("mint adopt: refusing an item with no client uid");
                continue;
            }

            // Idempotent: the same answer can reach us twice (a retried bridge
            // request, a replayed mint), and a second copy would be a duplicate
            // item that the next push would try to create.
            if (!heldUids.insert(incoming.clientUid).second) {
                continue;
            }

            InventoryItem item = incoming;
            item.itemId = allocate_local_item_id();
            item.gcItemId = 0;      // the game has not written it yet
            item.gcSlot = 0;        // ...and has not positioned it
            item.fileSourced = false;
            // The GAME already has this item, under an id only it knows. Until
            // it writes that id and the import binds it, the launcher must keep
            // its own local id out of inventory.txt -- see the member's note.
            mintedAwaitingGcBind_[item.clientUid] = std::chrono::steady_clock::now();
            recentlyAdoptedAt_[item.clientUid] = std::chrono::steady_clock::now();  // M24 (1.4)
            if (item.acquiredAt == 0) {
                item.acquiredAt = now_epoch();
            }
            player->inventory.push_back(std::move(item));
            changed = true;
        }

        if (changed && persistNow) {
            // Persist, but do NOT rewrite inventory.txt: the game is mid-unbox
            // and about to write that file itself. Stamping over it here is the
            // race the sync repair spent Phase 1 removing.
            //
            // `persistNow == false` is the mint bridge, and it is a LATENCY
            // choice rather than a correctness one. Everything this function
            // does above is in memory, and memory is what the ordering
            // guarantee is about: the launcher has to know about the item
            // before the import tick reads the game's file. Writing ~120 KB of
            // TSV -- twice, counting the mirror into the game folder -- is not
            // part of that, and doing it here meant the game could not be told
            // what it had opened until the disk had caught up. The caller posts
            // the write instead. A crash in that window loses nothing: the item
            // is already on the host, and the next sign-in adopts it back.
            persist_state(/*rewriteGcInventory=*/false);
        }
        return changed;
    }

    /**
     * Writes ClientState to disk, without touching csgo_gc/inventory.txt.
     *
     * The deferred half of adopt_host_minted_items(persistNow=false). Narrow on
     * purpose: persist_state stays private -- it is the single funnel every
     * mutation goes through and it has 40+ internal callers -- and this exposes
     * exactly one of its two jobs to exactly one caller, the window message
     * that drains the mint bridge's deferred write.
     *
     * rewriteGcInventory is false and not a parameter: the only reason to call
     * this from outside is a mint, and a mint is precisely when the game owns
     * that file.
     */
    bool flush_state_to_disk()
    {
        return persist_state(/*rewriteGcInventory=*/false);
    }

    // Stamps every item of the signed-in player with a permanent client uid and
    // writes them to disk. Called immediately before a database push, because
    // the uid is the key the backend dedupes on: it has to be stored *before*
    // the item is ever sent, or a save whose response is lost would be re-sent
    // under a fresh uid and inserted a second time. Duplicated uids (items that
    // were copy-constructed from another) are re-rolled so two distinct items
    // can never collapse onto a single database row.
    void ensure_client_uids()
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return;
        }
        std::unordered_set<std::string> used;
        used.reserve(player->inventory.size());
        bool changed = false;
        for (auto& item : player->inventory) {
            if (!item.clientUid.empty() && used.insert(item.clientUid).second) {
                continue;
            }
            do {
                item.clientUid = generate_client_uid();
            } while (!used.insert(item.clientUid).second);
            changed = true;
        }
        if (changed) {
            persist_state();
        }
    }

    // The signed-in player's wallet in US cents (-1 when nobody is signed in).
    long long active_wallet_balance() const
    {
        const PlayerProfile* player = current_player();
        return player ? player->walletBalanceCents : -1;
    }

    // Adopts the backend's authoritative wallet balance
    // (players.wallet_balance_cents, keyed by Steam id).
    void adopt_wallet_balance(long long cents)
    {
        if (apply_wallet_balance(cents)) {
            persist_state();
        }
    }

private:
    // Wallet half of a backend adopt, without the persist. False when the
    // balance did not move — which is the common case, and used to cost a
    // full inventory.txt rewrite anyway.
    bool apply_wallet_balance(long long cents)
    {
        PlayerProfile* player = current_player();
        if (!player || cents < 0 || player->walletBalanceCents == cents) {
            return false;
        }
        player->walletBalanceCents = cents;
        return true;
    }

public:

    // Adopts the backend's authoritative skill rating (player_elo.skill_rating,
    // keyed by Steam id). Only called once placements are done and the Elo
    // service reveals the rating.
    void adopt_skill_rating(int rating)
    {
        PlayerProfile* player = current_player();
        if (!player || rating < 0 || player->strikeRating == rating) {
            return;
        }
        player->strikeRating = rating;
        persist_state();
    }

    void set_on_state_persisted(std::function<void()> callback)
    {
        onStatePersisted_ = std::move(callback);
    }

    ActionResult set_presence(FriendPresence presence)
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before changing your status."};
        }
        presenceByPlayerId_[player->playerId] = presence;
        persist_state();
        return {true, "Status set to " + presence_label(presence) + "."};
    }

    // The signed-in account's email and username for threads other than the
    // state thread -- the launcher's matchmaking poll, which sends them with
    // every request. current_player() is a pointer into players_, which the
    // state thread can grow or clear under it, so those readers take this copy
    // instead. Refreshed by publish_identity() wherever the active player or
    // their username changes. Everything else here stays on the state thread.
    struct IdentitySnapshot {
        bool signedIn = false;
        std::string email;
        std::string username;
    };
    IdentitySnapshot identity_snapshot() const
    {
        std::lock_guard<std::mutex> lock(identitySnapshotMutex_);
        return identitySnapshot_;
    }

    PlayerProfile* current_player()
    {
        if (!activePlayerId_.has_value()) {
            return nullptr;
        }
        return find_mutable_player_by_id(*activePlayerId_);
    }

    const PlayerProfile* current_player() const
    {
        if (!activePlayerId_.has_value()) {
            return nullptr;
        }
        return find_player_by_id(*activePlayerId_);
    }

    std::size_t pending_request_count_for(int playerId) const
    {
        return static_cast<std::size_t>(std::count_if(pendingFriendRequests_.begin(), pendingFriendRequests_.end(), [playerId](const FriendRequest& request) {
            return request.toPlayerId == playerId;
        }));
    }

    std::optional<int> resolve_user_lookup(const std::string& token) const
    {
        if (token.empty()) {
            return std::nullopt;
        }

        try {
            const int id = std::stoi(token);
            if (find_player_by_id(id) != nullptr) {
                return id;
            }
        } catch (...) {
        }

        const auto byName = playerIdByUsername_.find(lower_copy(token));
        if (byName != playerIdByUsername_.end()) {
            return byName->second;
        }

        return std::nullopt;
    }

    std::vector<FriendRequest> incoming_requests() const
    {
        std::vector<FriendRequest> items;
        if (!activePlayerId_.has_value()) {
            return items;
        }

        for (const auto& request : pendingFriendRequests_) {
            if (request.toPlayerId == *activePlayerId_) {
                items.push_back(request);
            }
        }
        return items;
    }

    std::vector<TradeRequest> incoming_trade_requests() const
    {
        std::vector<TradeRequest> items;
        if (!activePlayerId_.has_value()) {
            return items;
        }

        for (const auto& request : pendingTradeRequests_) {
            if (request.toPlayerId == *activePlayerId_) {
                items.push_back(request);
            }
        }
        return items;
    }

    std::vector<TradeRequest> outgoing_trade_requests() const
    {
        std::vector<TradeRequest> items;
        if (!activePlayerId_.has_value()) {
            return items;
        }

        for (const auto& request : pendingTradeRequests_) {
            if (request.fromPlayerId == *activePlayerId_) {
                items.push_back(request);
            }
        }
        return items;
    }

    std::vector<const PlayerProfile*> friends() const
    {
        std::vector<const PlayerProfile*> items;
        const PlayerProfile* player = current_player();
        if (!player) {
            return items;
        }

        for (int friendId : player->friendIds) {
            const PlayerProfile* friendProfile = find_player_by_id(friendId);
            if (friendProfile) {
                items.push_back(friendProfile);
            }
        }
        return items;
    }

    const PlayerProfile* inviter_for(const PlayerProfile& player) const
    {
        if (player.invitedByPlayerId == 0) {
            return nullptr;
        }
        return find_player_by_id(player.invitedByPlayerId);
    }

    std::vector<const PlayerProfile*> invitees_for(const PlayerProfile& player) const
    {
        std::vector<const PlayerProfile*> items;
        for (int inviteeId : player.invitedPlayerIds) {
            const PlayerProfile* invitee = find_player_by_id(inviteeId);
            if (invitee) {
                items.push_back(invitee);
            }
        }
        return items;
    }

    std::vector<InviteCode> invite_codes_for(int ownerPlayerId) const
    {
        std::vector<InviteCode> items;
        for (const auto& inviteCode : inviteCodes_) {
            if (inviteCode.ownerPlayerId == ownerPlayerId) {
                items.push_back(inviteCode);
            }
        }

        std::sort(items.begin(), items.end(), [](const InviteCode& left, const InviteCode& right) {
            return left.createdAt > right.createdAt;
        });
        return items;
    }

    ActionResult generate_invite_code(std::string& generatedCode)
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before generating invitation codes."};
        }
        if (player->inviteAllowance <= 0) {
            return {false, "You have no invite codes remaining. Ask an admin to grant more."};
        }

        --player->inviteAllowance;
        generatedCode = issue_invite_code(player->playerId);
        persist_state();
        return {true, "New invitation code ready: " + generatedCode};
    }

    bool can_access_admin() const
    {
        const PlayerProfile* player = current_player();
        return player != nullptr && player->isAdmin;
    }

    bool invite_only_mode_enabled() const
    {
        return inviteOnlyModeEnabled_;
    }

    ActionResult set_invite_only_mode(bool enabled)
    {
        if (!can_access_admin()) {
            return {false, "Moderator access is required."};
        }

        inviteOnlyModeEnabled_ = enabled;
        persist_state();
        return {true, enabled ? "Invite-only mode enabled. Registration now requires a code." : "Public registration enabled. Invitation codes are now optional."};
    }

    ActionResult grant_invite_allowance(int playerId, int amount)
    {
        if (!can_access_admin()) {
            return {false, "Moderator access is required."};
        }
        if (amount == 0) {
            return {false, "Enter a non-zero invite amount."};
        }

        PlayerProfile* target = find_mutable_player_by_id(playerId);
        if (!target) {
            return {false, "That player could not be found."};
        }

        target->inviteAllowance = std::max(0, target->inviteAllowance + amount);
        persist_state();
        return {true, "Granted " + std::to_string(amount) + " invite(s) to " + target->username + ". They now have " + std::to_string(target->inviteAllowance) + "."};
    }

    ActionResult launch_invite_wave(int amountPerPlayer)
    {
        if (!can_access_admin()) {
            return {false, "Moderator access is required."};
        }
        if (amountPerPlayer <= 0) {
            return {false, "Enter a positive amount for the invite wave."};
        }

        for (auto& target : players_) {
            target.inviteAllowance += amountPerPlayer;
        }
        persist_state();
        return {true, "Invite wave launched: every player received " + std::to_string(amountPerPlayer) + " invite(s)."};
    }

    std::vector<PlayerReport> reports() const
    {
        std::vector<PlayerReport> items = reports_;
        std::sort(items.begin(), items.end(), [](const PlayerReport& left, const PlayerReport& right) {
            if (left.resolved != right.resolved) {
                return !left.resolved;
            }
            return left.createdAt > right.createdAt;
        });
        return items;
    }

    std::vector<const PlayerProfile*> all_players() const
    {
        std::vector<const PlayerProfile*> items;
        for (const auto& player : players_) {
            items.push_back(&player);
        }
        std::sort(items.begin(), items.end(), [](const PlayerProfile* left, const PlayerProfile* right) {
            return left->playerId < right->playerId;
        });
        return items;
    }

    std::vector<InviteCode> all_invite_codes() const
    {
        std::vector<InviteCode> items = inviteCodes_;
        std::sort(items.begin(), items.end(), [](const InviteCode& left, const InviteCode& right) {
            if (left.redeemed != right.redeemed) {
                return !left.redeemed;
            }
            return left.createdAt > right.createdAt;
        });
        return items;
    }

    ActionResult submit_report(int subjectPlayerId, const std::string& reason)
    {
        PlayerProfile* reporter = current_player();
        if (!reporter) {
            return {false, "Sign in before submitting reports."};
        }
        if (reason.empty()) {
            return {false, "Enter a report reason before submitting."};
        }
        if (subjectPlayerId == reporter->playerId) {
            return {false, "You cannot report your own account."};
        }
        if (!find_player_by_id(subjectPlayerId)) {
            return {false, "That player could not be found."};
        }

        for (const auto& report : reports_) {
            if (!report.resolved && report.reporterPlayerId == reporter->playerId && report.subjectPlayerId == subjectPlayerId && report.reason == reason) {
                return {false, "That report is already open."};
            }
        }

        PlayerReport report;
        report.reportId = nextReportId_++;
        report.reporterPlayerId = reporter->playerId;
        report.subjectPlayerId = subjectPlayerId;
        report.reason = reason;
        report.createdAt = now_epoch();
        reports_.push_back(report);
        persist_state();
        return {true, "Report submitted to moderators."};
    }

    ActionResult set_ban_state(int playerId, bool banned, const std::string& reason, std::time_t durationSeconds = 0)
    {
        if (!can_access_admin()) {
            return {false, "Moderator access is required."};
        }

        PlayerProfile* target = find_mutable_player_by_id(playerId);
        if (!target) {
            return {false, "That player could not be found."};
        }

        target->banned = banned;
        if (banned) {
            target->banReason = reason.empty() ? "No reason specified." : reason;
            target->banExpiresAt = durationSeconds > 0 ? now_epoch() + durationSeconds : 0;
        } else {
            target->banReason.clear();
            target->banExpiresAt = 0;
        }
        persist_state();

        if (!banned) {
            return {true, "Removed suspension for " + target->username + "."};
        }
        const std::string durationText = target->banExpiresAt == 0 ? "permanently" : ("until " + format_timestamp(target->banExpiresAt));
        return {true, "Suspended " + target->username + " " + durationText + "."};
    }

    ActionResult resolve_report(int reportId)
    {
        if (!can_access_admin()) {
            return {false, "Moderator access is required."};
        }

        for (auto& report : reports_) {
            if (report.reportId != reportId) {
                continue;
            }
            if (report.resolved) {
                return {false, "That report is already resolved."};
            }

            report.resolved = true;
            report.resolvedAt = now_epoch();
            persist_state();
            return {true, "Report resolved."};
        }

        return {false, "That report could not be found."};
    }

    ActionResult revoke_invite_code(const std::string& code)
    {
        if (!can_access_admin()) {
            return {false, "Moderator access is required."};
        }

        for (std::size_t index = 0; index < inviteCodes_.size(); ++index) {
            if (inviteCodes_[index].code != code) {
                continue;
            }
            if (inviteCodes_[index].redeemed) {
                return {false, "Redeemed codes cannot be revoked."};
            }

            inviteCodes_.erase(inviteCodes_.begin() + static_cast<std::ptrdiff_t>(index));
            persist_state();
            return {true, "Invite code revoked."};
        }

        return {false, "That invite code could not be found."};
    }

    ActionResult send_friend_request(const std::string& token)
    {
        PlayerProfile* sender = current_player();
        if (!sender) {
            return {false, "Sign in before sending friend requests."};
        }

        const auto targetId = resolve_user_lookup(token);
        if (!targetId.has_value()) {
            return {false, "No player matches that search."};
        }
        if (*targetId == sender->playerId) {
            return {false, "You cannot send a request to yourself."};
        }
        if (vector_contains(sender->friendIds, *targetId)) {
            return {false, "You are already friends with that player."};
        }

        for (const auto& request : pendingFriendRequests_) {
            if (request.fromPlayerId == sender->playerId && request.toPlayerId == *targetId) {
                return {false, "A request is already pending for that player."};
            }
        }

        pendingFriendRequests_.push_back(FriendRequest{sender->playerId, *targetId, now_epoch()});
        persist_state();
        return {true, "Friend request sent."};
    }

    ActionResult accept_friend_request(int fromPlayerId)
    {
        PlayerProfile* receiver = current_player();
        if (!receiver) {
            return {false, "Sign in before accepting requests."};
        }

        for (std::size_t index = 0; index < pendingFriendRequests_.size(); ++index) {
            const FriendRequest& request = pendingFriendRequests_[index];
            if (request.fromPlayerId != fromPlayerId || request.toPlayerId != receiver->playerId) {
                continue;
            }

            PlayerProfile* sender = find_mutable_player_by_id(fromPlayerId);
            if (!sender) {
                return {false, "The sender could not be found."};
            }

            if (!vector_contains(receiver->friendIds, sender->playerId)) {
                receiver->friendIds.push_back(sender->playerId);
            }
            if (!vector_contains(sender->friendIds, receiver->playerId)) {
                sender->friendIds.push_back(receiver->playerId);
            }

            pendingFriendRequests_.erase(pendingFriendRequests_.begin() + static_cast<std::ptrdiff_t>(index));
            persist_state();
            return {true, "Friend request accepted."};
        }

        return {false, "That request is no longer available."};
    }

    ActionResult send_trade_request(int targetPlayerId)
    {
        PlayerProfile* sender = current_player();
        if (!sender) {
            return {false, "Sign in before sending trades."};
        }
        if (targetPlayerId == sender->playerId) {
            return {false, "You cannot trade with yourself."};
        }

        PlayerProfile* receiver = find_mutable_player_by_id(targetPlayerId);
        if (!receiver) {
            return {false, "That player could not be found."};
        }
        if (!vector_contains(sender->friendIds, targetPlayerId)) {
            return {false, "You can only trade with players on your friends list."};
        }
        if (sender->inventory.empty() || receiver->inventory.empty()) {
            return {false, "Both players must have at least one inventory item to trade."};
        }

        for (const auto& request : pendingTradeRequests_) {
            if (request.fromPlayerId == sender->playerId && request.toPlayerId == targetPlayerId) {
                return {false, "A trade request is already pending for that player."};
            }
        }

        pendingTradeRequests_.push_back(TradeRequest{sender->playerId, targetPlayerId, now_epoch()});
        persist_state();
        return {true, "Trade request sent."};
    }

    ActionResult accept_trade_request(int fromPlayerId)
    {
        PlayerProfile* receiver = current_player();
        if (!receiver) {
            return {false, "Sign in before accepting trade requests."};
        }

        for (std::size_t index = 0; index < pendingTradeRequests_.size(); ++index) {
            const TradeRequest& request = pendingTradeRequests_[index];
            if (request.fromPlayerId != fromPlayerId || request.toPlayerId != receiver->playerId) {
                continue;
            }

            PlayerProfile* sender = find_mutable_player_by_id(fromPlayerId);
            if (!sender) {
                return {false, "The trade sender could not be found."};
            }
            if (sender->inventory.empty() || receiver->inventory.empty()) {
                return {false, "Both players must have at least one inventory item to trade."};
            }

            std::swap(sender->inventory.front(), receiver->inventory.front());
            sender->inventory.front().acquiredAt = now_epoch();
            receiver->inventory.front().acquiredAt = now_epoch();

            pendingTradeRequests_.erase(pendingTradeRequests_.begin() + static_cast<std::ptrdiff_t>(index));
            persist_state();
            return {true, "Trade accepted. Items were exchanged."};
        }

        return {false, "That trade request is no longer available."};
    }

    ActionResult decline_trade_request(int fromPlayerId)
    {
        PlayerProfile* receiver = current_player();
        if (!receiver) {
            return {false, "Sign in before declining trade requests."};
        }

        for (std::size_t index = 0; index < pendingTradeRequests_.size(); ++index) {
            const TradeRequest& request = pendingTradeRequests_[index];
            if (request.fromPlayerId != fromPlayerId || request.toPlayerId != receiver->playerId) {
                continue;
            }

            pendingTradeRequests_.erase(pendingTradeRequests_.begin() + static_cast<std::ptrdiff_t>(index));
            persist_state();
            return {true, "Trade request declined."};
        }

        return {false, "That trade request is no longer available."};
    }

    std::vector<DirectMessage> thread_with(int friendId) const
    {
        const PlayerProfile* player = current_player();
        if (!player) {
            return {};
        }

        const auto key = dm_key(player->playerId, friendId);
        const auto search = directMessages_.find(key);
        if (search == directMessages_.end()) {
            return {};
        }
        return search->second;
    }

    ActionResult send_message(int friendId, const std::string& text)
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before messaging players."};
        }
        if (text.empty()) {
            return {false, "Write a message before sending."};
        }
        if (!vector_contains(player->friendIds, friendId)) {
            return {false, "You can only message players on your friends list."};
        }

        directMessages_[dm_key(player->playerId, friendId)].push_back(DirectMessage{player->playerId, friendId, text, now_epoch()});
        persist_state();
        return {true, "Message sent."};
    }

    ActionResult host_lobby()
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before opening a lobby."};
        }

        Lobby lobby;
        lobby.lobbyId = nextLobbyId_++;
        lobby.leaderId = player->playerId;
        lobby.queueType = QueueType::Competitive;
        lobby.memberIds.push_back(player->playerId);
        activeLobby_ = lobby;
        return {true, "Party lobby created."};
    }

    ActionResult invite_friend(int friendId)
    {
        PlayerProfile* player = current_player();
        if (!player || !activeLobby_.has_value()) {
            return {false, "Create a lobby before inviting players."};
        }
        if (activeLobby_->leaderId != player->playerId) {
            return {false, "Only the lobby leader can invite friends."};
        }
        if (!vector_contains(player->friendIds, friendId)) {
            return {false, "Only players on your friends list can be invited."};
        }
        if (vector_contains(activeLobby_->memberIds, friendId)) {
            return {false, "That friend is already in the party."};
        }
        if (activeLobby_->memberIds.size() >= 5) {
            return {false, "The party is already full."};
        }

        activeLobby_->memberIds.push_back(friendId);
        const PlayerProfile* invited = find_player_by_id(friendId);
        return {true, std::string("Added ") + (invited ? invited->username : "friend") + " to the party."};
    }

    bool is_member_ready(int playerId) const
    {
        return activeLobby_.has_value() && vector_contains(activeLobby_->readyMemberIds, playerId);
    }

    bool all_non_leader_members_ready() const
    {
        if (!activeLobby_.has_value()) {
            return false;
        }

        for (int memberId : activeLobby_->memberIds) {
            if (memberId == activeLobby_->leaderId) {
                continue;
            }
            if (!vector_contains(activeLobby_->readyMemberIds, memberId)) {
                return false;
            }
        }
        return true;
    }

    ActionResult toggle_ready()
    {
        if (!activePlayerId_.has_value() || !activeLobby_.has_value()) {
            return {false, "Join a party before readying up."};
        }
        if (activeLobby_->leaderId == *activePlayerId_) {
            return {false, "The party leader does not need to ready up."};
        }

        auto& ready = activeLobby_->readyMemberIds;
        const auto position = std::find(ready.begin(), ready.end(), *activePlayerId_);
        if (position != ready.end()) {
            ready.erase(position);
            return {true, "You are no longer ready."};
        }

        ready.push_back(*activePlayerId_);
        return {true, "You are ready."};
    }

    ActionResult toggle_queue()
    {
        PlayerProfile* player = current_player();
        if (!player || !activeLobby_.has_value()) {
            return {false, "Create a lobby before changing queue type."};
        }
        if (activeLobby_->leaderId != player->playerId) {
            return {false, "Only the lobby leader can choose the queue."};
        }

        activeLobby_->queueType = activeLobby_->queueType == QueueType::Casual ? QueueType::Competitive : QueueType::Casual;
        return {true, "Queue switched to " + cs::to_string(activeLobby_->queueType) + "."};
    }

    ActionResult leave_lobby()
    {
        if (!activeLobby_.has_value() || !activePlayerId_.has_value()) {
            return {false, "There is no active lobby to leave."};
        }

        auto& members = activeLobby_->memberIds;
        members.erase(std::remove(members.begin(), members.end(), *activePlayerId_), members.end());
        auto& ready = activeLobby_->readyMemberIds;
        ready.erase(std::remove(ready.begin(), ready.end(), *activePlayerId_), ready.end());
        if (members.empty()) {
            activeLobby_.reset();
            return {true, "Party closed."};
        }

        if (activeLobby_->leaderId == *activePlayerId_) {
            activeLobby_->leaderId = members.front();
            return {true, "You left. Leadership moved to the next player."};
        }

        return {true, "You left the party."};
    }

    ActionResult simulate_match(std::string& report)
    {
        report.clear();
        if (!activePlayerId_.has_value() || !activeLobby_.has_value()) {
            return {false, "Create or join a party before searching for a match."};
        }
        if (activeLobby_->leaderId != *activePlayerId_) {
            return {false, "Only the party leader can search for matchmaking."};
        }
        if (!all_non_leader_members_ready()) {
            return {false, "Waiting for all party members to ready up before you can search."};
        }

        report = "Party ready. All members confirmed ready by the leader; launching CS:GO Project for this party.";
        return {true, "Party ready. Launching the game."};
    }

    // The mission methods that used to sit here -- simulate_mission_match /
    // simulate_mission_win, reconcile_missions, reconcile_active_missions and
    // claim_mission -- are gone. They moved the local `wins` / `losses`
    // counters and credited the local wallet, which the host refuses to take
    // from a client; the board is the host's now (InventoryManager::
    // missions_board / mission_claim, see missions.hpp). Nothing called them.

    /**
     * Spends `cents`, refusing rather than going negative.
     *
     * The shop's half of the wallet. The other half -- a mission claim --
     * is credited by the host now, so this is the one place in this file
     * that moves walletBalanceCents, and the "never below zero" rule is
     * written once.
     *
     * The refusal message names no unit. It used to say "enough credits",
     * which is now wrong in every currency and would be wrong again the next
     * time the economy is renamed -- and the player already knows what they
     * are short of, because the price is on the screen they pressed.
     */
    bool spend_money(long long cents, std::string& errorOut)
    {
        PlayerProfile* player = current_player();
        if (!player) {
            errorOut = "You are not signed in.";
            return false;
        }
        if (cents <= 0) {
            errorOut = "That is not a price.";
            return false;
        }
        if (player->walletBalanceCents < cents) {
            errorOut = "You cannot afford that.";
            return false;
        }
        player->walletBalanceCents -= cents;
        persist_state();
        return true;
    }

    /** Puts money back, for a purchase whose grant failed after the debit. */
    void refund_money(long long cents)
    {
        PlayerProfile* player = current_player();
        if (player != nullptr && cents > 0) {
            player->walletBalanceCents += cents;
            persist_state();
        }
    }

    // The id the game knows an item by: its inventory.txt file key (the key
    // the game wrote it under, else this launcher's local id, which is the
    // key it will be written under). What csgo_gc's "Newest" sort falls back
    // on between items acquired in the same second.
    static unsigned long long game_item_key(const InventoryItem& item)
    {
        return item.gcItemId != 0 ? item.gcItemId : static_cast<unsigned long long>(item.itemId);
    }

    // How many items the main inventory holds, by the host's rule
    // (item_limits.hpp): not inside a storage unit, and keys never count.
    // Checked against kGameItemLimit before every search and every game
    // start, and when items come out of a storage unit.
    std::size_t game_item_count() const
    {
        const PlayerProfile* player = current_player();
        if (!player) {
            return 0;
        }
        std::size_t count = 0;
        for (const InventoryItem& item : player->inventory) {
            if (!is_stored_in_unit(item) && effective_item_type(item) != InventoryItemType::Key) {
                ++count;
            }
        }
        return count;
    }

    std::vector<InventoryItem> sorted_inventory(InventorySort sortMode) const
    {
        const PlayerProfile* player = current_player();
        if (!player) {
            return {};
        }

        // Items inside a storage unit are not part of the visible inventory:
        // the unit holds them, and the unit is what the grid shows. Listing
        // them alongside it double-counted every stored item in the count, the
        // total value and the sort -- and offered a Delete button for something
        // the player had deliberately put away.
        //
        // A BASE WEAPON stays out for a different reason: it is the stock gun
        // the player already has, wearing a sticker or a name. The game shows
        // it in the loadout, not the backpack, and the launcher mirrors that
        // -- the row is kept (so the stickers survive a rewrite) and not drawn.
        std::vector<InventoryItem> items;
        items.reserve(player->inventory.size());
        for (const InventoryItem& item : player->inventory) {
            if (!is_stored_in_unit(item) && !is_base_weapon(item)) {
                items.push_back(item);
            }
        }
        // Bucket first (skins lead, containers and tools trail), then the user's
        // sort key, then a fixed tie-break chain ending in the unique itemId.
        // That last link makes the comparator a strict total order, so equal
        // keys (every non-skin has floatValue 0, every case the same rarity)
        // resolve identically on every call instead of re-shuffling the grid.
        // std::sort is kept rather than stable_sort precisely because the order
        // no longer depends on the input order.
        //
        // MostRecent is exempt from bucketing: it answers "what did I just
        // get", so a fresh unbox must lead the grid no matter what it is —
        // bucketing here pushed every new knife/glove (Extraordinary, bucket 1)
        // below all ordinary skins, which read as the unbox not being saved.
        //
        // MostRecent is also THE GAME'S ORDER (20 Oct 2026): csgo_gc sorts the
        // in-game inventory's "Newest" by the acquisition time this launcher
        // writes into inventory.txt, newest first, and by item id (newest
        // first) between items got in the same second -- exactly what is
        // done here, with the id the game knows the item by. The name and
        // float tie-breaks the other sorts use would put a quick open's haul
        // in alphabetical order where the game shows it in unbox order.
        std::sort(items.begin(), items.end(), [sortMode](const InventoryItem& left, const InventoryItem& right) {
            if (sortMode != InventorySort::MostRecent) {
                const int leftBucket = inventory_sort_bucket(left, sortMode);
                const int rightBucket = inventory_sort_bucket(right, sortMode);
                if (leftBucket != rightBucket) {
                    return leftBucket < rightBucket;
                }
            }
            switch (sortMode) {
            case InventorySort::MostRecent: {
                if (left.acquiredAt != right.acquiredAt) {
                    return left.acquiredAt > right.acquiredAt;
                }
                const unsigned long long leftKey = game_item_key(left);
                const unsigned long long rightKey = game_item_key(right);
                if (leftKey != rightKey) {
                    return leftKey > rightKey;
                }
                return left.itemId < right.itemId;
            }
            case InventorySort::FloatValue:
                if (left.floatValue != right.floatValue) {
                    return left.floatValue < right.floatValue;
                }
                break;
            case InventorySort::Rarity:
                if (rarity_weight(left.rarity) != rarity_weight(right.rarity)) {
                    return rarity_weight(left.rarity) > rarity_weight(right.rarity);
                }
                break;
            case InventorySort::Collection:
                if (left.collectionName != right.collectionName) {
                    return left.collectionName < right.collectionName;
                }
                break;
            }
            if (left.itemName != right.itemName) {
                return left.itemName < right.itemName;
            }
            if (left.floatValue != right.floatValue) {
                return left.floatValue < right.floatValue;
            }
            if (left.acquiredAt != right.acquiredAt) {
                return left.acquiredAt > right.acquiredAt;
            }
            return left.itemId < right.itemId;
        });
        return items;
    }

    const cs::ItemCatalogEntry* random_game_inventory_entry()
    {
        std::vector<const cs::ItemCatalogEntry*> eligibleEntries;
        eligibleEntries.reserve(all_catalog_entries().size());

        for (const auto& entry : all_catalog_entries()) {
            if (entry.defIndex != 0 && entry.paintKitId != 0) {
                eligibleEntries.push_back(&entry);
            }
        }

        if (eligibleEntries.empty()) {
            return nullptr;
        }

        const std::size_t idx = static_cast<std::size_t>(
            random_int(0, static_cast<int>(eligibleEntries.size()) - 1));
        return eligibleEntries[idx];
    }

    ActionResult add_mock_inventory_item()
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before modifying inventory."};
        }

        const cs::ItemCatalogEntry* entry = random_game_inventory_entry();
        if (!entry) {
            return {false, "No in-game inventory items are available in the catalog."};
        }

        const float wear = random_float(0.01F, 0.95F);
        player->inventory.push_back(
            create_item(std::string(entry->name), entry->rarity, std::string(entry->collection), wear));
        persist_state();
        return {true, "A new mock drop was added to your inventory: " + std::string(entry->name) + "."};
    }

    // Returns true for crate/capsule/container catalog entries (weapon cases,
    // souvenir packages, sticker/autograph capsules, etc.). Most generated catalog
    // entries do not carry an explicit itemType, so containers are identified by
    // their "Cases" collection as well as the explicit Case item type.
    static bool is_container_entry(const cs::ItemCatalogEntry& entry)
    {
        return entry.itemType == cs::InventoryItemType::Case
            || entry.collection == std::string_view("Cases");
    }

    // Returns true for key catalog entries. Keys are not ownable items in this
    // launcher — write_gc_inventory derives one per case the player holds — so a
    // key must never be reachable through a name lookup. The synthesized
    // "<Case> Key" entries that made this possible are gone, but this guard stays
    // as the boundary check: it also covers any real key that shows up in a
    // regenerated item_catalog.hpp.
    static bool is_key_entry(const cs::ItemCatalogEntry& entry)
    {
        return entry.itemType == cs::InventoryItemType::Key
            || entry.collection == std::string_view("Keys");
    }

    // Controls which catalog entries a name lookup considers.
    enum class CatalogFilter {
        Any,               // every entry (skins, stickers, containers, ...)
        ContainersOnly,    // only crates/capsules/containers
        ExcludeContainers  // everything except crates/capsules/containers
    };

    std::vector<const cs::ItemCatalogEntry*> catalog_matches_for_query(const std::string& query,
                                                                          CatalogFilter filter,
                                                                          int maxResults = 12) const
    {
        if (query.empty()) {
            return {};
        }

        const std::string normalizedQuery = normalize_skin_name(query);
        if (normalizedQuery.empty()) {
            return {};
        }

        std::vector<std::string> queryTokens = tokenize_skin_name(normalizedQuery);
        const std::unordered_map<std::string, std::vector<std::string>> TOKEN_SYNONYMS = {
            { "redline", { "red", "line" } },
            { "crimsonweb", { "crimson", "web" } },
            { "crimson", { "crimson" } },
        };
        std::vector<std::string> expandedTokens;
        expandedTokens.reserve(queryTokens.size() * 2);
        for (const auto& token : queryTokens) {
            expandedTokens.push_back(token);
            const auto it = TOKEN_SYNONYMS.find(token);
            if (it != TOKEN_SYNONYMS.end()) {
                for (const auto& extra : it->second) {
                    expandedTokens.push_back(extra);
                }
            }
        }
        queryTokens.swap(expandedTokens);
        if (queryTokens.empty()) {
            return {};
        }

        // Built once, and built thread-safely. This used to be a plain
        // `static` map filled under `if (empty())`, which is only safe while a
        // single thread ever calls this -- true of the GDI client, where every
        // catalog search ran on the UI thread. The web host answers
        // admin/catalog-search on a worker pool, so two searches could race
        // the fill and leave a half-built map behind. A function-local static
        // with an initialiser is once-initialised by the language.
        static const std::unordered_map<std::string, int> weaponNameToDefIndex = [] {
            std::unordered_map<std::string, int> map;
            for (const auto& entry : all_catalog_entries()) {
                const std::string nameStr(entry.name);
                const auto sep = nameStr.find('|');
                if (sep != std::string::npos) {
                    std::string weapon = normalize_skin_name(nameStr.substr(0, sep));
                    if (!weapon.empty() && entry.defIndex != 0 && map.find(weapon) == map.end()) {
                        map[weapon] = entry.defIndex;
                    }
                }
            }
            return map;
        }();

        int preferredDefIndex = 0;
        for (const auto& token : queryTokens) {
            const auto it = weaponNameToDefIndex.find(token);
            if (it != weaponNameToDefIndex.end()) {
                preferredDefIndex = it->second;
                break;
            }
        }

        std::vector<std::pair<int, const cs::ItemCatalogEntry*>> ranked;
        const auto& catalog = all_catalog_entries();
        const auto& normalizedNames = normalized_catalog_names();
        const auto& normalizedTokens = normalized_catalog_name_tokens();
        ranked.reserve(catalog.size());
        for (std::size_t catalogIndex = 0; catalogIndex < catalog.size(); ++catalogIndex) {
            const cs::ItemCatalogEntry& entry = catalog[catalogIndex];
            // Unconditional, ahead of the filter: no CatalogFilter value may
            // surface a key, including the default `Any` used by
            // add_inventory_item_by_name and preview_catalog_name.
            if (is_key_entry(entry)) {
                continue;
            }
            // A base weapon is not something anybody adds by name: the game
            // creates one when a sticker or a name tag goes on a stock gun,
            // and a search for "AK-47" means the skins, not a bare AK-47.
            if (cs::is_base_weapon_collection(entry.collection)) {
                continue;
            }
            if (filter == CatalogFilter::ContainersOnly && !is_container_entry(entry)) {
                continue;
            }
            if (filter == CatalogFilter::ExcludeContainers && is_container_entry(entry)) {
                continue;
            }

            // Normalised once per process, not once per entry per search.
            const std::string& normalizedName = normalizedNames[catalogIndex].name;
            int score = 0;
            if (normalizedName == normalizedQuery) {
                score += 10000;
            } else if (normalizedName.find(normalizedQuery) != std::string::npos) {
                score += 5000;
            }

            const std::vector<std::string>& nameTokens = normalizedTokens[catalogIndex];
            int exactMatches = 0;
            int partialMatches = 0;
            bool allTokensMatched = true;
            for (const std::string& token : queryTokens) {
                bool tokenFound = false;
                for (const std::string& nameToken : nameTokens) {
                    if (nameToken == token) {
                        exactMatches += 1;
                        tokenFound = true;
                        break;
                    }
                    if (nameToken.find(token) != std::string::npos) {
                        partialMatches += 1;
                        tokenFound = true;
                        break;
                    }
                }
                if (!tokenFound) {
                    allTokensMatched = false;
                    break;
                }
            }
            if (!allTokensMatched) {
                continue;
            }
            score += exactMatches * 10 + partialMatches;
            if (preferredDefIndex != 0 && entry.defIndex == preferredDefIndex) {
                score += 50;
            }
            if (score <= 0) {
                continue;
            }

            ranked.emplace_back(score, &entry);
        }

        std::sort(ranked.begin(), ranked.end(), [](const auto& left, const auto& right) {
            if (left.first != right.first) {
                return left.first > right.first;
            }
            return std::string_view(left.second->name) < std::string_view(right.second->name);
        });

        std::vector<const cs::ItemCatalogEntry*> matches;
        matches.reserve(std::min(maxResults, static_cast<int>(ranked.size())));
        for (const auto& rankedEntry : ranked) {
            matches.push_back(rankedEntry.second);
            if (static_cast<int>(matches.size()) >= maxResults) {
                break;
            }
        }
        return matches;
    }

    // Finds the best matching catalog entry for a query, restricted by filter.
    const cs::ItemCatalogEntry* find_catalog_entry_by_name(const std::string& query, CatalogFilter filter = CatalogFilter::Any) const
    {
        const std::vector<const cs::ItemCatalogEntry*> matches = catalog_matches_for_query(query, filter, 1);
        return matches.empty() ? nullptr : matches.front();
    }

    ActionResult add_inventory_item_by_name(const std::string& query)
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before modifying inventory."};
        }

        const cs::ItemCatalogEntry* entry = find_catalog_entry_by_name(query);
        if (!entry) {
            return {false, "No catalog entry matches that skin name. Try a different term."};
        }

        const float wear = random_float(0.01F, 0.95F);
        player->inventory.push_back(
            create_item(std::string(entry->name), entry->rarity, std::string(entry->collection), wear));
        persist_state();
        return {true, "Added skin to your inventory: " + std::string(entry->name) + "."};
    }

    // Returns the catalog display name that would be added for the given search
    // query, or std::nullopt when nothing matches. Used to preview the match in
    // the inventory search bar before the item is added. When containersOnly is
    // true only crate/capsule/container entries are considered; otherwise
    // containers are excluded so they only appear in the dedicated crate search.
    std::optional<std::string> preview_catalog_name(const std::string& query, bool containersOnly = false) const
    {
        const CatalogFilter filter = containersOnly ? CatalogFilter::ContainersOnly : CatalogFilter::ExcludeContainers;
        const cs::ItemCatalogEntry* entry = find_catalog_entry_by_name(query, filter);
        if (!entry) {
            return std::nullopt;
        }
        return std::string(entry->name);
    }

    // Adds a skin using an explicit pattern (paint seed) and float value chosen by
    // the user instead of randomising them. A paintSeed of 0 keeps the automatic
    // (item-id derived) seed, and hasFloat=false keeps a randomised wear value.
    // quantity copies are added (each with an independently randomised wear when
    // hasFloat is false).
    ActionResult add_inventory_item_by_name_with_details(const std::string& query, bool hasFloat, float floatValue, int paintSeed, int quantity = 1, bool statTrak = false)
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before modifying inventory."};
        }
        if (quantity < 1) {
            return {false, "Quantity must be at least 1."};
        }

        const cs::ItemCatalogEntry* entry = find_catalog_entry_by_name(query, CatalogFilter::ExcludeContainers);
        if (!entry) {
            return {false, "No catalog entry matches that skin name. Try a different term."};
        }

        for (int i = 0; i < quantity; ++i) {
            const float wear = hasFloat ? floatValue : random_float(0.01F, 0.95F);
            InventoryItem item =
                create_item(std::string(entry->name), entry->rarity, std::string(entry->collection), wear, paintSeed);
            if (statTrak) {
                item.statTrakCount = 0;  // fresh kill counter
            }
            player->inventory.push_back(std::move(item));
        }
        persist_state();
        const std::string suffix = quantity > 1 ? (" x" + std::to_string(quantity)) : "";
        return {true, std::string("Added skin to your inventory: ") + (statTrak ? "StatTrak\xE2\x84\xA2 " : "") + std::string(entry->name) + suffix + "."};
    }

    // Adds a crate/capsule/container by name. Containers have no float or pattern,
    // so quantity copies are added with default values.
    ActionResult add_container_by_name(const std::string& query, int quantity = 1)
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before modifying inventory."};
        }
        if (quantity < 1) {
            return {false, "Quantity must be at least 1."};
        }

        const cs::ItemCatalogEntry* entry = find_catalog_entry_by_name(query, /*filter=*/CatalogFilter::ContainersOnly);
        if (!entry) {
            return {false, "No crate, capsule or container matches that name. Try a different term."};
        }

        for (int i = 0; i < quantity; ++i) {
            player->inventory.push_back(
                create_item(std::string(entry->name), entry->rarity, std::string(entry->collection), 0.0F));
        }
        persist_state();
        const std::string suffix = quantity > 1 ? (" x" + std::to_string(quantity)) : "";
        return {true, "Added container to your inventory: " + std::string(entry->name) + suffix + "."};
    }

    /**
     * Adds items the player has ACQUIRED into their own inventory.
     *
     * The counterpart to spend_money, and it exists because the shop had no
     * such counterpart: a purchase took the money through ClientState, the
     * player's own path, and then tried to deliver the goods through
     * InventoryManager::spawn_items_for -- the ADMIN grant. In a player build
     * that is a stub which fails with "This launcher build has no admin
     * capabilities", so every player was refunded instead of served, and the
     * launcher told them their build was the problem.
     *
     * Buying something is not an act of administration. Nothing here is
     * gated on the build, because the build a caller happens to be running is
     * not an authorisation -- the same rule the shop's own read/mutator split
     * is already written to.
     *
     * The items arrive fully built (build_grant_items rolls the float, the
     * seed and the StatTrak counter per unit, so ten of a thing are ten
     * independent rows). What they do not arrive with is the local
     * bookkeeping every launcher-minted item needs, which is what this adds:
     * an id, an acquisition time, and the GC-derived fields. persist_state()
     * then carries them to the backend the ordinary way -- the same push that
     * has always carried the debit.
     */
    ActionResult add_acquired_items(std::vector<InventoryItem> items)
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before modifying inventory."};
        }
        if (items.empty()) {
            return {false, "Nothing to add."};
        }
        for (InventoryItem& item : items) {
            // Zero means "not minted yet". An item that already carries an id
            // -- one adopted from the backend, say -- keeps it.
            if (item.itemId == 0) {
                item.itemId = allocate_local_item_id();
            }
            if (item.acquiredAt == 0) {
                item.acquiredAt = now_epoch();
            }
            // A1: the same normalisation create_item applies, so a bought item
            // is born with the values the GC file will carry and does not
            // provoke a full adopt on the first game write of the session.
            normalize_gc_derived_fields(item);
            player->inventory.push_back(std::move(item));
        }
        persist_state();
        return {true, std::string()};
    }

    // Adds a Storage Unit (casket, def_index 1201). It lives in the "Tools"
    // collection which neither inventory search matches, so it has a dedicated
    // spawn button. Name it in-game to start using it.
    ActionResult add_storage_unit()
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before modifying inventory."};
        }

        InventoryItem item = create_item("Storage Unit", RarityTier::Consumer, "Tools", 0.0F);
        item.itemType = cs::InventoryItemType::Case;
        player->inventory.push_back(std::move(item));
        persist_state();
        return {true, "Added a Storage Unit. Name it in-game to start storing items."};
    }

    // Removes every item from the current player's inventory. persist_state()
    // rewrites both the launcher store and csgo_gc/inventory.txt, so this clears
    // the in-game inventory as well.
    // Flips the padlock on one item. Locked items are excluded from Clear
    // Inventory; everything else about them is unchanged.
    ActionResult set_item_locked(int itemId, bool locked)
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before modifying inventory."};
        }
        for (auto& item : player->inventory) {
            if (item.itemId != itemId) {
                continue;
            }
            if (item.locked == locked) {
                return {true, std::string()};
            }
            item.locked = locked;
            persist_state(/*rewriteGcInventory=*/false);  // the game never sees the padlock
            return {true, (locked ? "Locked " : "Unlocked ") + item.itemName + "."};
        }
        return {false, "That item is no longer in your inventory."};
    }

    /**
     * 18 Oct 2026: the padlock on many items at once (the Inventory page's
     * Lock / Unlock for a selection), with ONE persist -- set_item_locked
     * persists per item, which for a few thousand selected items was a few
     * thousand full writes. Ids that are not held are skipped.
     */
    ActionResult set_items_locked(const std::vector<int>& itemIds, bool locked)
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before modifying inventory."};
        }
        const std::unordered_set<int> wanted(itemIds.begin(), itemIds.end());
        int changed = 0;
        for (auto& item : player->inventory) {
            if (wanted.count(item.itemId) == 0 || item.locked == locked) {
                continue;
            }
            item.locked = locked;
            ++changed;
        }
        if (changed > 0) {
            persist_state(/*rewriteGcInventory=*/false);  // the game never sees the padlock
        }
        return {true, std::string(locked ? "Locked " : "Unlocked ") + std::to_string(changed) +
                          (changed == 1 ? " item." : " items.")};
    }

    // -- storage units from the launcher (9 Oct 2026) ------------------------
    //
    // The same move the in-game context menu makes, done to the launcher's
    // own copy: an item's casketId points at the unit's LOCAL id (0 = the
    // backpack), the persist that follows writes inventory.txt with the
    // casket key the game reads, and the push carries the membership to the
    // host (save_inventory's storage_units link). The in-game rules that
    // matter are kept: a unit cannot hold a unit, a key is not an item, an
    // equipped item stays out until it is unequipped, and a unit holds at
    // most kStorageUnitCapacity. Refused while the game is running -- the
    // game streams a unit's contents on its own, and a file rewritten under
    // it would race that.
    static constexpr int kStorageUnitCapacity = 1000;

    ActionResult store_items_in_unit(const std::vector<int>& itemIds, int unitId)
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before modifying inventory."};
        }
        if (isGameRunning_ && isGameRunning_()) {
            return {false, "Close the game first. While it is running the game owns your storage units."};
        }
        InventoryItem* unit = nullptr;
        for (auto& item : player->inventory) {
            if (item.itemId == unitId) {
                unit = &item;
                break;
            }
        }
        if (unit == nullptr || !is_storage_unit(*unit)) {
            return {false, "That item is not a storage unit."};
        }
        if (is_stored_in_unit(*unit)) {
            return {false, "That storage unit is inside another unit."};
        }
        int held = 0;
        for (const auto& item : player->inventory) {
            if (item.casketId == unitId) {
                ++held;
            }
        }
        const std::unordered_set<int> wanted(itemIds.begin(), itemIds.end());
        int moved = 0;
        std::string refusal;
        for (auto& item : player->inventory) {
            if (wanted.count(item.itemId) == 0 || item.casketId == unitId) {
                continue;
            }
            if (is_storage_unit(item)) {
                refusal = "a storage unit cannot go inside another unit";
                continue;
            }
            if (effective_item_type(item) == InventoryItemType::Key) {
                refusal = "keys cannot be stored";
                continue;
            }
            if (!item.equippedState.empty()) {
                refusal = item.itemName + " is equipped - unequip it first";
                continue;
            }
            if (held >= kStorageUnitCapacity) {
                refusal = "the unit is full (" + std::to_string(kStorageUnitCapacity) + " items)";
                break;
            }
            item.casketId = unitId;
            ++held;
            ++moved;
        }
        if (moved == 0) {
            return {false, refusal.empty() ? "Nothing to store." : "Nothing stored: " + refusal + "."};
        }
        persist_state();
        const std::string unitName = unit->nameTag.empty() ? std::string("Storage Unit") : unit->nameTag;
        std::string message = "Stored " + std::to_string(moved) + (moved == 1 ? " item" : " items") + " in " +
                              unitName + ".";
        if (!refusal.empty()) {
            message += " Left out: " + refusal + ".";
        }
        return {true, message};
    }

    /** `itemIds` empty = everything in the unit. */
    ActionResult retrieve_items_from_unit(int unitId, const std::vector<long long>& dbItemIds,
                                          const std::vector<int>& itemIds)
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before modifying inventory."};
        }
        if (isGameRunning_ && isGameRunning_()) {
            return {false, "Close the game first. While it is running the game owns your storage units."};
        }
        const InventoryItem* unit = nullptr;
        for (const auto& item : player->inventory) {
            if (item.itemId == unitId) {
                unit = &item;
                break;
            }
        }
        if (unit == nullptr || !is_storage_unit(*unit)) {
            return {false, "That item is not a storage unit."};
        }
        const bool all = dbItemIds.empty() && itemIds.empty();
        const std::unordered_set<long long> wantedDb(dbItemIds.begin(), dbItemIds.end());
        const std::unordered_set<int> wantedLocal(itemIds.begin(), itemIds.end());
        // The inventory limit (6 Dec 2026): items only come out while the
        // main inventory has room for them.
        const std::size_t held = game_item_count();
        std::size_t room = held < kGameItemLimit ? kGameItemLimit - held : 0;
        int moved = 0;
        bool full = false;
        for (auto& item : player->inventory) {
            if (item.casketId != unitId) {
                continue;
            }
            if (!all && wantedLocal.count(item.itemId) == 0 &&
                (item.dbItemId == 0 || wantedDb.count(item.dbItemId) == 0)) {
                continue;
            }
            if (room == 0) {
                full = true;
                break;
            }
            item.casketId = 0;
            --room;
            ++moved;
        }
        if (moved == 0) {
            if (full) {
                return {false, "Your inventory is full (" + game_item_count_text(kGameItemLimit) +
                                   " items). Make room before taking items out of a storage unit."};
            }
            return {false, all ? "That storage unit is empty." : "Those items are not in that unit."};
        }
        persist_state();
        const std::string unitName = unit->nameTag.empty() ? std::string("Storage Unit") : unit->nameTag;
        return {true, "Took " + std::to_string(moved) + (moved == 1 ? " item" : " items") + " out of " +
                          unitName + "." +
                          (full ? " The rest stayed in the unit: your inventory is full (" +
                                      game_item_count_text(kGameItemLimit) + " items)."
                                : std::string())};
    }

    ActionResult toggle_item_locked(int itemId)
    {
        const PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before modifying inventory."};
        }
        for (const auto& item : player->inventory) {
            if (item.itemId == itemId) {
                return set_item_locked(itemId, !item.locked);
            }
        }
        return {false, "That item is no longer in your inventory."};
    }

    /**
     * What a Clear would remove, without removing it. M19: removal is a
     * two-step -- the host deletes the rows first (InventoryManager::
     * delete_items), and only then does the launcher drop its copies
     * (remove_planned_items). A save cannot delete any more, so a local
     * removal the host never heard of would simply come back on the next
     * sync; asking first is what makes the delete stick.
     */
    ActionResult plan_inventory_clear(std::vector<int>& localIdsOut,
                                      std::vector<long long>& dbItemIdsOut) const
    {
        localIdsOut.clear();
        dbItemIdsOut.clear();
        const PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before modifying inventory."};
        }
        if (player->inventory.empty()) {
            return {false, "Your inventory is already empty."};
        }
        // Locked items survive a wipe - that is the whole point of the padlock.
        // Anything stored inside a locked storage unit stays with it, otherwise
        // locking the unit would still lose its contents.
        std::unordered_set<int> keptUnitIds;
        for (const auto& item : player->inventory) {
            if (item.locked && is_storage_unit(item)) {
                keptUnitIds.insert(item.itemId);
            }
        }
        // ...and a unit holding a locked item is kept whole, contents and all:
        // sparing the item but deleting its home left it loose in the backpack
        // afterwards, which read as Clear "pulling items out of" the unit.
        // The host applies the same rule from its own links (delete_items),
        // so the two agree about what survives.
        for (const auto& item : player->inventory) {
            if (item.locked && item.casketId > 0) {
                keptUnitIds.insert(static_cast<int>(item.casketId));
            }
        }
        for (const auto& item : player->inventory) {
            // M38: what is equipped is spared too. A player who asked for a
            // wipe did not ask to lose the loadout they built. Cases are
            // spared as well: an unopened drop is not clutter, and a case in
            // the backpack is money waiting for a key. Delete-selected still
            // takes a case somebody points at. The host applies the same
            // rule from item_definitions.item_type (delete_items).
            const bool survives = item.locked || !item.equippedState.empty()
                || effective_item_type(item) == InventoryItemType::Case
                || (item.casketId > 0 && keptUnitIds.count(static_cast<int>(item.casketId)) != 0)
                || (is_storage_unit(item) && keptUnitIds.count(item.itemId) != 0);
            if (survives) {
                continue;
            }
            localIdsOut.push_back(item.itemId);
            if (item.dbItemId > 0) {
                dbItemIdsOut.push_back(item.dbItemId);
            }
        }
        if (localIdsOut.empty()) {
            return {false, "Every item in your inventory is locked, equipped or a case - nothing to clear."};
        }
        return {true, std::string()};
    }

    /**
     * What "Clear items under <amount>" would remove: every LOOSE item whose
     * price is SETTLED and below `maxCents`, and nothing else.
     *
     * The asymmetry is the point. An item with no price -- a lookup still in
     * flight, or every source answered and none had one -- is never
     * deleted, however cheap it might turn out to be: a player who typed
     * "under $1" meant "the junk", and a knife nobody has priced yet is not
     * junk. `pricer` answers 2 with the settled cents, 1 while a lookup is
     * still in flight, 0 when no source has a price
     * (InventoryPriceCache::lookup: known && cents > 0 / pending / neither).
     * Locked and equipped items survive as they do in a full clear; storage
     * units and everything inside them are left alone entirely, because a
     * unit's own price says nothing about what it holds. Cases are spared
     * like in a full clear: an unopened drop is not clutter.
     *
     * `keptUnpricedOut` / `keptPendingOut` count what the rule spared, so
     * the page can say so before AND after.
     */
    ActionResult plan_inventory_clear_under(long long maxCents,
                                            const std::function<int(const InventoryItem&, long long&)>& pricer,
                                            std::vector<int>& localIdsOut,
                                            std::vector<long long>& dbItemIdsOut,
                                            long long& valueCentsOut,
                                            int& keptUnpricedOut,
                                            int& keptPendingOut) const
    {
        localIdsOut.clear();
        dbItemIdsOut.clear();
        valueCentsOut = 0;
        keptUnpricedOut = 0;
        keptPendingOut = 0;
        const PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before modifying inventory."};
        }
        if (maxCents <= 0) {
            return {false, "Enter an amount above zero."};
        }
        if (player->inventory.empty()) {
            return {false, "Your inventory is already empty."};
        }
        for (const auto& item : player->inventory) {
            if (item.locked || !item.equippedState.empty() || is_storage_unit(item) || item.casketId > 0
                || effective_item_type(item) == InventoryItemType::Case) {
                continue;
            }
            long long cents = 0;
            const int verdict = pricer(item, cents);
            if (verdict != 2) {
                if (verdict == 1) {
                    ++keptPendingOut;
                } else {
                    ++keptUnpricedOut;
                }
                continue;
            }
            if (cents >= maxCents) {
                continue;
            }
            localIdsOut.push_back(item.itemId);
            if (item.dbItemId > 0) {
                dbItemIdsOut.push_back(item.dbItemId);
            }
            valueCentsOut += cents;
        }
        return {true, std::string()};
    }

    /**
     * What a FILTERED clear would remove (9 Oct 2026): every loose item the
     * caller's `matcher` accepts. The matcher answers 0 (does not match), 1
     * (would match but its price is still being looked up), 2 (would match
     * but no source has a price, and the filter wants one) or 3 (match),
     * filling `centsOut` for a match. Locked and equipped items, storage
     * units and everything inside them are never offered to the matcher:
     * those are the floor every clear stands on.
     */
    ActionResult plan_inventory_clear_by(const std::function<int(const InventoryItem&, long long&)>& matcher,
                                         std::vector<int>& localIdsOut,
                                         std::vector<long long>& dbItemIdsOut,
                                         long long& valueCentsOut,
                                         int& keptLockedOut,
                                         int& keptEquippedOut,
                                         int& keptUnpricedOut,
                                         int& keptPendingOut) const
    {
        localIdsOut.clear();
        dbItemIdsOut.clear();
        valueCentsOut = 0;
        keptLockedOut = 0;
        keptEquippedOut = 0;
        keptUnpricedOut = 0;
        keptPendingOut = 0;
        const PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before modifying inventory."};
        }
        if (player->inventory.empty()) {
            return {false, "Your inventory is already empty."};
        }
        for (const auto& item : player->inventory) {
            if (is_storage_unit(item) || item.casketId > 0) {
                continue;
            }
            if (item.locked) {
                ++keptLockedOut;
                continue;
            }
            if (!item.equippedState.empty()) {
                ++keptEquippedOut;
                continue;
            }
            long long cents = 0;
            const int verdict = matcher(item, cents);
            if (verdict == 1) {
                ++keptPendingOut;
                continue;
            }
            if (verdict == 2) {
                ++keptUnpricedOut;
                continue;
            }
            if (verdict != 3) {
                continue;
            }
            localIdsOut.push_back(item.itemId);
            if (item.dbItemId > 0) {
                dbItemIdsOut.push_back(item.dbItemId);
            }
            valueCentsOut += cents;
        }
        return {true, std::string()};
    }

    ActionResult clear_inventory()
    {
        std::vector<int> localIds;
        std::vector<long long> dbItemIds;
        const ActionResult plan = plan_inventory_clear(localIds, dbItemIds);
        if (!plan.success) {
            return plan;
        }
        return remove_planned_items(localIds, "Cleared");
    }

    /**
     * The host consumed these rows in a mint (the crate an unbox opened, a
     * contract's inputs, a gift package). Their launcher copies go now,
     * tombstoned by file key so the game's next write -- which may still
     * list them for a second -- is not re-imported. No persist here: the
     * mint forwarder's deferred persist follows. M19: this is what tells the
     * sync a consumed item is gone; absence from the game's file no longer
     * does.
     */
    int remove_host_consumed(const std::vector<long long>& dbItemIds)
    {
        PlayerProfile* player = current_player();
        if (!player || dbItemIds.empty()) {
            return 0;
        }
        const std::unordered_set<long long> gone(dbItemIds.begin(), dbItemIds.end());
        // 14 Nov 2026: remembered even when this copy does not hold the row
        // yet, so a backend load answered before the host consumed it cannot
        // put it back (apply_db_inventory drops it for kRecentConsumeGraceSeconds).
        const auto consumedAt = std::chrono::steady_clock::now();
        for (long long id : dbItemIds) {
            if (id != 0) {
                recentlyConsumedAt_[id] = consumedAt;
            }
        }
        int removed = 0;
        for (const InventoryItem& item : player->inventory) {
            if (item.dbItemId != 0 && gone.count(item.dbItemId) != 0) {
                gcRemovedTombstones_.insert(gc_file_key(item));
                absentFromGameFile_.erase(item.dbItemId);
                // A consumed row is no longer "minted moments ago": without
                // this, a stale load that put it back was then carried over by
                // the recent-adopt exemption, and the row stayed on screen
                // until some other change made the launcher load again (the
                // insta filter's sold skins, 14 Nov 2026).
                if (!item.clientUid.empty()) {
                    recentlyAdoptedAt_.erase(item.clientUid);
                    mintedAwaitingGcBind_.erase(item.clientUid);
                }
                ++removed;
            }
        }
        if (removed == 0) {
            return 0;
        }
        player->inventory.erase(
            std::remove_if(player->inventory.begin(), player->inventory.end(),
                [&gone](const InventoryItem& item) {
                    return item.dbItemId != 0 && gone.count(item.dbItemId) != 0;
                }),
            player->inventory.end());
        return removed;
    }

    /**
     * STICKER STUDIO (21 Oct 2026): the host made the craft
     * (InventoryManager::craft_stickers) and this is the launcher's copy
     * catching up. The gun's sticker layout becomes what the host now holds
     * -- kits, wears and placements for every slot, as the host answered,
     * never as the studio asked -- the sticker items the host used up go the
     * way a mint's consume takes them (remove_host_consumed), and the state
     * file and the game's inventory.txt are rewritten so the next game start
     * loads the craft. The bridge only calls this with the game closed: the
     * GC does not adopt a launcher change to an item it already knows
     * mid-session (csgo_gc RefreshFromFile), so a craft made under a running
     * game would show up one restart late and look lost until then.
     */
    ActionResult apply_craft(int localWeaponId,
                             const std::vector<int>& stickerKits,
                             const std::vector<float>& stickerWears,
                             const std::vector<StickerPlacement>& stickerPlacements,
                             const std::vector<long long>& consumedDbItemIds)
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before modifying inventory."};
        }
        InventoryItem* weapon = nullptr;
        for (InventoryItem& item : player->inventory) {
            if (item.itemId == localWeaponId) {
                weapon = &item;
                break;
            }
        }
        if (!weapon) {
            return {false, "That weapon is no longer in your inventory."};
        }
        // The layout, trimmed to its last sticker so the vectors stay the
        // shape every other writer produces (slots beyond the last kit are
        // "nothing there" whether present or absent).
        std::size_t slots = std::min(stickerKits.size(), static_cast<std::size_t>(cs::kGcStickerSlots));
        while (slots > 0 && stickerKits[slots - 1] == 0) {
            --slots;
        }
        weapon->stickerKits.assign(stickerKits.begin(), stickerKits.begin() + static_cast<std::ptrdiff_t>(slots));
        weapon->stickerWears.assign(slots, 0.0F);
        weapon->stickerPlacements.assign(slots, StickerPlacement{});
        for (std::size_t slot = 0; slot < slots; ++slot) {
            if (slot < stickerWears.size()) {
                weapon->stickerWears[slot] = stickerWears[slot];
            }
            if (slot < stickerPlacements.size() && weapon->stickerKits[slot] != 0) {
                weapon->stickerPlacements[slot] = stickerPlacements[slot];
            }
        }
        weapon->stickerPlacementsKnown = true;
        remove_host_consumed(consumedDbItemIds);
        persist_state();
        return {true, std::string()};
    }

    /**
     * Charms and sticker slabs on guns (6 Dec 2026, weapon_charms.hpp): the
     * host's list, by the gun's database id. Written into the GC file as
     * attributes 299, 321 and 322 for each gun that has one. Rewrites the
     * files only when something changed.
     */
    ActionResult set_weapon_charms(const std::vector<WeaponCharm>& charms)
    {
        std::unordered_map<long long, WeaponCharm> next;
        for (const WeaponCharm& charm : charms) {
            if (charm.itemId > 0 && weapon_charm_known(charm.charmId)) {
                next[charm.itemId] = charm;
            }
        }
        bool same = next.size() == weaponCharms_.size();
        for (const auto& entry : next) {
            if (!same) {
                break;
            }
            const auto had = weaponCharms_.find(entry.first);
            same = had != weaponCharms_.end() && had->second.charmId == entry.second.charmId
                && had->second.stickerKit == entry.second.stickerKit && had->second.placement == entry.second.placement;
        }
        if (same) {
            return {true, std::string()};
        }
        weaponCharms_.swap(next);
        persist_state();
        return {true, std::string()};
    }

    /** One gun's charm as the host answered it (charmId 0 = none now), and the sticker a slab used up. */
    ActionResult adopt_weapon_charm(const WeaponCharm& charm, long long consumedDbItemId)
    {
        if (charm.itemId > 0) {
            if (charm.charmId == 0) {
                weaponCharms_.erase(charm.itemId);
            } else {
                weaponCharms_[charm.itemId] = charm;
            }
        }
        if (consumedDbItemId > 0) {
            remove_host_consumed(std::vector<long long>{consumedDbItemId});
        }
        persist_state();
        return {true, std::string()};
    }

    const std::unordered_map<long long, WeaponCharm>& weapon_charms() const { return weaponCharms_; }

    /**
     * Drops the given local items from the launcher (tombstoning their file
     * keys so the running game's re-listing is not re-imported) and persists.
     * The host has already deleted their rows -- see plan_* above.
     */
    ActionResult remove_planned_items(const std::vector<int>& localIds, const char* verb)
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before modifying inventory."};
        }
        const std::unordered_set<int> toRemove(localIds.begin(), localIds.end());
        // 4.3: tombstone every wiped key BEFORE anything is moved out of the
        // vector, or a wipe performed while the game was running is undone by
        // the game's next write -- it re-lists everything it still holds (its
        // refresh adopts additions only) and the import mints the lot back as
        // brand-new acquisitions.
        for (const InventoryItem& item : player->inventory) {
            if (toRemove.count(item.itemId) != 0) {
                gcRemovedTombstones_.insert(gc_file_key(item));
            }
        }
        const std::size_t before = player->inventory.size();
        player->inventory.erase(
            std::remove_if(player->inventory.begin(), player->inventory.end(),
                [&toRemove](const InventoryItem& item) { return toRemove.count(item.itemId) != 0; }),
            player->inventory.end());
        const std::size_t removed = before - player->inventory.size();
        if (removed == 0) {
            return {false, "The selected items no longer exist."};
        }
        for (const InventoryItem& item : player->inventory) {
            gcRemovedTombstones_.erase(gc_file_key(item));
        }
        persist_state();
        const std::string keptNote = std::string(verb) == "Cleared" && !player->inventory.empty()
            ? " " + std::to_string(player->inventory.size()) + " locked item(s) kept."
            : std::string();
        return {true, std::string(verb) + " " + std::to_string(removed) +
                      " item(s) from your launcher and in-game inventory." + keptNote};
    }

    // Removes specific items (by local itemId) from the current player's
    // inventory. Deleting a storage unit also deletes the items stored inside
    // it so no orphaned casket references survive. persist_state() rewrites
    // both the launcher store and csgo_gc/inventory.txt.
    ActionResult remove_inventory_items(const std::unordered_set<int>& itemIds)
    {
        std::vector<int> localIds;
        std::vector<long long> dbItemIds;
        const ActionResult plan = plan_item_removal(itemIds, localIds, dbItemIds);
        if (!plan.success) {
            return plan;
        }
        return remove_planned_items(localIds, "Deleted");
    }

    /** What a Delete of `itemIds` would remove (see plan_inventory_clear). */
    ActionResult plan_item_removal(const std::unordered_set<int>& itemIds,
                                   std::vector<int>& localIdsOut,
                                   std::vector<long long>& dbItemIdsOut) const
    {
        localIdsOut.clear();
        dbItemIdsOut.clear();
        const PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before modifying inventory."};
        }
        if (itemIds.empty()) {
            return {false, "No items are selected."};
        }

        // A locked storage unit protects everything inside it. The padlock is
        // the player saying "not this" about the unit, and a unit whose contents
        // can still be deleted one by one -- or destroyed wholesale by deleting
        // the unit -- is not protecting anything. Refused rather than silently
        // skipped: a delete that quietly does less than it was asked to is how
        // someone finds out afterwards.
        {
            std::unordered_set<int> lockedUnitIds;
            for (const auto& item : player->inventory) {
                if (item.locked && is_storage_unit(item)) {
                    lockedUnitIds.insert(item.itemId);
                }
            }
            if (!lockedUnitIds.empty()) {
                for (const auto& item : player->inventory) {
                    const bool selected = itemIds.count(item.itemId) != 0;
                    if (!selected) {
                        continue;
                    }
                    if (lockedUnitIds.count(item.itemId) != 0) {
                        return {false, "That storage unit is locked. Unlock it before deleting it."};
                    }
                    if (item.casketId > 0 &&
                        lockedUnitIds.count(static_cast<int>(item.casketId)) != 0) {
                        return {false, "That item is inside a locked storage unit. "
                                       "Unlock the unit first."};
                    }
                }
            }
        }

        // M38: an equipped item is not deletable until it is unequipped.
        // Refused by name rather than skipped, same as the locked unit above.
        for (const auto& item : player->inventory) {
            if (itemIds.count(item.itemId) != 0 && !item.equippedState.empty()) {
                return {false, item.itemName + " is equipped. Unequip it before deleting it."};
            }
        }

        std::unordered_set<int> toRemove = itemIds;
        for (const auto& item : player->inventory) {
            if (item.casketId != 0 && toRemove.count(static_cast<int>(item.casketId)) != 0) {
                toRemove.insert(item.itemId);
            }
        }
        for (const auto& item : player->inventory) {
            if (toRemove.count(item.itemId) == 0) {
                continue;
            }
            localIdsOut.push_back(item.itemId);
            if (item.dbItemId > 0) {
                dbItemIdsOut.push_back(item.dbItemId);
            }
        }
        if (localIdsOut.empty()) {
            return {false, "The selected items no longer exist."};
        }
        return {true, std::string()};
    }

    /**
     * M38 (2026-09-11): equip an item from the launcher. `forT`/`forCT` pick
     * the teams; `unequip` clears every equip on the item instead. The
     * (team, slot) the item takes is vacated on every other item first, the
     * way the game does it, so a slot never holds two. persist_state()
     * rewrites inventory.txt with the new equipped_state, which is what the
     * game reads on its next start; while the game is running it owns the
     * loadout (its own file writes would undo this), so the change is refused
     * then rather than applied and lost.
     */
    ActionResult set_item_equipped(int itemId, bool forT, bool forCT, bool unequip)
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before changing your loadout."};
        }
        if (isGameRunning_ && isGameRunning_()) {
            return {false, "Close the game first. While it is running the game owns your loadout, "
                           "and a change made here would be overwritten."};
        }
        InventoryItem* target = nullptr;
        for (auto& item : player->inventory) {
            if (item.itemId == itemId) {
                target = &item;
                break;
            }
        }
        if (target == nullptr) {
            return {false, "That item no longer exists."};
        }
        if (target->casketId > 0) {
            return {false, "Take it out of the storage unit first."};
        }
        cs::LoadoutSlotInfo slot;
        if (!cs::loadout_slot_for_item(*target, slot)) {
            return {false, "Only weapons, knives and gloves can be equipped from the launcher."};
        }
        bool changed = false;
        if (unequip) {
            changed = !target->equippedState.empty();
            target->equippedState.clear();
        } else {
            std::vector<int> teams;
            if (forT) {
                if (!slot.terrorist) {
                    return {false, target->itemName + " is a Counter-Terrorist weapon."};
                }
                teams.push_back(cs::kLoadoutTeamT);
            }
            if (forCT) {
                if (!slot.counterTerrorist) {
                    return {false, target->itemName + " is a Terrorist weapon."};
                }
                teams.push_back(cs::kLoadoutTeamCT);
            }
            if (teams.empty()) {
                return {false, "Pick a team to equip it for."};
            }
            for (const int team : teams) {
                for (auto& other : player->inventory) {
                    if (other.itemId == itemId) {
                        continue;
                    }
                    auto& equips = other.equippedState;
                    const std::size_t before = equips.size();
                    equips.erase(std::remove_if(equips.begin(), equips.end(),
                                                [&](const cs::EquippedSlot& e) {
                                                    return e.classId == team && e.slotId == slot.slotId;
                                                }),
                                 equips.end());
                    changed = changed || equips.size() != before;
                }
                if (!cs::is_equipped_for_team(*target, team)) {
                    cs::EquippedSlot equip;
                    equip.classId = team;
                    equip.slotId = slot.slotId;
                    target->equippedState.push_back(equip);
                    changed = true;
                }
            }
        }
        if (!changed) {
            return {true, unequip ? "It was not equipped." : "Already equipped."};
        }
        persist_state();
        return {true, unequip ? "Unequipped. The game picks this up when it next starts."
                              : "Equipped. The game picks this up when it next starts."};
    }

    // ---- three loadouts to switch between (30 Nov 2026) -------------------
    //
    // See loadout_sets.hpp for how they are kept. The launcher's part is
    // three small steps, called by the "loadout/switch" bridge command:
    //   1. loadout_change_refusal(): the same two rules as an equip.
    //   2. loadout_snapshot(): what is on now, to be kept under the loadout
    //      being left.
    //   3. apply_loadout_snapshot(): put the other loadout on.

    /** Why the loadout cannot be changed right now, or success. */
    ActionResult loadout_change_refusal() const
    {
        if (current_player() == nullptr) {
            return {false, "Sign in before changing your loadout."};
        }
        if (isGameRunning_ && isGameRunning_()) {
            return {false, "Close the game first. While it is running the game owns your loadout, "
                           "and a change made here would be overwritten."};
        }
        return {true, ""};
    }

    /**
     * Everything that is equipped now, by host item id, plus the stock weapon
     * choices. An item the host has not stored yet (no host id) cannot be
     * named, so it is left out; that only lasts the moment between an item
     * being made and its first save.
     */
    cs::LoadoutSnapshot loadout_snapshot() const
    {
        cs::LoadoutSnapshot snapshot;
        const PlayerProfile* player = current_player();
        if (player == nullptr) {
            return snapshot;
        }
        for (const auto& item : player->inventory) {
            if (item.dbItemId <= 0) {
                continue;
            }
            for (const auto& equipped : item.equippedState) {
                cs::LoadoutSetEquip equip;
                equip.classId = equipped.classId;
                equip.slotId = equipped.slotId;
                equip.dbItemId = static_cast<unsigned long long>(item.dbItemId);
                snapshot.equips.push_back(equip);
            }
        }
        snapshot.defaults = player->defaultEquips;
        return snapshot;
    }

    /**
     * Takes everything off and puts `snapshot` on. An item it names that is
     * no longer in the inventory (sold, traded), or is inside a storage unit,
     * is skipped and counted in `skippedOut`; that slot is then the stock
     * weapon. A side and slot only ever gets one item. persist_state()
     * rewrites inventory.txt, the same as an equip from the Loadout page.
     *
     * No "is the game running" check here on purpose: the caller asks
     * loadout_change_refusal() before it tells the host about the switch, and
     * once the host has switched the launcher must follow.
     */
    ActionResult apply_loadout_snapshot(const cs::LoadoutSnapshot& snapshot, int& appliedOut, int& skippedOut)
    {
        appliedOut = 0;
        skippedOut = 0;
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before changing your loadout."};
        }
        std::unordered_map<unsigned long long, InventoryItem*> byHostId;
        for (auto& item : player->inventory) {
            item.equippedState.clear();
            if (item.dbItemId > 0) {
                byHostId[static_cast<unsigned long long>(item.dbItemId)] = &item;
            }
        }
        std::set<std::pair<int, int>> taken;
        std::set<unsigned long long> skippedIds;
        std::set<unsigned long long> appliedIds;
        for (const auto& equip : snapshot.equips) {
            const auto found = byHostId.find(equip.dbItemId);
            if (found == byHostId.end() || found->second->casketId > 0) {
                skippedIds.insert(equip.dbItemId);
                continue;
            }
            if (!taken.insert({equip.classId, equip.slotId}).second) {
                continue;
            }
            cs::EquippedSlot slot;
            slot.classId = equip.classId;
            slot.slotId = equip.slotId;
            found->second->equippedState.push_back(slot);
            appliedIds.insert(equip.dbItemId);
        }
        player->defaultEquips = snapshot.defaults;
        appliedOut = static_cast<int>(appliedIds.size());
        skippedOut = static_cast<int>(skippedIds.size());
        persist_state();
        return {true, ""};
    }

    ActionResult buy_premium()
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before making purchases."};
        }
        if (player->premiumTier) {
            return {false, "Premium is already active on this account."};
        }
        if (!spend_money(*player, 1000)) {
            return {false, "You cannot afford premium."};
        }
        player->premiumTier = true;
        persist_state();
        return {true, "Premium activated."};
    }

    /**
     * Renames the signed-in local profile to what the community host calls
     * this player. No cost, no uniqueness rule of its own: the host has
     * already decided the name (see InventoryManager::set_own_display_name),
     * and this is the local shell adopting it. A blank name, or one the local
     * table already holds for somebody else, leaves the profile as it is.
     */
    void set_current_username(const std::string& name)
    {
        PlayerProfile* player = current_player();
        if (!player || name.empty() || player->username == name) {
            return;
        }
        const auto taken = playerIdByUsername_.find(lower_copy(name));
        if (taken != playerIdByUsername_.end() && taken->second != player->playerId) {
            return;
        }
        playerIdByUsername_.erase(lower_copy(player->username));
        player->username = name;
        playerIdByUsername_[lower_copy(name)] = player->playerId;
        publish_identity();
        persist_state();
    }

    ActionResult buy_username_change(const std::string& newName)
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before making purchases."};
        }
        if (newName.empty()) {
            return {false, "Enter a new username before submitting the change."};
        }
        if (playerIdByUsername_.count(lower_copy(newName)) > 0) {
            return {false, "That username is already taken."};
        }
        if (!spend_money(*player, 300)) {
            return {false, "You cannot afford a username change."};
        }

        playerIdByUsername_.erase(lower_copy(player->username));
        player->username = newName;
        playerIdByUsername_[lower_copy(newName)] = player->playerId;
        publish_identity();
        persist_state();
        return {true, "Username updated."};
    }

    ActionResult rent_server(int days, int cost)
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before renting servers."};
        }
        if (!spend_money(*player, cost)) {
            return {false, "You cannot afford that rental."};
        }
        persist_state();
        return {true, "Private server rental confirmed for " + std::to_string(days) + " day(s)."};
    }

    ActionResult donate_to_devs()
    {
        PlayerProfile* player = current_player();
        if (!player) {
            return {false, "Sign in before making purchases."};
        }
        if (!spend_money(*player, 500)) {
            return {false, "You cannot afford that donation."};
        }
        player->supporterBadge = true;
        persist_state();
        return {true, "Developer donation sent. Supporter badge unlocked."};
    }

    const std::optional<Lobby>& active_lobby() const
    {
        return activeLobby_;
    }

    void set_active_lobby(Lobby lobby)
    {
        activeLobby_ = std::move(lobby);
    }

    void clear_active_lobby()
    {
        activeLobby_.reset();
    }

    bool is_active_lobby_leader() const
    {
        return activeLobby_.has_value() && activePlayerId_.has_value() && activeLobby_->leaderId == *activePlayerId_;
    }

    const PlayerProfile* find_player_by_id(int playerId) const
    {
        for (const auto& player : players_) {
            if (player.playerId == playerId) {
                return &player;
            }
        }
        return nullptr;
    }

    FriendPresence presence_for(int playerId) const
    {
        const auto search = presenceByPlayerId_.find(playerId);
        if (search != presenceByPlayerId_.end()) {
            return search->second;
        }
        return FriendPresence::Offline;
    }

    void set_game_sync_path(std::filesystem::path path)
    {
        gameSyncPath_ = std::move(path);
    }

    // Binds the path and deliberately does NOT stamp the baseline yet.
    //
    // The old shape wrote the baseline here, unconditionally, on every bind
    // (startup, sign-in, settings change). That is what destroyed a session
    // unboxed with the launcher closed: the write landed before any import
    // could run, AND it stamped lastGcInventoryMtime_, which made the
    // first-observation adopt (C9/C12) unreachable in this host. The evidence
    // was burned before anything read it.
    //
    // Both halves are deferred to activate_gc_inventory_binding(), which the
    // front end calls once a player is signed in and the authoritative backend
    // inventory has been adopted. Until then every GC rewrite is suppressed,
    // so the game's file survives long enough to be imported.
    /**
     * The folder inventory.txt is written into, or empty when no game folder
     * is bound. The mint bridge's pairing file lives beside it, and beside it
     * for a reason: same folder, same trust level, same lifetime.
     */
    std::filesystem::path gc_folder() const
    {
        return gcInventoryPath_.empty() ? std::filesystem::path{} : gcInventoryPath_.parent_path();
    }

    void set_gc_inventory_path(std::filesystem::path path)
    {
        if (!gcInventoryPath_.empty() && gcInventoryPath_ == path) {
            return;  // same file, same binding: re-arming would re-import it
        }
        gcInventoryPath_ = std::move(path);
        gcInventoryBaselineWritten_ = false;
        gcBaselineDeferred_ = true;
        // A different file is a file we have observed nothing about, so the
        // first-observation rule must be allowed to run against it again.
        lastGcInventoryMtimeValid_ = false;
        gcEqualityCheckedValid_ = false;
        gcParseFailures_ = 0;
        // A2: a different file is a file we have committed nothing to, so
        // nothing may be elided against it.
        lastWrittenGcBody_.clear();
        lastWrittenGcBodyValid_ = false;
    }

    // True while a bind is still waiting for activate_gc_inventory_binding().
    bool gc_binding_deferred() const
    {
        return !gcInventoryPath_.empty() && gcBaselineDeferred_;
    }

    // Completes a deferred bind: ONE import attempt against the file as the
    // game left it, and then — only if that import did not already rewrite the
    // file — the launcher's baseline.
    //
    // Import-then-baseline is the whole point of the deferral. Every gate the
    // one-second tick uses still applies: an unstamped, launcher-stamped or
    // stale file is refused and overwritten exactly as before, which is the
    // anti-tamper property (a hand edit made with the game closed must die).
    //
    // Returns true when the import changed the inventory.
    bool activate_gc_inventory_binding()
    {
        if (gcInventoryPath_.empty() || !gcBaselineDeferred_) {
            return false;
        }
        // Cleared BEFORE the import: a successful sync_inventory_from_gc ends
        // in persist_state(), whose GC rewrite is what stamps the baseline on
        // that path, and that write must not be suppressed.
        gcBaselineDeferred_ = false;
        const bool imported = sync_inventory_from_gc(/*bindTimeImport=*/true);
        if (imported) {
            return true;  // the import's persist_state() wrote the file and the known-set
        }
        rewrite_gc_inventory_baseline();
        // The baseline IS what the game will read, so the game is about to know
        // exactly these ids. Without this the known-set stayed empty until the
        // next persist, and until then the import's late-window rule refused
        // every game-authored write as "containing unknown entries" -- which is
        // the one window where a session played with the launcher closed has
        // its unboxes waiting to be read.
        if (gcInventoryBaselineWritten_ && (!isGameRunning_ || !isGameRunning_())) {
            gcKnownItemIds_ = lastWrittenGcItemIds_;
            gcKnownValid_ = true;
            persist_state(/*rewriteGcInventory=*/false);
        }
        return false;
    }

    // csgo_gc/inventory.txt is OWNED by the launcher: it is a cache regenerated
    // from the launcher's own state, not an input. It used to be trusted on
    // startup, which meant anything typed into that file became a real item in
    // the database on the next sync. Wiping and rewriting it whenever the path
    // is (re)bound removes that path entirely, and the import tick stays
    // disarmed until a rewrite has actually landed.
    void rewrite_gc_inventory_baseline()
    {
        if (gcInventoryPath_.empty() || gcBaselineDeferred_) {
            return;
        }
        // B2: no separate pre-truncate any more — the writer commits atomically
        // via tmp+rename and stamps an empty "items" document itself when there
        // is no player, so a crash can never leave an empty or hand-edited
        // inventory.txt behind while still guaranteeing the baseline overwrite.
        write_gc_inventory(gcInventoryPath_);
    }

    // Called after every successful inventory.txt write; used to trigger
    // a live hot-reload in the running CS:GO process via coordinator reconnect.
    void set_on_inventory_written(std::function<void()> callback)
    {
        onInventoryWritten_ = std::move(callback);
    }

    void set_game_running_provider(std::function<bool()> provider)
    {
        isGameRunning_ = std::move(provider);
    }

    // Where write_gc_inventory gets the host's inventory voucher from: the
    // base64 the host's last load/save answer carried (InventoryManager keeps
    // it). See the cs_voucher block in write_gc_inventory.
    void set_gc_voucher_provider(std::function<std::string()> provider)
    {
        gcVoucherProvider_ = std::move(provider);
    }

    // Where write_gc_inventory gets the Season Pass's "cs_operation" block
    // from (6 Nov 2026, season_pass_link.hpp): the whole block as text, or
    // "" for none, which the game reads as "the operation is off". The web
    // host keeps it from the host's last pass_state answer.
    void set_gc_operation_provider(std::function<std::string()> provider)
    {
        gcOperationProvider_ = std::move(provider);
    }

    // Rewrites inventory.txt from the current state without changing any of
    // it. For when only the voucher changed: the host answered a save with a
    // new one and the game needs it on disk to re-publish its cache under it.
    void refresh_gc_inventory_file()
    {
        if (gcInventoryPath_.empty()) {
            return;
        }
        write_gc_inventory(gcInventoryPath_);
    }

    // Records that the game's GC (re)reads the CURRENT inventory.txt as-is —
    // called right before the game is launched. Rewrites the file first so
    // the acknowledged set is exactly what the game will read.
    void mark_gc_inventory_acknowledged()
    {
        if (gcInventoryPath_.empty()) {
            return;
        }
        // A launch is the last moment a deferred bind can still be honoured:
        // after this the game owns the file. Import first (a session unboxed
        // with the launcher closed is still sitting in it), then stamp.
        activate_gc_inventory_binding();
        // B5: only acknowledge what verifiably reached the disk.
        if (!write_gc_inventory(gcInventoryPath_)) {
            debug_log("mark_gc_inventory_acknowledged: write failed, known-set NOT advanced");
            return;
        }
        gcKnownItemIds_ = lastWrittenGcItemIds_;
        gcKnownValid_ = true;
        persist_state(/*rewriteGcInventory=*/false);  // store the fresh GCKNOWN row
    }

    // Reads csgo_gc/inventory.txt back into the launcher's inventory. csgc.dll
    // rewrites that file when the player performs actions in-game (trade-up
    // contracts, case unlocks, ...). Without this, those changes never reach the
    // launcher: the skins consumed by a trade-up stay in the launcher inventory and
    // the resulting skin never appears. Returns true if the inventory changed.
    //
    // The file is a launcher-owned cache, NOT a trusted input. Two conditions
    // gate every import: the launcher must have stamped its own baseline over
    // the file this session, and the game must currently own it (plus a short
    // grace window for the GC's shutdown write). An edit made with the game
    // closed is therefore never adopted — it is overwritten instead.
    // `bindTimeImport` is the one-shot import activate_gc_inventory_binding()
    // runs when the path is bound, BEFORE the launcher stamps its baseline
    // over the file. It is the only caller allowed to run without a baseline:
    // reading the file the game left behind is precisely the point, and the
    // baseline write would destroy it. Every other gate below still applies.
    bool sync_inventory_from_gc(bool bindTimeImport = false)
    {
        // B8: every refusal is logged once per state change — a wrong
        // game-running predicate used to silently swallow in-game unboxes.
        const auto log_refusal_once = [this](int state, const char* reason) {
            if (gcImportRefusalLogged_ != state) {
                gcImportRefusalLogged_ = state;
                debug_log(std::string("GC sync: imports disabled (") + reason + ")");
            }
        };

        if (gcInventoryPath_.empty() || (!gcInventoryBaselineWritten_ && !bindTimeImport)) {
            if (!gcInventoryPath_.empty()) {
                log_refusal_once(1, "baseline not written yet");
            }
            return false;
        }

        // refresh_controller_runtime(true) runs earlier in the same one-second
        // tick, so on the tick the game exits the process handle is already gone
        // while csgo_gc's final write — the one carrying everything unboxed in
        // that session — has only just landed. Keep importing for a while after
        // the game disappears so that write is not dropped.
        bool lateWindow = false;
        if (isGameRunning_ && isGameRunning_()) {
            gcPostGameImportTicks_ = 10;
        } else if (gcPostGameImportTicks_ > 0) {
            --gcPostGameImportTicks_;
        } else {
            // B8: not an unconditional refusal any more — a game-authored write
            // can land after the grace window (slow exit flush). Defer the
            // decision: it is accepted below only if every entry is already
            // known to the game (subset of GCKNOWN ∪ ack), a shape that cannot
            // invent items and therefore cannot be exploited by hand-editing.
            lateWindow = true;
        }

        std::error_code ec;
        if (!std::filesystem::exists(gcInventoryPath_, ec) || ec) {
            return false;
        }
        const std::filesystem::file_time_type gcMtime =
            std::filesystem::last_write_time(gcInventoryPath_, ec);
        if (ec) {
            return false;
        }

        bool firstObservationStale = false;
        if (lastGcInventoryMtimeValid_) {
            if (gcMtime < lastGcInventoryMtime_) {
                return false; // older than our own last write
            }
            if (gcMtime == lastGcInventoryMtime_) {
                // 4.5: EQUAL is not "unchanged". Both processes write this file
                // within the same tick during a hot reload, and filesystem
                // timestamps are coarse, so a game write can carry our own
                // timestamp — while the C9 nonce that would recognise a real
                // self-write only becomes readable after the parse. Resolve the
                // collision by parsing exactly once per timestamp: a self-write
                // is recognised below and the file then stays quiet; a game
                // write that collided is imported instead of being lost.
                if (gcEqualityCheckedValid_ && gcEqualityCheckedMtime_ == gcMtime) {
                    return false;
                }
                gcEqualityCheckedMtime_ = gcMtime;
                gcEqualityCheckedValid_ = true;
            }
        } else {
            // First observation this session: only adopt the game's file if it is
            // newer than our persisted state (i.e. the game changed it while the
            // launcher was closed). Otherwise take it as the baseline without syncing.
            // C9: mtime is only a hint now — a "gc" writer stamp found after the
            // parse overrides a stale-looking timestamp (clock steps, restores).
            std::error_code stateEc;
            bool gameFileIsNewer = true;
            if (std::filesystem::exists(storage_path(), stateEc) && !stateEc) {
                const auto stateMtime = std::filesystem::last_write_time(storage_path(), stateEc);
                if (!stateEc && gcMtime <= stateMtime) {
                    gameFileIsNewer = false;
                }
            }
            if (!gameFileIsNewer) {
                firstObservationStale = true;
            }
        }

        // The inventory.txt file always belongs to the signed-in player (the one
        // whose inventory we wrote for the game). Without an active player there is
        // nothing meaningful to reconcile.
        PlayerProfile* player = activePlayerId_.has_value()
            ? find_mutable_player_by_id(*activePlayerId_)
            : nullptr;
        if (!player) {
            lastGcInventoryMtime_ = gcMtime;
            lastGcInventoryMtimeValid_ = true;
            return false;
        }

        // A1 safety net: whatever route an item took into launcher state, its
        // derived fields are settled BEFORE the comparison that would otherwise
        // read the difference as a whole-inventory change. The file the game
        // wrote already carries the derived values — it has no way to carry
        // anything else.
        normalize_gc_derived_fields(*player);

        std::vector<InventoryItem> parsed;
        std::vector<cs::DefaultEquip> parsedDefaultEquips;
        GcFileMeta fileMeta;
        if (!parse_gc_inventory_file(gcInventoryPath_, parsed, parsedDefaultEquips, &fileMeta)) {
            // 4.5: adopting the mtime here used to be permanent — catching the
            // GC mid-write burned a real write's timestamp and that write was
            // then never imported. Retry on the next few ticks instead; only a
            // file that stays unparseable is written off, and it says so once.
            if (++gcParseFailures_ < kGcParseRetryTicks) {
                // Re-arm the equality resolution too, or a write that shares our
                // timestamp AND was caught mid-flight would be skipped by the
                // gate above on every retry — a retry that cannot retry.
                gcEqualityCheckedValid_ = false;
                return false;
            }
            if (gcParseFailures_ == kGcParseRetryTicks) {
                debug_log("GC sync: inventory.txt did not parse after "
                          + std::to_string(kGcParseRetryTicks)
                          + " attempts; this write is being ignored");
            }
            lastGcInventoryMtime_ = gcMtime;
            lastGcInventoryMtimeValid_ = true;
            return false;
        }
        gcParseFailures_ = 0;

        // C9: exact self-write recognition — our own file can carry a fresh
        // mtime (copy/restore, clock step) without being a game write.
        if (fileMeta.writer == "launcher"
            && lastWrittenGcNonce_ != 0 && fileMeta.nonce == lastWrittenGcNonce_) {
            lastGcInventoryMtime_ = gcMtime;
            lastGcInventoryMtimeValid_ = true;
            return false;
        }

        if (firstObservationStale && fileMeta.writer != "gc") {
            // Looks older than our persisted state and carries no game stamp:
            // treat as our own (or an unknown writer's) baseline, don't import.
            lastGcInventoryMtime_ = gcMtime;
            lastGcInventoryMtimeValid_ = true;
            return false;
        }

        // The ids the game has EVER seen this session (file-key space); read
        // once here, used by the late-window gate and the kept-back loop below.
        std::unordered_set<unsigned long long> gcAckIds;
        {
            const std::filesystem::path ackPath =
                gcInventoryPath_.parent_path() / "inventory_ack.txt";
            if (std::FILE* ackFile = _wfopen(ackPath.c_str(), L"r")) {
                char line[64];
                while (std::fgets(line, sizeof(line), ackFile)) {
                    const unsigned long long id = std::strtoull(line, nullptr, 10);
                    if (id > 0) {
                        gcAckIds.insert(id);
                    }
                }
                std::fclose(ackFile);
            }
        }

        if (lateWindow) {
            bool allKnown = true;
            for (const auto& invItem : parsed) {
                const unsigned long long fileKey = invItem.gcItemId != 0
                    ? invItem.gcItemId
                    : static_cast<unsigned long long>(invItem.itemId);
                if (gcAckIds.count(fileKey) == 0
                    && gcKnownItemIds_.count(invItem.itemId) == 0) {
                    allKnown = false;
                    break;
                }
            }
            if (!allKnown) {
                log_refusal_once(2, "game not running and the write contains unknown entries");
                lastGcInventoryMtime_ = gcMtime;
                lastGcInventoryMtimeValid_ = true;
                return false;
            }
            debug_log("GC sync: accepting late game-authored write (all entries known to the game)");
        }
        gcImportRefusalLogged_ = 0;

        // Souvenir skins are created in-game with the gold tag (quality 12) but no
        // tournament id and no stickers. Apply the customary 2 team stickers + 1
        // event logo the first time we see one; once written they round-trip via the
        // file and are preserved here, so they stay stable.
        for (auto& invItem : parsed) {
            if (invItem.souvenir && invItem.stickerKits.empty()) {
                assign_souvenir_stickers(invItem);
            }
        }

        // Items the launcher deliberately removed (traded away, deleted,
        // sold) while the game ran: the game re-lists them on every write
        // because its refresh never adopts removals. Importing that echo as a
        // "new in-game item" resurrected the item — both sides of a trade
        // kept what they gave. Drop tombstoned keys; a tombstone is retired
        // the first time a game-authored file no longer reports the key.
        if (!gcRemovedTombstones_.empty()) {
            std::unordered_set<unsigned long long> parsedKeys;
            parsedKeys.reserve(parsed.size());
            for (const auto& invItem : parsed) {
                parsedKeys.insert(gc_file_key(invItem));
            }
            parsed.erase(
                std::remove_if(parsed.begin(), parsed.end(),
                    [this](const InventoryItem& invItem) {
                        return gcRemovedTombstones_.count(gc_file_key(invItem)) != 0;
                    }),
                parsed.end());
            for (auto it = gcRemovedTombstones_.begin(); it != gcRemovedTombstones_.end();) {
                it = parsedKeys.count(*it) == 0 ? gcRemovedTombstones_.erase(it) : ++it;
            }
        }

        // AN OLD GC DOES NOT GET TO WIPE A CRAFT (21 Oct 2026). A game whose
        // csgo_gc predates free sticker placement and the added slots (the
        // sixth sticker slot and up) reads this file without the
        // "sticker_placements" block and without the stickers in those slots,
        // and writes it back without them. Taking that write as the truth
        // put every placed sticker back on its slot's own spot and took the
        // added-slot stickers off -- the owner's six-sticker AK-47 |
        // Hydroponic came back with five, unplaced, after two games on an
        // install still running the 10 Oct GC. Such a write is recognised by
        // what its stamp does NOT say (a current GC names "placements" in
        // cs_meta's features); for it, the launcher's own placements stay
        // wherever the same sticker still sits in the slot, and the stickers
        // in the added slots, which that GC cannot see or scrape, stay as
        // they are. Everything else in the write is adopted as before.
        if (fileMeta.writer != "launcher" && !fileMeta.knowsPlacements) {
            std::unordered_map<std::string, const InventoryItem*> previousByUid;
            std::unordered_map<unsigned long long, const InventoryItem*> previousByKey;
            for (const auto& previous : player->inventory) {
                if (!previous.clientUid.empty()) {
                    previousByUid[previous.clientUid] = &previous;
                }
                previousByKey[gc_file_key(previous)] = &previous;
            }
            int keptPlacements = 0;
            int keptStickers = 0;
            for (auto& invItem : parsed) {
                const InventoryItem* previous = nullptr;
                if (!invItem.clientUid.empty()) {
                    const auto byUid = previousByUid.find(invItem.clientUid);
                    if (byUid != previousByUid.end()) {
                        previous = byUid->second;
                    }
                }
                if (!previous) {
                    const auto byKey = previousByKey.find(gc_file_key(invItem));
                    if (byKey != previousByKey.end()) {
                        previous = byKey->second;
                    }
                }
                if (!previous || previous->itemName != invItem.itemName) {
                    continue;
                }
                const std::size_t slots = std::min(previous->stickerKits.size(), static_cast<std::size_t>(cs::kGcStickerSlots));
                for (std::size_t slot = 0; slot < slots; ++slot) {
                    const int kit = previous->stickerKits[slot];
                    if (kit == 0) {
                        continue;
                    }
                    if (invItem.stickerKits.size() <= slot) {
                        invItem.stickerKits.resize(slot + 1, 0);
                    }
                    if (invItem.stickerWears.size() < invItem.stickerKits.size()) {
                        invItem.stickerWears.resize(invItem.stickerKits.size(), 0.0F);
                    }
                    if (invItem.stickerPlacements.size() < invItem.stickerKits.size()) {
                        invItem.stickerPlacements.resize(invItem.stickerKits.size());
                    }
                    // The schema's own slots are 0-5 (gc_sticker_attribute);
                    // an old GC sees those, so what it says about them stands.
                    if (slot >= 6 && invItem.stickerKits[slot] == 0) {
                        invItem.stickerKits[slot] = kit;
                        invItem.stickerWears[slot] = slot < previous->stickerWears.size() ? previous->stickerWears[slot] : 0.0F;
                        ++keptStickers;
                    }
                    const bool placed = slot < previous->stickerPlacements.size() && previous->stickerPlacements[slot].set;
                    if (placed && invItem.stickerKits[slot] == kit && !invItem.stickerPlacements[slot].set) {
                        invItem.stickerPlacements[slot] = previous->stickerPlacements[slot];
                        ++keptPlacements;
                    }
                }
            }
            if (keptPlacements > 0 || keptStickers > 0) {
                debug_log("GC sync: the game's csgo_gc does not know sticker placements; kept "
                          + std::to_string(keptPlacements) + " placement(s) and "
                          + std::to_string(keptStickers) + " sticker(s) in the added slots that its write left out "
                          "(update csgo_gc in that game folder)");
            }
        }

        // M29: ONE GAME KEY, ONE ROW. Rows left over from the duplication era
        // can share a gcItemId -- the owner's inventory had three P2000 |
        // Coach Class rows (three database ids, three uids, one float) all
        // bound to key 500000654, and pairs of Katowice 2014 stickers bound
        // to one key each. The game holds one item per key, so its file
        // names the key once: the sync bound that entry to one row and found
        // the others "absent", M19 kept them and rewrote them into the file
        // under the SAME key, the game read one of the duplicate keys, and
        // the rest were absent again -- a rewrite and a full push every few
        // seconds, forever (2026-09-08). The row the game's file confirms by
        // uid keeps the key; every other row on that key is unbound here
        // (gcItemId = 0), so it is written under its own local id, adopted by
        // the game as the separate item the host says it is, and bound to
        // its own key by uid on the next pass.
        {
            std::unordered_set<std::string> uidsInFile;
            for (const auto& invItem : parsed) {
                if (!invItem.clientUid.empty()) {
                    uidsInFile.insert(invItem.clientUid);
                }
            }
            std::unordered_map<unsigned long long, std::vector<InventoryItem*>> rowsByKey;
            for (auto& previous : player->inventory) {
                if (previous.gcItemId != 0) {
                    rowsByKey[previous.gcItemId].push_back(&previous);
                }
            }
            std::string unshared;
            for (auto& [key, rows] : rowsByKey) {
                if (rows.size() < 2) {
                    continue;
                }
                InventoryItem* keeper = nullptr;
                for (InventoryItem* row : rows) {
                    if (!row->clientUid.empty() && uidsInFile.count(row->clientUid) != 0) {
                        keeper = row;
                        break;
                    }
                }
                if (keeper == nullptr) {
                    keeper = rows.front();
                }
                for (InventoryItem* row : rows) {
                    if (row == keeper) {
                        continue;
                    }
                    row->gcItemId = 0;
                    row->gcSlot = 0;
                    if (unshared.size() < 400) {
                        unshared += (unshared.empty() ? "" : ", ") + row->itemName + " (db " +
                                    std::to_string(row->dbItemId) + " off key " + std::to_string(key) + ")";
                    }
                }
            }
            // The other shape of the same leftover: a row still bound to a key
            // the game has DESTROYED -- its duplicate was the crate that got
            // opened (remove_host_consumed tombstoned the key), and this row
            // stayed bound to it. The game will never list that key again,
            // so the row is unbound here for the same reason.
            for (auto& previous : player->inventory) {
                if (previous.gcItemId != 0 && previous.dbItemId != 0 &&
                    gcRemovedTombstones_.count(previous.gcItemId) != 0) {
                    if (unshared.size() < 400) {
                        unshared += (unshared.empty() ? "" : ", ") + previous.itemName + " (db " +
                                    std::to_string(previous.dbItemId) + " off destroyed key " +
                                    std::to_string(previous.gcItemId) + ")";
                    }
                    previous.gcItemId = 0;
                    previous.gcSlot = 0;
                }
            }
            if (!unshared.empty()) {
                debug_log("GC sync: unbound row(s) that shared a game key with another row; each will be "
                          "adopted by the game as its own item: " + unshared);
            }
        }

        // Carry over launcher-only fields the GC file knows nothing about
        // (permanent database ids, StatTrak, nametags, acquisition times) by
        // matching the stable per-item ids. Without this every in-game change
        // would reset dbItemId to 0 and the next database sync would re-insert
        // the entire inventory under fresh ids.
        {
            std::unordered_map<int, const InventoryItem*> previousById;
            std::unordered_map<unsigned long long, const InventoryItem*> previousByGcId;
            // M24: by the host's identity. Every row this launcher holds has a
            // uid; every entry a current game writes carries the uid it was
            // given (by the mint answer, or by this launcher's own file). So
            // an entry whose key we have never seen -- a host-minted item the
            // game just created, a re-key -- is matched here EXACTLY, where
            // it used to be matched by comparing name, seed and float (and
            // for knives, not matched at all).
            std::unordered_map<std::string, const InventoryItem*> previousByUid;
            std::unordered_set<const InventoryItem*> claimed;
            std::vector<InventoryItem*> unmatched;
            previousById.reserve(player->inventory.size());
            previousByGcId.reserve(player->inventory.size());
            previousByUid.reserve(player->inventory.size());
            for (const auto& previous : player->inventory) {
                previousById[previous.itemId] = &previous;
                if (previous.gcItemId != 0) {
                    previousByGcId[previous.gcItemId] = &previous;
                }
                if (!previous.clientUid.empty()) {
                    previousByUid[previous.clientUid] = &previous;
                }
            }
            for (auto& invItem : parsed) {
                // Match the game's file key first — it is the game's identity
                // for the item and survives local re-ids — then the uid (M24),
                // then fall back to the local id for launcher-written entries.
                const InventoryItem* previousPtr = nullptr;
                bool boundByUid = false;
                if (invItem.gcItemId != 0) {
                    const auto byGcId = previousByGcId.find(invItem.gcItemId);
                    if (byGcId != previousByGcId.end()) {
                        previousPtr = byGcId->second;
                    }
                }
                if (previousPtr == nullptr && !invItem.clientUid.empty()) {
                    const auto byUid = previousByUid.find(invItem.clientUid);
                    if (byUid != previousByUid.end()) {
                        previousPtr = byUid->second;
                        boundByUid = true;
                    }
                }
                if (previousPtr == nullptr && invItem.itemId > 0) {
                    const auto byId = previousById.find(invItem.itemId);
                    if (byId != previousById.end()) {
                        previousPtr = byId->second;
                    }
                }
                if (previousPtr == nullptr) {
                    // New to the game's file — usually an unbox or trade-up, but
                    // also every item the GC re-keyed mid-session. Defer to the
                    // pass below, which runs once `claimed` is complete.
                    unmatched.push_back(&invItem);
                    continue;
                }
                if (!claimed.insert(previousPtr).second) {
                    // A second file entry resolving to the same launcher item:
                    // the game held it under two keys because an old build
                    // re-keyed the file mid-session and the game's refresh
                    // adopts additions only. Treating this echo as a new item
                    // was the mass-duplication event — drop it instead.
                    invItem.itemId = std::numeric_limits<int>::min();
                    continue;
                }
                const InventoryItem& previous = *previousPtr;
                // Keep the local id stable so the item is recognised as
                // game-authored below instead of being duplicated.
                invItem.itemId = previous.itemId;
                invItem.dbItemId = previous.dbItemId;
                // The client uid must survive every in-game edit: it is the key
                // the database dedupes on, so dropping it here would make each
                // edited item look brand new and insert a duplicate row.
                invItem.clientUid = previous.clientUid;
                // The GC file round-trips StatTrak (attribute 80), so a value
                // parsed from it is fresher (it includes in-game kills) than the
                // launcher's stored count. Only fall back to the stored count
                // when the file carried no kill-eater attribute at all.
                if (invItem.statTrakCount < 0) {
                    invItem.statTrakCount = previous.statTrakCount;
                }
                // The name tag is the game's answer, empty included. csgo_gc
                // writes "custom_name" for every item -- "" when it has none
                // -- so an entry without one is an item the player took the
                // tag OFF in game (k_EMsgGCRemoveItemName), not a field the
                // file forgot. This used to fall back to the stored name, so
                // the launcher, the host and the host's voucher all kept a
                // name the game no longer showed, and with voucher_mode 2 the
                // server held the weapon back from that moment on: the
                // player's own fix -- removing the tag -- was what broke it.
                if (invItem.nameTag.empty() && !previous.nameTag.empty()) {
                    debug_log("GC sync: the game removed the name tag from '" + invItem.itemName +
                              "' (was \"" + previous.nameTag + "\")");
                }
                invItem.tradeLockUntil = previous.tradeLockUntil;
                invItem.acquiredAt = previous.acquiredAt;
                // The FILE wins when it carries a slot: that is the game's own
                // answer, and the whole point of reading it back. Only a file
                // entry with no slot (an item the game has not positioned --
                // still unacknowledged) falls back to what we knew before, so a
                // deliberate arrangement is not lost to one unacknowledged tick.
                if (invItem.gcSlot == 0) {
                    invItem.gcSlot = previous.gcSlot;
                }
                // The padlock is launcher-only: csgo_gc's file has no field for
                // it, so the parsed entry always comes back unlocked. Missing it
                // here is what silently cleared every lock the moment the game
                // wrote inventory.txt - which is every unbox, every trade-up and
                // every admin spawn (a spawn round-trips through the game too).
                invItem.locked = previous.locked;
                // M24: a row the host minted, bound to the game's key by its
                // uid. This is the moment it stops being withheld from the
                // file (see write_gc_inventory) and the moment the guesswork
                // this replaced used to fail.
                if (boundByUid && previous.dbItemId != 0 && previous.gcItemId == 0 &&
                    invItem.gcItemId != 0) {
                    mintedAwaitingGcBind_.erase(previous.clientUid);
                    debug_log("GC sync: bound host-minted '" + invItem.itemName + "' (db " +
                              std::to_string(previous.dbItemId) + ") to the game's file key " +
                              std::to_string(invItem.gcItemId) + " by uid");
                } else if (boundByUid && invItem.gcItemId != 0 && previous.gcItemId != 0 &&
                           previous.gcItemId != invItem.gcItemId) {
                    debug_log("GC sync: '" + invItem.itemName + "' re-keyed by the game from " +
                              std::to_string(previous.gcItemId) + " to " +
                              std::to_string(invItem.gcItemId) + " (matched by uid)");
                }
            }
            // Unmatched entries were stamped with the current time by the parser.
            // When an unclaimed launcher item is physically identical (same name,
            // paint kit, seed and float) the entry is that item re-keyed by the
            // GC, not a new acquisition, so inherit its original acquisition time:
            // a fresh now_epoch() on a whole re-imported batch collapses the
            // MostRecent sort into one huge tie group that reorders every tick.
            // Only acquiredAt is inherited — never an id — so a wrong guess here
            // cannot corrupt item identity or database ownership.
            {
                std::unordered_set<const InventoryItem*> timeClaimed;
                for (InventoryItem* invItem : unmatched) {
                    // M24: an entry that CARRIES a uid and matched nothing is
                    // not one of ours under a new key -- a uid is exact, and
                    // the exact answer was "no". The fingerprint pass below is
                    // for entries with no uid: a file from an older DLL, or an
                    // item the game created itself (a stock-weapon clone).
                    if (!invItem->clientUid.empty()) {
                        continue;
                    }
                    for (const auto& previous : player->inventory) {
                        if (claimed.count(&previous) != 0 || timeClaimed.count(&previous) != 0) {
                            continue;
                        }
                        if (previous.itemName != invItem->itemName) {
                            continue;
                        }
                        if (previous.paintKit != invItem->paintKit) {
                            continue;
                        }
                        // ---- M17: an item with no pattern has no seed to compare
                        //
                        // effective_paint_seed derives a seed from the ITEM ID when
                        // the stored one is 0, because that is what the writer
                        // publishes for such an item (4.4b). That derivation is only
                        // meaningful when both sides share an id space. Here they
                        // do not: a host-minted row carries a fresh LOCAL id and the
                        // game's entry carries the GC's file key, so for anything
                        // that legitimately has no pattern -- a sticker, a graffiti,
                        // a patch, a music kit, a purchased case -- the two derived
                        // seeds could never agree, the bind below never happened,
                        // the entry was imported as a new item and the withheld row
                        // was written after the grace period as a second copy. That
                        // was "the first sticker in every capsule duplicates"; skins
                        // were spared only because a rolled skin has a real seed.
                        //
                        // When NEITHER side has a pattern there is nothing to
                        // compare; when either does, the derived comparison stands.
                        const bool neitherHasPattern =
                            previous.paintSeed <= 0 && invItem->paintSeed <= 0;
                        if (!neitherHasPattern &&
                            effective_paint_seed(previous) != effective_paint_seed(*invItem)) {
                            continue;
                        }
                        if (std::fabs(previous.floatValue - invItem->floatValue) > 0.0001F) {
                            continue;
                        }
                        invItem->acquiredAt = previous.acquiredAt;
                        if (invItem->gcSlot == 0) {
                            invItem->gcSlot = previous.gcSlot;
                        }
                        // Same reasoning as acquiredAt: this entry is that item
                        // re-keyed by the GC, not a new acquisition, so it keeps
                        // its padlock. A wrong guess here can only move a lock
                        // between two items the player cannot tell apart (same
                        // name, kit, seed and float) and is reversible with one
                        // click - losing the lock on every re-key is not.
                        invItem->locked = previous.locked;

                        // ---- host-minted items: bind IDENTITY, not just time
                        //
                        // 2026-08-30. An item the HOST minted reaches the
                        // launcher first (adopt_host_minted_items, called from
                        // the mint bridge) and reaches the GAME second, when
                        // the GC writes its file. That file entry is
                        // physically identical to the row we already hold and
                        // is the SAME ITEM -- the first time the game has ever
                        // written it.
                        //
                        // Recognising it here is what removes the mint echo
                        // entirely. Without this the entry looks new, the push
                        // that follows tries to create it, and the hardened
                        // `save` refuses it as a client-minted instance --
                        // every legitimate unbox would file an integrity alert
                        // about itself.
                        //
                        // The condition is deliberately narrow: the local row
                        // must already be BACKED (a real dbItemId, i.e. the
                        // host minted it) and must have no GC binding yet
                        // (gcItemId == 0, i.e. the game has never written it).
                        // A row that is merely unbacked is exactly the C8
                        // "unbacked file-sourced item" case and still gets the
                        // old treatment.
                        if (previous.dbItemId != 0 && previous.gcItemId == 0) {
                            invItem->itemId = previous.itemId;
                            invItem->dbItemId = previous.dbItemId;
                            invItem->clientUid = previous.clientUid;
                            if (invItem->statTrakCount < 0) {
                                invItem->statTrakCount = previous.statTrakCount;
                            }
                            if (invItem->nameTag.empty()) {
                                invItem->nameTag = previous.nameTag;
                            }
                            invItem->tradeLockUntil = previous.tradeLockUntil;
                            claimed.insert(&previous);
                            // Bound: the launcher now knows the game's key for
                            // this item and writes THAT, so it stops being
                            // withheld from the file.
                            if (!invItem->clientUid.empty()) {
                                mintedAwaitingGcBind_.erase(invItem->clientUid);
                            }
                            debug_log("GC sync: bound host-minted '" + invItem->itemName +
                                      "' (db " + std::to_string(previous.dbItemId) +
                                      ") to the game's file key " +
                                      std::to_string(invItem->gcItemId) +
                                      " by fingerprint (the entry carried no uid)");
                        }

                        timeClaimed.insert(&previous);
                        break;
                    }
                }
            }
            parsed.erase(
                std::remove_if(parsed.begin(), parsed.end(),
                    [](const InventoryItem& invItem) {
                        return invItem.itemId == std::numeric_limits<int>::min();
                    }),
                parsed.end());

            if (!unmatched.empty()) {
                // Duplication canary: in a healthy session this roughly equals
                // the number of unboxes/trade-ups performed in-game.
                debug_log("GC sync canary: minted " + std::to_string(unmatched.size()) +
                          " new item(s) from the game file");
            }
        }

        // Give fresh local ids to items whose 64-bit game id did not fit BEFORE
        // the merge below, so the game-authored set is expressed entirely in
        // local ids. A zero there made every such item look unknown to the game
        // and resurrected the ones the player had just consumed in-game.
        {
            // C1: new local ids come from the launcher band (file keys must
            // never alias a GC-allocated key). M18: and the band is the only
            // thing that moves the counter -- `parsed` is full of game keys
            // (every entry the game wrote carries its key as itemId), and
            // taking the max over those is what walked the counter into the
            // game's own range.
            int maxItemId = in_launcher_band(nextItemId_ - 1) ? nextItemId_ - 1 : kLauncherLocalIdBase;
            for (const auto& invItem : parsed) {
                raise_band_max(maxItemId, invItem.itemId);
            }
            for (const auto& previous : player->inventory) {
                raise_band_max(maxItemId, previous.itemId);
            }
            std::unordered_set<int> taken = band_ids_in_use();
            for (const auto& invItem : parsed) {
                if (invItem.itemId > 0) {
                    taken.insert(invItem.itemId);
                }
            }
            for (auto& invItem : parsed) {
                if (invItem.itemId <= 0) {
                    do {
                        ++maxItemId;
                    } while (!taken.insert(maxItemId).second);
                    invItem.itemId = maxItemId;
                }
            }
            nextItemId_ = maxItemId + 1;
        }

        // Casket refs parsed from the file (attr 273) are in FILE-KEY space;
        // translate them to the units' local ids, which is what the rest of
        // the launcher matches casketId against.
        {
            // Only STORAGE UNITS may be the target of a casket ref. Mapping
            // against every item would let a stray reference land on an
            // unrelated one and make it vanish into a "unit" that is a rifle.
            std::unordered_map<long long, int> unitLocalIdByFileKey;
            for (const auto& invItem : parsed) {
                if (!is_storage_unit(invItem)) {
                    continue;
                }
                const unsigned long long fileKey = invItem.gcItemId != 0
                    ? invItem.gcItemId
                    : static_cast<unsigned long long>(invItem.itemId);
                unitLocalIdByFileKey.emplace(static_cast<long long>(fileKey), invItem.itemId);
            }
            // The units the launcher holds right now, by the file key it
            // writes them under (the same rule as write_gc_inventory).
            std::unordered_map<long long, int> heldUnitLocalIdByFileKey;
            for (const auto& unit : player->inventory) {
                if (!is_storage_unit(unit) || unit.itemId <= 0) {
                    continue;
                }
                const unsigned long long heldKey = unit.gcItemId != 0
                    ? unit.gcItemId
                    : static_cast<unsigned long long>(unit.itemId);
                heldUnitLocalIdByFileKey.emplace(static_cast<long long>(heldKey), unit.itemId);
            }
            int keptInHeldUnit = 0;
            std::string strandedNames;
            for (auto& invItem : parsed) {
                if (invItem.casketId <= 0) {
                    continue;
                }
                const auto mapped = unitLocalIdByFileKey.find(invItem.casketId);
                if (mapped != unitLocalIdByFileKey.end()) {
                    invItem.casketId = mapped->second;
                    continue;
                }
                // 29 Nov 2026: the unit is missing from THIS file, but the
                // launcher still holds it. The kept-back pass below puts a
                // unit like that straight back (absence from one game file is
                // not a removal), so its contents must stay inside it. They
                // used to be released here, BEFORE that pass ran, and the next
                // save to the host made the release permanent: items "fell
                // out" of storage units for no reason the player could see.
                // Bigger inventories hit it more, because they have more ways
                // for one entry to be missing from one file. The check after
                // the kept-back pass still releases anything whose unit really
                // is gone, so nothing can end up hidden.
                const auto held = heldUnitLocalIdByFileKey.find(invItem.casketId);
                if (held != heldUnitLocalIdByFileKey.end()) {
                    invItem.casketId = held->second;
                    ++keptInHeldUnit;
                    continue;
                }
                // The unit is not in this file: it was deleted, or the
                // reference never resolved. Leaving the ref in FILE-KEY space
                // is the dangerous option -- the writer would emit it verbatim,
                // the game would file the item under a unit that does not
                // exist, and it would be invisible in the backpack AND absent
                // from every unit. Release it to the main inventory instead.
                strandedNames += (strandedNames.empty() ? "" : ", ") + invItem.itemName;
                invItem.casketId = 0;
            }
            if (!strandedNames.empty()) {
                debug_log("GC sync: released item(s) referencing a storage unit that is "
                          "no longer in the file: " + strandedNames);
            }
            if (keptInHeldUnit > 0) {
                debug_log("GC sync: " + std::to_string(keptInHeldUnit) +
                          " stored item(s) name a storage unit missing from this game file that the "
                          "launcher still holds; kept inside it");
            }
        }

        // csgo_gc writes this sidecar with every id that has EVER entered its
        // memory this session (it is never pruned, so consumed trade-up
        // ingredients and opened cases stay listed). Without it, an item the
        // launcher handed over while the game was running — a case the player
        // bought, an admin spawn, an in-game drop — was never in a
        // game-authored file, so when the game consumed it the kept-back loop
        // below saw "the game never knew this" and restored it. That is the
        // duplication: the opened case comes back and the unboxed skin stays.
        // The ids are FILE keys, so they are compared against each item's
        // gcItemId, never unioned into the local-id known-set (a raw union
        // could mark an unrelated launcher item as game-known and delete it).
        // (gcAckIds itself is read once, right after the parse above.)

        // The game rewrites this file wholesale from ITS in-memory inventory
        // (fully on exit). Items the launcher added while the game was running
        // often never reached that memory — the websocket hot-reload is
        // best-effort — so adopting the file as-is used to DELETE them here
        // (and the follow-up database sync deleted them server-side too).
        // Keep every launcher item the game was never told about; genuine
        // in-game deletions (trade-up ingredients, deleted items) only concern
        // items the game knew, which still pass through.
        bool rewriteForAbsent = false;
        std::unordered_set<long long> stillAbsent;  // M29: read again at the rewrite below
        {
            std::unordered_set<int> gameAuthoredIds;
            gameAuthoredIds.reserve(parsed.size());
            for (const auto& invItem : parsed) {
                gameAuthoredIds.insert(invItem.itemId);
            }
            std::string keptNames;
            std::string removedNames;
            std::string absentNames;
            int absentCount = 0;
            if (gcKnownValid_ || !gcAckIds.empty()) {
                for (const auto& previous : player->inventory) {
                    if (gameAuthoredIds.count(previous.itemId) != 0) {
                        continue;
                    }
                    const unsigned long long previousFileKey = previous.gcItemId != 0
                        ? previous.gcItemId
                        : static_cast<unsigned long long>(previous.itemId);
                    const bool gameKnewIt = gcKnownItemIds_.count(previous.itemId) != 0
                        || gcAckIds.count(previousFileKey) != 0;
                    if (!gameKnewIt) {
                        keptNames += (keptNames.empty() ? "" : ", ") + previous.itemName;
                        parsed.push_back(previous);
                    } else if (previous.dbItemId != 0) {
                        // M19: ABSENCE FROM ONE GAME FILE IS NOT A REMOVAL.
                        //
                        // The game writes inventory.txt in place and the
                        // launcher polls it every second; a ~2000-entry
                        // file takes long enough to write that this read
                        // regularly caught it half-done and parsed a prefix.
                        // Treating the missing tail as "the game no longer
                        // reports these" dropped 623 items in one pass on
                        // 2026-09-05 -- and the game listed them all again
                        // seven seconds later. An item the HOST holds a row
                        // for leaves this launcher only when the host says
                        // so: a mint consumed it (remove_host_consumed, from
                        // the mint response), a delete the host accepted
                        // (remove_planned_items), or a load that no longer
                        // lists it (apply_db_inventory). Until then it is
                        // kept, and if the game keeps not listing it the
                        // file is rewritten so the game adopts it back.
                        stillAbsent.insert(previous.dbItemId);
                        ++absentCount;
                        if (absentNames.size() < 400) {
                            absentNames += (absentNames.empty() ? "" : ", ") + previous.itemName;
                        }
                        parsed.push_back(previous);
                    } else {
                        // No row on the host: nothing the host could give
                        // back, and nothing the launcher may keep.
                        removedNames += (removedNames.empty() ? "" : ", ") + previous.itemName;
                    }
                }
            }
            if (!keptNames.empty()) {
                debug_log("GC sync: kept launcher item(s) the game never saw: " + keptNames);
            }
            if (!removedNames.empty()) {
                debug_log("GC sync: removed unbacked item(s) the game knew but no longer reports: " + removedNames);
            }
            // Absence is counted per item across consecutive game files; a
            // single miss is the half-written read and clears itself on the
            // next file. Three in a row means the game really is not holding
            // the item, and the file is rewritten below so it adopts it.
            for (auto it = absentFromGameFile_.begin(); it != absentFromGameFile_.end();) {
                it = stillAbsent.count(it->first) == 0 ? absentFromGameFile_.erase(it) : ++it;
            }
            for (auto it = absentRewrites_.begin(); it != absentRewrites_.end();) {
                it = stillAbsent.count(it->first) == 0 ? absentRewrites_.erase(it) : ++it;
            }
            // M27: WITH BACK-OFF. A game that drops an item every time it is
            // handed back (a sticker its schema cannot build, say) turned this
            // into a loop: three passes, a rewrite, a full 107 KB push and a
            // grid re-render, every three seconds, for as long as the game
            // ran -- 12 rewrites in three minutes on 2026-09-08. Each rewrite
            // an item has already had doubles the passes before its next one,
            // up to kAbsentPassesMax (~5 min at one pass a second), and the
            // second rewrite is logged as a warning naming the items so the
            // cause -- which is on the GAME side -- gets looked at.
            std::string refusedNames;
            for (long long dbItemId : stillAbsent) {
                ++absentFromGameFile_[dbItemId];
                const int rewrites = absentRewrites_[dbItemId];
                const int threshold = std::min(kAbsentPassesBeforeRewrite << std::min(rewrites, 7), kAbsentPassesMax);
                if (absentFromGameFile_[dbItemId] >= threshold) {
                    rewriteForAbsent = true;
                }
            }
            if (rewriteForAbsent) {
                for (long long dbItemId : stillAbsent) {
                    if (++absentRewrites_[dbItemId] >= 2 && refusedNames.size() < 400) {
                        for (const auto& kept : parsed) {
                            if (kept.dbItemId == dbItemId) {
                                refusedNames += (refusedNames.empty() ? "" : ", ") + kept.itemName +
                                                " (x" + std::to_string(absentRewrites_[dbItemId]) + ")";
                                break;
                            }
                        }
                    }
                }
            }
            if (absentCount > 0) {
                debug_log("GC sync: kept " + std::to_string(absentCount) +
                          " host-backed item(s) absent from the game's file (" +
                          (rewriteForAbsent ? "rewriting the file so the game adopts them back"
                                            : "waiting for the next file") + "): " + absentNames);
            }
            if (!refusedNames.empty()) {
                // debug_log, not log_warn: this header is compiled by test
                // binaries that do not link launcher_log.cpp.
                debug_log("GC sync: WARNING the game keeps dropping item(s) the launcher hands back; "
                          "backing off the rewrite. Check the game console for why it refuses them: " +
                          refusedNames);
            }
            // This GC-authored file IS the game's memory: rebase the known set
            // to exactly what the game wrote (not the items we kept back).
            gcKnownItemIds_ = std::move(gameAuthoredIds);
            gcKnownValid_ = true;
        }
        // 29 Nov 2026: the safety net for the held-unit rule above. A stored
        // item was kept inside a unit this file did not list because the
        // launcher held that unit; if the kept-back pass did NOT keep the unit
        // after all, the item would point at nothing and be invisible
        // everywhere. Release exactly those, now that the final list is known.
        {
            std::unordered_set<int> finalUnitIds;
            for (const auto& invItem : parsed) {
                if (is_storage_unit(invItem)) {
                    finalUnitIds.insert(invItem.itemId);
                }
            }
            std::string releasedNames;
            for (auto& invItem : parsed) {
                if (invItem.casketId > 0 && finalUnitIds.count(static_cast<int>(invItem.casketId)) == 0) {
                    releasedNames += (releasedNames.empty() ? "" : ", ") + invItem.itemName;
                    invItem.casketId = 0;
                }
            }
            if (!releasedNames.empty()) {
                debug_log("GC sync: released item(s) whose storage unit is gone: " + releasedNames);
            }
        }

        // csgo_gc saves the file after every StatTrak kill increment. If the
        // only difference is kill counts (or nothing changed at all), adopt the
        // values without rewriting inventory.txt or forcing a GC reconnect: a
        // reconnect mid-match would be disruptive, and the game's own file is
        // already the freshest copy.
        bool nonStatTrakChange = false;
        bool statTrakChange = false;
        // A host-minted item the game has just written for the first time:
        // the bind above gave the parsed entry the game's file key. That is
        // not a change to the ITEM, so it must not force the full adopt and
        // file rewrite -- but it must be KEPT, so it takes the same light path
        // a StatTrak tick takes. Before this it was dropped by the "nothing
        // changed" return below: the launcher re-bound the same item on every
        // pass (logging it each time), never wrote the game's key to the file
        // or the database, and left the game to re-key by fingerprint on every
        // refresh -- the path that produced in-game duplicates.
        bool bindingChange = false;
        {
            if (parsed.size() != player->inventory.size()
                || parsedDefaultEquips.size() != player->defaultEquips.size()) {
                nonStatTrakChange = true;
            }
            // 4.4a: compared as a SET, not positionally. The two sides emit
            // default equips in whatever order they happen to walk their own
            // containers, so a pure reordering registered as a change — which
            // forced a full adopt, a rewrite, a 2s game re-read and another
            // import: an oscillation that kept the file hot with nothing
            // actually changing.
            if (!nonStatTrakChange) {
                std::vector<std::array<int, 3>> parsedEquipKeys;
                std::vector<std::array<int, 3>> previousEquipKeys;
                parsedEquipKeys.reserve(parsedDefaultEquips.size());
                previousEquipKeys.reserve(player->defaultEquips.size());
                for (const auto& equip : parsedDefaultEquips) {
                    parsedEquipKeys.push_back({equip.itemDefinition, equip.classId, equip.slotId});
                }
                for (const auto& equip : player->defaultEquips) {
                    previousEquipKeys.push_back({equip.itemDefinition, equip.classId, equip.slotId});
                }
                std::sort(parsedEquipKeys.begin(), parsedEquipKeys.end());
                std::sort(previousEquipKeys.begin(), previousEquipKeys.end());
                if (parsedEquipKeys != previousEquipKeys) {
                    nonStatTrakChange = true;
                }
            }
            std::unordered_map<int, const InventoryItem*> previousById;
            previousById.reserve(player->inventory.size());
            for (const auto& previous : player->inventory) {
                previousById[previous.itemId] = &previous;
            }
            for (const auto& invItem : parsed) {
                if (nonStatTrakChange) {
                    break;
                }
                const auto found = previousById.find(invItem.itemId);
                if (found == previousById.end()) {
                    nonStatTrakChange = true;
                    break;
                }
                const InventoryItem& previous = *found->second;
                if (invItem.statTrakCount != previous.statTrakCount) {
                    statTrakChange = true;
                }
                if (invItem.gcItemId != previous.gcItemId) {
                    bindingChange = true;
                }
                bool equipsMatch = invItem.equippedState.size() == previous.equippedState.size();
                for (std::size_t i = 0; equipsMatch && i < invItem.equippedState.size(); ++i) {
                    equipsMatch = invItem.equippedState[i].classId == previous.equippedState[i].classId
                        && invItem.equippedState[i].slotId == previous.equippedState[i].slotId;
                }
                if (!equipsMatch
                    || invItem.itemName != previous.itemName
                    || invItem.paintKit != previous.paintKit
                    || effective_paint_seed(invItem) != effective_paint_seed(previous)
                    || std::fabs(invItem.floatValue - previous.floatValue) > 0.000001F
                    || invItem.souvenir != previous.souvenir
                    || invItem.tournamentEventId != previous.tournamentEventId
                    || invItem.stickerKits != previous.stickerKits
                    || !sticker_wears_equal(invItem.stickerWears, previous.stickerWears)
                    || !cs::sticker_placements_equal(invItem.stickerPlacements, previous.stickerPlacements)
                    || invItem.nameTag != previous.nameTag
                    || invItem.casketId != previous.casketId) {
                    nonStatTrakChange = true;
                }
            }
        }

        if (!nonStatTrakChange && !rewriteForAbsent) {
            // The game's file stays authoritative; just take the new baseline
            // so this write isn't re-processed every tick.
            lastGcInventoryMtime_ = gcMtime;
            lastGcInventoryMtimeValid_ = true;
            if (!statTrakChange && !bindingChange) {
                return false;
            }
            player->inventory = std::move(parsed);
            player->defaultEquips = std::move(parsedDefaultEquips);
            persist_state(/*rewriteGcInventory=*/false);
            return true;
        }
        if (rewriteForAbsent) {
            // The game has now missed these items in three files running;
            // the rewrite below hands them back to it. Counted from zero
            // again afterwards so a game that still refuses them is noticed.
            //
            // M29: handed back under a FRESH key. The GC adopts an unknown
            // key as a new item; a key it has already seen and destroyed (the
            // crate it opened, whose duplicate row stayed bound to that key)
            // it will never adopt again, and rewriting under it was the
            // Fracture Case loop of 2026-09-08. Unbinding here makes the
            // file key the row's local id, which the game has never seen.
            std::string rekeyed;
            for (auto& invItem : parsed) {
                if (invItem.gcItemId != 0 && invItem.dbItemId != 0 && stillAbsent.count(invItem.dbItemId) != 0) {
                    if (rekeyed.size() < 400) {
                        rekeyed += (rekeyed.empty() ? "" : ", ") + invItem.itemName + " (off key " +
                                   std::to_string(invItem.gcItemId) + ")";
                    }
                    invItem.gcItemId = 0;
                    invItem.gcSlot = 0;
                }
            }
            if (!rekeyed.empty()) {
                debug_log("GC sync: handing absent item(s) back under fresh keys: " + rekeyed);
            }
            absentFromGameFile_.clear();
        }

        player->inventory = std::move(parsed);
        player->defaultEquips = std::move(parsedDefaultEquips);

        // persist_state() rewrites both the TSV and csgo_gc/inventory.txt and updates
        // lastGcInventoryMtime_, so this change is not detected again on the next tick.
        persist_state();

        // A rewrite that hands items back is only a rewrite if the writer
        // actually put them in the file. write_gc_inventory silently leaves
        // out an item whose name it cannot resolve to a def_index, and the
        // "absent from the game's file ... rewriting" loop above cannot tell
        // that apart from a game that refuses the item: both look like the
        // next file still missing it. Name the ones that never reached the
        // disk, so the log says which side to look at.
        if (rewriteForAbsent) {
            std::string unwritten;
            for (const auto& invItem : player->inventory) {
                if (invItem.dbItemId == 0 || stillAbsent.count(invItem.dbItemId) == 0
                    || lastWrittenGcItemIds_.count(invItem.itemId) != 0) {
                    continue;
                }
                if (unwritten.size() < 400) {
                    unwritten += (unwritten.empty() ? "" : ", ") + invItem.itemName + " (db " +
                                 std::to_string(invItem.dbItemId) + ", local id " +
                                 std::to_string(invItem.itemId) + ")";
                }
            }
            if (!unwritten.empty()) {
                debug_log("GC sync: WARNING absent item(s) were NOT written to inventory.txt by the launcher "
                          "itself (name not resolvable to a game def_index, or withheld): " + unwritten);
            }
        }
        return true;
    }

private:
    // See identity_snapshot().
    void publish_identity()
    {
        IdentitySnapshot next;
        if (const PlayerProfile* player = current_player()) {
            next.signedIn = true;
            next.email = player->email;
            next.username = player->username;
        }
        std::lock_guard<std::mutex> lock(identitySnapshotMutex_);
        identitySnapshot_ = std::move(next);
    }
    mutable std::mutex identitySnapshotMutex_;
    IdentitySnapshot identitySnapshot_;

    std::vector<PlayerProfile> players_;
    std::unordered_map<std::string, int> playerIdByEmail_;
    std::unordered_map<std::string, int> playerIdByUsername_;
    std::vector<InviteCode> inviteCodes_;
    std::vector<PlayerReport> reports_;
    std::vector<FriendRequest> pendingFriendRequests_;
    std::vector<TradeRequest> pendingTradeRequests_;
    std::map<std::pair<int, int>, std::vector<DirectMessage>> directMessages_;
    std::optional<int> activePlayerId_;
    std::optional<Lobby> activeLobby_;
    int nextPlayerId_ = 1;
    int nextItemId_ = 1;
    int nextLobbyId_ = 1;
    int nextInviteCodeSequence_ = 1;
    int nextReportId_ = 1;
    int communityCaptainId_ = 0;
    bool inviteOnlyModeEnabled_ = true;
    std::mt19937 randomEngine_;
    std::unordered_map<int, FriendPresence> presenceByPlayerId_;
    std::filesystem::path gameSyncPath_;
    std::filesystem::path gcInventoryPath_;
    std::function<void()> onInventoryWritten_;
    // Fired at the end of every persist_state(); used by the MariaDB bridge.
    std::function<void()> onStatePersisted_;
    // True while the game process is running (set by the launcher shell).
    // Used to decide whether a fresh inventory.txt write actually reached the
    // game's GC memory (it only reliably reads the file at game launch).
    std::function<bool()> isGameRunning_;
    std::function<std::string()> gcVoucherProvider_;
    std::function<std::string()> gcOperationProvider_;  // the Season Pass block (set_gc_operation_provider)
    // Item ids the game's GC in-memory inventory is believed to contain:
    // rebased from every GC-authored file we adopt, and from our own writes
    // made while the game is NOT running (the next launch reads that file).
    // Items missing from a GC-authored file are only deleted when the game
    // actually knew them — protects launcher-side adds (admin spawns, trades,
    // drops pushed from the backend) from the stale exit-time rewrite.
    // Charms and sticker slabs on guns, by the gun's database id (set_weapon_charms).
    std::unordered_map<long long, WeaponCharm> weaponCharms_;

    // mutable: updated from const persist_state()/write_gc_inventory().
    mutable std::unordered_set<int> gcKnownItemIds_;
    mutable bool gcKnownValid_ = false;
    // Ids write_gc_inventory actually emitted last time — items it cannot
    // resolve are SKIPPED (vanilla knives, agents, anything off-catalog), so
    // acknowledgement must never assume the whole inventory reached the game.
    mutable std::unordered_set<int> lastWrittenGcItemIds_;
    // File keys of items the launcher removed on purpose; echoes of these
    // from the running game's memory must not be re-imported.
    mutable std::unordered_set<unsigned long long> gcRemovedTombstones_;

    // Client uids of HOST-MINTED items the running game already holds under an
    // id of its own, which this launcher does not know yet.
    //
    // THE IN-GAME DUPLICATION. The mint bridge hands the launcher the item
    // before the game creates it, so the launcher stores a row with
    // gcItemId == 0 -- it cannot know the id csgo_gc will allocate. The next
    // full rewrite of inventory.txt therefore lists the item under
    // gc_file_key()'s fallback, its LOCAL id, which is a key the game has never
    // seen. The game's mid-session refresh adopts an unknown key as a new
    // acquisition, so the player saw the item twice: once as the GC minted it,
    // once as the launcher described it. Only in game -- the launcher and the
    // database always held exactly one -- and gone after a relaunch, because a
    // cold read of the file finds only the launcher's copy.
    //
    // csgo_gc has a re-key path for precisely this shape (RefreshFromFile's C3
    // fingerprint match) and it has been widened to accept host-minted ids.
    // But it cannot be the whole answer, because the launcher's copy of an item
    // is LOSSY: it stores no quality, deriving one from souvenir/StatTrak
    // instead, so a knife the host rolled at QualityUnusual (3) is written back
    // as QualityUnique (4) and the fingerprints do not match -- the fix would
    // hold for ordinary skins and fail on exactly the items people care about.
    //
    // So the launcher simply does not write these until the game has told it
    // what key they live under. Not serialised: on a relaunch the game holds
    // nothing, the file IS the source, and every item must be written.
    //
    // mutable because write_gc_inventory is const and clears this the moment it
    // writes with the game closed -- see there.
    //
    // A MAP OF WHEN, not a set. The bind normally lands within a second of the
    // mint (the game writes, the import reads). When it does not, the likeliest
    // reason is that the game never received the answer at all -- the GC's
    // bridge timed out and dropped it -- in which case the game holds NO copy,
    // and withholding the launcher's copy "until the game binds it" withholds
    // it forever: the player was told the mint failed while the launcher
    // silently kept an item the game could never show. So the withholding has
    // a deadline (kMintBindGraceSeconds), after which the item is written under
    // its local id like any other launcher-known item. If by then the GC did
    // create it, its re-key absorbs the entry -- by uid since M24, so it is
    // exact rather than a fingerprint guess; if it did not, the game adopts
    // it as new. Both are correct.
    mutable std::unordered_map<std::string, std::chrono::steady_clock::time_point> mintedAwaitingGcBind_;
    // M19: consecutive game-authored files that did not list a host-backed
    // item, by dbItemId. Cleared the moment a file lists it again.
    std::unordered_map<long long, int> absentFromGameFile_;
    static constexpr int kAbsentPassesBeforeRewrite = 3;
    // M27: rewrites already tried per absent dbItemId (the back-off exponent);
    // cleared the moment a file lists the item again.
    std::unordered_map<long long, int> absentRewrites_;
    static constexpr int kAbsentPassesMax = 300;
    static constexpr long kMintBindGraceSeconds = 20;
    // M24 (1.4): when adopt_host_minted_items last put each uid here. A backend
    // load that lacks one of these rows inside the grace is treated as a load
    // answered before the mint committed, and the row is carried over rather
    // than dropped and tombstoned (apply_db_inventory). Entries expire on the
    // next adopt; the map is only ever as large as one grace window of mints.
    std::unordered_map<std::string, std::chrono::steady_clock::time_point> recentlyAdoptedAt_;
    static constexpr long kRecentAdoptGraceSeconds = 30;
    // 14 Nov 2026: when remove_host_consumed last took each dbItemId. A load
    // that still lists one inside the grace was answered before the consume
    // committed, and the row is left out (apply_db_inventory). Pruned on
    // every adopt.
    std::unordered_map<long long, std::chrono::steady_clock::time_point> recentlyConsumedAt_;
    static constexpr long kRecentConsumeGraceSeconds = 120;  // ❓ tune from the timing log (Phase 0)

    static unsigned long long gc_file_key(const InventoryItem& item)
    {
        return item.gcItemId != 0 ? item.gcItemId
                                  : static_cast<unsigned long long>(item.itemId);
    }

    // A2: what happened to a freshly written document.
    enum class GcCommitOutcome {
        Failed,     // nothing reached disk; the caller must change no bookkeeping
        Elided,     // byte-identical to what is already there; the file was left alone
        Committed,  // the temp file replaced the target
    };

    // Closes `file`, then decides whether replacing `path` with it is worth
    // doing at all.
    //
    // persist_state() has 41 call sites and only about a dozen can change a
    // single byte of this document. The rest — a presence change, a direct
    // message, a friend request, an invite, a report, a ban, a wallet-only
    // adopt, update_db_item_ids, ensure_client_uids (neither dbItemId nor
    // clientUid is even emitted here) — rewrote an identical file. Each of
    // those rewrites moved the mtime, so the game re-parsed 42KB on its worker;
    // each fired onInventoryWritten_, which used to drop every coordinator
    // subscriber. Setting your away status rewrote the game's inventory file.
    //
    // The elision is deliberately conservative. It requires a fingerprint from
    // a write we actually committed this session, and it requires the file on
    // disk to still be that write — if the GAME has touched it since, our
    // cached fingerprint no longer describes what is there, and skipping would
    // leave the wrong document in place.
    GcCommitOutcome commit_gc_inventory_document(std::FILE* file,
                                                 const std::filesystem::path& tmpPath,
                                                 const std::filesystem::path& path) const
    {
        bool ok = (std::ferror(file) == 0);
        if (std::fclose(file) != 0) {
            ok = false;
        }
        if (!ok) {
            _wremove(tmpPath.c_str());
            debug_log("write_gc_inventory: write/close failed, temp file discarded");
            return GcCommitOutcome::Failed;
        }

        const std::optional<std::string> written = read_file_bytes(tmpPath);
        if (!written.has_value()) {
            _wremove(tmpPath.c_str());
            debug_log("write_gc_inventory: temp file could not be read back, nothing replaced");
            return GcCommitOutcome::Failed;
        }
        std::string body = gc_document_body(*written);

        if (lastWrittenGcBodyValid_ && body == lastWrittenGcBody_
            && gcInventoryBaselineWritten_ && lastGcInventoryMtimeValid_) {
            // Is the file on disk still the one that fingerprint describes?
            std::error_code ec;
            const bool stillOurs =
                std::filesystem::exists(path, ec) && !ec
                && std::filesystem::last_write_time(path, ec) == lastGcInventoryMtime_ && !ec;
            if (stillOurs) {
                _wremove(tmpPath.c_str());
                return GcCommitOutcome::Elided;
            }
        }

        if (!MoveFileExW(tmpPath.c_str(), path.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            debug_log("write_gc_inventory: MoveFileExW failed (error " +
                      std::to_string(GetLastError()) + "), temp file discarded");
            _wremove(tmpPath.c_str());
            return GcCommitOutcome::Failed;
        }
        lastWrittenGcBody_ = std::move(body);
        lastWrittenGcBodyValid_ = true;
        return GcCommitOutcome::Committed;
    }

    // A1: sticker wears compared the way they are WRITTEN. The writer emits a
    // wear for every sticker slot it fills, defaulting a missing one to 0, so a
    // launcher item with kits and no wears round-trips as kits plus zeros. An
    // exact vector comparison called that a change; padding both sides with the
    // same default is what the writer already does.
    static bool sticker_wears_equal(const std::vector<float>& a, const std::vector<float>& b)
    {
        const std::size_t count = std::max(a.size(), b.size());
        for (std::size_t i = 0; i < count; ++i) {
            const float left = i < a.size() ? a[i] : 0.0F;
            const float right = i < b.size() ? b[i] : 0.0F;
            if (std::fabs(left - right) > 0.000001F) {
                return false;
            }
        }
        return true;
    }

    // A1: fill in the values write_gc_inventory would otherwise DERIVE at emit
    // time, so the document the game echoes back is the document the launcher
    // already holds.
    //
    // Three fields were derived-but-never-stored, and each one made the FIRST
    // game-authored write of a session look like a whole-inventory change: the
    // launcher compared the value it never stored against the value the game
    // round-tripped, took the full-adopt path, rewrote inventory.txt, and the
    // game re-read it two seconds later. Flicker with nothing behind it.
    //
    // Storing them fixes two quieter problems as well. The database row keeps
    // the pattern the player actually sees, and samePhysicalItem — which
    // matches on name + kit + seed — can still re-unite an item after a lost
    // response instead of minting a duplicate.
    //
    // Deterministic throughout: no randomness, so running it twice is a no-op
    // and running it late (on an old TSV) reaches the same answer as running it
    // at mint. Returns true when something changed.
    bool normalize_gc_derived_fields(InventoryItem& item) const
    {
        if (item.itemName.empty() || item.itemId <= 0) {
            return false;
        }
        bool changed = false;

        // Doppler first, because it decides the name every later lookup uses.
        //
        // The catalog collapses every phase and gem into one "<weapon> |
        // Doppler" entry, so a bare Doppler with no stored kit was written
        // under that entry's kit id — and the parser reads a kit id back as a
        // SPECIFIC finish (415 is Ruby). The item came back renamed, for good,
        // the first time the game touched it. Resolve the phase here instead:
        // deterministically from the local id, so the same item always lands on
        // the same phase, and never on a gem — handing out Ruby, Sapphire,
        // Black Pearl or Emerald for free is not a rounding error.
        if (item.paintKit == 0 && is_doppler_family_name(item.itemName)) {
            const auto baseIt = catalog_by_exact_name().find(item.itemName);
            if (baseIt != catalog_by_exact_name().end() && baseIt->second->defIndex != 0) {
                const bool gamma =
                    item.itemName.find(" | Gamma Doppler") != std::string::npos;
                std::vector<const cs::ItemCatalogEntry*> phases;
                for (const cs::ItemCatalogEntry& phase : cs::DOPPLER_PHASE_CATALOG) {
                    if (phase.defIndex != baseIt->second->defIndex) {
                        continue;
                    }
                    const std::string_view phaseName = phase.name;
                    if (phaseName.find(" (Phase ") == std::string_view::npos) {
                        continue;  // gems are not handed out here
                    }
                    if ((phaseName.find(" | Gamma Doppler") != std::string_view::npos) != gamma) {
                        continue;
                    }
                    phases.push_back(&phase);
                }
                if (!phases.empty()) {
                    // Sorted so the pick cannot move if the generated catalog is
                    // ever regenerated in a different order.
                    std::sort(phases.begin(), phases.end(),
                        [](const cs::ItemCatalogEntry* a, const cs::ItemCatalogEntry* b) {
                            return a->paintKitId < b->paintKitId;
                        });
                    const cs::ItemCatalogEntry* pick =
                        phases[static_cast<std::size_t>(item.itemId) % phases.size()];
                    item.itemName = std::string(pick->name);
                    item.paintKit = pick->paintKitId;
                    changed = true;
                }
            }
        }

        const auto entryIt = catalog_by_exact_name().find(item.itemName);
        if (entryIt == catalog_by_exact_name().end() || entryIt->second->paintKitId == 0) {
            // Not a painted skin: the writer emits neither a paint kit nor a
            // pattern for it, so there is nothing to keep stable.
            return changed;
        }
        if (item.paintKit == 0) {
            item.paintKit = entryIt->second->paintKitId;
            changed = true;
        }
        if (item.paintSeed <= 0) {
            item.paintSeed = item.dbItemId > 0 ? static_cast<int>(item.dbItemId % 1000) + 1
                                               : effective_paint_seed(item);
            changed = true;
        }
        return changed;
    }

    // Every item of one player, same contract. Returns true if anything moved.
    bool normalize_gc_derived_fields(PlayerProfile& player) const
    {
        bool changed = false;
        for (InventoryItem& item : player.inventory) {
            changed = normalize_gc_derived_fields(item) || changed;
        }
        return changed;
    }

    // 4.4b: the pattern index actually PUBLISHED for an item. A stored seed of
    // 0 means "no pattern chosen", and the writer derives one from the local id
    // rather than emitting 0 — so the game round-trips the derived value and a
    // naive comparison against the stored 0 reported a change on every single
    // import. One derivation, used by the writer and by both comparisons, is
    // what makes the round trip byte-stable.
    static int effective_paint_seed(const InventoryItem& item)
    {
        return item.paintSeed > 0 ? item.paintSeed : (item.itemId % 1000) + 1;
    }

    // 4.11: neither KeyValues writer escapes anything and neither parser
    // understands an escape sequence, so a quote inside a value terminates the
    // string early and a brace re-nests the document. A name tag containing
    // either used to corrupt inventory.txt for BOTH sides at once. The only
    // encoding both parsers agree on is to not emit the character.
    static std::string sanitize_kv_value(const std::string& value)
    {
        std::string safe;
        safe.reserve(value.size());
        for (const char c : value) {
            switch (c) {
            case '"':  safe += '\''; break;
            case '{':  safe += '(';  break;
            case '}':  safe += ')';  break;
            case '\\': safe += '/';  break;
            case '\n':
            case '\r':
            case '\t': safe += ' ';  break;
            default:   safe += c;    break;
            }
        }
        return safe;
    }
    // C1: launcher-minted ids double as inventory.txt file keys for GC-unbound
    // items, so they live in a reserved band: never aliasing a GC-allocated key
    // (small, organic) and below the injected-key range (1e9+). Old small ids
    // in existing TSVs stay valid; only NEW mints come from the band.
    static constexpr int kLauncherLocalIdBase = 500000000;
    // ...and its CEILING, which is where csgo_gc's own allocator starts
    // (inventory.cpp: GcItemIdBase = 700000000). A launcher-local id is the
    // file key of every host-minted item the game has not bound yet, so an id
    // at or above this would be a key the game hands out on its own -- to a
    // different item. That is exactly what happened (2026-09-05, M18): the
    // two "fresh id" passes below raised the counter to the highest id they
    // saw, and every game-authored entry carries the GC's key as its id, so
    // one sync walked the counter from 5e8 straight into the 7.5e8 range. From
    // then on an unboxed sticker adopted from the mint response could sit
    // under the same file key as a capsule the game allocated a minute later;
    // db_item_ids_for_gc_keys found the sticker first and the host refused
    // the capsule as "not a container".
    static constexpr int kLauncherLocalIdCeiling = 700000000;
    static bool in_launcher_band(int itemId)
    {
        return itemId >= kLauncherLocalIdBase && itemId < kLauncherLocalIdCeiling;
    }
    // The highest launcher-band id any player holds; kLauncherLocalIdBase
    // when none does. What the counter is rebuilt from whenever it is found
    // outside the band.
    int highest_band_id_in_use() const
    {
        int highest = kLauncherLocalIdBase;
        for (const auto& player : players_) {
            for (const auto& item : player.inventory) {
                if (in_launcher_band(item.itemId) && item.itemId > highest) {
                    highest = item.itemId;
                }
            }
        }
        return highest;
    }
    int allocate_local_item_id()
    {
        if (!in_launcher_band(nextItemId_) || nextItemId_ <= kLauncherLocalIdBase) {
            nextItemId_ = highest_band_id_in_use() + 1;
        }
        return nextItemId_++;
    }
    // Raises `maxItemId` to `candidate` only when the candidate is a
    // launcher-band id. Game keys (>= the ceiling) and old small ids never
    // move the counter -- the band is the counter's only input.
    static void raise_band_max(int& maxItemId, int candidate)
    {
        if (in_launcher_band(candidate) && candidate > maxItemId) {
            maxItemId = candidate;
        }
    }
    // Every launcher-band id currently in use, for the fresh-id passes'
    // collision check: the counter can be rebuilt (see allocate_local_item_id)
    // and must not re-issue an id an item still carries.
    std::unordered_set<int> band_ids_in_use() const
    {
        std::unordered_set<int> ids;
        for (const auto& player : players_) {
            for (const auto& item : player.inventory) {
                if (in_launcher_band(item.itemId)) {
                    ids.insert(item.itemId);
                }
            }
        }
        return ids;
    }
    // Last-write timestamp of the inventory.txt file we produced. Used to tell our
    // own writes apart from writes made by csgc.dll (mutable because it is
    // updated from const write_gc_inventory()).
    mutable std::filesystem::file_time_type lastGcInventoryMtime_{};
    mutable bool lastGcInventoryMtimeValid_ = false;
    // True once write_gc_inventory has stamped the launcher's own state over
    // inventory.txt this session. Until then the file's contents are unowned and
    // sync_inventory_from_gc refuses to import from it.
    mutable bool gcInventoryBaselineWritten_ = false;
    // True between set_gc_inventory_path() and activate_gc_inventory_binding():
    // the path is known but every GC rewrite is suppressed so the file the game
    // left behind survives its one import attempt.
    mutable bool gcBaselineDeferred_ = false;
    // 4.5: the one timestamp whose mtime collision has already been resolved by
    // parsing, so an equal mtime costs a single parse per write rather than one
    // per tick.
    mutable std::filesystem::file_time_type gcEqualityCheckedMtime_{};
    mutable bool gcEqualityCheckedValid_ = false;
    // 4.5: consecutive parse failures against the current file. A write caught
    // mid-flight is retried instead of having its timestamp written off.
    static constexpr int kGcParseRetryTicks = 3;
    mutable int gcParseFailures_ = 0;
    // A2: the meaningful part (cs_meta excluded) of the last inventory.txt this
    // launcher actually committed. Stored whole rather than hashed: it is about
    // 42KB, and a hash collision here would silently skip a real write.
    mutable std::string lastWrittenGcBody_;
    mutable bool lastWrittenGcBodyValid_ = false;
    // Ticks (~1s each) left in which a game-authored write is still accepted
    // after the game process disappears. See sync_inventory_from_gc.
    mutable int gcPostGameImportTicks_ = 0;
    // Last logged import-refusal state (0 = importing normally); keeps the
    // once-per-state-change logging in sync_inventory_from_gc cheap (B8).
    mutable int gcImportRefusalLogged_ = 0;
    // Nonce stamped into the cs_meta block of every inventory.txt we write
    // (C9): exact self-write recognition instead of mtime guessing.
    mutable unsigned long lastWrittenGcNonce_ = 0;
    unsigned long next_gc_write_nonce() const
    {
        lastWrittenGcNonce_ = lastWrittenGcNonce_ != 0 ? lastWrittenGcNonce_ + 1
                                                       : (std::random_device{}() | 1UL);
        return lastWrittenGcNonce_;
    }

    bool is_ban_active(const PlayerProfile& player) const
    {
        if (!player.banned) {
            return false;
        }
        if (player.banExpiresAt != 0 && now_epoch() >= player.banExpiresAt) {
            return false;
        }
        return true;
    }

    std::filesystem::path storage_path() const
    {
        return module_directory() / "csgo_project_state.tsv";
    }


    void ensure_demo_account()
    {
        PlayerProfile* demo = nullptr;
        const auto byEmail = playerIdByEmail_.find(lower_copy(demo_email()));
        if (byEmail != playerIdByEmail_.end()) {
            demo = find_mutable_player_by_id(byEmail->second);
        }

        if (!demo) {
            PlayerProfile profile = make_player(demo_email(), "DemoAce", demo_password(), 1531);
            players_.push_back(profile);
            playerIdByEmail_[lower_copy(profile.email)] = profile.playerId;
            playerIdByUsername_[lower_copy(profile.username)] = profile.playerId;
            presenceByPlayerId_[profile.playerId] = FriendPresence::Online;
            demo = &players_.back();
        } else {
            playerIdByEmail_.erase(lower_copy(demo->email));
            playerIdByUsername_.erase(lower_copy(demo->username));
            playerIdByEmail_[lower_copy(demo->email)] = demo->playerId;
            playerIdByUsername_[lower_copy(demo->username)] = demo->playerId;
            presenceByPlayerId_[demo->playerId] = FriendPresence::Online;
        }
    }

    bool load_state()
    {
        std::FILE* input = _wfopen(storage_path().c_str(), L"r");
        if (!input) {
            return false;
        }

        players_.clear();
        playerIdByEmail_.clear();
        playerIdByUsername_.clear();
        inviteCodes_.clear();
        reports_.clear();
        pendingFriendRequests_.clear();
        pendingTradeRequests_.clear();
        directMessages_.clear();
        presenceByPlayerId_.clear();
        activePlayerId_.reset();
        activeLobby_.reset();
        publish_identity();

        // M24 (1.8): a growable line reader. A single fgets into a fixed 4 KB
        // buffer split any longer row in two: the head was parsed as a
        // truncated row and the tail as a row of its own (usually one that
        // matched nothing). PLAYER rows with a long friend list and the joined
        // GCKNOWN / GCTOMB lists both reached that length in practice.
        // 7 Oct 2026: how many lines could not be read (see the catch at the
        // foot of the loop).
        int damagedLines = 0;
        char buffer[4096]{};
        std::string line;
        while (std::fgets(buffer, sizeof(buffer), input) != nullptr) {
            line.assign(buffer);
            while (!line.empty() && line.back() != '\n' &&
                   std::fgets(buffer, sizeof(buffer), input) != nullptr) {
                line += buffer;
            }
            while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
                line.pop_back();
            }
            if (line.empty()) {
                continue;
            }

            const std::vector<std::string> parts = split_string(line, '\t');
            if (parts.empty()) {
                continue;
            }

            // 7 Oct 2026: ONE DAMAGED LINE IS SKIPPED, NOT FATAL. The numbers
            // below are read with std::stoi and friends, which throw on text
            // that is not a number -- and this runs inside ClientState's
            // constructor, so a single bad field (a hand edit, a disk fault)
            // stopped the launcher from starting at all, every time, until
            // the file was deleted by hand. The line is now left out and
            // counted; everything else in the file still loads.
            try {

            const auto part_or_empty = [&parts](std::size_t index) {
                return index < parts.size() ? parts[index] : std::string("<empty>");
            };

            if (parts[0] == "META" && parts.size() >= 7) {
                nextPlayerId_ = std::stoi(parts[1]);
                nextItemId_ = std::stoi(parts[2]);
                nextLobbyId_ = std::stoi(parts[3]);
                nextInviteCodeSequence_ = std::stoi(parts[4]);
                communityCaptainId_ = std::stoi(parts[5]);
                nextReportId_ = std::stoi(parts[6]);
                inviteOnlyModeEnabled_ = parts.size() > 7 ? string_to_bool(parts[7]) : true;
                // parts[8] is the build stamp (G3); parts[9] the C9 nonce.
                lastWrittenGcNonce_ = parts.size() > 9
                    ? std::strtoul(parts[9].c_str(), nullptr, 10) : 0UL;
                continue;
            }

            if (parts[0] == "PLAYER" && parts.size() >= 15) {
                PlayerProfile player;
                player.playerId = std::stoi(parts[1]);
                player.email = decode_storage_field(part_or_empty(2));
                player.password = decode_storage_field(part_or_empty(3));
                player.username = decode_storage_field(part_or_empty(4));
                player.strikeRating = std::stoi(parts[5]);
                player.wins = std::stoi(parts[6]);
                player.losses = std::stoi(parts[7]);
                player.totalMvpStars = std::stoi(parts[8]);
                // Field 9 was credits and is now cents, and the numbers are
                // the same: 1 credit = 1 cent, so an offline profile carries
                // its balance across untouched. stoll rather than stoi
                // because the field is now a long long and a hand-edited file
                // should not be able to overflow the parse.
                player.walletBalanceCents = std::stoll(parts[9]);
                player.premiumTier = string_to_bool(parts[10]);
                player.supporterBadge = string_to_bool(parts[11]);
                player.invitedByPlayerId = std::stoi(parts[12]);
                player.isAdmin = string_to_bool(parts[13]);
                player.banned = string_to_bool(parts[14]);
                player.banReason = decode_storage_field(part_or_empty(15));
                player.friendIds = parse_int_vector(decode_storage_field(part_or_empty(16)));
                player.invitedPlayerIds = parse_int_vector(decode_storage_field(part_or_empty(17)));
                player.completedMissionIds = parts.size() > 18 ? parse_int_vector(decode_storage_field(part_or_empty(18))) : std::vector<int>{};
                player.inviteAllowance = parts.size() > 19 && parts[19] != "<empty>" ? std::stoi(parts[19]) : 0;
                player.banExpiresAt = parts.size() > 20 && parts[20] != "<empty>" ? static_cast<std::time_t>(std::stoll(parts[20])) : 0;
                players_.push_back(player);
                playerIdByEmail_[lower_copy(player.email)] = player.playerId;
                playerIdByUsername_[lower_copy(player.username)] = player.playerId;
                continue;
            }

            if (parts[0] == "ITEM" && parts.size() >= 8) {
                PlayerProfile* player = find_mutable_player_by_id(std::stoi(parts[1]));
                if (!player) {
                    continue;
                }
                InventoryItem item;
                item.itemId = std::stoi(parts[2]);
                item.itemName = strip_inventory_star_prefix(decode_storage_field(part_or_empty(3)));
                // Mojibake heal (2026-09-13): a state file written while the
                // host still served a double-encoded name comes back healed.
                heal_utf8_mojibake(item.itemName);
                heal_legacy_item_name(item.itemName);  // stale internal glove finishes
                item.acquiredAt = static_cast<std::time_t>(std::stoll(parts[4]));
                item.floatValue = std::stof(parts[5]);
                item.rarity = static_cast<RarityTier>(std::stoi(parts[6]));
                item.collectionName = decode_storage_field(part_or_empty(7));
                item.paintSeed = parts.size() > 8 && parts[8] != "<empty>" ? std::stoi(parts[8]) : 0;
                item.souvenir = parts.size() > 9 && string_to_bool(parts[9]);
                item.tournamentEventId = parts.size() > 10 && parts[10] != "<empty>" ? std::stoi(parts[10]) : 0;
                if (parts.size() > 11) {
                    item.stickerKits = parse_int_vector(part_or_empty(11));
                }
                item.paintKit = parts.size() > 12 && parts[12] != "<empty>" ? std::stoi(parts[12]) : 0;
                item.dbItemId = parts.size() > 13 && parts[13] != "<empty>" ? std::stoll(parts[13]) : 0;
                item.statTrakCount = parts.size() > 14 && parts[14] != "<empty>" ? std::stoi(parts[14]) : -1;
                item.nameTag = parts.size() > 15 ? decode_storage_field(part_or_empty(15)) : std::string();
                item.tradeLockUntil = parts.size() > 16 && parts[16] != "<empty>" ? static_cast<std::time_t>(std::stoll(parts[16])) : 0;
                if (parts.size() > 17) {
                    item.equippedState = parse_equipped_state(decode_storage_field(part_or_empty(17)));
                }
                item.casketId = parts.size() > 18 && parts[18] != "<empty>" ? std::stoll(parts[18]) : 0;
                if (parts.size() > 19) {
                    item.stickerWears = parse_float_vector(part_or_empty(19));
                }
                item.clientUid = parts.size() > 20 ? decode_storage_field(part_or_empty(20)) : std::string();
                item.gcItemId = parts.size() > 21 && parts[21] != "<empty>"
                    ? std::strtoull(parts[21].c_str(), nullptr, 10)
                    : 0ULL;
                // Trailing field: absent in saves written before origin tracking,
                // which read back as 0 = unknown.
                item.origin = parts.size() > 22 && parts[22] != "<empty>" ? std::stoi(parts[22]) : 0;
                item.locked = parts.size() > 23 && parts[23] == "1";
                // The in-game backpack slot, appended after `locked`. Absent in
                // saves from before the arrangement was preserved, and absent
                // reads as 0 = the game has never positioned this item.
                item.gcSlot = parts.size() > 24 && parts[24] != "<empty>"
                    ? static_cast<unsigned int>(std::strtoul(parts[24].c_str(), nullptr, 10))
                    : 0u;
                // Trailing field: where each sticker was placed (20 Oct 2026).
                // Absent in older saves = every sticker on its slot's own spot.
                // Absent also says the file is from a launcher that knew only
                // the schema's six slots: its stickers past those and their
                // placements were never in it, so this line must not tell the
                // host to take them off (21 Oct 2026, the AK that lost four).
                // Saved without the field (inventory_manager.cpp), the host
                // keeps what it holds; its answer marks the item known again.
                item.stickerPlacementsKnown = parts.size() > 25;
                if (parts.size() > 25) {
                    item.stickerPlacements = cs::parse_sticker_placements(decode_storage_field(part_or_empty(25)));
                }
                // A1: an item saved before the derived fields were stored gets
                // them here, once, so an existing inventory stops causing a
                // spurious full adopt on the first game write of every session.
                normalize_gc_derived_fields(item);
                player->inventory.push_back(item);
                continue;
            }

            if (parts[0] == "DEFEQUIP" && parts.size() >= 5) {
                PlayerProfile* player = find_mutable_player_by_id(std::stoi(parts[1]));
                if (player) {
                    player->defaultEquips.push_back(cs::DefaultEquip{std::stoi(parts[2]), std::stoi(parts[3]), std::stoi(parts[4])});
                }
                continue;
            }

            if (parts[0] == "INVITE" && parts.size() >= 7) {
                InviteCode inviteCode;
                inviteCode.code = decode_storage_field(part_or_empty(1));
                inviteCode.ownerPlayerId = std::stoi(parts[2]);
                inviteCode.redeemed = string_to_bool(parts[3]);
                inviteCode.redeemedByPlayerId = std::stoi(parts[4]);
                inviteCode.createdAt = static_cast<std::time_t>(std::stoll(parts[5]));
                inviteCode.redeemedAt = static_cast<std::time_t>(std::stoll(parts[6]));
                inviteCodes_.push_back(inviteCode);
                continue;
            }

            if (parts[0] == "REQUEST" && parts.size() >= 4) {
                pendingFriendRequests_.push_back(FriendRequest{std::stoi(parts[1]), std::stoi(parts[2]), static_cast<std::time_t>(std::stoll(parts[3]))});
                continue;
            }

            if (parts[0] == "TRADE" && parts.size() >= 4) {
                pendingTradeRequests_.push_back(TradeRequest{std::stoi(parts[1]), std::stoi(parts[2]), static_cast<std::time_t>(std::stoll(parts[3]))});
                continue;
            }

            if (parts[0] == "MESSAGE" && parts.size() >= 5) {
                const int fromPlayerId = std::stoi(parts[1]);
                const int toPlayerId = std::stoi(parts[2]);
                directMessages_[dm_key(fromPlayerId, toPlayerId)].push_back(DirectMessage{fromPlayerId, toPlayerId, decode_storage_field(part_or_empty(4)), static_cast<std::time_t>(std::stoll(parts[3]))});
                continue;
            }

            if (parts[0] == "PRESENCE" && parts.size() >= 3) {
                presenceByPlayerId_[std::stoi(parts[1])] = static_cast<FriendPresence>(std::stoi(parts[2]));
                continue;
            }

            // M24 (1.8): the header row (flag, and the joined list an older
            // file still carries) followed by one GCKNOWNID row per id. The
            // header clears the set, so the file's rows are the whole truth.
            if (parts[0] == "GCKNOWN" && parts.size() >= 2) {
                gcKnownItemIds_.clear();
                if (parts.size() >= 3) {
                    for (const int id : parse_int_vector(part_or_empty(2))) {
                        gcKnownItemIds_.insert(id);
                    }
                }
                gcKnownValid_ = parts[1] == "1";
                continue;
            }
            if (parts[0] == "GCKNOWNID" && parts.size() >= 2) {
                const int id = std::atoi(parts[1].c_str());
                if (id > 0) {
                    gcKnownItemIds_.insert(id);
                }
                continue;
            }

            if (parts[0] == "GCTOMB") {
                gcRemovedTombstones_.clear();
                if (parts.size() >= 2) {
                    const std::string& csv = parts[1];
                    std::size_t pos = 0;
                    while (pos < csv.size()) {
                        char* end = nullptr;
                        const unsigned long long key = std::strtoull(csv.c_str() + pos, &end, 10);
                        if (key != 0) {
                            gcRemovedTombstones_.insert(key);
                        }
                        if (end == nullptr || *end != ',') {
                            break;
                        }
                        pos = static_cast<std::size_t>(end - csv.c_str()) + 1;
                    }
                }
                continue;
            }
            if (parts[0] == "GCTOMBID" && parts.size() >= 2) {
                const unsigned long long key = std::strtoull(parts[1].c_str(), nullptr, 10);
                if (key != 0) {
                    gcRemovedTombstones_.insert(key);
                }
                continue;
            }

            if (parts[0] == "REPORT" && parts.size() >= 8) {
                PlayerReport report;
                report.reportId = std::stoi(parts[1]);
                report.reporterPlayerId = std::stoi(parts[2]);
                report.subjectPlayerId = std::stoi(parts[3]);
                report.reason = decode_storage_field(part_or_empty(4));
                report.resolved = string_to_bool(parts[5]);
                report.createdAt = static_cast<std::time_t>(std::stoll(parts[6]));
                report.resolvedAt = static_cast<std::time_t>(std::stoll(parts[7]));
                reports_.push_back(report);
            }

            } catch (const std::exception&) {
                ++damagedLines;
            }
        }

        std::fclose(input);

        if (damagedLines > 0) {
            // The constructor saves the state straight after this, which
            // would write the file again without the lines that could not be
            // read. A copy of the file as it was found is kept beside it
            // first, so nothing in it is lost for good.
            std::error_code copyError;
            std::filesystem::path kept = storage_path();
            kept += L".damaged";
            std::filesystem::copy_file(storage_path(), kept,
                                       std::filesystem::copy_options::overwrite_existing, copyError);
            debug_log("load_state: " + std::to_string(damagedLines) +
                      " line(s) of the saved state could not be read and were left out" +
                      (copyError ? std::string(" (a copy of the file could NOT be kept)")
                                 : std::string("; the file as it was found is kept beside it as .damaged")));
        }

        repair_local_id_band();

        return !players_.empty();
    }

    /**
     * M18 repair, once per load. Two things a state file written by the faulty
     * counter can carry: a counter parked in the game's key range, and
     * unbound items (gcItemId == 0) whose local id -- their file key -- sits
     * there too. The counter is rebuilt from the band. The items are given a
     * band id, with every casket reference that pointed at the old id moved
     * with it. Their file key changes, which the GC's next refresh sees as one
     * key gone and one arrived; C3 re-keys the entry by fingerprint, and the
     * host-minted bind rule then reattaches it -- the same path every unbound
     * host-minted item already takes. Bound items are untouched: their file
     * key is gcItemId and never their local id.
     */
    void repair_local_id_band()
    {
        std::unordered_set<int> taken = band_ids_in_use();
        int next = highest_band_id_in_use() + 1;
        int moved = 0;
        for (auto& player : players_) {
            std::unordered_map<int, int> renumbered;
            for (auto& item : player.inventory) {
                if (item.gcItemId != 0 || item.itemId < kLauncherLocalIdCeiling) {
                    continue;
                }
                while (!taken.insert(next).second) {
                    ++next;
                }
                renumbered[item.itemId] = next;
                item.itemId = next++;
                ++moved;
            }
            if (renumbered.empty()) {
                continue;
            }
            for (auto& item : player.inventory) {
                const auto casket = renumbered.find(item.casketId);
                if (casket != renumbered.end()) {
                    item.casketId = casket->second;
                }
            }
        }
        if (!in_launcher_band(nextItemId_) || nextItemId_ < next) {
            nextItemId_ = std::max(next, kLauncherLocalIdBase + 1);
        }
        if (moved > 0) {
            debug_log("M18: moved " + std::to_string(moved) +
                      " unbound local id(s) out of the game's key range into the launcher band; "
                      "next local id " + std::to_string(nextItemId_));
        }
    }

    bool persist_state(bool rewriteGcInventory = true) const
    {
        CS_ZONE("launcher.state.Persist"); // profiling build only
        // Write the csgo_gc inventory.txt that the game reads directly for
        // skins FIRST, so the acknowledgement below (and the GCKNOWN row in
        // the TSV) reflect exactly what the file now contains. Skipped for
        // StatTrak-only syncs: the game's file already carries the fresh kill
        // counts and rewriting it would force a mid-match reconnect.
        // 4.11: the advance is decided here but COMMITTED after the TSV that
        // records it has landed. Advancing the member first left GCKNOWN
        // describing a state that was never durably recorded: on the next start
        // the launcher believed the game knew ids the persisted file did not
        // list, and the exit-file adopt then deleted real items.
        bool advanceKnownSet = false;
        if (rewriteGcInventory && !gcInventoryPath_.empty() && !gcBaselineDeferred_) {
            // B5: the known-set advances only after a CONFIRMED write - claiming
            // the game will see ids that never reached disk caused wrongful
            // deletions on the next exit-file adopt.
            const bool gcWriteOk = write_gc_inventory(gcInventoryPath_);
            // With the game closed, this exact file is what the next game
            // session reads at launch — the game will know precisely the ids
            // the writer emitted (unresolvable items are skipped and must
            // stay protected). While the game runs the hot-reload is
            // best-effort, so the known-set is NOT advanced (see
            // sync_inventory_from_gc).
            advanceKnownSet = gcWriteOk && (!isGameRunning_ || !isGameRunning_());
        }
        // What the GCKNOWN row must say, which is the value the members take
        // once the commit below succeeds.
        const std::unordered_set<int>& knownForTsv =
            advanceKnownSet ? lastWrittenGcItemIds_ : gcKnownItemIds_;
        const bool knownValidForTsv = advanceKnownSet || gcKnownValid_;

        // B1: the TSV is the only copy of META (id allocators), GCKNOWN and
        // GCTOMB - it is never truncated in place; a crash mid-write leaves
        // the previous file intact.
        const std::filesystem::path tsvPath = storage_path();
        const std::filesystem::path tsvTmpPath = tsvPath.wstring() + L".tmp";
        std::FILE* output = _wfopen(tsvTmpPath.c_str(), L"w");
        if (!output) {
            debug_log("persist_state: cannot open TSV temp file, state NOT saved");
            return false;
        }

        // Trailing build-stamp field (G3): old builds ignore extra META fields.
        // Trailing field 9 is the C9 self-write nonce. Without it the launcher
        // forgot which nonce it last stamped across a restart, so self-write
        // recognition was inert for the first observation of every session.
        std::fprintf(output, "META\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%s\t%lu\n", nextPlayerId_, nextItemId_, nextLobbyId_, nextInviteCodeSequence_, communityCaptainId_, nextReportId_, inviteOnlyModeEnabled_ ? 1 : 0, CS_BUILD_STAMP, lastWrittenGcNonce_);
        for (const auto& player : players_) {
            // Field 9 (the wallet) is %lld: it is money in cents and a long
            // long, and printing it with %d is undefined behaviour that would
            // have silently corrupted every offline profile.
            std::fprintf(output, "PLAYER\t%d\t%s\t%s\t%s\t%d\t%d\t%d\t%d\t%lld\t%d\t%d\t%d\t%d\t%d\t%s\t%s\t%s\t%s\t%d\t%lld\n",
                player.playerId,
                encode_storage_field(player.email).c_str(),
                encode_storage_field(player.password).c_str(),
                encode_storage_field(player.username).c_str(),
                player.strikeRating,
                player.wins,
                player.losses,
                player.totalMvpStars,
                player.walletBalanceCents,
                player.premiumTier ? 1 : 0,
                player.supporterBadge ? 1 : 0,
                player.invitedByPlayerId,
                player.isAdmin ? 1 : 0,
                player.banned ? 1 : 0,
                encode_storage_field(player.banReason).c_str(),
                join_int_vector(player.friendIds).c_str(),
                join_int_vector(player.invitedPlayerIds).c_str(),
                join_int_vector(player.completedMissionIds).c_str(),
                player.inviteAllowance,
                static_cast<long long>(player.banExpiresAt));

            for (const auto& item : player.inventory) {
                // A1: %.6f, matching csgo_gc/inventory.txt exactly. At %.5f the
                // stored value was quantized one digit coarser than the file, so
                // after a launcher restart under a running game the two differed
                // by up to 5e-6 — past the comparator's 1e-6 tolerance — and the
                // first import of every session took the full-adopt path.
                // Trailing field is gcSlot: appended, so a state file written
                // by an older build simply lacks it and reads back as 0 -- an
                // inventory that has never been arranged in game, which sorts
                // by acquisition time exactly as it did before.
                std::fprintf(output, "ITEM\t%d\t%d\t%s\t%lld\t%.6f\t%d\t%s\t%d\t%d\t%d\t%s\t%d\t%lld\t%d\t%s\t%lld\t%s\t%lld\t%s\t%s\t%llu\t%d\t%d\t%u\t%s\n",
                    player.playerId,
                    item.itemId,
                    encode_storage_field(item.itemName).c_str(),
                    static_cast<long long>(item.acquiredAt),
                    item.floatValue,
                    static_cast<int>(item.rarity),
                    encode_storage_field(item.collectionName).c_str(),
                    item.paintSeed,
                    item.souvenir ? 1 : 0,
                    item.tournamentEventId,
                    join_int_vector(item.stickerKits).c_str(),
                    item.paintKit,
                    item.dbItemId,
                    item.statTrakCount,
                    encode_storage_field(item.nameTag).c_str(),
                    static_cast<long long>(item.tradeLockUntil),
                    encode_storage_field(join_equipped_state(item.equippedState)).c_str(),
                    item.casketId,
                    join_float_vector(item.stickerWears).c_str(),
                    encode_storage_field(item.clientUid).c_str(),
                    item.gcItemId,
                    item.origin,
                    item.locked ? 1 : 0,
                    item.gcSlot,
                    encode_storage_field(cs::join_sticker_placements(item.stickerPlacements)).c_str());
            }

            for (const auto& defaultEquip : player.defaultEquips) {
                std::fprintf(output, "DEFEQUIP\t%d\t%d\t%d\t%d\n",
                    player.playerId, defaultEquip.itemDefinition, defaultEquip.classId, defaultEquip.slotId);
            }
        }

        for (const auto& inviteCode : inviteCodes_) {
            std::fprintf(output, "INVITE\t%s\t%d\t%d\t%d\t%lld\t%lld\n",
                encode_storage_field(inviteCode.code).c_str(),
                inviteCode.ownerPlayerId,
                inviteCode.redeemed ? 1 : 0,
                inviteCode.redeemedByPlayerId,
                static_cast<long long>(inviteCode.createdAt),
                static_cast<long long>(inviteCode.redeemedAt));
        }
        for (const auto& request : pendingFriendRequests_) {
            std::fprintf(output, "REQUEST\t%d\t%d\t%lld\n", request.fromPlayerId, request.toPlayerId, static_cast<long long>(request.createdAt));
        }
        for (const auto& request : pendingTradeRequests_) {
            std::fprintf(output, "TRADE\t%d\t%d\t%lld\n", request.fromPlayerId, request.toPlayerId, static_cast<long long>(request.createdAt));
        }
        for (const auto& entry : directMessages_) {
            for (const auto& message : entry.second) {
                std::fprintf(output, "MESSAGE\t%d\t%d\t%lld\t%s\n", message.fromPlayerId, message.toPlayerId, static_cast<long long>(message.sentAt), encode_storage_field(message.text).c_str());
            }
        }
        for (const auto& entry : presenceByPlayerId_) {
            std::fprintf(output, "PRESENCE\t%d\t%d\n", entry.first, static_cast<int>(entry.second));
        }
        // Item ids the game's GC memory is believed to contain — must survive
        // launcher restarts so the game-exit rewrite can't delete items the
        // game never knew about (see sync_inventory_from_gc).
        //
        // M24 (1.8): one id per line. The joined forms ("GCKNOWN\t1\ta,b,c",
        // "GCTOMB\ta,b,c") grew past the reader's fixed 4 KB line buffer at a
        // few hundred items, and the tail of the list was silently lost on the
        // next load -- ids the game held that the launcher then forgot it
        // knew. The header row is kept (with an empty list) so the flag still
        // reads, and load_state still accepts the joined forms from an older
        // file. The reader is growable now as well, so neither shape is
        // length-bound any more.
        if (knownValidForTsv) {
            std::vector<int> knownIds(knownForTsv.begin(), knownForTsv.end());
            std::sort(knownIds.begin(), knownIds.end());
            std::fprintf(output, "GCKNOWN\t1\t\n");
            for (const int id : knownIds) {
                std::fprintf(output, "GCKNOWNID\t%d\n", id);
            }
        }
        if (!gcRemovedTombstones_.empty()) {
            std::vector<unsigned long long> tombstones(gcRemovedTombstones_.begin(), gcRemovedTombstones_.end());
            std::sort(tombstones.begin(), tombstones.end());
            std::fprintf(output, "GCTOMB\t\n");
            for (const unsigned long long key : tombstones) {
                std::fprintf(output, "GCTOMBID\t%llu\n", key);
            }
        }
        for (const auto& report : reports_) {
            std::fprintf(output, "REPORT\t%d\t%d\t%d\t%s\t%d\t%lld\t%lld\n",
                report.reportId,
                report.reporterPlayerId,
                report.subjectPlayerId,
                encode_storage_field(report.reason).c_str(),
                report.resolved ? 1 : 0,
                static_cast<long long>(report.createdAt),
                static_cast<long long>(report.resolvedAt));
        }

        if (!commit_file_atomically(output, tsvTmpPath, tsvPath)) {
            debug_log("persist_state: TSV commit FAILED, previous state file left intact");
            return false;
        }

        // Durable now: the row that records this known-set is on disk.
        if (advanceKnownSet) {
            gcKnownItemIds_ = lastWrittenGcItemIds_;
            gcKnownValid_ = true;
        }

        // Mirror the state file to the game directory so the embedded coordinator
        // inside csgo.exe also serves the latest inventory when the game is launched
        // without our app running first.
        if (!gameSyncPath_.empty() && gameSyncPath_ != storage_path()) {
            // B6/G5: copy_file(overwrite_existing) truncates the destination
            // first, so a crash — or the embedded coordinator reading it —
            // mid-copy sees a half-written state file. Copy beside it and
            // rename over, the same guarantee the TSV itself has.
            mirror_file_atomically(storage_path(), gameSyncPath_);
        }

        // Notify the database bridge (if any) that state changed. Every
        // inventory mutation in the launcher funnels through persist_state(),
        // so this single hook keeps MariaDB in sync.
        if (onStatePersisted_) {
            onStatePersisted_();
        }

        return true;
    }

    // Write csgo_gc/inventory.txt ÔÇö the Valve KeyValues file read by csgc.dll.
public:
    // --- what the game is shown, per item ---------------------------------
    //
    // The catalog's answer for an item name: its def_index, paint kit and
    // which kind of entry write_gc_inventory writes for it. Hoisted out of
    // write_gc_inventory so cs::gc_look_of (gc_item_mapping.cpp) -- which the
    // HOST uses to sign what it serves (csgo_gc/voucher.h) -- derives the
    // same def/kit the launcher will write, from the same table. One table,
    // one derivation, or the host would vouch for something the game never
    // shows and refuse what it does.
    struct GcIds { int defIndex; int paintKitId; RarityTier rarity; bool isContainer; bool isCase; bool isSticker; bool isCollectible; bool isTool; bool isBaseWeapon; bool isMusicKit = false; };
    static const std::unordered_map<std::string, GcIds>& gc_name_lookup()
    {
        static const std::unordered_map<std::string, GcIds> lookup = [] {
            std::unordered_map<std::string, GcIds> lookup;
            lookup.reserve(all_catalog_entries().size());
            for (const auto& entry : all_catalog_entries()) {
                // Weapon skins carry a paint kit (paintKitId != 0). Cases, souvenir
                // containers, sticker capsules and keys have no paint kit but must still
                // be written so they appear in the in-game inventory; they only need
                // their def_index and are identified by the "Cases"/"Keys" collections.
                // Stickers ("Stickers" collection) also have no paint kit; their defIndex
                // field holds the sticker kit id, written via the sticker tool item.
                const bool isCase = entry.collection == "Cases";
                const bool isContainer = isCase || entry.collection == "Keys";
                const bool isSticker = entry.collection == "Stickers";
                const bool isTool = entry.collection == "Tools";  // storage units
                const bool isCollectible = entry.collection == "Collectibles";  // trophies, pins, coins
                // Music kits: defIndex is the music id, written as item 1314.
                const bool isMusicKit = entry.collection == "Music Kits";
                // A vanilla knife or a stickered stock gun: (def, 0), written
                // by the weapon path below WITHOUT paint attributes.
                const bool isBaseItem = cs::is_base_weapon_collection(entry.collection)
                    || (entry.collection == "Knives & Gloves" && entry.paintKitId == 0);
                if (entry.defIndex != 0 && (entry.paintKitId != 0 || isContainer || isSticker || isTool || isCollectible || isBaseItem || isMusicKit)) {
                    lookup[std::string(entry.name)] = { entry.defIndex, entry.paintKitId, entry.rarity, isContainer, isCase, isSticker, isCollectible, isTool,
                                                        cs::is_base_weapon_collection(entry.collection), isMusicKit };
                }
            }
            return lookup;
        }();
        return lookup;
    }

    // The lookup with the Doppler fallback write_gc_inventory applies: a
    // phase's display name is not in the catalog, its base weapon is.
    static const GcIds* gc_ids_for(const std::string& itemName)
    {
        const auto& lookup = gc_name_lookup();
        auto it = lookup.find(itemName);
        if (it == lookup.end()) {
            for (const std::string& candidate : doppler_base_name_candidates(itemName)) {
                it = lookup.find(candidate);
                if (it != lookup.end()) break;
            }
        }
        if (it == lookup.end()) {
            // Mojibake heal (2026-09-13): a double-encoded name from a row
            // the host has not repaired yet ("Negev | MjÃ¶lnir") still
            // resolves to the skin it spells. See text_encoding.hpp.
            const std::string decoded = undo_utf8_mojibake(itemName);
            if (!decoded.empty()) {
                return gc_ids_for(decoded);
            }
        }
        return it == lookup.end() ? nullptr : &it->second;
    }
    static int gc_effective_paint_seed(const InventoryItem& item) { return effective_paint_seed(item); }
    static std::string gc_sanitized_name(const std::string& value) { return sanitize_kv_value(value); }
private:

    // Each item needs a def_index (weapon) and paint_kit_id (attribute 6).
    // These are looked up from the item catalog by matching the item display name.
    // Returns true only when the file was atomically replaced on disk; on false
    // NOTHING changed: not the file, not lastWrittenGcItemIds_, not the baseline.
    bool write_gc_inventory(const std::filesystem::path& path) const
    {
        // Display name -> catalog entry (defIndex, paintKitId, rarity). Using
        // catalog rarity directly ensures correct in-game colours regardless of
        // whatever rarity value is stored in the persisted TSV.
        //
        // This map is a pure function of compiled-in catalog data, so it is
        // built exactly once instead of on every call. It used to be rebuilt
        // from scratch here — ~12,900 entries, each with a std::string key —
        // and write_gc_inventory() is reached from persist_state(), which has
        // 40+ call sites covering essentially every action that touches an
        // item. Every unbox, equip, lock, trade and admin grant was paying for
        // a full catalog rehash before it could write the file.
        const auto& nameLookup = gc_name_lookup();

        // Rarity tier -> game rarity integer (1-7)
        auto to_game_rarity = [](RarityTier t) -> int {
            switch (t) {
            case RarityTier::Consumer:      return 1;
            case RarityTier::Industrial:    return 2;
            case RarityTier::MilSpec:       return 3;
            case RarityTier::Restricted:    return 4;
            case RarityTier::Classified:    return 5;
            case RarityTier::Covert:        return 6;
            case RarityTier::Contraband:    return 7;
            // 6, not 7. Knives and gloves are rarity Ancient in the schema --
            // "gold" is their QUALITY (Unusual, 3), not a rarity -- and 7 is
            // Immortal, which the client draws as CONTRABAND. A painted knife
            // was rescued by the GC's GetPaintedRarity clamp; a vanilla one
            // has no paint kit, kept the 7, and showed as contraband.
            case RarityTier::Extraordinary: return 6;
            default:                        return 1;
            }
        };

        // csgo_gc's CSOEconItem origin drives the "Found in a Crate" / "Crafted"
        // provenance line the client shows on the item. 24 is outside the real
        // ItemOrigin range and is what this writer has always emitted; it stays the
        // fallback for launcher-minted items so their in-game presentation is
        // unchanged. Items that came back from the game carry their real origin and
        // must round-trip it, otherwise every launcher rewrite relabels an unboxed
        // skin as launcher-created.
        // The origin the GAME CLIENT will accept for this item, given the
        // quality it is written at.
        //
        // The client's IsPotentiallyTradable (econ_item_interface.cpp in the
        // cstrike15 source) is a hard filter and the inventory's context menu
        // hangs "Add to Storage Unit" off it -- the 'intocasket' action is
        // available only when InventoryAPI.IsPotentiallyMarketable(id). Its
        // rules, by quality:
        //
        //   4  Unique     any origin EXCEPT Invalid, Achievement (1), Foreign
        //                 (14), PreviewItem (17), Workshop (18), StockItem (22)
        //   9  Strange    only FoundInCrate (8), Crafted (4), Purchased (2)
        //   3  Unusual    only FoundInCrate (8)   -- knives and gloves
        //   12 Tournament only FoundInCrate (8)   -- souvenirs
        //   anything else: never tradable
        //
        // The launcher's own vocabulary did not fit that. A match drop is
        // "drop", which round-trips as origin 1 -- kEconItemOrigin_ACHIEVEMENT
        // in the client's enum, an untradable origin -- and an admin spawn or
        // season reward is 25 / 26, PAST kEconItemOrigin_Max (25). So every
        // drop-spawned skin, and every souvenir or StatTrak that did not come
        // out of a crate, was an item the client would not let into a storage
        // unit (or sell, or list) however it looked. The database keeps the
        // real provenance; this is only what the game is told.
        const auto origin_of = [](const InventoryItem& invItem, int quality) -> int {
            int origin = invItem.origin;
            switch (origin) {
            case 0:  origin = 24; break;  // unknown/launcher: LevelUpReward, the placeholder this always wrote
            case 1:  origin = 0;  break;  // "drop": kEconItemOrigin_Drop, a timed drop -- exactly what it is
            case 25: origin = 7;  break;  // admin spawn: SupportGranted
            case 26: origin = 19; break;  // season reward: PeriodicScoreReward
            case 27: origin = 19; break;  // friend-code reward: a reward, like the season one
            default: break;
            }
            switch (quality) {
            case 3:   // Unusual: knives and gloves
            case 12:  // Tournament: souvenirs
                return 8;
            case 9:   // Strange
                return (origin == 8 || origin == 4 || origin == 2) ? origin : 8;
            default:
                return origin;
            }
        };

        // Find the current player's inventory.
        const PlayerProfile* player = nullptr;
        if (activePlayerId_.has_value()) {
            for (const auto& p : players_) {
                if (p.playerId == *activePlayerId_) { player = &p; break; }
            }
        }
        // 4.8: NEVER fall back to another profile. With a multi-profile TSV
        // and no active player (the pre-sign-in bind) this used to publish
        // players_.front()'s inventory into the game folder — one account's
        // items handed to whoever launched the game. With no active player the
        // writer emits the empty stub below, which is also what keeps the
        // anti-tamper overwrite honest.

        // A2: an elided write leaves the PREVIOUS document on disk, so the
        // nonce the C9 self-write check compares against has to be the previous
        // one too. The emit below bumps it unconditionally; this is what it is
        // rolled back to.
        const unsigned long nonceBeforeWrite = lastWrittenGcNonce_;

        // B1: written to a temp file and renamed over the target; a crash
        // mid-write can no longer leave a truncated or empty inventory.txt.
        const std::filesystem::path tmpPath = path.wstring() + L".tmp";
        std::FILE* f = _wfopen(tmpPath.c_str(), L"w");
        if (!f) {
            debug_log("write_gc_inventory: cannot open temp file, inventory.txt NOT rewritten");
            return false;
        }

        if (!player) {
            // No player to write for: stamp an empty baseline so a hand-edited
            // file still cannot survive the bind (B2 — this replaces the old
            // separate truncate, which had a crash window with an empty file).
            std::fprintf(f, "\"items\"\n{\n}\n");
            std::fprintf(f, "\"cs_meta\"\n{\n\t\"writer\"\t\t\"launcher\"\n\t\"nonce\"\t\t\"%lu\"\n}\n",
                next_gc_write_nonce());
            const GcCommitOutcome emptyOutcome = commit_gc_inventory_document(f, tmpPath, path);
            if (emptyOutcome == GcCommitOutcome::Failed) {
                return false;
            }
            lastWrittenGcItemIds_.clear();
            gcInventoryBaselineWritten_ = true;
            if (emptyOutcome == GcCommitOutcome::Elided) {
                lastWrittenGcNonce_ = nonceBeforeWrite;
                return true;
            }
            std::error_code emptyMtimeEc;
            lastGcInventoryMtime_ = std::filesystem::last_write_time(path, emptyMtimeEc);
            lastGcInventoryMtimeValid_ = !emptyMtimeEc;
            gcEqualityCheckedValid_ = false;  // 4.5: a new write, a new collision to resolve
            if (onInventoryWritten_) {
                onInventoryWritten_();
            }
            return true;
        }

        // The KV key MUST be the key the game already holds this item under:
        // csgo_gc matches purely by file key and its refresh adopts unknown
        // keys as brand-new items, so keying by the launcher's local id
        // re-keyed every item whose ids had diverged — the game then held the
        // same item under BOTH keys, wrote both back on exit, and the next
        // sync turned the echoed second key into a duplicate.
        const auto file_key_of = [](const InventoryItem& invItem) -> unsigned long long {
            return invItem.gcItemId != 0
                ? invItem.gcItemId
                : static_cast<unsigned long long>(invItem.itemId);
        };
        // NOTE (20 Oct 2026): the game does NOT order its grid by this field.
        // The Panorama inventory always applies its saved sort, whose default
        // "Newest" ranks by item id (client.dll's inv_sort_age), and csgo_gc
        // now hooks that to rank by the "acquired" line written above. The
        // slot only decides whether an item is on a backpack page at all
        // (the storage-unit and trade-up pickers enumerate pages), so what
        // follows is kept for that, not for the order. The history:
        //
        // The game orders the inventory grid by the "inventory" field (the item's
        // SLOT), ascending. That field used to be written as the item's local id,
        // which put the grid in first-seen order: once ids stopped being
        // renumbered on every adopt (C1b) a freshly spawned item always carried
        // the highest id and therefore always landed at the very BOTTOM in game,
        // while the launcher showed it first. Position became a real 1-based slot
        // instead, so the slot no longer depends on an id.
        //
        // Deliberately NOT the player's current sort button: the file (and the
        // forced GC reconnect behind it) must not be rewritten every time someone
        // toggles Float/Rarity in the UI.
        //
        // THE PLAYER'S OWN ARRANGEMENT COMES FIRST NOW, and that is the fix for
        // an item that would not stay put. Numbering every slot from acquiredAt
        // on every write meant this file OVERRODE the game on each rewrite: an
        // item dragged somewhere in game went straight back to wherever its
        // acquisition time put it, because the launcher had no idea it had been
        // moved. A traded-for item carries the newest acquisition time of
        // anything owned -- accept_trade stamps it, so it lands at the top the
        // way a new item should -- and so it went back to the very top on every
        // write and could not be moved off it.
        //
        // An item the game HAS positioned now keeps that order (gcSlot, read
        // back out of this same file; see InventoryItem::gcSlot). Only an item
        // the game has never positioned is placed by acquisition time, so a new
        // item still arrives above everything arranged and stops being special
        // the moment the game gives it a slot.
        std::unordered_map<int, int> positionByLocalId;
        std::vector<const InventoryItem*> ordered;
        {
            ordered.reserve(player->inventory.size());
            for (const auto& invItem : player->inventory) {
                ordered.push_back(&invItem);
            }
            std::sort(ordered.begin(), ordered.end(),
                [](const InventoryItem* left, const InventoryItem* right) {
                    // Unplaced before placed. Each group is ordered by its own
                    // rule and neither rule can order the other: a slot says
                    // where the player put something, a timestamp says when it
                    // arrived, and there is no arithmetic between the two.
                    const bool leftPlaced = left->gcSlot != 0;
                    const bool rightPlaced = right->gcSlot != 0;
                    if (leftPlaced != rightPlaced) {
                        return !leftPlaced;
                    }
                    if (leftPlaced) {
                        if (left->gcSlot != right->gcSlot) {
                            return left->gcSlot < right->gcSlot;  // the game's own order
                        }
                    } else if (left->acquiredAt != right->acquiredAt) {
                        return left->acquiredAt > right->acquiredAt;  // newest first
                    }
                    if (left->itemName != right->itemName) {
                        return left->itemName < right->itemName;
                    }
                    if (left->floatValue != right->floatValue) {
                        return left->floatValue < right->floatValue;
                    }
                    return left->itemId < right->itemId;  // unique: strict total order
                });
            // Slots 1..kGcTopSlotReserve are left EMPTY on purpose. The game
            // client acknowledges an item it just unboxed or crafted by asking
            // for the slot after the last one in use, which put every new skin
            // at the bottom of the in-game grid; csgo_gc overrides that request
            // with a slot from this reserved block (InventoryTopSlotReserve in
            // gc_const_csgo.h - keep the two numbers in step), so new items land
            // above everything written here. This rewrite then renumbers them
            // into the normal run and frees the block again.
            //
            // Slots advance in steps of TWO. Every case can carry an injected
            // key, and a key used to be written with its case's own slot - two
            // items claiming one grid cell. The odd slot after each item is that
            // key's, so the key still sits next to its case and no two entries
            // ever share a slot.
            constexpr int kGcTopSlotReserve = 512;
            int position = kGcTopSlotReserve + 1;
            for (const InventoryItem* invItem : ordered) {
                positionByLocalId[invItem->itemId] = position;
                position += 2;
            }
        }
        const auto position_of = [&](const InventoryItem& invItem) -> int {
            const auto found = positionByLocalId.find(invItem.itemId);
            return found != positionByLocalId.end() ? found->second : 65;
        };

        std::unordered_map<long long, unsigned long long> unitFileKeyByLocalId;
        for (const auto& unit : player->inventory) {
            if (is_storage_unit(unit)) {
                unitFileKeyByLocalId[unit.itemId] = file_key_of(unit);
            }
        }
        // Casket refs (attr 273) are matched by the game against the unit's
        // FILE key, which is not always the unit's local id.
        //
        // 0 means "there is no such unit in this document". It used to fall
        // back to the raw local id, which the game then read as a unit id it
        // had never seen: the item was filed inside a storage unit that does
        // not exist, so it appeared neither in the backpack nor in any unit.
        // The caller writes no storage link at all in that case, which puts the
        // item back in the player's hands where they can see it.
        const auto casket_key_of = [&](long long casketId) -> unsigned long long {
            const auto it = unitFileKeyByLocalId.find(casketId);
            return it != unitFileKeyByLocalId.end() ? it->second : 0ULL;
        };

        std::fprintf(f, "\"items\"\n{\n");

        // Track the keys required to open any cases the player owns, so a matching
        // key can be injected below (see note there). One entry per case INSTANCE:
        // the key's file key and its inventory slot are both derived from the case
        // it belongs to, so it appears next to that case and dies with it.
        struct PendingKey { int keyDef; unsigned long long caseFileKey; int casePosition; };
        std::vector<PendingKey> keyDefsToInject;
        std::unordered_set<int> writtenIds;
        // M19: every entry this file carries is counted and the count is
        // stamped into cs_meta, so a reader that parses fewer knows it has an
        // incomplete file rather than a smaller inventory.
        std::size_t entriesWritten = 0;
        const auto open_entry = [f, &entriesWritten](unsigned long long key, const std::string& uid,
                                                     std::time_t acquiredAt = 0) {
            ++entriesWritten;
            std::fprintf(f, "\t\"%llu\"\n\t{\n", key);
            // M24: the host's identity for the entry, so a game reading this
            // file (or re-keying it later) carries it and writes it back.
            // 32 hex characters by construction; anything else is not written.
            if (uid.size() == 32 &&
                std::all_of(uid.begin(), uid.end(), [](char c) {
                    return std::isxdigit(static_cast<unsigned char>(c)) != 0;
                })) {
                std::fprintf(f, "\t\t\"cs_uid\"\t\t\"%s\"\n", uid.c_str());
            }
            // When the player got the item (20 Oct 2026): csgo_gc carries it
            // and sorts the in-game inventory's "Newest" by it, so the game
            // and the launcher list items in the same order (the game's own
            // rule is by item id, which puts every in-game unbox above
            // everything the launcher ever minted). Unix seconds; 0 = unknown.
            if (acquiredAt > 0) {
                std::fprintf(f, "\t\t\"acquired\"\t\t\"%lld\"\n", static_cast<long long>(acquiredAt));
            }
        };
        // Equip state (which team and slot this item is equipped in). One
        // helper for every kind of item that can be equipped: weapons, knives,
        // gloves, pins and trophies (flair, class 0 slot 55) and music kits
        // (class 0 slot 54). Without it the game forgets the choice on every
        // rewrite of this file.
        const auto write_equipped_state = [f](const InventoryItem& invItem) {
            if (invItem.equippedState.empty()) {
                return;
            }
            std::fprintf(f, "\t\t\"equipped_state\"\n\t\t{\n");
            for (const auto& equipped : invItem.equippedState) {
                std::fprintf(f, "\t\t\t\"%d\"\t\t\"%d\"\n", equipped.classId, equipped.slotId);
            }
            std::fprintf(f, "\t\t}\n");
        };
        // Where each sticker was placed (csgo_gc free sticker placement, 20
        // Oct 2026): "<slot>" "<across> <up> <rotate> <size>", the GC's own
        // block, for every slot that holds a sticker and was placed.
        const auto write_sticker_placements = [f](const InventoryItem& invItem) {
            bool open = false;
            for (std::size_t slot = 0; slot < invItem.stickerPlacements.size() && slot < cs::kGcStickerSlots; ++slot) {
                const cs::StickerPlacement& placement = invItem.stickerPlacements[slot];
                if (!placement.set || slot >= invItem.stickerKits.size() || invItem.stickerKits[slot] <= 0) {
                    continue;
                }
                if (!open) {
                    std::fprintf(f, "\t\t\"sticker_placements\"\n\t\t{\n");
                    open = true;
                }
                std::fprintf(f, "\t\t\t\"%u\"\t\t\"%.4f %.4f %.4f %.4f\"\n", static_cast<unsigned>(slot),
                             static_cast<double>(placement.across), static_cast<double>(placement.up),
                             static_cast<double>(placement.rotate), static_cast<double>(placement.size));
            }
            if (open) {
                std::fprintf(f, "\t\t}\n");
            }
        };
        std::unordered_set<unsigned long long> writtenFileKeys;
        writtenIds.reserve(player->inventory.size());
        writtenFileKeys.reserve(player->inventory.size());

        // Entries are emitted in SLOT order, not storage order. csgo_gc reads
        // the file into its item map and the client lays the backpack out in
        // the order the objects reach it, so an inventory written oldest-first
        // shows up oldest-first in game no matter what slot numbers say - that
        // is why the slot fix alone did not move unboxed skins off the bottom.
        // Asked ONCE for the whole document, not per item: the answer must not
        // be allowed to change halfway through and produce a file that withholds
        // some minted items and writes others.
        const bool gameHoldsItsOwnCopies = isGameRunning_ && isGameRunning_();
        if (!gameHoldsItsOwnCopies) {
            // The game is closed, so nothing is holding a competing copy and
            // everything below is about to be written under its local id --
            // which is the key the next launch will read it under. Clearing here
            // is what stops an item being withheld all over again when the game
            // comes back: by then the file is its source and the local id is its
            // real key, and the import binds it on the first tick.
            mintedAwaitingGcBind_.clear();
        }

        for (const InventoryItem* orderedItem : ordered) {
            const InventoryItem& item = *orderedItem;
            auto it = nameLookup.find(item.itemName);
            if (it == nameLookup.end()) {
                // Doppler-phase items carry a finish-specific display name that is not
                // in the catalog (which only stores one collapsed entry per weapon).
                // Fall back to the base name(s) to recover the def_index; the real paint
                // kit id is preserved on the item itself.
                for (const std::string& candidate : doppler_base_name_candidates(item.itemName)) {
                    it = nameLookup.find(candidate);
                    if (it != nameLookup.end()) break;
                }
                if (it == nameLookup.end()) {
                    // Mojibake heal (2026-09-13): "Negev | MjÃ¶lnir" is a
                    // "Negev | Mjölnir" whose name was double-encoded on the
                    // host (a drop-plugin row); it spent every sync pass as
                    // "kept launcher item(s) the game never saw" because
                    // this lookup missed and the item was withheld from the
                    // file. Resolve the decoded name (and its Doppler base)
                    // exactly as the raw one. See text_encoding.hpp.
                    const std::string decoded = undo_utf8_mojibake(item.itemName);
                    if (!decoded.empty()) {
                        it = nameLookup.find(decoded);
                        if (it == nameLookup.end()) {
                            for (const std::string& candidate : doppler_base_name_candidates(decoded)) {
                                it = nameLookup.find(candidate);
                                if (it != nameLookup.end()) break;
                            }
                        }
                    }
                }
                if (it == nameLookup.end()) {
                    // Not resolvable to a def_index (vanilla knives, agents,
                    // anything off-catalog). Policy: the item stays in the
                    // launcher inventory and the database, it is simply not
                    // exposed to the game. This matters now that the file is
                    // wiped and regenerated on every open — such items were
                    // already absent from it before, so nothing is lost, but
                    // the omission is deliberate rather than incidental.
                    // lastWrittenGcItemIds_ therefore never covers them, which
                    // is what keeps GC acknowledgement honest.
                    continue;
                }
            }

            // A host-minted item the RUNNING game already holds under its own
            // id is deliberately not written.
            //
            // The launcher has no idea what that id is -- csgo_gc allocated it
            // after the mint bridge answered -- so file_key_of() would fall
            // back to the LOCAL id, and an unknown key in a file the running
            // game re-reads is adopted as a brand new item. That is the in-game
            // duplication: one skin, two entries, launcher and database
            // unaffected, and gone on the next relaunch because a cold read
            // sees only this file.
            //
            // Withheld only while the game is RUNNING. With the game closed the
            // file is the sole source of truth, nothing is holding a competing
            // copy, and the item must be written under the local id -- which is
            // exactly what the next launch will read and create it from. The
            // set is not serialised, so that is also the state after a restart.
            //
            // M24: the grace fallback below is SAFE now, which it was not.
            // Writing a withheld row under its local id used to put a second
            // copy in the game whenever the bind had failed for an innocent
            // reason (a knife's quality, a slow tick), because the game's
            // re-key and the launcher's bind were both guesses from name, seed
            // and float. Every entry now carries the row's uid (cs_uid): the
            // game re-keys its copy onto this entry by uid, the launcher binds
            // by uid, and the only case the fallback still serves is the one
            // it was written for -- the game never created the item at all.
            if (!item.clientUid.empty() && item.gcItemId == 0 && gameHoldsItsOwnCopies) {
                const auto awaiting = mintedAwaitingGcBind_.find(item.clientUid);
                if (awaiting != mintedAwaitingGcBind_.end()) {
                    const auto waitedSeconds = std::chrono::duration_cast<std::chrono::seconds>(
                        std::chrono::steady_clock::now() - awaiting->second).count();
                    if (waitedSeconds < kMintBindGraceSeconds) {
                        continue;  // the game is about to write it under its own key
                    }
                    // Past the grace: the game evidently never created it (a
                    // dropped answer), so it is the launcher's to give. Stop
                    // withholding for good rather than re-checking every write.
                    mintedAwaitingGcBind_.erase(awaiting);
                }
            }

            const unsigned long long fileKey = file_key_of(item);
            // Duplicate file keys (already-corrupted inventories) would make the
            // game's id allocator mint yet another item — write each key once.
            if (!writtenFileKeys.insert(fileKey).second) {
                continue;
            }
            writtenIds.insert(item.itemId);

            const int defIndex   = it->second.defIndex;

            // Collectibles (trophies, map pins, coins, medals): plain paintless
            // items; rarity drives the pin grade colour in-game.
            if (it->second.isCollectible) {
                open_entry(fileKey, item.clientUid, item.acquiredAt);
                std::fprintf(f, "\t\t\"inventory\"\t\t\"%d\"\n", position_of(item));
                std::fprintf(f, "\t\t\"def_index\"\t\t\"%d\"\n", defIndex);
                std::fprintf(f, "\t\t\"level\"\t\t\"1\"\n");
                std::fprintf(f, "\t\t\"quality\"\t\t\"4\"\n");
                std::fprintf(f, "\t\t\"flags\"\t\t\"0\"\n");
                std::fprintf(f, "\t\t\"origin\"\t\t\"%d\"\n", origin_of(item, 4));
                std::fprintf(f, "\t\t\"in_use\"\t\t\"%d\"\n", item.equippedState.empty() ? 0 : 1);
                std::fprintf(f, "\t\t\"rarity\"\t\t\"%d\"\n", to_game_rarity(it->second.rarity));
                if (const unsigned long long unitKey = casket_key_of(item.casketId)) {
                    std::fprintf(f, "\t\t\"attributes\"\n\t\t{\n");
                    std::fprintf(f, "\t\t\t\"272\"\t\t\"0\"\n");
                    std::fprintf(f, "\t\t\t\"273\"\t\t\"%llu\"\n", unitKey);
                    std::fprintf(f, "\t\t}\n");
                }
                // 10 Oct 2026: a pin or trophy shown on the scoreboard is
                // equipped in the flair slot (class 0, slot 55). This block
                // was missing, so every rewrite of the file (and so every
                // start of the game) took the pin off again.
                write_equipped_state(item);
                std::fprintf(f, "\t}\n");
                continue;
            }

            // Music kits (10 Oct 2026). In the game every music kit is ONE
            // item, def 1314, and which kit it is lives in attribute 166 (the
            // music id). The catalog keeps the music id in defIndex. A
            // StatTrak kit is quality 9 with an MVP counter: attribute 80 is
            // the count and attribute 81 (score type) is 1, meaning MVPs.
            // The equipped block is what keeps the chosen kit (class 0,
            // slot 54) after the game restarts.
            if (it->second.isMusicKit) {
                constexpr int kMusicKitItemDefIndex = 1314;
                const bool kitIsStatTrak = item.statTrakCount >= 0;
                open_entry(fileKey, item.clientUid, item.acquiredAt);
                std::fprintf(f, "\t\t\"inventory\"\t\t\"%d\"\n", position_of(item));
                std::fprintf(f, "\t\t\"def_index\"\t\t\"%d\"\n", kMusicKitItemDefIndex);
                std::fprintf(f, "\t\t\"level\"\t\t\"1\"\n");
                std::fprintf(f, "\t\t\"quality\"\t\t\"%d\"\n", kitIsStatTrak ? 9 : 4);
                std::fprintf(f, "\t\t\"flags\"\t\t\"0\"\n");
                std::fprintf(f, "\t\t\"origin\"\t\t\"%d\"\n", origin_of(item, kitIsStatTrak ? 9 : 4));
                std::fprintf(f, "\t\t\"in_use\"\t\t\"%d\"\n", item.equippedState.empty() ? 0 : 1);
                std::fprintf(f, "\t\t\"rarity\"\t\t\"%d\"\n", to_game_rarity(it->second.rarity));
                if (!item.nameTag.empty()) {
                    std::fprintf(f, "\t\t\"custom_name\"\t\t\"%s\"\n",
                                 sanitize_kv_value(item.nameTag).c_str());
                }
                std::fprintf(f, "\t\t\"attributes\"\n\t\t{\n");
                std::fprintf(f, "\t\t\t\"166\"\t\t\"%d\"\n", defIndex);
                if (kitIsStatTrak) {
                    std::fprintf(f, "\t\t\t\"80\"\t\t\"%d\"\n", item.statTrakCount);
                    std::fprintf(f, "\t\t\t\"81\"\t\t\"1\"\n");
                }
                if (const unsigned long long unitKey = casket_key_of(item.casketId)) {
                    std::fprintf(f, "\t\t\t\"272\"\t\t\"0\"\n");
                    std::fprintf(f, "\t\t\t\"273\"\t\t\"%llu\"\n", unitKey);
                }
                std::fprintf(f, "\t\t}\n");
                write_equipped_state(item);
                std::fprintf(f, "\t}\n");
                continue;
            }

            // The other tool -- a name tag (1200). No paint kit, no seed, no
            // wear: written like a container, def_index and quality only, so
            // the painted-weapon path below never stamps paint attributes on
            // it. Quality 4 for the same reason as a case (see there). It can
            // sit inside a storage unit like anything else.
            if (it->second.isTool && defIndex != 1201) {
                open_entry(fileKey, item.clientUid, item.acquiredAt);
                std::fprintf(f, "\t\t\"inventory\"\t\t\"%d\"\n", position_of(item));
                std::fprintf(f, "\t\t\"def_index\"\t\t\"%d\"\n", defIndex);
                std::fprintf(f, "\t\t\"level\"\t\t\"1\"\n");
                std::fprintf(f, "\t\t\"quality\"\t\t\"4\"\n");
                std::fprintf(f, "\t\t\"flags\"\t\t\"0\"\n");
                std::fprintf(f, "\t\t\"origin\"\t\t\"%d\"\n", origin_of(item, 4));
                std::fprintf(f, "\t\t\"in_use\"\t\t\"0\"\n");
                std::fprintf(f, "\t\t\"rarity\"\t\t\"1\"\n");
                if (const unsigned long long unitKey = casket_key_of(item.casketId)) {
                    std::fprintf(f, "\t\t\"attributes\"\n\t\t{\n");
                    std::fprintf(f, "\t\t\t\"272\"\t\t\"0\"\n");
                    std::fprintf(f, "\t\t\t\"273\"\t\t\"%llu\"\n", unitKey);
                    std::fprintf(f, "\t\t}\n");
                }
                std::fprintf(f, "\t}\n");
                continue;
            }

            // Storage units: written with their custom name and metadata
            // attributes (270 = stored item count, 271 = modification date).
            if (defIndex == 1201) {
                int storedCount = 0;
                for (const auto& stored : player->inventory) {
                    if (stored.casketId == item.itemId) {
                        ++storedCount;
                    }
                }
                // The count and the links have to agree: a unit that claims two
                // items while only one carries a 273 reads as corrupt in game.
                // Both now come from the same resolution.
                open_entry(fileKey, item.clientUid, item.acquiredAt);
                std::fprintf(f, "\t\t\"inventory\"\t\t\"%d\"\n", position_of(item));
                std::fprintf(f, "\t\t\"def_index\"\t\t\"1201\"\n");
                std::fprintf(f, "\t\t\"level\"\t\t\"1\"\n");
                std::fprintf(f, "\t\t\"quality\"\t\t\"4\"\n");
                std::fprintf(f, "\t\t\"flags\"\t\t\"0\"\n");
                std::fprintf(f, "\t\t\"origin\"\t\t\"%d\"\n", origin_of(item, 4));
                std::fprintf(f, "\t\t\"in_use\"\t\t\"0\"\n");
                std::fprintf(f, "\t\t\"rarity\"\t\t\"1\"\n");
                if (!item.nameTag.empty()) {
                    std::fprintf(f, "\t\t\"custom_name\"\t\t\"%s\"\n",
                                 sanitize_kv_value(item.nameTag).c_str());
                }
                std::fprintf(f, "\t\t\"attributes\"\n\t\t{\n");
                std::fprintf(f, "\t\t\t\"270\"\t\t\"%d\"\n", storedCount);
                std::fprintf(f, "\t\t\t\"271\"\t\t\"%lld\"\n", static_cast<long long>(item.acquiredAt));
                std::fprintf(f, "\t\t}\n\t}\n");
                continue;
            }

            if (it->second.isSticker) {
                // Standalone stickers are written as the generic sticker tool item
                // (def_index 1209); the catalog defIndex holds the sticker kit id,
                // which goes in attribute 113. This lets stickers unboxed from
                // capsules persist in the in-game inventory.
                open_entry(fileKey, item.clientUid, item.acquiredAt);
                std::fprintf(f, "\t\t\"inventory\"\t\t\"%d\"\n", position_of(item));
                std::fprintf(f, "\t\t\"def_index\"\t\t\"%d\"\n", kStickerItemDefIndex);
                std::fprintf(f, "\t\t\"level\"\t\t\"1\"\n");
                std::fprintf(f, "\t\t\"quality\"\t\t\"4\"\n");
                std::fprintf(f, "\t\t\"flags\"\t\t\"0\"\n");
                std::fprintf(f, "\t\t\"origin\"\t\t\"%d\"\n", origin_of(item, 4));
                std::fprintf(f, "\t\t\"in_use\"\t\t\"0\"\n");
                // Use the sticker's own rarity (the catalog tags all stickers as
                // Consumer, so it cannot be trusted for the grade colour).
                std::fprintf(f, "\t\t\"rarity\"\t\t\"%d\"\n", to_game_rarity(item.rarity));
                std::fprintf(f, "\t\t\"attributes\"\n\t\t{\n");
                std::fprintf(f, "\t\t\t\"113\"\t\t\"%d\"\n", defIndex);
                // Stickers live in storage units too — without 272/273 the game
                // shows them loose in the main inventory after every rewrite.
                if (const unsigned long long unitKey = casket_key_of(item.casketId)) {
                    std::fprintf(f, "\t\t\t\"272\"\t\t\"0\"\n");
                    std::fprintf(f, "\t\t\t\"273\"\t\t\"%llu\"\n", unitKey);
                }
                std::fprintf(f, "\t\t}\n\t}\n");
                continue;
            }

            if (it->second.isContainer) {
                // Cases, souvenir containers and sticker capsules have no paint kit
                // and no wear/seed attributes. Writing just the crate def_index makes
                // the game display them (and keeps them openable via the crate loot
                // list, which csgo_gc resolves purely from def_index).
                // A case INSIDE a storage unit gets no key. The key is not an
                // item anywhere -- it is injected per case at write time and
                // dropped again on read -- and it exists so the backpack can
                // open the case beside it. A stored case cannot be opened from
                // the unit, so its key would sit loose in the backpack with no
                // case next to it. Recomputed from casketId on every rewrite:
                // the moment the case comes back out and the import sees it,
                // its key is emitted again (one to two seconds later -- the
                // 1s import tick, then this write and the hot reload).
                if (it->second.isCase && casket_key_of(item.casketId) == 0) {
                    // The game client refuses to open a case unless the player holds
                    // its matching key, so remember it and inject one further down.
                    const int keyDef = cs::case_key_def_index(defIndex);
                    if (keyDef != 0) {
                        // the odd slot reserved right after the case (see the
                        // stride-2 note above) - never the case's own slot
                        keyDefsToInject.push_back({ keyDef, fileKey, position_of(item) + 1 });
                    }
                }
                open_entry(fileKey, item.clientUid, item.acquiredAt);
                std::fprintf(f, "\t\t\"inventory\"\t\t\"%d\"\n", position_of(item));
                std::fprintf(f, "\t\t\"def_index\"\t\t\"%d\"\n", defIndex);
                std::fprintf(f, "\t\t\"level\"\t\t\"1\"\n");
                // Quality 4 (Unique), like a real CS:GO case -- NOT 0. Quality 0
                // is QualityNormal, the stock-weapon quality, and the client's
                // storage-unit picker refuses items by quality: a quality-0 case
                // gets the stock context menu (Unbox / Delete) and can never be
                // put in a unit. Painted weapons written at 0 are healed by the
                // GC's NormalizePaintedItem, but that only runs for items with a
                // paint kit, so a container was the one kind that reached the
                // client looking like a stock item.
                std::fprintf(f, "\t\t\"quality\"\t\t\"4\"\n");
                std::fprintf(f, "\t\t\"flags\"\t\t\"0\"\n");
                std::fprintf(f, "\t\t\"origin\"\t\t\"%d\"\n", origin_of(item, 4));
                std::fprintf(f, "\t\t\"in_use\"\t\t\"0\"\n");
                std::fprintf(f, "\t\t\"rarity\"\t\t\"%d\"\n", to_game_rarity(it->second.rarity));
                // containers can live inside a storage unit too
                if (const unsigned long long unitKey = casket_key_of(item.casketId)) {
                    std::fprintf(f, "\t\t\"attributes\"\n\t\t{\n");
                    std::fprintf(f, "\t\t\t\"272\"\t\t\"0\"\n");
                    std::fprintf(f, "\t\t\t\"273\"\t\t\"%llu\"\n", unitKey);
                    std::fprintf(f, "\t\t}\n");
                }
                std::fprintf(f, "\t}\n");
                continue;
            }

            // Prefer the item's own paint kit when set: Doppler phases/gems share one
            // catalog entry, so its stored paintKitId is only the collapsed base id.
            const int paintKitId = item.paintKit > 0 ? item.paintKit : it->second.paintKitId;
            const bool isKnifeOrGlove = defIndex >= 500;
            // Always use catalog rarity ÔÇö it is the authoritative source derived from
            // client_loot_lists in items_game.txt. Knives/gloves (defIndex >= 500) are
            // forced to 6 (Ancient) unconditionally; their gold is quality 3.
            // A base weapon is written at rarity 0 (RarityDefault), which is
            // what the GC created it with and what its ScrapeSticker keys on:
            // "rarity default" is how it knows this is a default-weapon clone
            // that should be destroyed, not kept, once its last sticker goes.
            // Writing the catalog's Consumer (1) here is what made a stickered
            // stock gun show a rarity in game and outlive its stickers.
            const int gameRarity = isKnifeOrGlove ? 6  // Ancient; see to_game_rarity
                : it->second.isBaseWeapon ? 0
                : to_game_rarity(it->second.rarity);
            // Souvenir skins use quality 12 (Tournament/gold tag); knives/gloves use
            // quality 3 (Unusual) and carry StatTrak purely via the kill-eater
            // attributes; StatTrak weapons use quality 9 (Strange); everything
            // else is quality 0.
            const bool isStatTrak = item.statTrakCount >= 0 && !item.souvenir;
            const int itemQuality = item.souvenir ? 12 : (isKnifeOrGlove ? 3 : (isStatTrak ? 9 : 0));
            // Use the user-chosen pattern (paint seed) when set, otherwise derive a
            // stable seed from the item ID (1-1000 range).
            const int paintSeed  = effective_paint_seed(item);
            // A base item -- a vanilla knife, a stock gun with a sticker on it --
            // has no finish, so it gets no paint kit, no pattern and no wear:
            // writing "6" "0" would hand the GC a painted item with paint kit
            // 0, which is neither the vanilla knife it was nor anything else.
            // Its stickers, name and storage link are written like anyone's.
            const bool isBaseItem = paintKitId == 0;

            open_entry(fileKey, item.clientUid, item.acquiredAt);
            std::fprintf(f, "\t\t\"inventory\"\t\t\"%d\"\n", position_of(item));
            std::fprintf(f, "\t\t\"def_index\"\t\t\"%d\"\n", defIndex);
            std::fprintf(f, "\t\t\"level\"\t\t\"1\"\n");
            std::fprintf(f, "\t\t\"quality\"\t\t\"%d\"\n", itemQuality);
            std::fprintf(f, "\t\t\"flags\"\t\t\"0\"\n");
            // A base weapon is origin 22 (ItemOriginBaseItem) whatever the row
            // says: it is what the GC keys "leave the stock quality alone" on,
            // and a row stored before that origin round-tripped says 0.
            std::fprintf(f, "\t\t\"origin\"\t\t\"%d\"\n", it->second.isBaseWeapon ? 22 : origin_of(item, itemQuality));
            std::fprintf(f, "\t\t\"in_use\"\t\t\"%d\"\n", item.equippedState.empty() ? 0 : 1);
            std::fprintf(f, "\t\t\"rarity\"\t\t\"%d\"\n", gameRarity);
            if (!item.nameTag.empty()) {
                std::fprintf(f, "\t\t\"custom_name\"\t\t\"%s\"\n",
                             sanitize_kv_value(item.nameTag).c_str());
            }
            std::fprintf(f, "\t\t\"attributes\"\n\t\t{\n");
            if (!isBaseItem) {
                std::fprintf(f, "\t\t\t\"6\"\t\t\"%d.000000\"\n", paintKitId);
                std::fprintf(f, "\t\t\t\"7\"\t\t\"%d.000000\"\n", paintSeed);
                std::fprintf(f, "\t\t\t\"8\"\t\t\"%.6f\"\n", item.floatValue);
            }
            // StatTrak kill-eater attributes: 80 = kill count, 81 = score type
            // (0 = kills). Without these a StatTrak weapon loses its counter
            // (and its Strange quality) every time the launcher rewrites the file.
            if (isStatTrak) {
                std::fprintf(f, "\t\t\t\"80\"\t\t\"%d\"\n", item.statTrakCount);
                std::fprintf(f, "\t\t\t\"81\"\t\t\"0\"\n");
            }
            // Tournament event id (attribute 137) only applies to souvenirs.
            if (item.souvenir && item.tournamentEventId > 0) {
                std::fprintf(f, "\t\t\t\"137\"\t\t\"%d\"\n", item.tournamentEventId);
            }
            // Stickers (slot N id attribute = 113 + N*4) apply to souvenirs AND
            // skins the player stickered manually in-game — write them whenever
            // present so they survive launcher rewrites and game restarts. The
            // wear attribute (114 + N*4) MUST accompany every sticker: csgo_gc
            // treats a missing wear as "patch" and removes the sticker outright
            // on the first scrape after a reload.
            // Ten slots (kGcStickerSlots): the attribute numbers come from
            // gc_sticker_attribute, as csgo_gc numbers them.
            for (std::size_t slot = 0; slot < item.stickerKits.size() && slot < cs::kGcStickerSlots; ++slot) {
                if (item.stickerKits[slot] > 0) {
                    std::fprintf(f, "\t\t\t\"%d\"\t\t\"%d\"\n",
                        cs::gc_sticker_attribute(static_cast<int>(slot)), item.stickerKits[slot]);
                    const float wear = slot < item.stickerWears.size() ? item.stickerWears[slot] : 0.0F;
                    std::fprintf(f, "\t\t\t\"%d\"\t\t\"%.6f\"\n",
                        cs::gc_sticker_attribute(static_cast<int>(slot), true), wear);
                }
            }
            // A charm or sticker slab (6 Dec 2026, weapon_charms.hpp): which
            // charm (299), the sticker in a slab or a CS2 charm's pattern (321,
            // 8 Dec 2026) and where it hangs (322).
            if (item.dbItemId > 0) {
                const auto charm = weaponCharms_.find(item.dbItemId);
                if (charm != weaponCharms_.end() && weapon_charm_known(charm->second.charmId)) {
                    std::fprintf(f, "\t\t\t\"299\"\t\t\"%d\"\n", charm->second.charmId);
                    if (weapon_charm_has_pattern(charm->second.charmId) || charm->second.stickerKit > 0) {
                        std::fprintf(f, "\t\t\t\"321\"\t\t\"%d\"\n", weapon_charm_attribute_321(charm->second));
                    }
                    std::fprintf(f, "\t\t\t\"322\"\t\t\"%u\"\n", static_cast<unsigned>(charm->second.placement));
                }
            }
            // Storage link: which unit this item is stored in. The launcher
            // writes only the stable high half (the unit's file key);
            // csgo_gc recomposes the account-id low half when it loads the file.
            if (const unsigned long long unitKey = casket_key_of(item.casketId)) {
                std::fprintf(f, "\t\t\t\"272\"\t\t\"0\"\n");
                std::fprintf(f, "\t\t\t\"273\"\t\t\"%llu\"\n", unitKey);
            }
            std::fprintf(f, "\t\t}\n");
            // Equip state (which team/slot this item is equipped in) — without
            // this the game forgets the player's loadout on every rewrite.
            write_equipped_state(item);
            // Where each sticker was placed (csgo_gc free sticker placement):
            // the GC reads this block back and derives the packed attribute
            // other players see from it, so it is the one thing to carry.
            write_sticker_placements(item);
            std::fprintf(f, "\t}\n");
        }

        // Inject a matching key for every case the player owns. csgo_gc never
        // validates keys, but the game client will not offer the "open" flow unless
        // a compatible key is present, so this removes the need to obtain keys: each
        // case always ships with its key. Keys are never imported back (the parser
        // skips the "Keys" collection) and are not ownable items in the launcher.
        //
        // One key per case INSTANCE, id derived from that case's file key and placed
        // at the case's own inventory slot. That gives the key a stable identity
        // (so csgo_gc stops destroying and re-creating it on every rewrite), keeps
        // it sitting next to its case instead of at the top of the inventory, and
        // makes it vanish with the case: opening the case consumes both, and the
        // next rewrite no longer emits either.
        constexpr unsigned long long kInjectedKeyIdBase = 1000000000ULL;
        std::unordered_set<unsigned long long> injectedKeyIds;
        unsigned long long nextSpareKeyId = kInjectedKeyIdBase;
        for (const PendingKey& pending : keyDefsToInject) {
            unsigned long long injectItemId = kInjectedKeyIdBase + pending.caseFileKey;
            // The file key is a 32-bit slot in csgo_gc, so a case whose own key is
            // already large has to fall back to the next free reserved id.
            if (injectItemId > 0xFFFFFFFFULL || !injectedKeyIds.insert(injectItemId).second) {
                while (!injectedKeyIds.insert(nextSpareKeyId).second) {
                    ++nextSpareKeyId;
                }
                injectItemId = nextSpareKeyId++;
            }
            open_entry(injectItemId, std::string());
            std::fprintf(f, "\t\t\"inventory\"\t\t\"%d\"\n", pending.casePosition);
            std::fprintf(f, "\t\t\"def_index\"\t\t\"%d\"\n", pending.keyDef);
            std::fprintf(f, "\t\t\"level\"\t\t\"1\"\n");
            // 4 (Unique), like a real key and like its case (see the container
            // branch). Unboxing worked at 0 too; this is consistency, not a fix.
            std::fprintf(f, "\t\t\"quality\"\t\t\"4\"\n");
            std::fprintf(f, "\t\t\"flags\"\t\t\"0\"\n");
            std::fprintf(f, "\t\t\"origin\"\t\t\"24\"\n");
            std::fprintf(f, "\t\t\"in_use\"\t\t\"0\"\n");
            std::fprintf(f, "\t\t\"rarity\"\t\t\"1\"\n");
            std::fprintf(f, "\t}\n");
        }

        std::fprintf(f, "}\n");

        // csgo_gc's parser treats every top-level block as a subkey, so the
        // default_equips block (stock-weapon loadout choices like M4A1-S vs
        // M4A4) can sit next to "items" exactly like in game-written files.
        if (!player->defaultEquips.empty()) {
            std::fprintf(f, "\"default_equips\"\n{\n");
            for (const auto& defaultEquip : player->defaultEquips) {
                std::fprintf(f, "\t\"%d\"\n\t{\n", defaultEquip.itemDefinition);
                std::fprintf(f, "\t\t\"class_id\"\t\t\"%d\"\n", defaultEquip.classId);
                std::fprintf(f, "\t\t\"slot_id\"\t\t\"%d\"\n", defaultEquip.slotId);
                std::fprintf(f, "\t}\n");
            }
            std::fprintf(f, "}\n");
        }

        // The host's signature over this inventory (csgo_gc/voucher.h), as
        // the host handed it over -- base64 of the voucher text, which is
        // what keeps it clear of the quoting neither KeyValues parser
        // escapes. The game carries it to the server unread; the server
        // checks every equipped item against it. Absent when the host issued
        // none, which the server's voucher_mode decides the meaning of.
        //
        // BEFORE cs_meta, deliberately. commit_gc_inventory_document elides a
        // write whose body -- everything up to "cs_meta" -- matches the last
        // one, and this block used to sit after the stamp, outside that body.
        // So the one write that exists to carry a NEW voucher to the game
        // (refresh_gc_inventory_file, after every save the host answers, and
        // the launch-time rewrite) was skipped as "nothing changed" whenever
        // the items were the same, and the game kept connecting with the
        // voucher from the save before: every rename, sticker, unbox or
        // trade-up made mid-session was "not in voucher" on the server until
        // the game itself happened to rewrite the file. In the body, a
        // voucher change is a change.
        // The Season Pass (6 Nov 2026, season_pass_link.hpp): the host's
        // pass as the game's "cs_operation" block. In the body like the
        // voucher, so a new balance or a claimed tier is a change the game is
        // sent, never an elided write. Only the provider's own text: it is
        // built by gc_operation_block, numbers and quotes only.
        if (gcOperationProvider_) {
            const std::string operation = gcOperationProvider_();
            if (!operation.empty() && operation.rfind("\"cs_operation\"", 0) == 0) {
                std::fputs(operation.c_str(), f);
            }
        }

        if (gcVoucherProvider_) {
            const std::string voucher = gcVoucherProvider_();
            if (!voucher.empty()
                && voucher.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=") == std::string::npos) {
                std::fprintf(f, "\"cs_voucher\"\n{\n\t\"v\"\t\t\"%s\"\n}\n", voucher.c_str());
            }
        }

        // C9: writer stamp — both writers tag their files so each side
        // recognises its own writes exactly; csgo_gc ignores the unknown block.
        // M19: plus the entry count (see open_entry). Last in the file: the
        // elision fingerprint is everything before it (gc_document_body).
        std::fprintf(f, "\"cs_meta\"\n{\n\t\"writer\"\t\t\"launcher\"\n\t\"nonce\"\t\t\"%lu\"\n\t\"item_count\"\t\t\"%zu\"\n}\n",
            next_gc_write_nonce(), entriesWritten);

        const GcCommitOutcome outcome = commit_gc_inventory_document(f, tmpPath, path);
        if (outcome == GcCommitOutcome::Failed) {
            // Nothing changed on disk, so nothing about our bookkeeping may
            // change either: the known-set, baseline flag and mtime all still
            // describe the PREVIOUS (intact) file.
            debug_log("write_gc_inventory: commit FAILED, previous inventory.txt left intact");
            return false;
        }

        // Identical to what the caller emitted last time, so the ids it just
        // computed are the ids already on disk.
        lastWrittenGcItemIds_ = std::move(writtenIds);
        // The file now holds the launcher's own state, so importing from it is
        // safe again. Every rewrite path (startup baseline, persist_state,
        // adopt_db_inventory) funnels through here.
        gcInventoryBaselineWritten_ = true;

        if (outcome == GcCommitOutcome::Elided) {
            // A2: the document did not change, so neither did the file. Leave
            // the mtime, the equality resolution and the nonce describing what
            // is actually on disk, and do not wake anything: this is a write
            // the game never needs to hear about.
            lastWrittenGcNonce_ = nonceBeforeWrite;
            return true;
        }

        // Record the timestamp of the file we just wrote so the GC->launcher sync
        // (sync_inventory_from_gc) can distinguish our own writes from writes made
        // by csgc.dll when the player performs actions in-game (trade-up
        // contracts, case unlocks, sticker application).
        std::error_code gcMtimeEc;
        lastGcInventoryMtime_ = std::filesystem::last_write_time(path, gcMtimeEc);
        lastGcInventoryMtimeValid_ = !gcMtimeEc;
        gcEqualityCheckedValid_ = false;  // 4.5: a new write, a new collision to resolve

        // Notify the coordinator to close GC client WebSocket connections so
        // csgc.dll reconnects and re-reads the updated inventory.txt live.
        if (onInventoryWritten_) {
            onInventoryWritten_();
        }

        return true;
    }

    // ------------------------------------------------------------------
    // The (def_index, paint_kit) -> catalog mapping moved to
    // src/gc_item_mapping.cpp (2026-08-30, the mint work) because the HOST
    // needs the same answers when it stores a rolled item, and two converters
    // would have meant two answers -- diverging first on the Doppler family,
    // which is exactly where an item goes missing.
    //
    // These stay as forwarders: eighteen call sites in this header and in
    // gui_app.cpp name them, and renaming those is a different change.
    // ------------------------------------------------------------------
    static const std::unordered_map<std::uint64_t, const cs::ItemCatalogEntry*>& gc_reverse_lookup()
    {
        return cs::gc_reverse_lookup();
    }

    using DopplerFinish = cs::DopplerFinish;

    static const std::unordered_map<int, DopplerFinish>& doppler_finish_table()
    {
        return cs::doppler_finish_table();
    }

    static bool is_doppler_family_name(std::string_view name)
    {
        return cs::is_doppler_family_name(name);
    }

    static const std::unordered_map<int, const cs::ItemCatalogEntry*>& doppler_base_by_def()
    {
        return cs::doppler_base_by_def();
    }

    static std::string make_doppler_name(std::string_view baseName, const DopplerFinish& finish)
    {
        return cs::make_doppler_name(baseName, finish);
    }

public:  // also used by GraphicalClient's inventory image lookup
    // Reverse of make_doppler_name(): recovers the catalog base name(s) so the write
    // path can map a Doppler-phase item back to its weapon def_index. The finish is
    // appended in parentheses, so stripping it yields the base; because knife Gamma
    // Doppler phases are catalogued under the plain "| Doppler" entry, a
    // "Gamma Doppler" -> "Doppler" fallback is also offered. Empty when not a Doppler
    // name.
    static std::vector<std::string> doppler_base_name_candidates(const std::string& name)
    {
        return cs::doppler_base_name_candidates(name);
    }
private:

    // Gloves were catalogued under their paint kit's INTERNAL name ("Sport
    // Gloves | Sporty Purple") instead of the finish players actually see
    // ("Sport Gloves | Pandora's Box"). Nothing resolves those: no image sheet
    // lists them, so each one fell through to the numeric image guesser and
    // they read as gibberish in the launcher. item_catalog.hpp now carries the
    // real names (taken from items_game.txt paint_kits -> csgo_english.txt
    // description tags), and this table heals rows already stored under the old
    // name, so existing TSVs and database rows come good on load instead of
    // turning into items no catalog entry matches.
    static const std::unordered_map<std::string, std::string>& legacy_item_name_aliases()
    {
        static const std::unordered_map<std::string, std::string> aliases = {
            { "Driver Gloves | Slick Black", "Driver Gloves | Lunar Weave" },
            { "Driver Gloves | Slick Jaguar White", "Driver Gloves | Snow Leopard" },
            { "Driver Gloves | Slick Jaguar Yellow", "Driver Gloves | Queen Jaguar" },
            { "Driver Gloves | Slick Military", "Driver Gloves | Convoy" },
            { "Driver Gloves | Slick Plaid Purple", "Driver Gloves | Imperial Plaid" },
            { "Driver Gloves | Slick Red", "Driver Gloves | Crimson Weave" },
            { "Driver Gloves | Slick Rezan", "Driver Gloves | Rezan the Red" },
            { "Driver Gloves | Slick Snakeskin White", "Driver Gloves | King Snake" },
            { "Driver Gloves | Slick Snakeskin Yellow", "Driver Gloves | Diamondback" },
            { "Driver Gloves | Slick Stitched Black Orange", "Driver Gloves | Overtake" },
            { "Driver Gloves | Slick Stitched Black White", "Driver Gloves | Black Tie" },
            { "Driver Gloves | Slick Stitched Green Grey", "Driver Gloves | Racing Green" },
            { "Hand Wraps | Handwrap Camo Grey", "Hand Wraps | Spruce DDPAT" },
            { "Hand Wraps | Handwrap Fabric Houndstooth Orange", "Hand Wraps | Desert Shamagh" },
            { "Hand Wraps | Handwrap Fabric Orange Camo", "Hand Wraps | Badlands" },
            { "Hand Wraps | Handwrap Leathery", "Hand Wraps | Leather" },
            { "Hand Wraps | Handwrap Leathery Caution", "Hand Wraps | CAUTION!" },
            { "Hand Wraps | Handwrap Leathery Ducttape", "Hand Wraps | Duct Tape" },
            { "Hand Wraps | Handwrap Leathery Fabric Blue Skulls", "Hand Wraps | Cobalt Skulls" },
            { "Hand Wraps | Handwrap Leathery Fabric Geometric Blue", "Hand Wraps | Overprint" },
            { "Hand Wraps | Handwrap Leathery Fabric Giraffe", "Hand Wraps | Giraffe" },
            { "Hand Wraps | Handwrap Leathery Fabric Green Camo", "Hand Wraps | Arboreal" },
            { "Hand Wraps | Handwrap Leathery Snakeskin Orange", "Hand Wraps | Constrictor" },
            { "Hand Wraps | Handwrap Red Slaughter", "Hand Wraps | Slaughter" },
            { "Moto Gloves | Motorcycle Basic Black", "Moto Gloves | Eclipse" },
            { "Moto Gloves | Motorcycle Basic Green Orange", "Moto Gloves | Turtle" },
            { "Moto Gloves | Motorcycle Carbonfiber Red", "Moto Gloves | Blood Pressure" },
            { "Moto Gloves | Motorcycle Checker Flag Blue Green", "Moto Gloves | Finish Line" },
            { "Moto Gloves | Motorcycle Choco Boom", "Moto Gloves | POW!" },
            { "Moto Gloves | Motorcycle Commando Ksk", "Moto Gloves | 3rd Commando Company" },
            { "Moto Gloves | Motorcycle Mint Triangle", "Moto Gloves | Spearmint" },
            { "Moto Gloves | Motorcycle Mono Boom", "Moto Gloves | Boom!" },
            { "Moto Gloves | Motorcycle Smoke", "Moto Gloves | Smoke Out" },
            { "Moto Gloves | Motorcycle Triangle Blue", "Moto Gloves | Cool Mint" },
            { "Moto Gloves | Motorcycle Trigrid Blue", "Moto Gloves | Polygon" },
            { "Moto Gloves | Motorcycle Yellow Camo", "Moto Gloves | Transport" },
            { "Specialist Gloves | Specialist Ddpat Green Camo", "Specialist Gloves | Forest DDPAT" },
            { "Specialist Gloves | Specialist Emerald Web", "Specialist Gloves | Emerald Web" },
            { "Specialist Gloves | Specialist Fade", "Specialist Gloves | Fade" },
            { "Specialist Gloves | Specialist Fbi", "Specialist Gloves | Field Agent" },
            { "Specialist Gloves | Specialist Forest Brown", "Specialist Gloves | Buckshot" },
            { "Specialist Gloves | Specialist Kimono Diamonds Red", "Specialist Gloves | Crimson Kimono" },
            { "Specialist Gloves | Specialist Marble Fade", "Specialist Gloves | Marble Fade" },
            { "Specialist Gloves | Specialist Orange White", "Specialist Gloves | Foundation" },
            { "Specialist Gloves | Specialist Ricksaw Camo", "Specialist Gloves | Lt. Commander" },
            { "Specialist Gloves | Specialist Tiger Orange", "Specialist Gloves | Tiger Strike" },
            { "Specialist Gloves | Specialist Webs Red", "Specialist Gloves | Crimson Web" },
            { "Specialist Gloves | Specialist Winterhex", "Specialist Gloves | Mogul" },
            { "Sport Gloves | Sporty Black Webbing Yellow", "Sport Gloves | Omega" },
            { "Sport Gloves | Sporty Blue Pink", "Sport Gloves | Vice" },
            { "Sport Gloves | Sporty Green", "Sport Gloves | Hedge Maze" },
            { "Sport Gloves | Sporty Houndstooth Red", "Sport Gloves | Scarlet Shamagh" },
            { "Sport Gloves | Sporty Hunter", "Sport Gloves | Big Game" },
            { "Sport Gloves | Sporty Jaguar", "Sport Gloves | Nocts" },
            { "Sport Gloves | Sporty Light Blue", "Sport Gloves | Superconductor" },
            { "Sport Gloves | Sporty Military", "Sport Gloves | Arid" },
            { "Sport Gloves | Sporty Poison Frog Blue White", "Sport Gloves | Amphibious" },
            { "Sport Gloves | Sporty Poison Frog Red Green", "Sport Gloves | Bronze Morph" },
            { "Sport Gloves | Sporty Purple", "Sport Gloves | Pandora's Box" },
            { "Sport Gloves | Sporty Slingshot", "Sport Gloves | Slingshot" },
        };
        return aliases;
    }

    // Rewrites a stale catalog name in place. Returns true when it changed.
    static bool heal_legacy_item_name(std::string& name)
    {
        const auto& aliases = legacy_item_name_aliases();
        const auto found = aliases.find(name);
        if (found == aliases.end()) {
            return false;
        }
        name = found->second;
        return true;
    }

    // csgo_gc represents a standalone sticker as a generic sticker tool item
    // (def_index 1209) whose sticker kit id is carried in attribute 113. In the
    // catalog, sticker entries live in the "Stickers" collection and store the
    // sticker kit id in their defIndex field, so this maps kit id -> entry.
    static constexpr int kStickerItemDefIndex = 1209;
    static const std::unordered_map<int, const cs::ItemCatalogEntry*>& sticker_kit_lookup()
    {
        static const std::unordered_map<int, const cs::ItemCatalogEntry*> map = [] {
            std::unordered_map<int, const cs::ItemCatalogEntry*> result;
            for (const auto& entry : all_catalog_entries()) {
                if (entry.collection != std::string_view("Stickers")) continue;
                if (entry.defIndex == 0) continue;
                result.emplace(entry.defIndex, &entry); // first occurrence wins
            }
            return result;
        }();
        return map;
    }

    // Writer stamp parsed from the file's cs_meta block (C9). Absent in files
    // from pre-stamp builds: writer stays empty and nonce 0.
    struct GcFileMeta {
        std::string writer;
        unsigned long nonce = 0;
        // 21 Oct 2026: the GC that wrote the file keeps free sticker
        // placements and the added sticker slots (cs_meta "features" names
        // "placements"). A GC from before them reads the file without either
        // and writes it back without them -- see the guard in the import.
        bool knowsPlacements = false;
        // M19: the entry count the writer stamped, or -1 for a file from a
        // writer that predates the stamp.
        long long itemCount = -1;
    };

    // Minimal Valve-KeyValues reader for csgo_gc/inventory.txt. It only handles the
    // subset used by the inventory file (quoted tokens and { } blocks) and extracts
    // each item's def_index and its 6/7/8 attributes (paint kit, pattern seed, wear).
    static bool parse_gc_inventory_file(const std::filesystem::path& path,
        std::vector<InventoryItem>& out, std::vector<cs::DefaultEquip>& defaultEquipsOut,
        GcFileMeta* metaOut = nullptr)
    {
        std::FILE* f = _wfopen(path.c_str(), L"rb");
        if (!f) {
            return false;
        }
        std::string data;
        char readBuffer[4096];
        std::size_t readCount = 0;
        while ((readCount = std::fread(readBuffer, 1, sizeof(readBuffer), f)) > 0) {
            data.append(readBuffer, readCount);
        }
        std::fclose(f);

        // Tokenize into quoted strings and brace punctuation ('{' / '}').
        std::vector<std::string> tokens;
        for (std::size_t i = 0; i < data.size();) {
            const char c = data[i];
            if (c == '{' || c == '}') {
                tokens.emplace_back(1, c);
                ++i;
            } else if (c == '"') {
                std::string token;
                ++i;
                while (i < data.size() && data[i] != '"') {
                    if (data[i] == '\\' && i + 1 < data.size()) {
                        ++i; // skip escape char, keep the escaped byte
                    }
                    token.push_back(data[i]);
                    ++i;
                }
                if (i < data.size()) {
                    ++i; // consume closing quote
                }
                tokens.push_back(std::move(token));
            } else if (c == '/' && i + 1 < data.size() && data[i + 1] == '/') {
                while (i < data.size() && data[i] != '\n') {
                    ++i;
                }
            } else {
                ++i; // whitespace or unquoted noise (unused by this format)
            }
        }

        struct KvNode {
            std::string key;
            std::string value;
            std::vector<KvNode> children;
            bool leaf = true;
        };

        std::size_t pos = 0;
        std::function<std::vector<KvNode>()> parseBlock = [&]() {
            std::vector<KvNode> nodes;
            while (pos < tokens.size() && tokens[pos] != "}") {
                KvNode node;
                node.key = tokens[pos++];
                if (pos < tokens.size() && tokens[pos] == "{") {
                    ++pos; // consume '{'
                    node.children = parseBlock();
                    node.leaf = false;
                } else if (pos < tokens.size()) {
                    node.value = tokens[pos++];
                    node.leaf = true;
                }
                nodes.push_back(std::move(node));
            }
            if (pos < tokens.size() && tokens[pos] == "}") {
                ++pos; // consume '}'
            }
            return nodes;
        };
        const std::vector<KvNode> roots = parseBlock();

        // Locate the "items" block. The launcher writes it at the root; csgc.dll
        // nests it under an "inventory" root, so search recursively.
        std::function<const KvNode*(const std::vector<KvNode>&)> findItems =
            [&](const std::vector<KvNode>& nodes) -> const KvNode* {
                for (const auto& node : nodes) {
                    if (!node.leaf && node.key == "items") {
                        return &node;
                    }
                }
                for (const auto& node : nodes) {
                    if (!node.leaf) {
                        if (const KvNode* found = findItems(node.children)) {
                            return found;
                        }
                    }
                }
                return nullptr;
            };
        const KvNode* itemsNode = findItems(roots);
        if (!itemsNode) {
            return false;
        }

        // C9: writer stamp — a top-level block in files from stamp-aware builds.
        if (metaOut != nullptr) {
            for (const auto& node : roots) {
                if (node.leaf || node.key != "cs_meta") {
                    continue;
                }
                for (const auto& field : node.children) {
                    if (field.leaf && field.key == "writer") {
                        metaOut->writer = field.value;
                    } else if (field.leaf && field.key == "nonce") {
                        metaOut->nonce = std::strtoul(field.value.c_str(), nullptr, 10);
                    } else if (field.leaf && field.key == "item_count") {
                        metaOut->itemCount = std::strtoll(field.value.c_str(), nullptr, 10);
                    } else if (field.leaf && field.key == "features") {
                        metaOut->knowsPlacements = field.value.find("placements") != std::string::npos;
                    }
                }
                break;
            }
        }
        // M19: a file whose entries do not add up to the count its writer
        // stamped is INCOMPLETE -- however it got that way -- and is not a
        // smaller inventory. Refused like a parse failure: the caller retries
        // on the next tick, and adopts nothing from this read.
        {
            long long stampedCount = -1;
            for (const auto& node : roots) {
                if (node.leaf || node.key != "cs_meta") {
                    continue;
                }
                for (const auto& field : node.children) {
                    if (field.leaf && field.key == "item_count") {
                        stampedCount = std::strtoll(field.value.c_str(), nullptr, 10);
                    }
                }
                break;
            }
            if (stampedCount >= 0) {
                long long entries = 0;
                for (const auto& itemNode : itemsNode->children) {
                    if (!itemNode.leaf) {
                        ++entries;
                    }
                }
                if (entries != stampedCount) {
                    debug_log("GC sync: inventory.txt is incomplete (" + std::to_string(entries) +
                              " entries parsed, writer stamped " + std::to_string(stampedCount) +
                              "); not adopting this read");
                    return false;
                }
            }
        }

        // csgo_gc's default_equips block (stock-weapon loadout choices, e.g.
        // M4A1-S vs M4A4) — sibling of "items" in the game-written file.
        defaultEquipsOut.clear();
        std::function<const KvNode*(const std::vector<KvNode>&)> findDefaults =
            [&](const std::vector<KvNode>& nodes) -> const KvNode* {
                for (const auto& node : nodes) {
                    if (!node.leaf && node.key == "default_equips") {
                        return &node;
                    }
                }
                for (const auto& node : nodes) {
                    if (!node.leaf) {
                        if (const KvNode* found = findDefaults(node.children)) {
                            return found;
                        }
                    }
                }
                return nullptr;
            };
        if (const KvNode* defaultsNode = findDefaults(roots)) {
            for (const auto& defaultNode : defaultsNode->children) {
                if (defaultNode.leaf) {
                    continue;
                }
                cs::DefaultEquip defaultEquip;
                defaultEquip.itemDefinition = std::atoi(defaultNode.key.c_str());
                for (const auto& field : defaultNode.children) {
                    if (field.leaf && field.key == "class_id") {
                        defaultEquip.classId = std::atoi(field.value.c_str());
                    } else if (field.leaf && field.key == "slot_id") {
                        defaultEquip.slotId = std::atoi(field.value.c_str());
                    }
                }
                defaultEquipsOut.push_back(defaultEquip);
            }
        }

        // The (def_index, paint_kit) reverse lookup is warmed here rather than
        // consulted here: gc_item_from_attributes owns the lookup now, and
        // touching the table once outside the loop keeps its first-use
        // construction off whichever item happens to be first.
        (void)gc_reverse_lookup();
        for (const auto& itemNode : itemsNode->children) {
            if (itemNode.leaf) {
                continue;
            }

            int defIndex = 0;
            int paintKit = 0;
            int paintSeed = 0;
            float wear = 0.0F;
            int quality = 0;
            int origin = 0;
            // The in-game backpack SLOT. See InventoryItem::gcSlot: this is the
            // one field in the file that is the PLAYER's answer rather than the
            // launcher's, because dragging an item is what changes it.
            unsigned int gcSlot = 0;
            int gameRarity = 0;
            int tournamentEventId = 0;
            int killEaterCount = -1;
            int musicId = 0;  // attribute 166: which music kit a def 1314 item is
            int stickerSlots[cs::kGcStickerSlots] = {};
            float stickerWearSlots[cs::kGcStickerSlots] = {};
            cs::StickerPlacement stickerPlacements[cs::kGcStickerSlots] = {};
            std::vector<cs::EquippedSlot> equippedState;
            std::string customName;
            // M24: the host's identity for the entry, when the writer knew it
            // (csgo_gc writes it for every item it holds a uid for; this
            // launcher writes it for every item it holds). Empty = an entry
            // from an older DLL, bound by fingerprint below as before.
            std::string fileClientUid;
            // When the player got it, as the file says (20 Oct 2026): what
            // this launcher wrote for its own items, or what csgo_gc stamped
            // on an item made in game. 0 = an older writer, unknown.
            long long fileAcquiredAt = 0;
            unsigned int casketLow = 0;
            unsigned int casketHigh = 0;
            long long casketModDate = 0;
            for (const auto& field : itemNode.children) {
                if (field.leaf && field.key == "acquired") {
                    fileAcquiredAt = std::strtoll(field.value.c_str(), nullptr, 10);
                } else if (field.leaf && field.key == "inventory") {
                    // Bit 30 marks an item the player has not acknowledged yet
                    // (InventoryUnacknowledgedMask in the GC's gc_const_csgo.h).
                    // While it is set the low bits are the ACQUISITION TYPE, not
                    // a slot -- reading them as one would file a fresh unbox at
                    // slot 8 and call it the player's choice. So an
                    // unacknowledged item reports no slot at all, and keeps
                    // sorting by acquisition time until the game gives it one.
                    constexpr unsigned int kGcUnacknowledgedMask = 1u << 30;
                    const unsigned int raw =
                        static_cast<unsigned int>(std::strtoul(field.value.c_str(), nullptr, 10));
                    gcSlot = (raw & kGcUnacknowledgedMask) != 0 ? 0u : (raw & ~kGcUnacknowledgedMask);
                } else if (field.leaf && field.key == "def_index") {
                    defIndex = std::atoi(field.value.c_str());
                } else if (field.leaf && field.key == "quality") {
                    quality = std::atoi(field.value.c_str());
                } else if (field.leaf && field.key == "origin") {
                    // CSOEconItem origin: how the item was acquired. csgo_gc stamps
                    // 8 on unboxes and 4 on trade-ups; carry it so the database
                    // records the real provenance instead of "launcher".
                    origin = std::atoi(field.value.c_str());
                } else if (field.leaf && field.key == "rarity") {
                    gameRarity = std::atoi(field.value.c_str());
                } else if (field.leaf && field.key == "custom_name") {
                    customName = field.value;
                } else if (field.leaf && field.key == "cs_uid") {
                    if (field.value.size() == 32 &&
                        std::all_of(field.value.begin(), field.value.end(), [](char c) {
                            return std::isxdigit(static_cast<unsigned char>(c)) != 0;
                        })) {
                        fileClientUid = field.value;
                    }
                } else if (!field.leaf && field.key == "equipped_state") {
                    // Where this item is equipped: entries are "<class>" "<slot>".
                    for (const auto& equippedNode : field.children) {
                        if (equippedNode.leaf) {
                            equippedState.push_back(cs::EquippedSlot{
                                std::atoi(equippedNode.key.c_str()),
                                std::atoi(equippedNode.value.c_str())});
                        }
                    }
                } else if (!field.leaf && field.key == "sticker_placements") {
                    // Where each sticker was placed (csgo_gc free sticker
                    // placement): "<slot>" "<across> <up> <rotate> <size>".
                    for (const auto& placementNode : field.children) {
                        if (!placementNode.leaf) {
                            continue;
                        }
                        const int slot = std::atoi(placementNode.key.c_str());
                        if (slot < 0 || slot >= cs::kGcStickerSlots) {
                            continue;
                        }
                        std::string values = placementNode.value;
                        std::replace(values.begin(), values.end(), ' ', ':');
                        cs::StickerPlacement placement;
                        if (cs::parse_sticker_placement_values(values.c_str(), placement)) {
                            stickerPlacements[slot] = placement;
                        }
                    }
                } else if (!field.leaf && field.key == "attributes") {
                    for (const auto& attr : field.children) {
                        if (!attr.leaf) {
                            continue;
                        }
                        const double value = std::atof(attr.value.c_str());
                        if (attr.key == "6") {
                            paintKit = static_cast<int>(value + 0.5);
                        } else if (attr.key == "7") {
                            paintSeed = static_cast<int>(value + 0.5);
                        } else if (attr.key == "8") {
                            wear = static_cast<float>(value);
                        } else if (attr.key == "80") {
                            // kill eater (StatTrak kill count)
                            killEaterCount = static_cast<int>(value + 0.5);
                        } else if (attr.key == "137") {
                            tournamentEventId = static_cast<int>(value + 0.5);
                        } else if (attr.key == "166") {
                            musicId = static_cast<int>(value + 0.5);
                        } else if (attr.key == "272") {
                            casketLow = static_cast<unsigned int>(value + 0.5);
                        } else if (attr.key == "273") {
                            casketHigh = static_cast<unsigned int>(value + 0.5);
                        } else if (attr.key == "271") {
                            casketModDate = static_cast<long long>(value + 0.5);
                        } else {
                            // The sticker slots: ten of them (kGcStickerSlots),
                            // kit id at gc_sticker_attribute(N) and scrape wear
                            // one above it.
                            const int key = std::atoi(attr.key.c_str());
                            for (int slot = 0; slot < cs::kGcStickerSlots; ++slot) {
                                if (key == cs::gc_sticker_attribute(slot)) {
                                    stickerSlots[slot] = static_cast<int>(value + 0.5);
                                    break;
                                }
                                if (key == cs::gc_sticker_attribute(slot, true)) {
                                    stickerWearSlots[slot] = static_cast<float>(value);
                                    break;
                                }
                            }
                        }
                    }
                }
            }

            if (defIndex == 0) {
                continue;
            }

            // Storage units (def_index 1201) carry no paint kit and are not in
            // the reverse lookup; build them explicitly so they (and their
            // custom names) survive the round-trip.
            if (defIndex == 1201) {
                InventoryItem casketItem;
                const unsigned long long rawCasketId = std::strtoull(itemNode.key.c_str(), nullptr, 10);
                casketItem.gcItemId = rawCasketId;
                casketItem.itemId = rawCasketId <= 0x7FFFFFFFULL ? static_cast<int>(rawCasketId) : 0;
                casketItem.itemName = "Storage Unit";
                casketItem.acquiredAt = casketModDate > 0 ? static_cast<std::time_t>(casketModDate) : now_epoch();
                casketItem.rarity = RarityTier::Consumer;
                casketItem.collectionName = "Tools";
                casketItem.itemType = cs::InventoryItemType::Case;
                casketItem.nameTag = customName;
                casketItem.origin = origin;
                casketItem.fileSourced = true;
                casketItem.clientUid = fileClientUid;  // M24
                out.push_back(std::move(casketItem));
                continue;
            }

            // Standalone sticker items (def_index 1209) are identified by their
            // sticker kit id (attribute 113), not a paint kit. Map that kit id to
            // the catalog so stickers unboxed from capsules are preserved.
            if (defIndex == kStickerItemDefIndex) {
                const int stickerKitId = stickerSlots[0];
                const auto stickerIt = sticker_kit_lookup().find(stickerKitId);
                if (stickerIt == sticker_kit_lookup().end()) {
                    continue; // unknown sticker kit
                }
                const cs::ItemCatalogEntry* stickerEntry = stickerIt->second;
                InventoryItem stickerItem;
                const unsigned long long rawStickerId = std::strtoull(itemNode.key.c_str(), nullptr, 10);
                stickerItem.gcItemId = rawStickerId;
                stickerItem.itemId = rawStickerId <= 0x7FFFFFFFULL ? static_cast<int>(rawStickerId) : 0;
                stickerItem.itemName = std::string(stickerEntry->name);
                stickerItem.acquiredAt = now_epoch();
                stickerItem.floatValue = 0.0F;
                // The generated catalog tags every sticker as Consumer, so trust the
                // rarity csgo_gc wrote (mapped from game rarity 1-7) instead. This
                // keeps the correct sticker grade across saves and restarts.
                stickerItem.rarity = gameRarity > 0
                    ? static_cast<RarityTier>(std::min(std::max(gameRarity - 1, 0), 6))
                    : stickerEntry->rarity;
                stickerItem.collectionName = std::string(stickerEntry->collection);
                stickerItem.itemType = cs::InventoryItemType::Sticker;
                stickerItem.casketId = static_cast<long long>(casketHigh);
                stickerItem.origin = origin;
                stickerItem.fileSourced = true;
                stickerItem.clientUid = fileClientUid;  // M24
                out.push_back(std::move(stickerItem));
                continue;
            }

            // ONE mapping, shared with the host (src/gc_item_mapping.cpp).
            // The tuple this parser just read out of inventory.txt is exactly
            // the tuple the host's mint service hands the same function after
            // a roll -- which is the point: a catalog gap now shows up on both
            // paths at once instead of only on whichever one somebody tested.
            cs::GcItemAttributes attributes;
            attributes.gcItemId = std::strtoull(itemNode.key.c_str(), nullptr, 10);
            // The launcher's own injected case keys live at 1e9+ (see
            // write_gc_inventory). They come straight back in every game
            // file, are never items, and were the "DROPPING unknown item
            // (def_index=1365 ...)" lines that ran to thousands per session
            // and buried every real diagnostic. Skipped here, silently.
            if (attributes.gcItemId >= 1000000000ULL && attributes.gcItemId < 2000000000ULL) {
                continue;
            }
            attributes.defIndex = defIndex;
            attributes.paintKit = paintKit;
            attributes.paintSeed = paintSeed;
            attributes.wear = wear;
            attributes.quality = quality;
            attributes.origin = origin;
            attributes.gcSlot = gcSlot;
            attributes.tournamentEventId = tournamentEventId;
            attributes.killEaterCount = killEaterCount;
            attributes.musicId = musicId;
            for (int slotIndex = 0; slotIndex < cs::kGcStickerSlots; ++slotIndex) {
                attributes.stickerSlots[slotIndex] = stickerSlots[slotIndex];
                attributes.stickerWearSlots[slotIndex] = stickerWearSlots[slotIndex];
                attributes.stickerPlacements[slotIndex] = stickerPlacements[slotIndex];
            }
            attributes.customName = customName;
            attributes.equippedState = std::move(equippedState);
            // csgo_gc composes runtime ids as (file_key << 32) | account_id;
            // the high half of the casket reference is therefore the casket's
            // launcher-local item id — the only stable half across sessions.
            attributes.casketId = static_cast<long long>(casketHigh);
            attributes.fileSourced = true;

            InventoryItem item;
            std::string dropReason;
            if (!cs::gc_item_from_attributes(attributes, item, &dropReason)) {
                if (dropReason.rfind("keys are", 0) == 0) {
                    continue;  // keys are auto-injected per case; never stored
                }
                // Never silent: an unresolvable (def_index, paint_kit) is a
                // catalog coverage gap, and the next launcher rewrite erases the
                // item from the game - exactly how unboxed Bloodhound/Hydra/
                // Broken Fang gloves used to vanish.
                //
                // But never a flood either. The same unknown item is re-dropped
                // on EVERY import pass, and the game rewrites its file constantly
                // while running -- one session produced 9,787 copies of this line,
                // burying every other diagnostic. Log each (def_index, paint_kit)
                // the first time, then a running count every 500th.
                static std::mutex droppedLogMutex;
                static std::unordered_map<std::uint64_t, int> droppedLogCounts;
                const std::uint64_t key =
                    (static_cast<std::uint64_t>(static_cast<std::uint32_t>(defIndex)) << 32) |
                    static_cast<std::uint32_t>(paintKit);
                int occurrences = 0;
                {
                    std::lock_guard<std::mutex> droppedLock(droppedLogMutex);
                    occurrences = ++droppedLogCounts[key];
                }
                if (occurrences == 1 || occurrences % 500 == 0) {
                    debug_log("GC import: DROPPING unknown item (" + dropReason +
                              (occurrences == 1
                                   ? std::string()
                                   : "; dropped " + std::to_string(occurrences) + " times this session") +
                              ")");
                }
                continue;
            }

            // A base weapon with nothing on it is not an item: it is the stock
            // gun, which the player has anyway. The GC destroys the clone when
            // its last sticker is scraped, but a clone that was rewritten at
            // the wrong rarity before that fix survived the scrape as a bare
            // duplicate. Leaving it out here is what retires it -- the next
            // rewrite no longer lists it, and the game drops it on reload.
            if (is_base_weapon(item) && item.nameTag.empty() &&
                std::all_of(item.stickerKits.begin(), item.stickerKits.end(),
                            [](int kit) { return kit == 0; })) {
                continue;
            }

            // The parser's own answer for the local id: gc_item_from_attributes
            // fills it from the file key when it fits, and the caller assigns a
            // fresh one from the launcher band when it does not.
            item.clientUid = fileClientUid;  // M24
            // An item this launcher already holds keeps its own acquisition
            // time at the merge (the launcher is the authority for those);
            // one it has never seen -- made in game -- takes the game's stamp
            // rather than "now", so it sorts where it was really acquired.
            if (fileAcquiredAt > 0 && fileAcquiredAt < 4102444800LL) {
                item.acquiredAt = static_cast<std::time_t>(fileAcquiredAt);
            }
            out.push_back(std::move(item));
        }

        return true;
    }

    // Tournament events that have at least two team stickers and one event-logo
    // sticker, i.e. enough for the customary 2 team + 1 logo souvenir loadout.
    static const std::vector<int>& souvenir_eligible_events()
    {
        static const std::vector<int> events = [] {
            std::vector<int> result;
            for (const auto& pair : cs::tournament_sticker_table()) {
                if (pair.second.teamKits.size() >= 2 && !pair.second.logoKits.empty()) {
                    result.push_back(pair.first);
                }
            }
            std::sort(result.begin(), result.end());
            return result;
        }();
        return events;
    }

    // Applies a souvenir sticker loadout to an item from a specific tournament:
    // two distinct random team stickers (slots 0-1) and one event logo (slot 2).
    void apply_tournament_stickers(InventoryItem& item, const cs::TournamentStickerKits& kits)
    {
        const std::vector<int>& teams = kits.teamKits;
        const std::vector<int>& logos = kits.logoKits;

        item.stickerKits.clear();
        // A1: wears are assigned alongside the kits. The writer emits a wear
        // attribute for EVERY sticker it writes (csgo_gc treats a missing wear
        // as "patch" and scrapes the sticker off), so a kit list with no wear
        // list came back from the game as a wear list of zeros — and the
        // comparator, which compares the two vectors exactly, called that a
        // change. One spurious full adopt per souvenir, every session.
        item.stickerWears.clear();
        item.stickerPlacements.clear();  // a souvenir's stickers sit on their slots' own spots
        if (teams.size() >= 2) {
            const int first = random_int(0, static_cast<int>(teams.size()) - 1);
            int second = random_int(0, static_cast<int>(teams.size()) - 2);
            if (second >= first) {
                ++second; // ensure a distinct second team sticker
            }
            item.stickerKits.push_back(teams[first]);
            item.stickerKits.push_back(teams[second]);
        } else if (teams.size() == 1) {
            item.stickerKits.push_back(teams[0]);
        }
        if (!logos.empty()) {
            item.stickerKits.push_back(logos[random_int(0, static_cast<int>(logos.size()) - 1)]);
        }
        item.stickerWears.assign(item.stickerKits.size(), 0.0F);
    }

    // Ensures a souvenir skin has stickers that match ITS OWN tournament. csgo_gc
    // now stamps the tournament id (attribute 137) on souvenirs unboxed from
    // packages, so when the item already carries a tournament id we honour it and
    // only ever apply stickers from that tournament -- never reassign it to a
    // random event, which previously produced stickers from a different tournament.
    // Only when there is no tournament id at all do we pick a random eligible event.
    // The chosen event id and stickers are persisted, so they stay stable.
    void assign_souvenir_stickers(InventoryItem& item)
    {
        const auto& table = cs::tournament_sticker_table();

        // Honour a tournament id supplied by csgo_gc: apply matching stickers only.
        if (item.tournamentEventId > 0) {
            auto entry = table.find(item.tournamentEventId);
            if (entry == table.end()) {
                return; // no sticker data for this tournament: leave the item as-is
            }
            apply_tournament_stickers(item, entry->second);
            return;
        }

        // No tournament id: pick a random event that has a full team + logo set and
        // tag the item so its tournament and stickers stay consistent.
        const std::vector<int>& eligible = souvenir_eligible_events();
        if (eligible.empty()) {
            return;
        }
        item.tournamentEventId = eligible[random_int(0, static_cast<int>(eligible.size()) - 1)];
        auto entry = table.find(item.tournamentEventId);
        if (entry == table.end()) {
            return;
        }
        apply_tournament_stickers(item, entry->second);
    }

    PlayerProfile* find_mutable_player_by_id(int playerId)
    {
        for (auto& player : players_) {
            if (player.playerId == playerId) {
                return &player;
            }
        }
        return nullptr;
    }

    InventoryItem create_item(const std::string& name, RarityTier rarity, const std::string& collection, float floatValue, int paintSeed = 0)
    {
        InventoryItem item;
        item.itemId = allocate_local_item_id();
        item.itemName = name;
        item.acquiredAt = now_epoch();
        item.floatValue = floatValue;
        item.rarity = rarity;
        item.collectionName = collection;
        item.paintSeed = paintSeed;
        // Stickers, cases/capsules, graffiti, agents, keys and music kits have
        // no wear float or pattern ID; store their real type and zero both.
        item.itemType = effective_item_type(item);
        if (item.itemType != cs::InventoryItemType::Skin) {
            item.floatValue = 0.0F;
            item.paintSeed = 0;
        }
        // A1: the single mint point, so every launcher-created item is born
        // with the values the GC file will carry. Runs after the non-skin
        // zeroing above, and is a no-op for anything the writer does not emit a
        // paint kit for.
        normalize_gc_derived_fields(item);
        return item;
    }

    std::string issue_invite_code(int ownerPlayerId)
    {
        std::ostringstream builder;
        builder << "CS" << ownerPlayerId << "-" << std::setw(4) << std::setfill('0') << nextInviteCodeSequence_++;

        InviteCode inviteCode;
        inviteCode.code = builder.str();
        inviteCode.ownerPlayerId = ownerPlayerId;
        inviteCode.createdAt = now_epoch();
        inviteCodes_.push_back(inviteCode);
        return inviteCode.code;
    }

    InviteCode* find_mutable_invite_code(const std::string& code)
    {
        const std::string key = lower_copy(code);
        for (auto& inviteCode : inviteCodes_) {
            if (lower_copy(inviteCode.code) == key) {
                return &inviteCode;
            }
        }
        return nullptr;
    }

    void add_friend_request_if_missing(int fromPlayerId, int toPlayerId)
    {
        if (fromPlayerId == 0 || toPlayerId == 0 || fromPlayerId == toPlayerId) {
            return;
        }

        PlayerProfile* sender = find_mutable_player_by_id(fromPlayerId);
        PlayerProfile* receiver = find_mutable_player_by_id(toPlayerId);
        if (!sender || !receiver || vector_contains(sender->friendIds, toPlayerId)) {
            return;
        }

        const bool alreadyPending = std::any_of(pendingFriendRequests_.begin(), pendingFriendRequests_.end(), [fromPlayerId, toPlayerId](const FriendRequest& request) {
            return request.fromPlayerId == fromPlayerId && request.toPlayerId == toPlayerId;
        });
        if (!alreadyPending) {
            pendingFriendRequests_.push_back(FriendRequest{fromPlayerId, toPlayerId, now_epoch()});
        }
    }

    void record_invitation(int inviterId, int inviteeId, const std::string& code, std::time_t createdAt, std::time_t redeemedAt)
    {
        PlayerProfile* inviter = find_mutable_player_by_id(inviterId);
        PlayerProfile* invitee = find_mutable_player_by_id(inviteeId);
        if (!inviter || !invitee) {
            return;
        }

        invitee->invitedByPlayerId = inviterId;
        if (!vector_contains(inviter->invitedPlayerIds, inviteeId)) {
            inviter->invitedPlayerIds.push_back(inviteeId);
        }

        InviteCode inviteCode;
        inviteCode.code = code;
        inviteCode.ownerPlayerId = inviterId;
        inviteCode.redeemed = true;
        inviteCode.redeemedByPlayerId = inviteeId;
        inviteCode.createdAt = createdAt;
        inviteCode.redeemedAt = redeemedAt;
        inviteCodes_.push_back(inviteCode);
    }

    PlayerProfile make_player(const std::string& email, const std::string& username, const std::string& password, int strikeRating)
    {
        PlayerProfile profile;
        profile.playerId = nextPlayerId_++;
        profile.email = email;
        profile.password = password;
        profile.username = username;
        profile.strikeRating = strikeRating;
        playerIdByEmail_[lower_copy(email)] = profile.playerId;
        playerIdByUsername_[lower_copy(username)] = profile.playerId;
        return profile;
    }

    void add_auto_friend_request(int newPlayerId)
    {
        if (communityCaptainId_ != 0) {
            pendingFriendRequests_.push_back(FriendRequest{communityCaptainId_, newPlayerId, now_epoch()});
        }
    }

    void ensure_player_has_activity(PlayerProfile& player)
    {
        if (player.friendIds.empty() && communityCaptainId_ != 0 && player.playerId != communityCaptainId_) {
            const bool alreadyPending = std::any_of(pendingFriendRequests_.begin(), pendingFriendRequests_.end(), [&](const FriendRequest& request) {
                return request.fromPlayerId == communityCaptainId_ && request.toPlayerId == player.playerId;
            });
            if (!alreadyPending) {
                pendingFriendRequests_.push_back(FriendRequest{communityCaptainId_, player.playerId, now_epoch()});
                persist_state();
            }
        }
    }

    bool spend_money(PlayerProfile& player, long long cost)
    {
        if (player.walletBalanceCents < cost) {
            return false;
        }
        player.walletBalanceCents -= cost;
        return true;
    }

    float random_float(float minValue, float maxValue)
    {
        std::uniform_real_distribution<float> distribution(minValue, maxValue);
        return distribution(randomEngine_);
    }

    int random_int(int minValue, int maxValue)
    {
        std::uniform_int_distribution<int> distribution(minValue, maxValue);
        return distribution(randomEngine_);
    }
};

}  // namespace cs
