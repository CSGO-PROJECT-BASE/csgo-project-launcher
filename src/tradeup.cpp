// The preview of a trade-up contract. The host does the real roll. What other
// files may use from here is listed in tradeup.hpp.

#include "csgo_project/tradeup.hpp"

#include "csgo_project/rare_special_items.hpp"
#include "csgo_project/source_assets.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <unordered_set>

namespace cs {

namespace {

std::string lower_copy(std::string text)
{
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

int to_int(const std::string& text, int fallback)
{
    if (text.empty()) {
        return fallback;
    }
    char* end = nullptr;
    const long value = std::strtol(text.c_str(), &end, 10);
    return end == text.c_str() ? fallback : static_cast<int>(value);
}

float to_float(const std::string& text, float fallback)
{
    if (text.empty()) {
        return fallback;
    }
    char* end = nullptr;
    const double value = std::strtod(text.c_str(), &end);
    return end == text.c_str() ? fallback : static_cast<float>(value);
}

std::uint64_t item_key(int defIndex, int paintKit)
{
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(defIndex)) << 32) |
           static_cast<std::uint32_t>(paintKit);
}

// csgo_gc/item_schema.cpp ItemRarityFromString: a fixed table, not the
// "rarities" block, and an unknown word is "common".
int rarity_from_string(std::string_view name)
{
    static const std::pair<std::string_view, int> table[] = {
        { "default", 0 }, { "common", 1 }, { "uncommon", 2 }, { "rare", 3 }, { "mythical", 4 },
        { "legendary", 5 }, { "ancient", 6 }, { "immortal", 7 }, { "unusual", 99 },
    };
    for (const auto& [word, value] : table) {
        if (word == name) {
            return value;
        }
    }
    return kTradeUpRarityCommon;
}

// csgo_gc/item_schema.cpp PaintedItemRarity.
int painted_item_rarity(int itemRarity, int paintKitRarity)
{
    const int rarity = (itemRarity - 1) + paintKitRarity;
    if (rarity < 0) {
        return 0;
    }
    if (rarity > kTradeUpRarityAncient) {
        return paintKitRarity == kTradeUpRarityImmortal ? kTradeUpRarityImmortal : kTradeUpRarityAncient;
    }
    return rarity;
}

// "[cu_ak47_rubber]weapon_ak47" -> ("cu_ak47_rubber", "weapon_ak47").
bool split_set_item(const std::string& entry, std::string& attributeOut, std::string& itemOut)
{
    attributeOut.clear();
    itemOut = entry;
    if (entry.empty() || entry[0] != '[') {
        return false;  // no attribute: not a paintable item
    }
    const std::size_t end = entry.find(']', 1);
    if (end == std::string::npos) {
        return false;
    }
    attributeOut = entry.substr(1, end - 1);
    itemOut = entry.substr(end + 1);
    return !attributeOut.empty() && !itemOut.empty();
}

// csgo_gc/mint_roll.cpp StockDefForCs2Mesh: the CS2 cases list their guns as
// the CS2-shaped item ("weapon_ak47_cs2", 9000 + 7); an inventory holds the
// normal gun with the skin, so that is the number everything here speaks.
int stock_def_for(const std::string& itemName, int defIndex)
{
    const bool mesh = defIndex > 9000 && defIndex < 9900 && itemName.size() > 4 &&
                      itemName.compare(itemName.size() - 4, 4, "_cs2") == 0;
    return mesh ? defIndex - 9000 : defIndex;
}

}  // namespace

const char* tradeup_rarity_name(int rarity)
{
    switch (rarity) {
    case 1: return "Consumer";
    case 2: return "Industrial";
    case 3: return "Mil-Spec";
    case 4: return "Restricted";
    case 5: return "Classified";
    case 6: return "Covert";
    case 7: return "Contraband";
    default: return "";
    }
}

