#include "csgo_project/mint_service.hpp"

#include "csgo_project/gc_item_mapping.hpp"
#include "csgo_project/launcher_log.hpp"

#include <cstdio>
#include <ctime>
#include <sstream>

// The launcher's CMake defines this as 1 (admin build, mint library found) or
// 0 (player build, or admin build without the library). A VALUE test, not a
// defined() test: `CS_HAVE_GC_MINT=0` is the player build saying "definitely
// not", and defined() would read that as yes.
#ifndef CS_HAVE_GC_MINT
#define CS_HAVE_GC_MINT 0
#endif

#if CS_HAVE_GC_MINT
#include "mint_platform_host.h"
#include "mint_roll.h"
#endif

namespace cs {

namespace {

#if CS_HAVE_GC_MINT

GcMint::Engine& engine()
{
    static GcMint::Engine instance;
    return instance;
}

// GcMint::Item -> the launcher's InventoryItem, through the ONE mapping.
bool to_inventory_item(const GcMint::Item& rolled, const std::string& clientUid,
                       InventoryItem& itemOut, std::string& errorOut)
{
    GcItemAttributes attributes;
    attributes.defIndex = static_cast<int>(rolled.defIndex);
    attributes.paintKit = static_cast<int>(rolled.paintKit);
    attributes.paintSeed = static_cast<int>(rolled.paintSeed);
    attributes.wear = rolled.wear;
    attributes.quality = static_cast<int>(rolled.quality);
    attributes.origin = static_cast<int>(rolled.origin);
    attributes.tournamentEventId = static_cast<int>(rolled.tournamentEventId);
    attributes.killEaterCount = rolled.statTrakCount;
    // A music kit is item 1314; which kit it is rides in the music id.
    attributes.musicId = static_cast<int>(rolled.musicDefIndex);
    for (std::size_t slot = 0; slot < rolled.stickerKits.size() && slot < 5; ++slot) {
        attributes.stickerSlots[slot] = static_cast<int>(rolled.stickerKits[slot]);
        attributes.stickerWearSlots[slot] =
            slot < rolled.stickerWears.size() ? rolled.stickerWears[slot] : 0.0F;
    }
    attributes.fileSourced = false;

    std::string dropReason;
    if (!gc_item_from_attributes(attributes, itemOut, &dropReason)) {
        // The roll produced something the launcher's catalog cannot name. That
        // is a coverage gap, and on THIS path it must fail the mint: storing an
        // item nobody can display, price or trade is worse than refusing the
        // unbox, and the player still has their case.
        errorOut = "the host rolled an item its catalog does not know (" + dropReason + ")";
        return false;
    }

    itemOut.clientUid = clientUid;
    itemOut.acquiredAt = std::time(nullptr);
    itemOut.dbItemId = 0;
    itemOut.gcItemId = 0;   // the game allocates its own id when it draws this
    itemOut.itemId = 0;
    itemOut.fileSourced = false;
    return true;
}

std::string join_uints(const std::vector<std::uint32_t>& values)
{
    std::ostringstream out;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i != 0) {
            out << ',';
        }
        out << values[i];
    }
    return out.str();
}

std::string join_floats(const std::vector<float>& values)
{
    std::ostringstream out;
    char buffer[32];
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i != 0) {
            out << ',';
        }
        std::snprintf(buffer, sizeof(buffer), "%.6f", values[i]);
        out << buffer;
    }
    return out.str();
}

// The GCITEM line, built straight from the ROLL -- not from the InventoryItem.
//
// That direction matters. The roll knows the exact paint kit, the exact
// tournament event and the exact sticker slots; the InventoryItem knows a
// catalog name, and the catalog collapses the whole Doppler family onto one
// entry. Going through the name would hand the game back a Phase 1 when it
// rolled a Sapphire.
std::string to_gc_item_line(const GcMint::Item& rolled, const std::string& clientUid,
                            long long dbItemId, int unacknowledgedType)
{
    char wear[32];
    std::snprintf(wear, sizeof(wear), "%.6f", rolled.wear);

    std::ostringstream out;
    out << "GCITEM"
        << '\t' << rolled.defIndex
        << '\t' << rolled.paintKit
        << '\t' << rolled.paintSeed
        << '\t' << wear
        << '\t' << rolled.rarity
        << '\t' << rolled.quality
        << '\t' << rolled.origin
        << '\t' << rolled.statTrakCount
        << '\t' << rolled.tournamentEventId
        << '\t' << (rolled.souvenir ? 1 : 0)
        << '\t' << join_uints(rolled.stickerKits)
        << '\t' << join_floats(rolled.stickerWears)
        << '\t' << rolled.musicDefIndex
        << '\t' << rolled.sprayTintId
        << '\t' << unacknowledgedType
        << '\t' << clientUid
        << '\t' << dbItemId;
    return out.str();
}

