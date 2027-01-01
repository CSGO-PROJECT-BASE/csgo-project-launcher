#pragma once

// ---------------------------------------------------------------------------
// Trade-up contracts, launcher side (8 Oct 2026).
//
// The HOST runs the contract -- MintService::trade_up, which is csgo_gc's
// GcMint::Engine::TradeUp / RedTradeUp -- and nothing here rolls anything.
// What this file holds is the part the host does not offer: the PREVIEW.
// Which items may go in, what can come out, with what chance and what wear.
//
// It answers those questions the way the GC does, from the SAME file the host
// rolls against (assets/gc/items_game.txt, the copy the mint library loads):
//
//   * rarity of a painted item   = PaintedItemRarity(item rarity, kit rarity)
//                                 = (itemRarity - 1) + kitRarity, clamped
//   * collection of an input      = the alphabetically FIRST item_set (with
//                                   is_collection 1) holding (def, paint kit)
//   * outcomes of a contract      = every paintable item at (input rarity + 1)
//                                   in each input's collection, the collection
//                                   weighted by how many inputs it supplied
//   * output wear                 = kitMin + avgWear * (kitMax - kitMin), with
//                                   avgWear the plain mean of the inputs'
//                                   floats, clamped to [0, 1]
//
// That last line is deliberately the GC's formula and NOT Valve's (which
// normalises each input into its own kit's range first): a preview that
// disagreed with the roll would be worse than none.
//
// items_game.txt repeats its top-level blocks ("paint_kits" and "item_sets"
// appear dozens of times); the GC's KeyValue parser merges duplicate keys
// with first-one-wins, and so does the loader here.
//
// Portable (no Windows headers) so tools/tradeup_tests.cpp can run it on Linux
// against the shipped schema.
// ---------------------------------------------------------------------------

#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace cs {

// The GC's rarity values (csgo_gc/item_schema.h).
constexpr int kTradeUpRarityCommon = 1;     // Consumer
constexpr int kTradeUpRarityLegendary = 5;  // Classified: the highest input of a standard contract
constexpr int kTradeUpRarityAncient = 6;    // Covert: the highest output, and the red contract's input
constexpr int kTradeUpRarityImmortal = 7;

constexpr int kTradeUpInputs = 10;
constexpr int kRedTradeUpInputs = 5;

/** A rarity value -> the launcher's word for it ("Mil-Spec"), or "" when unknown. */
const char* tradeup_rarity_name(int rarity);

class TradeUpSchema {
public:
    struct PaintKit {
        int id = 0;
        std::string name;
        float minWear = 0.0F;
        float maxWear = 1.0F;
        int rarity = kTradeUpRarityCommon;  // paint_kits_rarity; common when unlisted
    };

    /** One paintable entry of an item_set. */
    struct SetItem {
        int defIndex = 0;
        int paintKit = 0;
        int rarity = 0;  // PaintedItemRarity
    };

    struct ItemSet {
        std::string key;   // "set_dust_2"
        std::string name;  // "#CSGO_set_dust_2"
        bool isCollection = false;
        std::vector<SetItem> items;  // file order
    };

    /** Parses the file. Safe to call again (reloads); thread-safe. */
    bool load(const std::filesystem::path& itemsGame, std::string& errorOut);
    /**
     * Same, from text already in memory (tests). `unusualLootLists` is
     * csgo_gc's unusual_loot_lists.txt (the knives and gloves a case's "rare
     * special item" draws from); load() finds it with rare_special_items.hpp.
     */
    bool load_text(std::string_view text, std::string& errorOut, std::string_view unusualLootLists = {});
    bool loaded() const;
    /** The path the tables were last loaded from (empty for load_text). */
    std::filesystem::path path() const;

    const PaintKit* paint_kit(int id) const;
    const ItemSet* item_set(const std::string& key) const;
    /** The rarity the GC gives (def, kit); 0 when either is unknown. */
    int painted_rarity(int defIndex, int paintKit) const;
    /** The GC's collection for an input (sorted-first); "" when none. */
    std::string collection_for(int defIndex, int paintKit) const;
    /**
     * The GC's collection for the Covert contract: the first (sorted) one
     * holding this skin whose case has knives or gloves. "" when there is
     * none, and then the host refuses the whole contract (20 Dec 2026).
     */
    std::string gold_collection_for(int defIndex, int paintKit) const;
    /** Every paintable item of `rarity` in the set, in file order. */
    std::vector<SetItem> candidates(const std::string& setKey, int rarity) const;
    /** True when any item_set holding (def, kit) has an item at `rarity`. */
    bool has_outcome(int defIndex, int paintKit, int rarity) const;