// Reads the item lists, to show what a trade-up could give.
bool TradeUpSchema::load(const std::filesystem::path& itemsGame, std::string& errorOut)
{
    errorOut.clear();
    std::ifstream in(itemsGame, std::ios::binary);
    if (!in) {
        errorOut = "could not open " + itemsGame.string();
        return false;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    const std::string text = buffer.str();
    // The knives and gloves behind a case's rare special item live in
    // csgo_gc's own file (rare_special_items.hpp says where). Optional: without
    // it a case has rare special items, but not their names.
    if (!load_text(text, errorOut, read_rare_special_lists(itemsGame))) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    path_ = itemsGame;
    return true;
}

// Same, from text already in memory (tests). `unusualLootLists` is csgo_gc's
// unusual_loot_lists.txt (the knives and gloves a case's "rare special item"
// draws from); load() finds it with rare_special_items.hpp.
bool TradeUpSchema::load_text(std::string_view text, std::string& errorOut, std::string_view unusualLootLists)
{
    errorOut.clear();
    const source::KvNode root = source::parse_keyvalues(text);
    const source::KvNode* schema = root.find("items_game");
    if (!schema) {
        errorOut = "items_game.txt has no items_game block";
        return false;
    }

    // Collected with first-one-wins across the file's repeated blocks, which
    // is what the GC's KeyValue parser does when it merges duplicate keys.
    std::unordered_map<std::string, const source::KvNode*> prefabs;
    std::unordered_map<std::string, const source::KvNode*> items;  // by def index text
    std::vector<std::string> itemOrder;
    std::unordered_map<int, PaintKit> paintKits;
    std::unordered_map<std::string, int> paintKitIdByName;
    std::unordered_map<std::string, int> paintKitRarityByName;
    std::map<std::string, ItemSet> sets;
    // Raw set entries, resolved once every item and kit is known.
    std::map<std::string, std::vector<std::string>> setEntries;
    // Container contents: the loot lists, the series -> list table, and the
    // sticker kits by name.
    std::unordered_map<std::string, std::vector<std::string>> lootLists;
    std::unordered_set<std::string> unusualLists;
    std::unordered_map<std::string, std::string> revolving;
    std::unordered_map<std::string, int> stickerKitIdByName;

    for (const source::KvNode& section : schema->children) {
        const std::string key = lower_copy(section.key);
        if (key == "prefabs") {
            for (const source::KvNode& prefab : section.children) {
                prefabs.emplace(lower_copy(prefab.key), &prefab);
            }
        } else if (key == "items") {
            for (const source::KvNode& item : section.children) {
                if (!item.isBlock || lower_copy(item.key) == "default") {
                    continue;
                }
                if (items.emplace(item.key, &item).second) {
                    itemOrder.push_back(item.key);
                }
            }
        } else if (key == "paint_kits") {
            for (const source::KvNode& node : section.children) {
                if (!node.isBlock) {
                    continue;
                }
                const int id = to_int(node.key, -1);
                if (id < 0 || paintKits.count(id) != 0) {
                    continue;
                }
                PaintKit kit;
                kit.id = id;
                kit.name = node.get("name");
                kit.minWear = to_float(node.get("wear_remap_min"), 0.0F);
                kit.maxWear = to_float(node.get("wear_remap_max"), 1.0F);
                paintKits.emplace(id, kit);
                if (!kit.name.empty()) {
                    paintKitIdByName.emplace(kit.name, id);
                }
            }
        } else if (key == "paint_kits_rarity") {
            for (const source::KvNode& node : section.children) {
                if (node.isBlock) {
                    continue;
                }
                paintKitRarityByName.emplace(node.key, rarity_from_string(node.value));
            }
        } else if (key == "client_loot_lists") {
            for (const source::KvNode& node : section.children) {
                if (!node.isBlock || lootLists.count(node.key) != 0) {
                    continue;
                }
                std::vector<std::string>& entries = lootLists[node.key];
                for (const source::KvNode& entry : node.children) {
                    entries.push_back(entry.key);
                }
            }
        } else if (key == "revolving_loot_lists") {
            for (const source::KvNode& node : section.children) {
                if (!node.isBlock) {
                    revolving.emplace(node.key, node.value);
                }
            }
        } else if (key == "sticker_kits") {
            for (const source::KvNode& node : section.children) {
                if (!node.isBlock) {
                    continue;
                }
                const int id = to_int(node.key, -1);
                const std::string name = node.get("name");
                if (id > 0 && !name.empty()) {
                    stickerKitIdByName.emplace(name, id);
                }
            }
        } else if (key == "item_sets") {
            for (const source::KvNode& node : section.children) {
                if (!node.isBlock) {
                    continue;
                }
                ItemSet& set = sets[node.key];
                if (set.key.empty()) {
                    set.key = node.key;
                    set.name = node.get("name", node.key);
                    set.isCollection = to_int(node.get("is_collection"), 0) != 0;
                }
                if (const source::KvNode* itemsNode = node.find("items")) {
                    std::vector<std::string>& entries = setEntries[node.key];
                    for (const source::KvNode& entry : itemsNode->children) {
                        if (std::find(entries.begin(), entries.end(), entry.key) == entries.end()) {
                            entries.push_back(entry.key);
                        }
                    }
                }
            }
        }
    }

    // Item rarities and names through the prefab chain (ParseItemRecursive):
    // the prefabs first, in order, then the item's own keys, so the innermost
    // value wins. Default rarity is common (ItemInfo's constructor).
    std::unordered_map<std::string, int> itemRarityByName;
    std::unordered_map<std::string, int> defIndexByName;
    std::unordered_map<int, int> itemRarityByDef;
    const auto walk = [&](const source::KvNode& node, int& rarity, std::string& name, auto& self, int depth) -> void {
        if (depth > 16) {
            return;
        }
        const std::string prefabString = node.get("prefab");
        if (!prefabString.empty()) {
            std::size_t start = 0;
            while (start < prefabString.size()) {
                std::size_t end = prefabString.find(' ', start);
                if (end == std::string::npos) {
                    end = prefabString.size();
                }
                if (end > start) {
                    const auto found = prefabs.find(lower_copy(prefabString.substr(start, end - start)));
                    if (found != prefabs.end()) {
                        self(*found->second, rarity, name, self, depth + 1);
                    }
                }
                start = end + 1;
            }
        }
        const std::string own = node.get("name");
        if (!own.empty()) {
            name = own;
        }
        const std::string rarityWord = node.get("item_rarity");
        if (!rarityWord.empty()) {
            rarity = rarity_from_string(rarityWord);
        }
    };
    for (const std::string& defText : itemOrder) {
        const int defIndex = to_int(defText, -1);
        if (defIndex < 0) {
            continue;
        }
        int rarity = kTradeUpRarityCommon;
        std::string name;
        walk(*items[defText], rarity, name, walk, 0);
        if (name.empty()) {
            continue;
        }
        // IndexItemNames: first definition of a name wins.
        if (defIndexByName.emplace(name, defIndex).second) {
            itemRarityByName.emplace(name, rarity);
        }
        itemRarityByDef.emplace(defIndex, rarity);
    }

    // csgo_gc's unusual lists: top-level blocks of their own, the same shape
    // as a client loot list. items_game wins a name both define.
    if (!unusualLootLists.empty()) {
        const source::KvNode unusualRoot = source::parse_keyvalues(unusualLootLists);
        for (const source::KvNode& node : unusualRoot.children) {
            if (!node.isBlock || lootLists.count(node.key) != 0) {
                continue;
            }
            std::vector<std::string>& entries = lootLists[node.key];
            for (const source::KvNode& entry : node.children) {
                entries.push_back(entry.key);
            }
            unusualLists.insert(node.key);
        }
    }
    // Each container's top list: its "set supply crate series" through the
    // revolving table, or a loot_list_name of its own, through the prefabs.
    std::unordered_map<int, std::string> lootListByDef;
    const auto container_list = [&](const source::KvNode& node, auto& self, int depth) -> std::string {
        if (depth > 16) {
            return std::string();
        }
        const std::string own = node.get("loot_list_name");
        if (!own.empty()) {
            return own;
        }
        if (const source::KvNode* attributes = node.find("attributes")) {
            if (const source::KvNode* series = attributes->find("set supply crate series")) {
                const auto found = revolving.find(series->get("value"));
                if (found != revolving.end()) {
                    return found->second;
                }
            }
        }
        const std::string prefabString = node.get("prefab");
        std::size_t start = 0;
        while (start < prefabString.size()) {
            std::size_t end = prefabString.find(' ', start);
            if (end == std::string::npos) {
                end = prefabString.size();
            }
            if (end > start) {
                const auto found = prefabs.find(lower_copy(prefabString.substr(start, end - start)));
                if (found != prefabs.end()) {
                    const std::string inherited = self(*found->second, self, depth + 1);
                    if (!inherited.empty()) {
                        return inherited;
                    }
                }
            }
            start = end + 1;
        }
        return std::string();
    };
    for (const std::string& defText : itemOrder) {
        const int defIndex = to_int(defText, -1);
        if (defIndex < 0) {
            continue;
        }
        const std::string list = container_list(*items[defText], container_list, 0);
        if (!list.empty() && lootLists.count(list) != 0) {
            lootListByDef.emplace(defIndex, list);
        }
    }

    // ParsePaintKitRarities: a kit named in the table takes that rarity;
    // every other kit stays common.
    for (auto& [id, kit] : paintKits) {
        const auto found = paintKitRarityByName.find(kit.name);
        if (found != paintKitRarityByName.end()) {
            kit.rarity = found->second;
        }
    }

    // The sets' paintable items, with the GC's rarity for each.
    std::unordered_map<std::uint64_t, std::vector<std::string>> setsByItem;
    for (auto& [key, set] : sets) {
        const auto entries = setEntries.find(key);
        if (entries == setEntries.end()) {
            continue;
        }
        for (const std::string& entry : entries->second) {
            std::string attribute;
            std::string itemName;
            if (!split_set_item(entry, attribute, itemName)) {
                continue;  // "weapon_knife_karambit" and the like: not paintable here
            }
            const auto def = defIndexByName.find(itemName);
            const auto kitId = paintKitIdByName.find(attribute);
            if (def == defIndexByName.end() || kitId == paintKitIdByName.end()) {
                continue;  // a sticker, music kit or unknown name: never a trade-up item
            }
            SetItem item;
            item.defIndex = stock_def_for(itemName, def->second);
            item.paintKit = kitId->second;
            item.rarity = painted_item_rarity(itemRarityByName[itemName], paintKits[kitId->second].rarity);
            set.items.push_back(item);
            if (set.isCollection) {
                setsByItem[item_key(item.defIndex, item.paintKit)].push_back(key);
            }
        }
    }
    for (auto& [key, list] : setsByItem) {
        std::sort(list.begin(), list.end());
        list.erase(std::unique(list.begin(), list.end()), list.end());
    }

    // BuildCollectionRareSpecials: a case with an unusual list gives its golds
    // to the collection most of its ordinary skins are in.
    std::unordered_set<std::string> goldSets;
    for (const auto& [listName, unused] : lootLists) {
        if (unusualLists.count(listName) != 0) {
            continue;
        }
        bool golds = false;
        std::map<std::string, int> votes;
        std::unordered_set<std::string> walked;
        const auto walk_list = [&](const std::string& name, auto& self, int depth) -> void {
            const auto list = lootLists.find(name);
            if (depth > 12 || list == lootLists.end() || !walked.insert(name).second) {
                return;
            }
            if (unusualLists.count(name) != 0) {
                golds = true;
                return;
            }
            for (const std::string& entry : list->second) {
                if (lootLists.count(entry) != 0) {
                    self(entry, self, depth + 1);
                    continue;
                }
                std::string attribute;
                std::string itemName;
                if (!split_set_item(entry, attribute, itemName)) {
                    golds = golds || names_rare_special_list(entry);  // a list this PC does not have
                    continue;
                }
                const auto def = defIndexByName.find(itemName);
                const auto kit = paintKitIdByName.find(attribute);
                if (def == defIndexByName.end() || kit == paintKitIdByName.end()) {
                    continue;
                }
                const auto in = setsByItem.find(item_key(stock_def_for(itemName, def->second), kit->second));
                if (in != setsByItem.end()) {
                    for (const std::string& set : in->second) {
                        ++votes[set];
                    }
                }
            }
        };
        walk_list(listName, walk_list, 0);
        if (!golds || votes.empty()) {
            continue;
        }
        const auto best = std::max_element(votes.begin(), votes.end(),
                                           [](const auto& a, const auto& b) { return a.second < b.second; });
        goldSets.insert(best->first);
    }

    std::lock_guard<std::mutex> lock(mutex_);
    itemRarityByName_ = std::move(itemRarityByName);
    defIndexByName_ = std::move(defIndexByName);
    itemRarityByDef_ = std::move(itemRarityByDef);
    paintKits_ = std::move(paintKits);
    paintKitIdByName_ = std::move(paintKitIdByName);
    sets_ = std::move(sets);
    setsByItem_ = std::move(setsByItem);
    goldSets_ = std::move(goldSets);
    lootLists_ = std::move(lootLists);
    unusualLists_ = std::move(unusualLists);
    lootListByDef_ = std::move(lootListByDef);
    stickerKitIdByName_ = std::move(stickerKitIdByName);
    path_.clear();
    loaded_ = !sets_.empty() && !paintKits_.empty();
    if (!loaded_) {
        errorOut = "items_game.txt has no item_sets or paint_kits";
    }
    return loaded_;
}

bool TradeUpSchema::loaded() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return loaded_;
}