// UnacknowledgedType, from csgo_gc/gc_const_csgo.h. Duplicated as named
// constants rather than including that header: it drags in the whole protobuf
// set, and these five values are persisted wire values that have never moved.
constexpr int kUnacknowledgedPurchased = 4;
constexpr int kUnacknowledgedFoundInCrate = 5;
constexpr int kUnacknowledgedGifted = 6;
constexpr int kUnacknowledgedRecycling = 17;

bool to_roll_input(const InventoryItem& item, GcMint::Input& inputOut, std::string& errorOut)
{
    GcItemAttributes attributes;
    std::string reason;
    if (!gc_attributes_from_item(item, attributes, &reason)) {
        errorOut = reason;
        return false;
    }

    inputOut = GcMint::Input{};
    inputOut.defIndex = static_cast<std::uint32_t>(attributes.defIndex);
    inputOut.paintKit = static_cast<std::uint32_t>(attributes.paintKit);
    inputOut.wear = item.floatValue;
    inputOut.rarity = static_cast<std::uint32_t>(static_cast<int>(item.rarity));
    inputOut.quality = static_cast<std::uint32_t>(attributes.quality);
    inputOut.statTrak = item.statTrakCount >= 0;
    inputOut.souvenir = item.souvenir;
    return true;
}

#endif  // CS_HAVE_GC_MINT

}  // namespace

MintService& MintService::instance()
{
    static MintService service;
    return service;
}

void MintService::install_logger()
{
#if CS_HAVE_GC_MINT
    // 8 Nov 2026: the GC's case code prints one "CASE OPENING: rarity N
    // weight W" line for every rarity of every case it opens. On the host,
    // with quick open doing thousands at a time, that was nearly four million
    // log lines (about 400 MB) in under two hours, all written to the VPS
    // disk while the player's request held the host lock. Those lines are
    // left out here; every other GC line still goes to the log.
    GcMintHost::SetLogSink([](const std::string& line) {
        if (line.rfind("mint: CASE OPENING: rarity ", 0) == 0) {
            return;
        }
        log_debug("mint", line);
    });
#endif
}

bool MintService::available() const
{
#if CS_HAVE_GC_MINT
    return engine().Loaded();
#else
    return false;
#endif
}

const std::string& MintService::status() const
{
    return status_;
}

std::string MintService::schema_hash() const
{
#if CS_HAVE_GC_MINT
    return engine().SchemaHash();
#else
    return std::string();
#endif
}

MintService::Info MintService::info() const
{
    Info info;
#if CS_HAVE_GC_MINT
    info.builtIn = true;
#endif
    info.loaded = available();
    info.status = status_;
    info.itemsGamePath = itemsGamePath_;
    info.unusualLootListsPath = unusualLootListsPath_;
    info.loadedAt = loadedAt_;
    info.searched = searched_;
    info.unopenableContainers = unopenableContainers_;
    return info;
}

