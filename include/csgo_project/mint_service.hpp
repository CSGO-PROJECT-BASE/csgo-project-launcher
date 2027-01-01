#pragma once

// ---------------------------------------------------------------------------
// The host's side of the roll.
//
// This is the thin layer between InventoryManager (which speaks InventoryItem,
// steam ids and SQL) and csgo_gc's mint library (which speaks def indices,
// paint kits and loot lists). It does three things and nothing else:
//
//   1. loads items_game.txt + unusual_loot_lists.txt once, at host start, and
//      REFUSES to serve if either fails to parse -- there is no fallback roll;
//   2. converts between InventoryItem and the roll's own vocabulary, using the
//      launcher's existing (def_index, paint_kit) mapping
//      (cs::gc_item_from_attributes) rather than a second one;
//   3. emits the GCITEM line the game needs, straight from the roll's output,
//      so nothing round-trips through a catalog NAME on its way to the client.
//
// WHEN THE LIBRARY IS NOT BUILT (CS_HAVE_GC_MINT undefined) every call fails
// with a plain explanation. That is not a graceful degradation -- it means
// this host cannot mint, so unboxing, contracts, store purchases and gifts are
// all dead until the operator builds csgo_gc's csgo_gc_mint target and links
// it. It fails LOUDLY rather than silently, which is the whole design rule:
// minting requires the host, and a host that cannot mint says so.
// ---------------------------------------------------------------------------

#include "csgo_project/models.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace cs {

// One rolled item, in both forms it has to exist in.
struct MintedItem {
    InventoryItem item;      // for the database, the launcher and other players
    std::string gcItemLine;  // GCITEM\t... for the game that asked
};

class MintService {
public:
    static MintService& instance();

    // True when the library is compiled in AND both data files parsed.
    bool available() const;

    // Human-readable reason when available() is false; empty when it is true.
    const std::string& status() const;

    /**
     * M24 (Phase 3.5): the hash of the two schema files this host rolls
     * from (ItemSchema::SchemaHash, 16 hex chars), empty when not loaded.
     * Every mint request carries the GC's own `schema=`; the host refuses a
     * request whose hash differs, with "your game files are out of date",
     * rather than consume inputs against files the two sides do not share.
     */
    std::string schema_hash() const;

    /**
     * Everything the host panel needs to answer "is minting switched on?"
     * before anyone goes looking for a feed that will never fill.
     *
     * The paths are recorded even on a FAILED load -- knowing which file the
     * host tried to parse is most of the diagnosis, and a status line that
     * says "it did not load" without saying from where sends the operator to
     * read this source.
     */
    struct Info {
        bool builtIn = false;      // the library is compiled into this binary
        bool loaded = false;       // ...and both data files parsed
        std::string status;        // why not, when not
        std::string itemsGamePath;
        std::string unusualLootListsPath;
        std::time_t loadedAt = 0;
        /**
         * Every directory that was looked in, in order.
         *
         * Shown in the host panel when the load FAILED, because "it did not
         * find items_game.txt" without saying where it looked is a sentence
         * that sends the operator to read this source. It is also how somebody
         * discovers that dropping the files next to the exe is supported.
         */
        std::vector<std::string> searched;
        /**
         * Containers the catalog sells that THIS schema cannot open -- one
         * line each, "EMS Katowice 2014 Legends (def 4015)". Empty on a
         * healthy host. Non-empty means the items_game.txt the host found
         * does not carry a loot list for them, and every one of these will be
         * refused the moment a player tries to open it.
         */
        std::vector<std::string> unopenableContainers;
    };

    Info info() const;

    /**
     * Loads the schema. Called once when the launcher enters host mode.
     *
     * The two files ship with the host build (assets/gc/); the paths are
     * explicit because the host does not run from a CS:GO directory and must
     * not depend on one being there.
     */
    bool load(const std::string& itemsGamePath, const std::string& unusualLootListsPath,
              std::string& errorOut);

    /**
     * Finds the two files across a list of directories, then loads them.
     *
     * SEARCHED INDEPENDENTLY, and that is the point rather than a convenience:
     * on a VPS with no CS:GO installed both files are dropped next to the exe,
     * while on a machine that has the game `items_game.txt` naturally lives in
     * `csgo/scripts/items/` and only the loot lists are loose. One search path
     * for the pair would force somebody to copy a 6 MB file they already have.
     *
     * First match wins, in the order given. Every directory tried is recorded
     * in Info::searched whether it hit or missed.
     */
    bool load_from(const std::vector<std::filesystem::path>& searchDirectories,
                   std::string& errorOut);

    /** Routes the roll library's own diagnostics into the launcher log. */
    void install_logger();

    // --- the rolls --------------------------------------------------------
    //
    // `adminOdds` is the host's answer to "is the REQUESTER on
    // admin_whitelist" and is passed by the caller that just asked the
    // database. Nothing a client sends can reach it.

    bool unbox(const InventoryItem& crate, bool adminOdds, const std::string& clientUid,
               MintedItem& itemOut, std::string& errorOut);