// What the container with this def index can drop -- its revolving loot list (or
// loot_list_name) walked down to the items, the unusual lists included -- in
// list order. Empty when the schema cannot open it.
std::vector<TradeUpSchema::ContainerDrop> TradeUpSchema::container_contents(int defIndex) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<ContainerDrop> drops;
    const auto top = lootListByDef_.find(defIndex);
    if (top == lootListByDef_.end()) {
        return drops;
    }
    // A sub-list's name says its grade ("crate_community_6_mythical"); an
    // unusual list is the rare special item, whatever it is called.
    const auto grade_of = [](const std::string& name, int inherited) {
        static const std::pair<std::string_view, int> suffixes[] = {
            { "_common", 1 }, { "_uncommon", 2 }, { "_rare", 3 }, { "_mythical", 4 },
            { "_legendary", 5 }, { "_ancient", 6 }, { "_immortal", 7 },
        };
        for (const auto& [suffix, grade] : suffixes) {
            if (name.size() >= suffix.size() &&
                name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0) {
                return grade;
            }
        }
        return inherited;
    };
    std::unordered_set<std::string> walked;
    const auto walk = [&](const std::string& listName, int grade, bool rare, auto& self, int depth) -> void {
        if (depth > 12 || !walked.insert(listName).second) {
            return;
        }
        const auto list = lootLists_.find(listName);
        if (list == lootLists_.end()) {
            return;
        }
        for (const std::string& entry : list->second) {
            if (lootLists_.count(entry) != 0) {
                const bool unusual = rare || unusualLists_.count(entry) != 0 ||
                                     entry.find("unusual") != std::string::npos;
                self(entry, grade_of(entry, grade), unusual, self, depth + 1);
                continue;
            }
            ContainerDrop drop;
            split_set_item(entry, drop.attribute, drop.item);
            if (names_rare_special_list(entry)) {  // a list this PC does not have: golds, names not known
                drop.grade = 99;
                drops.push_back(std::move(drop));
                continue;
            }
            const auto def = defIndexByName_.find(drop.item);
            if (def != defIndexByName_.end()) {
                drop.defIndex = stock_def_for(drop.item, def->second);
            }
            if (drop.item == "sticker" || drop.item == "spray" || drop.item == "patch") {
                const auto kit = stickerKitIdByName_.find(drop.attribute);
                drop.kitId = kit != stickerKitIdByName_.end() ? kit->second : 0;
            } else if (!drop.attribute.empty() && drop.attribute != "default") {
                const auto kit = paintKitIdByName_.find(drop.attribute);
                drop.kitId = kit != paintKitIdByName_.end() ? kit->second : 0;
            }
            drop.grade = rare ? 99 : grade;
            if (drop.grade == 0 && drop.defIndex != 0 && drop.kitId != 0) {
                const auto item = itemRarityByName_.find(drop.item);
                const auto kit = paintKits_.find(drop.kitId);
                if (item != itemRarityByName_.end() && kit != paintKits_.end()) {
                    drop.grade = painted_item_rarity(item->second, kit->second.rarity);
                }
            }
            drops.push_back(std::move(drop));
        }
    };
    walk(top->second, 0, false, walk, 0);
    return drops;
}