// Finds the two files across a list of directories, then loads them.
bool MintService::load_from(const std::vector<std::filesystem::path>& searchDirectories,
                            std::string& errorOut)
{
    errorOut.clear();
    searched_.clear();

    // Each file is looked for on its own. See the header for why: a host with
    // the game installed already has items_game.txt somewhere sensible, and a
    // headless VPS has neither file anywhere until somebody drops them in.
    std::filesystem::path itemsGame;
    std::filesystem::path lootLists;

    for (const auto& directory : searchDirectories) {
        if (directory.empty()) {
            continue;
        }
        searched_.push_back(directory.string());

        std::error_code ec;
        if (itemsGame.empty()) {
            const std::filesystem::path candidate = directory / "items_game.txt";
            if (std::filesystem::exists(candidate, ec) && !ec) {
                itemsGame = candidate;
            }
        }
        if (lootLists.empty()) {
            const std::filesystem::path candidate = directory / "unusual_loot_lists.txt";
            if (std::filesystem::exists(candidate, ec) && !ec) {
                lootLists = candidate;
            }
        }
        if (!itemsGame.empty() && !lootLists.empty()) {
            break;
        }
    }

    if (itemsGame.empty() || lootLists.empty()) {
        // Name what is missing and where it was looked for. A host that cannot
        // mint is a host with no economy, so this is the one error message an
        // operator must not have to go and read source to understand.
        std::string missing;
        if (itemsGame.empty()) {
            missing = "items_game.txt";
        }
        if (lootLists.empty()) {
            missing += (missing.empty() ? "" : " and ") + std::string("unusual_loot_lists.txt");
        }

        std::string where;
        for (const auto& directory : searched_) {
            where += "\n    " + directory;
        }

        errorOut = "could not find " + missing + ". Looked in:" + where;
        status_ = "This host cannot mint: " + errorOut +
                  "\n\nDrop both files into any of those folders and restart the launcher. "
                  "items_game.txt is the client's own copy; unusual_loot_lists.txt comes from the "
                  "csgo_gc folder.";
        // Recorded so the panel can still show what it was after.
        itemsGamePath_ = itemsGame.empty() ? std::string() : itemsGame.string();
        unusualLootListsPath_ = lootLists.empty() ? std::string() : lootLists.string();
        loadedAt_ = 0;
        log_error("mint", status_);
        return false;
    }

    // Keep the search list across the load: `load` clears the paths but not
    // this, and the panel wants both.
    std::vector<std::string> searched = searched_;
    const bool ok = load(itemsGame.string(), lootLists.string(), errorOut);
    searched_ = std::move(searched);
    return ok;
}

bool MintService::load(const std::string& itemsGamePath,
                       const std::string& unusualLootListsPath,
                       std::string& errorOut)
{
    // Recorded before the attempt, and kept whether it succeeds or fails: the
    // path the host TRIED is most of the diagnosis when it did not work.
    itemsGamePath_ = itemsGamePath;
    unusualLootListsPath_ = unusualLootListsPath;
    loadedAt_ = 0;

#if CS_HAVE_GC_MINT
    install_logger();
    if (!engine().Load(itemsGamePath, unusualLootListsPath, errorOut)) {
        status_ = "The item schema did not load: " + errorOut +
                  ". This host cannot mint until it does, so unboxing, contracts, "
                  "store purchases and gifts will all be refused.";
        log_error("mint", status_);
        return false;
    }
    status_.clear();
    loadedAt_ = std::time(nullptr);
    log_info("mint", "item schema loaded from " + itemsGamePath + " and " + unusualLootListsPath);
    audit_containers();
    return true;
#else
    (void)itemsGamePath;
    (void)unusualLootListsPath;
    errorOut = "This launcher was built without csgo_gc's mint library.";
    status_ =
        "This launcher was built without csgo_gc's mint library (csgo_gc_mint), so it cannot roll "
        "items. Unboxing, contracts, store purchases and gifts are refused. Build csgo_gc with "
        "-DCSGC_BUILD_MINT_LIB=ON and reconfigure the launcher with -DCS_CSGO_GC_DIR=<path>.";
    log_error("mint", status_);
    return false;
#endif
}

#if !CS_HAVE_GC_MINT

// --- the stub half ---------------------------------------------------------
//
// One refusal, one sentence, everywhere. A host in this state is not "running
// without unboxing"; it is a host whose economy is switched off, and every
// entry point says the same thing so the operator cannot mistake one failing
// action for a bug in that action.

bool MintService::unbox(const InventoryItem&, bool, const std::string&, MintedItem&,
                        std::string& errorOut)
{
    errorOut = status_;
    return false;
}

bool MintService::trade_up(const std::vector<InventoryItem>&, bool, const std::string&,
                           MintedItem&, std::string& errorOut)
{
    errorOut = status_;
    return false;
}

bool MintService::purchase(int, const std::string&, MintedItem&, std::string& errorOut)
{
    errorOut = status_;
    return false;
}

bool MintService::gift(const InventoryItem&, const std::vector<std::string>&,
                       std::vector<MintedItem>&, std::string& errorOut)
{
    errorOut = status_;
    return false;
}

// --- the custom operation (stub half): one refusal, as everywhere above -----