    /**
     * One thing a container can drop (22 Oct 2026, the shop's hover): the
     * loot list entry as the GC reads it, resolved to ids where it can be.
     */
    struct ContainerDrop {
        std::string item;       // "weapon_ak47", "sticker", "studded_bloodhound_gloves"
        std::string attribute;  // the paint kit or sticker kit NAME; "" or "default" for none
        int defIndex = 0;       // the item's def index; 0 when the schema does not know it
                                // (with grade 99: a list of golds this PC does not have)
        int kitId = 0;          // paint kit id, or the sticker kit id for a sticker
        int grade = 0;          // 1-7 from the list it sits in ("_rare" 3 ... "_ancient" 6); 99 rare special
    };
    /**
     * What the container with this def index can drop -- its revolving loot
     * list (or loot_list_name) walked down to the items, the unusual lists
     * included -- in list order. Empty when the schema cannot open it.
     */
    std::vector<ContainerDrop> container_contents(int defIndex) const;

    std::size_t item_count() const;
    std::size_t set_count() const;
    std::size_t paint_kit_count() const;

private:
    mutable std::mutex mutex_;
    std::filesystem::path path_;
    bool loaded_ = false;
    std::unordered_map<std::string, int> rarityByName_;         // "rare" -> 3
    std::unordered_map<std::string, int> itemRarityByName_;     // "weapon_ak47" -> 2
    std::unordered_map<std::string, int> defIndexByName_;       // "weapon_ak47" -> 7
    std::unordered_map<int, int> itemRarityByDef_;              // 7 -> 2
    std::unordered_map<int, PaintKit> paintKits_;               // by id
    std::unordered_map<std::string, int> paintKitIdByName_;     // "cu_ak47_rubber" -> 616
    std::map<std::string, ItemSet> sets_;                       // by key, sorted (the GC's map order)
    // (def << 32 | kit) -> the set keys holding it, sorted
    std::unordered_map<std::uint64_t, std::vector<std::string>> setsByItem_;
    std::unordered_set<std::string> goldSets_;  // sets whose case has an unusual list (BuildCollectionRareSpecials)
    std::vector<std::string> sets_of_locked(int defIndex, int paintKit) const;
    // Container contents (22 Oct 2026).
    std::unordered_map<std::string, std::vector<std::string>> lootLists_;  // client_loot_lists + unusual lists
    std::unordered_set<std::string> unusualLists_;
    std::unordered_map<int, std::string> lootListByDef_;                   // container def -> its top list
    std::unordered_map<std::string, int> stickerKitIdByName_;
};

// --- the preview ------------------------------------------------------------

struct TradeUpInput {
    int localId = 0;        // the launcher's item id (for the page)
    long long dbItemId = 0; // the host's (for the request)
    std::string name;
    int defIndex = 0;
    int paintKit = 0;
    float wear = 0.0F;
    bool statTrak = false;
    bool souvenir = false;
    bool rareSpecial = false;  // a knife or gloves (never an input)
};

struct TradeUpOutcome {
    int defIndex = 0;
    int paintKit = 0;
    int rarity = 0;
    std::string collection;  // set key
    double chance = 0.0;     // 0..1
    float wear = 0.0F;       // the float the contract would give it
};

struct TradeUpPreview {
    bool valid = false;
    std::string problem;      // why not, in the GC's own words
    bool red = false;         // the 5-Covert contract
    int inputRarity = 0;
    int outputRarity = 0;
    bool statTrak = false;
    float averageWear = 0.0F;
    std::map<std::string, int> collectionCounts;  // set key -> inputs from it
    std::vector<TradeUpOutcome> outcomes;         // standard contract: every possible output
    // Red contract: the collections whose rare-special pool may be rolled,
    // with the chance each one is chosen. The pool's contents are the host's
    // (crate loot lists), not enumerated here.
    std::map<std::string, double> redCollections;
};

/**
 * Validates and previews a contract exactly as GcMint::Engine::TradeUp would
 * judge the same inputs. Never touches the host.
 */
TradeUpPreview preview_tradeup(const TradeUpSchema& schema, const std::vector<TradeUpInput>& inputs);

/** The output's wear for one kit, the GC's way. */
float tradeup_output_wear(float averageWear, float kitMin, float kitMax);

}  // namespace cs