std::filesystem::path TradeUpSchema::path() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return path_;
}

const TradeUpSchema::PaintKit* TradeUpSchema::paint_kit(int id) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = paintKits_.find(id);
    return found == paintKits_.end() ? nullptr : &found->second;
}

const TradeUpSchema::ItemSet* TradeUpSchema::item_set(const std::string& key) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = sets_.find(key);
    return found == sets_.end() ? nullptr : &found->second;
}

// The rarity the GC gives (def, kit); 0 when either is unknown.
int TradeUpSchema::painted_rarity(int defIndex, int paintKit) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto kit = paintKits_.find(paintKit);
    if (kit == paintKits_.end()) {
        return 0;
    }
    const auto itemRarity = itemRarityByDef_.find(defIndex);
    if (itemRarity == itemRarityByDef_.end()) {
        return 0;
    }
    return painted_item_rarity(itemRarity->second, kit->second.rarity);
}

std::string TradeUpSchema::collection_for(int defIndex, int paintKit) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const std::vector<std::string> keys = sets_of_locked(defIndex, paintKit);
    return keys.empty() ? std::string() : keys.front();  // sorted: the GC's collections.front()
}

// The GC's collection for the Covert contract: the first (sorted) one holding
// this skin whose case has knives or gloves. "" when there is none, and then the
// host refuses the whole contract (20 Dec 2026).
std::string TradeUpSchema::gold_collection_for(int defIndex, int paintKit) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const std::vector<std::string> keys = sets_of_locked(defIndex, paintKit);
    if (goldSets_.empty()) {  // no unusual_loot_lists.txt beside the schema: only the host can say
        return keys.empty() ? std::string() : keys.front();
    }
    for (const std::string& key : keys) {
        if (goldSets_.count(key) != 0) {
            return key;
        }
    }
    return std::string();
}