bool MintService::season_redeemable(std::uint32_t, std::uint32_t, Redeemable&, std::string& errorOut)
{
    errorOut = status_;
    return false;
}

bool MintService::season_redeemables(std::uint32_t, std::vector<Redeemable>&, std::string& errorOut)
{
    errorOut = status_;
    return false;
}

bool MintService::roll_reward(const std::string&, const std::string&, MintedItem&, std::string& errorOut)
{
    errorOut = status_;
    return false;
}

bool MintService::pass_collection_drop(std::uint32_t, std::uint32_t, const std::string&, MintedItem&,
                                       std::string& errorOut)
{
    errorOut = status_;
    return false;
}

bool MintService::gc_item_line_for_stored(const InventoryItem&, const std::string&,
                                          std::string& lineOut, std::string& errorOut) const
{
    lineOut.clear();
    errorOut = status_;  // no library, no mints, and therefore no replays to describe
    return false;
}

bool MintService::is_container(const InventoryItem& item) const
{
    // Without the schema there is no authoritative answer, and the catalog's
    // "Cases" collection is a display grouping rather than a loot list. Saying
    // "no" is the safe direction: it refuses an unbox instead of allowing one
    // the host cannot roll.
    (void)item;
    return false;
}

std::string MintService::container_refusal(const InventoryItem&) const
{
    return status_;
}

void MintService::audit_containers()
{
    unopenableContainers_.clear();
}

bool MintService::plausible(const InventoryItem&, std::string& whyNotOut) const
{
    // NOT false. Plausibility is a REFUSAL mechanism, and a host that cannot
    // check must not therefore refuse every legacy row it already stores --
    // that would be an outage dressed as an integrity feature. It reports
    // "cannot tell", and the caller records nothing.
    whyNotOut.clear();
    return true;
}

bool MintService::roll_wear(const InventoryItem&, float&)
{
    return false;
}

bool MintService::roll_paint_seed(int&)
{
    return false;
}

#else

// --- the real half ---------------------------------------------------------

// Asks the case library what is in this case.
bool MintService::unbox(const InventoryItem& crate, bool adminOdds, const std::string& clientUid,
                        MintedItem& itemOut, std::string& errorOut)
{
    errorOut.clear();
    if (!available()) {
        errorOut = status_;
        return false;
    }

    GcItemAttributes crateAttributes;
    std::string reason;
    if (!gc_attributes_from_item(crate, crateAttributes, &reason)) {
        errorOut = "that container is not in the catalog (" + reason + ")";
        return false;
    }

    GcMint::Item rolled;
    const GcMint::Result result = engine().Unbox(
        static_cast<std::uint32_t>(crateAttributes.defIndex), adminOdds, rolled, errorOut);
    if (result != GcMint::Result::Ok) {
        if (errorOut.empty()) {
            errorOut = GcMint::ResultText(result);
        }
        return false;
    }

    if (!to_inventory_item(rolled, clientUid, itemOut.item, errorOut)) {
        return false;
    }
    itemOut.gcItemLine = to_gc_item_line(rolled, clientUid, 0, kUnacknowledgedFoundInCrate);
    return true;
}

// Asks the case library what a trade-up gives.
bool MintService::trade_up(const std::vector<InventoryItem>& inputs, bool redContract,
                           const std::string& clientUid, MintedItem& itemOut,
                           std::string& errorOut)
{
    errorOut.clear();
    if (!available()) {
        errorOut = status_;
        return false;
    }

    std::vector<GcMint::Input> rollInputs;
    rollInputs.reserve(inputs.size());
    for (const auto& input : inputs) {
        GcMint::Input rollInput;
        if (!to_roll_input(input, rollInput, errorOut)) {
            return false;
        }
        rollInputs.push_back(rollInput);
    }

    GcMint::Item rolled;
    const GcMint::Result result = redContract
        ? engine().RedTradeUp(rollInputs, rolled, errorOut)
        : engine().TradeUp(rollInputs, rolled, errorOut);
    if (result != GcMint::Result::Ok) {
        if (errorOut.empty()) {
            errorOut = GcMint::ResultText(result);
        }
        return false;
    }

    if (!to_inventory_item(rolled, clientUid, itemOut.item, errorOut)) {
        return false;
    }
    itemOut.gcItemLine = to_gc_item_line(rolled, clientUid, 0, kUnacknowledgedRecycling);
    return true;
}