    bool trade_up(const std::vector<InventoryItem>& inputs, bool redContract,
                  const std::string& clientUid, MintedItem& itemOut, std::string& errorOut);

    bool purchase(int defIndex, const std::string& clientUid,
                  MintedItem& itemOut, std::string& errorOut);

    /** One roll per uid; the caller pairs them with recipients in order. */
    bool gift(const InventoryItem& giftPackage, const std::vector<std::string>& clientUids,
              std::vector<MintedItem>& itemsOut, std::string& errorOut);

    // --- the custom operation (6 Nov 2026, PASS_LINK_SPEC.md) ---------------
    //
    // The in-game Armory and the Season Pass's collection drops, rolled
    // here for real (they were csgo_gc's test build's, session-only). See
    // GcMint::Engine::SeasonRedeemables / RollReward / PassCollectionDrop.

    /** One Armory entry of a season: its redeem id (as the page sends it), Star price and item. */
    struct Redeemable {
        std::uint32_t redeemId = 0;
        std::uint32_t points = 0;
        std::string itemName;
    };
    /** The entry of `season` whose redeem id is `redeemId`; false (with why) when there is none. */
    bool season_redeemable(std::uint32_t season, std::uint32_t redeemId, Redeemable& out, std::string& errorOut);
    /** Every Armory entry of `season`, in schema order. */
    bool season_redeemables(std::uint32_t season, std::vector<Redeemable>& out, std::string& errorOut);
    /** One roll of an Armory reward item's loot list. CS2-mesh guns come back as the stock def + kit. */
    bool roll_reward(const std::string& itemName, const std::string& clientUid, MintedItem& itemOut,
                     std::string& errorOut);
    /**
     * A Season Pass collection drop from `season`'s Armory collections:
     * rarity 0 = a random collection's roll; 5 / 6 = a Classified / Covert
     * skin (shown rarity) from a random collection holding one.
     */
    bool pass_collection_drop(std::uint32_t season, std::uint32_t rarity, const std::string& clientUid,
                              MintedItem& itemOut, std::string& errorOut);

    // --- queries ----------------------------------------------------------

    /** True when this item's definition has a crate loot list. */
    bool is_container(const InventoryItem& item) const;

    /**
     * Why is_container said no, for the player and the host log: the catalog
     * name, the def index the schema was asked about, and the file it was
     * asked against. "That item is not a container" on its own sent an
     * investigation through the launcher, the catalog and the schema parser
     * before the answer (M18: the launcher had named the wrong row) was found.
     */
    std::string container_refusal(const InventoryItem& item) const;

    /**
     * The GCITEM line for an item that ALREADY EXISTS -- a replay.
     *
     * A mint is rolled before it is stored, so a replayed request has rolled a
     * SECOND item by the time the repository says "that uid is already here".
     * Answering with the second roll's description and the first roll's
     * database id told the game to draw one item while the database held
     * another; the launcher's file showed the truth after a restart, which is
     * how it presented as "a dupe of the item from that package".
     *
     * This is the inverse of the roll: a stored InventoryItem back into the
     * game's vocabulary through the same (def_index, paint_kit) mapping. Lossy
     * only where the launcher's own model is -- music kits and spray tints,
     * which InventoryItem does not carry -- and exact for every skin, sticker,
     * container and glove.
     *
     * `kind` is the request kind ("unbox", "tradeup", ...) and picks the
     * unacknowledged-type the game shows the item under.
     */
    bool gc_item_line_for_stored(const InventoryItem& item, const std::string& kind,
                                 std::string& lineOut, std::string& errorOut) const;

    /**
     * "Could any loot list in this schema have produced this?"
     *
     * A FLOOR, not a ceiling. It proves the tuple is a shape the schema can
     * express -- not that the player obtained it legitimately, and not that
     * every legitimate item passes (a legacy row from before a schema change
     * can fail it, which is why it raises an integrity event rather than
     * deleting anything).
     */
    bool plausible(const InventoryItem& item, std::string& whyNotOut) const;

    /**
     * A wear drawn from the SAME generator and the SAME per-paintkit range the
     * roll uses.
     *
     * This retires the launcher's own wear RNG: build_grant_items drew
     * uniformly in [0.01, 0.95] from a process-wide std::mt19937, which
     * disagreed with the game about every finish whose range is narrower than
     * that -- an admin spawn could produce a float the item cannot have.
     * Returns false when the library is unavailable, and the caller then
     * refuses rather than falling back to the old distribution.
     */
    bool roll_wear(const InventoryItem& item, float& wearOut);
    bool roll_paint_seed(int& seedOut);

private:
    MintService() = default;

    std::string status_ =
        "The mint library has not been loaded yet.";
    std::string itemsGamePath_;
    std::string unusualLootListsPath_;
    std::time_t loadedAt_ = 0;
    std::vector<std::string> searched_;
    std::vector<std::string> unopenableContainers_;

    /** Fills unopenableContainers_ from the catalog after a successful load. */
    void audit_containers();
};

}  // namespace cs