// Which collections this skin is in.
std::vector<std::string> TradeUpSchema::sets_of_locked(int defIndex, int paintKit) const
{
    const auto found = setsByItem_.find(item_key(defIndex, paintKit));
    if (found != setsByItem_.end() && !found->second.empty()) {
        return found->second;
    }
    // GetCollectionsForPaintKit: any collection holding ANY item with this kit.
    std::vector<std::string> keys;
    for (const auto& [key, set] : sets_) {
        if (!set.isCollection) {
            continue;
        }
        for (const SetItem& item : set.items) {
            if (item.paintKit == paintKit) {
                keys.push_back(key);
                break;
            }
        }
    }
    std::sort(keys.begin(), keys.end());
    return keys;
}

// Every paintable item of `rarity` in the set, in file order.
std::vector<TradeUpSchema::SetItem> TradeUpSchema::candidates(const std::string& setKey, int rarity) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<SetItem> out;
    const auto found = sets_.find(setKey);
    if (found == sets_.end()) {
        return out;
    }
    for (const SetItem& item : found->second.items) {
        if (item.rarity == rarity) {
            out.push_back(item);
        }
    }
    return out;
}

bool TradeUpSchema::has_outcome(int defIndex, int paintKit, int rarity) const
{
    const std::string key = collection_for(defIndex, paintKit);
    return !key.empty() && !candidates(key, rarity).empty();
}