// Asks the case library to make a shop item.
bool MintService::purchase(int defIndex, const std::string& clientUid, MintedItem& itemOut,
                           std::string& errorOut)
{
    errorOut.clear();
    if (!available()) {
        errorOut = status_;
        return false;
    }

    GcMint::Item rolled;
    const GcMint::Result result =
        engine().Purchase(static_cast<std::uint32_t>(defIndex), rolled, errorOut);
    if (result != GcMint::Result::Ok) {
        if (errorOut.empty()) {
            errorOut = GcMint::ResultText(result);
        }
        return false;
    }

    if (!to_inventory_item(rolled, clientUid, itemOut.item, errorOut)) {
        return false;
    }
    itemOut.gcItemLine = to_gc_item_line(rolled, clientUid, 0, kUnacknowledgedPurchased);
    return true;
}

// One roll per uid; the caller pairs them with recipients in order.
bool MintService::gift(const InventoryItem& giftPackage,
                       const std::vector<std::string>& clientUids,
                       std::vector<MintedItem>& itemsOut, std::string& errorOut)
{
    errorOut.clear();
    itemsOut.clear();
    if (!available()) {
        errorOut = status_;
        return false;
    }

    GcItemAttributes giftAttributes;
    std::string reason;
    if (!gc_attributes_from_item(giftPackage, giftAttributes, &reason)) {
        errorOut = "that gift package is not in the catalog (" + reason + ")";
        return false;
    }

    std::vector<GcMint::Item> rolled;
    const GcMint::Result result = engine().Gift(
        static_cast<std::uint32_t>(giftAttributes.defIndex),
        static_cast<std::uint32_t>(clientUids.size()), rolled, errorOut);
    if (result != GcMint::Result::Ok) {
        if (errorOut.empty()) {
            errorOut = GcMint::ResultText(result);
        }
        return false;
    }
    if (rolled.size() != clientUids.size()) {
        errorOut = "the gift roll returned the wrong number of items";
        return false;
    }

    itemsOut.reserve(rolled.size());
    for (std::size_t i = 0; i < rolled.size(); ++i) {
        MintedItem minted;
        if (!to_inventory_item(rolled[i], clientUids[i], minted.item, errorOut)) {
            itemsOut.clear();
            return false;
        }
        minted.gcItemLine = to_gc_item_line(rolled[i], clientUids[i], 0, kUnacknowledgedGifted);
        itemsOut.push_back(std::move(minted));
    }

    return true;
}

// --- the custom operation (6 Nov 2026, PASS_LINK_SPEC.md) -------------------

// Every Armory entry of `season`, in schema order.
bool MintService::season_redeemables(std::uint32_t season, std::vector<Redeemable>& out, std::string& errorOut)
{
    out.clear();
    errorOut.clear();
    if (!available()) {
        errorOut = status_;
        return false;
    }
    std::vector<GcMint::Engine::Redeemable> entries;
    if (!engine().SeasonRedeemables(season, entries, errorOut)) {
        return false;
    }
    out.reserve(entries.size());
    for (const auto& entry : entries) {
        out.push_back(Redeemable{entry.redeemId, entry.points, entry.itemName});
    }
    return true;
}

// The entry of `season` whose redeem id is `redeemId`; false (with why) when
// there is none.
bool MintService::season_redeemable(std::uint32_t season, std::uint32_t redeemId, Redeemable& out,
                                    std::string& errorOut)
{
    out = Redeemable{};
    std::vector<Redeemable> entries;
    if (!season_redeemables(season, entries, errorOut)) {
        return false;
    }
    for (const Redeemable& entry : entries) {
        if (entry.redeemId != 0 && entry.redeemId == redeemId) {
            out = entry;
            return true;
        }
    }
    errorOut = "season " + std::to_string(season) + " of the host's items_game.txt has no Armory entry with redeem id " +
               std::to_string(redeemId) + " (" + std::to_string(entries.size()) + " entries there)";
    return false;
}