std::size_t TradeUpSchema::item_count() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return defIndexByName_.size();
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::size_t TradeUpSchema::set_count() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return sets_.size();
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::size_t TradeUpSchema::paint_kit_count() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return paintKits_.size();
}

// --- the preview ------------------------------------------------------------

float tradeup_output_wear(float averageWear, float kitMin, float kitMax)
{
    return kitMin + averageWear * (kitMax - kitMin);
}

// Validates and previews a contract exactly as GcMint::Engine::TradeUp would
// judge the same inputs. Never touches the host.
TradeUpPreview preview_tradeup(const TradeUpSchema& schema, const std::vector<TradeUpInput>& inputs)
{
    TradeUpPreview out;
    if (!schema.loaded()) {
        out.problem = "the item schema is not loaded";
        return out;
    }
    if (inputs.size() != static_cast<std::size_t>(kTradeUpInputs) &&
        inputs.size() != static_cast<std::size_t>(kRedTradeUpInputs)) {
        out.problem = "a contract takes " + std::to_string(kTradeUpInputs) + " items, or " +
                      std::to_string(kRedTradeUpInputs) + " Covert items";
        return out;
    }
    out.red = inputs.size() == static_cast<std::size_t>(kRedTradeUpInputs);

    bool statTrakSet = false;
    float totalWear = 0.0F;
    int inputRarity = 0;
    for (const TradeUpInput& input : inputs) {
        if (input.paintKit == 0) {
            out.problem = input.name + " has no paint kit";
            return out;
        }
        if (input.souvenir) {
            out.problem = input.name + " is a souvenir";
            return out;
        }
        if (input.rareSpecial) {
            out.problem = input.name + " is a knife or gloves";
            return out;
        }
        const int rarity = schema.painted_rarity(input.defIndex, input.paintKit);
        if (out.red) {
            if (rarity != kTradeUpRarityAncient) {
                out.problem = input.name + " is not Covert";
                return out;
            }
        } else if (rarity < kTradeUpRarityCommon || rarity > kTradeUpRarityLegendary) {
            out.problem = input.name + (rarity == kTradeUpRarityAncient
                                            ? " is Covert: Covert items only go in the Covert contract"
                                            : " has a rarity that cannot be traded up");
            return out;
        }
        if (inputRarity == 0) {
            inputRarity = rarity;
        } else if (rarity != inputRarity) {
            out.problem = "every item must be the same rarity (" + input.name + " is " +
                          tradeup_rarity_name(rarity) + ", the rest " + tradeup_rarity_name(inputRarity) + ")";
            return out;
        }
        std::string collection = schema.collection_for(input.defIndex, input.paintKit);
        if (out.red && !collection.empty()) {
            collection = schema.gold_collection_for(input.defIndex, input.paintKit);
            if (collection.empty()) {
                out.problem = input.name + " comes from a case or collection without knives or gloves, "
                                           "so it cannot become one";
                return out;
            }
        }
        if (collection.empty()) {
            out.problem = input.name + " is in no collection";
            return out;
        }
        ++out.collectionCounts[collection];
        if (!statTrakSet) {
            out.statTrak = input.statTrak;
            statTrakSet = true;
        } else if (input.statTrak != out.statTrak) {
            out.problem = "every item must be StatTrak, or none of them";
            return out;
        }
        totalWear += input.wear;
    }

    out.inputRarity = inputRarity;
    out.averageWear = std::max(0.0F, std::min(1.0F, totalWear / static_cast<float>(inputs.size())));

    if (out.red) {
        // The host picks the pool (crate loot lists); here only the
        // collection weighting is known.
        for (const auto& [key, count] : out.collectionCounts) {
            out.redCollections[key] = static_cast<double>(count) / static_cast<double>(inputs.size());
        }
        out.outputRarity = kTradeUpRarityAncient;
        out.valid = true;
        return out;
    }

    out.outputRarity = inputRarity + 1;
    // Weighted by inputs, as the GC's weightedCollections: a collection with
    // no item at the output rarity contributes nothing, and lowers nothing
    // either -- the roll is over the collections that do.
    int weightedTotal = 0;
    std::map<std::string, std::vector<TradeUpSchema::SetItem>> validByCollection;
    for (const auto& [key, count] : out.collectionCounts) {
        std::vector<TradeUpSchema::SetItem> candidates = schema.candidates(key, out.outputRarity);
        std::vector<TradeUpSchema::SetItem> valid;
        for (const TradeUpSchema::SetItem& candidate : candidates) {
            const TradeUpSchema::PaintKit* kit = schema.paint_kit(candidate.paintKit);
            if (!kit) {
                continue;
            }
            const float wear = tradeup_output_wear(out.averageWear, kit->minWear, kit->maxWear);
            if (wear < kit->minWear || wear > kit->maxWear) {
                continue;
            }
            valid.push_back(candidate);
        }
        if (candidates.empty()) {
            continue;  // GetTradeUpCandidates false: not in the roll at all
        }
        weightedTotal += count;
        validByCollection[key] = std::move(valid);
    }
    if (weightedTotal == 0) {
        out.problem = "none of these items' collections has anything at " +
                      std::string(tradeup_rarity_name(out.outputRarity));
        return out;
    }
    for (const auto& [key, valid] : validByCollection) {
        const double collectionChance =
            static_cast<double>(out.collectionCounts[key]) / static_cast<double>(weightedTotal);
        if (valid.empty()) {
            continue;  // the GC would refuse this roll; a chance that cannot land
        }
        for (const TradeUpSchema::SetItem& candidate : valid) {
            const TradeUpSchema::PaintKit* kit = schema.paint_kit(candidate.paintKit);
            TradeUpOutcome outcome;
            outcome.defIndex = candidate.defIndex;
            outcome.paintKit = candidate.paintKit;
            outcome.rarity = candidate.rarity;
            outcome.collection = key;
            outcome.chance = collectionChance / static_cast<double>(valid.size());
            outcome.wear = kit ? tradeup_output_wear(out.averageWear, kit->minWear, kit->maxWear) : out.averageWear;
            out.outcomes.push_back(outcome);
        }
    }
    std::sort(out.outcomes.begin(), out.outcomes.end(), [](const TradeUpOutcome& a, const TradeUpOutcome& b) {
        return a.chance != b.chance ? a.chance > b.chance : a.collection < b.collection;
    });
    out.valid = true;
    return out;
}

}  // namespace cs