// One roll of an Armory reward item's loot list. CS2-mesh guns come back as the
// stock def + kit.
bool MintService::roll_reward(const std::string& itemName, const std::string& clientUid, MintedItem& itemOut,
                              std::string& errorOut)
{
    errorOut.clear();
    if (!available()) {
        errorOut = status_;
        return false;
    }
    GcMint::Item rolled;
    const GcMint::Result result = engine().RollReward(itemName, rolled, errorOut);
    if (result != GcMint::Result::Ok) {
        if (errorOut.empty()) {
            errorOut = GcMint::ResultText(result);
        }
        return false;
    }
    if (!to_inventory_item(rolled, clientUid, itemOut.item, errorOut)) {
        return false;
    }
    itemOut.gcItemLine = to_gc_item_line(rolled, clientUid, 0, kUnacknowledgedFoundInCrate);
    return true;
}

// A Season Pass collection drop from `season`'s Armory collections: rarity 0 = a
// random collection's roll; 5 / 6 = a Classified / Covert skin (shown rarity)
// from a random collection holding one.
bool MintService::pass_collection_drop(std::uint32_t season, std::uint32_t rarity, const std::string& clientUid,
                                       MintedItem& itemOut, std::string& errorOut)
{
    errorOut.clear();
    if (!available()) {
        errorOut = status_;
        return false;
    }
    GcMint::Item rolled;
    const GcMint::Result result = engine().PassCollectionDrop(season, rarity, rolled, errorOut);
    if (result != GcMint::Result::Ok) {
        if (errorOut.empty()) {
            errorOut = GcMint::ResultText(result);
        }
        return false;
    }
    if (!to_inventory_item(rolled, clientUid, itemOut.item, errorOut)) {
        return false;
    }
    itemOut.gcItemLine = to_gc_item_line(rolled, clientUid, 0, kUnacknowledgedFoundInCrate);
    return true;
}

// The GCITEM line for an item that ALREADY EXISTS -- a replay. A mint is rolled
// before it is stored, so a replayed request has rolled a SECOND item by the
// time the repository says "that uid is already here".
bool MintService::gc_item_line_for_stored(const InventoryItem& item, const std::string& kind,
                                          std::string& lineOut, std::string& errorOut) const
{
    lineOut.clear();
    errorOut.clear();

    GcItemAttributes attributes;
    std::string reason;
    if (!gc_attributes_from_item(item, attributes, &reason)) {
        errorOut = "stored item cannot be described to the game (" + reason + ")";
        return false;
    }

    GcMint::Item stored;
    stored.defIndex = static_cast<std::uint32_t>(attributes.defIndex);
    stored.paintKit = static_cast<std::uint32_t>(attributes.paintKit);
    stored.paintSeed = static_cast<std::uint32_t>(item.paintSeed);
    stored.wear = item.floatValue;
    // The game's 1..7 ladder from the launcher's enum. RarityTier::Consumer is
    // 0 and game Consumer is 1, so it is +1 -- the same table
    // ClientState::write_gc_inventory keeps as to_game_rarity. Contraband and
    // the gold specials both cap at 7 (the ladder's top), so the +1 is clamped.
    const int gameRarity = static_cast<int>(item.rarity) + 1;
    stored.rarity = static_cast<std::uint32_t>(gameRarity > 7 ? 7 : gameRarity);
    stored.quality = static_cast<std::uint32_t>(attributes.quality);
    stored.origin = static_cast<std::uint32_t>(item.origin);
    stored.statTrakCount = item.statTrakCount;
    stored.tournamentEventId = static_cast<std::uint32_t>(item.tournamentEventId);
    stored.souvenir = item.souvenir;
    for (int slot = 0; slot < 5; ++slot) {
        stored.stickerKits.push_back(static_cast<std::uint32_t>(attributes.stickerSlots[slot]));
        stored.stickerWears.push_back(attributes.stickerWearSlots[slot]);
    }

    int unacknowledged = kUnacknowledgedFoundInCrate;
    if (kind == "purchase") {
        unacknowledged = kUnacknowledgedPurchased;
    } else if (kind == "gift") {
        unacknowledged = kUnacknowledgedGifted;
    } else if (kind == "tradeup" || kind == "red_tradeup") {
        unacknowledged = kUnacknowledgedRecycling;
    }

    lineOut = to_gc_item_line(stored, item.clientUid, item.dbItemId, unacknowledged);
    return true;
}

bool MintService::is_container(const InventoryItem& item) const
{
    if (!available()) {
        return false;
    }
    GcItemAttributes attributes;
    if (!gc_attributes_from_item(item, attributes, nullptr)) {
        return false;
    }
    return engine().IsCrate(static_cast<std::uint32_t>(attributes.defIndex));
}

// Why is_container said no, for the player and the host log: the catalog name,
// the def index the schema was asked about, and the file it was asked against.
std::string MintService::container_refusal(const InventoryItem& item) const
{
    if (!available()) {
        return status_;
    }
    GcItemAttributes attributes;
    std::string reason;
    if (!gc_attributes_from_item(item, attributes, &reason)) {
        return "'" + item.itemName + "' is not a container: " + reason + ".";
    }
    const std::string schemaName = engine().SchemaName(static_cast<std::uint32_t>(attributes.defIndex));
    return "'" + item.itemName + "' (def " + std::to_string(attributes.defIndex) +
           (schemaName.empty() ? std::string(", unknown to the schema") : ", schema name " + schemaName) +
           ") has no loot list in the host's " + itemsGamePath_ + ".";
}

// Fills unopenableContainers_ from the catalog after a successful load.
void MintService::audit_containers()
{
    unopenableContainers_.clear();
    if (!available()) {
        return;
    }
    for (const CatalogContainer& container : catalog_containers()) {
        if (!engine().IsCrate(static_cast<std::uint32_t>(container.defIndex))) {
            unopenableContainers_.push_back(std::string(container.name) + " (def " +
                                            std::to_string(container.defIndex) + ")");
        }
    }
    if (unopenableContainers_.empty()) {
        log_info("mint", "schema audit: every catalog container (" +
                             std::to_string(catalog_containers().size()) + ") has a loot list");
        return;
    }
    std::string list;
    for (std::size_t i = 0; i < unopenableContainers_.size() && i < 12; ++i) {
        list += (i ? ", " : "") + unopenableContainers_[i];
    }
    if (unopenableContainers_.size() > 12) {
        list += ", ... (" + std::to_string(unopenableContainers_.size() - 12) + " more)";
    }
    log_warn("mint", "schema audit: " + std::to_string(unopenableContainers_.size()) + " of " +
                         std::to_string(catalog_containers().size()) +
                         " catalog containers have NO loot list in " + itemsGamePath_ +
                         " and will be refused as 'not a container': " + list +
                         ". Check that this is the items_game.txt the launcher ships (assets/gc/).");
}

// "Could any loot list in this schema have produced this?" A FLOOR, not a
// ceiling.
bool MintService::plausible(const InventoryItem& item, std::string& whyNotOut) const
{
    whyNotOut.clear();
    if (!available()) {
        return true;  // cannot tell; see the stub's comment
    }

    GcItemAttributes attributes;
    std::string reason;
    if (!gc_attributes_from_item(item, attributes, &reason)) {
        whyNotOut = reason;
        return false;
    }

    GcMint::Item candidate;
    candidate.defIndex = static_cast<std::uint32_t>(attributes.defIndex);
    candidate.paintKit = static_cast<std::uint32_t>(attributes.paintKit);
    candidate.paintSeed = static_cast<std::uint32_t>(item.paintSeed);
    candidate.wear = item.floatValue;
    candidate.rarity = static_cast<std::uint32_t>(static_cast<int>(item.rarity));
    candidate.quality = static_cast<std::uint32_t>(attributes.quality);
    candidate.statTrakCount = item.statTrakCount;
    candidate.tournamentEventId = static_cast<std::uint32_t>(item.tournamentEventId);
    candidate.souvenir = item.souvenir;

    return engine().Plausible(candidate, whyNotOut);
}

// A wear drawn from the SAME generator and the SAME per-paintkit range the roll
// uses.
bool MintService::roll_wear(const InventoryItem& item, float& wearOut)
{
    if (!available()) {
        return false;
    }
    GcItemAttributes attributes;
    if (!gc_attributes_from_item(item, attributes, nullptr)) {
        return false;
    }
    if (attributes.paintKit == 0) {
        wearOut = 0.0F;
        return true;
    }
    wearOut = engine().RollWear(static_cast<std::uint32_t>(attributes.paintKit));
    return true;
}

bool MintService::roll_paint_seed(int& seedOut)
{
    if (!available()) {
        return false;
    }
    seedOut = static_cast<int>(engine().RollPaintSeed());
    return true;
}

#endif  // CS_HAVE_GC_MINT

}  // namespace cs
