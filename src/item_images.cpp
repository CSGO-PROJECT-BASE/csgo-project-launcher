// Finds the picture address of an item. What other files may use from here is
// listed in item_images.hpp.

#include "csgo_project/item_images.hpp"

#include "csgo_project/client_state.hpp"
#include "csgo_project/http_client.hpp"

#include "item_catalog.hpp"

#include <cctype>
#include <memory>
#include <mutex>
#include <sstream>
#include <utility>

#include <chrono>

namespace cs {

void ItemImageResolver::set_logger(std::function<void(const std::string&)> logger)
{
    std::lock_guard<std::mutex> lock(mutex_);
    logger_ = std::move(logger);
}

void ItemImageResolver::log(const std::string& line) const
{
    // Copied under the lock, called outside it: the logger writes to a file and
    // must not be holding the cache while it does.
    std::function<void(const std::string&)> logger;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        logger = logger_;
    }
    if (logger) {
        logger(line);
    }
}

namespace {

// Where the object that opens at "key": { ends, looking between `from` and
// `limit`. `bodyStart` is set to just inside its opening brace. npos when
// there is no such key with an object as its value. Braces inside strings are
// skipped, so a brace in a name or an address cannot throw the count out.
std::size_t object_span_in(const std::string& sheet, const std::string& key, std::size_t from,
                           std::size_t limit, std::size_t& bodyStart)
{
    const std::string token = "\"" + key + "\"";
    std::size_t pos = sheet.find(token, from);
    while (pos != std::string::npos && pos < limit) {
        const std::size_t colon = sheet.find_first_not_of(" \t\r\n", pos + token.size());
        if (colon != std::string::npos && sheet[colon] == ':') {
            const std::size_t brace = sheet.find_first_not_of(" \t\r\n", colon + 1);
            if (brace != std::string::npos && sheet[brace] == '{') {
                int depth = 0;
                for (std::size_t i = brace; i < limit && i < sheet.size(); ++i) {
                    const char ch = sheet[i];
                    if (ch == '"') {
                        // skip the string body so braces inside values are ignored
                        ++i;
                        while (i < sheet.size() && sheet[i] != '"') {
                            i += (sheet[i] == '\\') ? 2 : 1;
                        }
                        continue;
                    }
                    if (ch == '{') {
                        ++depth;
                    } else if (ch == '}') {
                        if (--depth == 0) {
                            bodyStart = brace + 1;
                            return i;
                        }
                    }
                }
            }
        }
        pos = sheet.find(token, pos + token.size());
    }
    return std::string::npos;
}

// The text of the first "image" value between `from` and `limit`, or empty.
std::string image_value_in(const std::string& sheet, std::size_t from, std::size_t limit)
{
    const std::size_t imagePos = sheet.find("\"image\"", from);
    if (imagePos == std::string::npos || imagePos >= limit) {
        return {};
    }
    const std::size_t colon = sheet.find(':', imagePos + 7);
    if (colon == std::string::npos || colon >= limit) {
        return {};
    }
    const std::size_t start = sheet.find('"', colon + 1);
    const std::size_t stop = start != std::string::npos ? sheet.find('"', start + 1) : std::string::npos;
    if (stop == std::string::npos || stop > limit) {
        return {};
    }
    return sheet.substr(start + 1, stop - start - 1);
}

// 7 Oct 2026: the picture of a plain, unpainted item (a stock AK-47, a
// vanilla Karambit) by its def_index, from the small "base weapons" sheet.
// The main sheet has no pictures for stock guns at all. Fetched at most once
// per run (it is about 40 KB), and only when a plain item is first shown.
std::string base_item_image(int defIndex)
{
    if (defIndex <= 0) {
        return {};
    }
    static std::mutex baseMutex;
    static std::shared_ptr<const std::string> baseSheet;
    // 18 Oct 2026: a failed fetch is tried again after a minute rather than
    // never again this run.
    static std::chrono::steady_clock::time_point lastAttempt{};
    std::shared_ptr<const std::string> sheet;
    {
        std::lock_guard<std::mutex> lock(baseMutex);
        const auto now = std::chrono::steady_clock::now();
        if (!baseSheet && (lastAttempt.time_since_epoch().count() == 0 || now - lastAttempt >= std::chrono::seconds(60))) {
            lastAttempt = now;
            const HttpResponse response = http_get_url(
                "https://raw.githubusercontent.com/ByMykel/CSGO-API/main/public/api/en/base_weapons.json", 10000);
            if (response.statusCode == 200 && !response.body.empty()) {
                baseSheet = std::make_shared<const std::string>(response.body);
            }
        }
        sheet = baseSheet;
    }
    if (!sheet) {
        return {};
    }
    // Each entry is one flat object: ... "def_index": 507, ... "image": "..."
    const std::string token = "\"def_index\"";
    const std::string wanted = std::to_string(defIndex);
    std::size_t pos = sheet->find(token);
    while (pos != std::string::npos) {
        const std::size_t next = sheet->find(token, pos + token.size());
        const std::size_t limit = next == std::string::npos ? sheet->size() : next;
        std::size_t value = sheet->find(':', pos + token.size());
        if (value != std::string::npos) {
            value = sheet->find_first_not_of(" \t\r\n\"", value + 1);
        }
        if (value != std::string::npos && sheet->compare(value, wanted.size(), wanted) == 0) {
            const std::size_t after = value + wanted.size();
            const bool wholeNumber = after >= sheet->size() || !std::isdigit(static_cast<unsigned char>((*sheet)[after]));
            if (wholeNumber) {
                return image_value_in(*sheet, after, limit);
            }
        }
        pos = next;
    }
    return {};
}

}  // namespace

std::string ItemImageResolver::cache_key(const InventoryItem& item)
{
    // 18 Oct 2026: WITHOUT the item's id. The picture is worked out from the
    // name, the collection, the paint kit and the type and nothing else, so
    // thirty copies of one case are one key. With the id in it every item was
    // its own key, a 9,000-item inventory registered 9,000 of them, and the
    // registry (which forgets the oldest) had already forgotten the keys of
    // the items at the top of the grid by the time the page asked for them --
    // an empty answer the page then kept for good. That was most of the
    // "pictures that never load". The leading 0 keeps the key's shape (the
    // page treats it as opaque either way).
    std::ostringstream key;
    key << 0 << "|" << item.itemName << "|" << item.collectionName << "|" << item.paintKit << "|" << static_cast<int>(item.itemType);
    return key.str();
}

const ItemCatalogEntry* ItemImageResolver::find_catalog_entry(const InventoryItem& item) const
{
    if (item.itemName.empty()) {
        return nullptr;
    }

    const std::string normalizedQuery = normalize_skin_name(item.itemName);
    const std::string normalizedCollection = normalize_skin_name(item.collectionName);
    const cs::ItemCatalogEntry* bestEntry = nullptr;
    int bestScore = -1;

    // The catalog side is normalised once per process (it was ~27,000 string
    // rebuilds for every item whose picture was looked up).
    const auto& catalog = all_catalog_entries();
    const auto& normalizedCatalog = normalized_catalog_names();
    for (std::size_t index = 0; index < catalog.size(); ++index) {
        const cs::ItemCatalogEntry& candidate = catalog[index];
        const std::string& normalizedName = normalizedCatalog[index].name;
        const std::string& normalizedCollectionName = normalizedCatalog[index].collection;
        int score = 0;

        if (normalizedName == normalizedQuery) {
            score += 120;
        } else if (normalizedName.find(normalizedQuery) != std::string::npos) {
            score += 80;
        }

        if (normalizedCollectionName == normalizedCollection) {
            score += 20;
        }

        if (item.paintKit > 0 && candidate.paintKitId == item.paintKit) {
            score += 60;
        }

        if (candidate.defIndex != 0) {
            score += 5;
        }

        if (score > bestScore) {
            bestScore = score;
            bestEntry = &candidate;
        }
    }

    return bestEntry;
}

// The sheet is nested by IDS, not by name:
//     "skins": { "<def_index>": { "<paint_kit>": { "name":..., "image":... } } }
// Every Doppler phase is its own paint-kit key under the same knife, while
// they all share one display name - which is why looking an image up by
// name handed every phase whichever one the sheet listed first (Ruby).
// Walking the nesting with brace tracking is exact: the def_index must be a
// key at its level and the paint kit a key inside THAT object, so stray
// digits elsewhere in the document cannot match.
std::string ItemImageResolver::find_by_ids(int defIndex, int paintKit) const
{
    if (defIndex <= 0 || paintKit < 0 || sheet_.empty()) {
        return {};
    }

    // 7 Oct 2026: paint kit 0 is a plain, unpainted item. The sheet files a
    // vanilla knife under its knife with the key "null" in place of a paint
    // kit number. This used to give up on paint kit 0, and the item fell
    // through to a loose search that showed a plain Karambit (def_index 507)
    // as "AUG | Ricochet" (paint kit 507).
    const std::string kitKey = paintKit > 0 ? std::to_string(paintKit) : std::string("null");

    // Category-agnostic: find the def_index wherever it sits as a KEY whose
    // value is an object, then the paint kit as a key inside that object.
    // Hard-coding the wrapper names ("skins"/"knives"/"gloves") is what made
    // this miss - knives are not filed where the old numeric fallback
    // assumed. Requiring both to be real keys, with brace tracking, is what
    // keeps stray digits in URLs and ids from matching.
    const std::size_t end = sheet_.size();
    const std::string defKey = std::to_string(defIndex);
    const std::string defToken = "\"" + defKey + "\"";
    std::size_t search = 0;
    while (search < end) {
        std::size_t weaponBody = 0;
        const std::size_t weaponEnd = object_span_in(sheet_, defKey, search, end, weaponBody);
        if (weaponEnd == std::string::npos) {
            break;
        }
        std::size_t kitBody = 0;
        const std::size_t kitEnd = object_span_in(sheet_, kitKey, weaponBody, weaponEnd, kitBody);
        if (kitEnd != std::string::npos) {
            const std::string image = image_value_in(sheet_, kitBody, kitEnd);
            if (!image.empty()) {
                return image;
            }
        }
        // that def_index object did not hold this kit - keep looking, the
        // same number can key more than one thing in the document
        const std::size_t next = sheet_.find(defToken, weaponBody);
        search = (next == std::string::npos || next >= weaponEnd) ? weaponEnd + 1 : next;
    }

    log(std::string("find_item_image_by_ids: no image for def_index=") +
              std::to_string(defIndex) + " paint_kit=" + std::to_string(paintKit));
    return {};
}

// Finds the picture of an item by its name.
std::string ItemImageResolver::find_by_name(const std::string& itemName)
{
    if (itemName.empty() || sheet_.empty()) {
        return {};
    }

    const std::string starPrefix = std::string("\xE2\x98\x85 ");

    auto unique_push_back = [](std::vector<std::string>& candidates, const std::string& candidate) {
        if (candidate.empty()) {
            return;
        }

        for (const auto& existing : candidates) {
            if (existing == candidate) {
                return;
            }
        }

        candidates.push_back(candidate);
    };

    auto build_star_name = [&](const std::string& value) {
        std::string out = starPrefix;
        out.append(value);
        return out;
    };

    auto escape_json_string = [](const std::string& value) -> std::string {
        std::string escaped;
        escaped.reserve(value.size());
        for (unsigned char ch : value) {
            if (ch == '\\' || ch == '"') {
                escaped.push_back('\\');
                escaped.push_back(static_cast<char>(ch));
            } else {
                escaped.push_back(static_cast<char>(ch));
            }
        }
        return escaped;
    };

    // requiredPhase: Doppler entries in the sheet all share ONE name
    // ("\u2605 Bayonet | Doppler") and are told apart by a "phase" field
    // ("Phase 1".."Phase 4", "Ruby", "Sapphire", "Emerald", "Black Pearl").
    // Matching on the name alone therefore returned whichever phase the
    // sheet happens to list first - Ruby - for every phase.
    auto tryFindImageInJson = [&escape_json_string](const std::string& json, const std::string& name,
                                                    const std::string& requiredPhase) -> std::string {
        if (json.empty() || name.empty()) {
            return {};
        }

        const std::string escapedName = escape_json_string(name);
        std::size_t namePos = json.find(escapedName);
        while (namePos != std::string::npos) {
            // The name must span a WHOLE JSON string, not sit inside one.
            // A plain substring search made "Butterfly Knife | Doppler"
            // match inside "\u2605 Butterfly Knife | Doppler (Ruby)", so every
            // phase this sheet does not list by name - Black Pearl, Sapphire,
            // Emerald - inherited whichever phase happened to appear first.
            const bool wholeString =
                namePos > 0 && json[namePos - 1] == '"' &&
                namePos + escapedName.size() < json.size() &&
                json[namePos + escapedName.size()] == '"';
            if (!wholeString) {
                namePos = json.find(escapedName, namePos + escapedName.size());
                continue;
            }
            const std::size_t nameKeyPos = json.rfind("\"name\"", namePos);
            if (nameKeyPos != std::string::npos) {
                const std::size_t imagePos = json.find("\"image\"", nameKeyPos);
                bool phaseOk = true;
                if (!requiredPhase.empty() && imagePos != std::string::npos) {
                    phaseOk = false;
                    const std::size_t phaseKeyPos = json.find("\"phase\"", nameKeyPos);
                    if (phaseKeyPos != std::string::npos && phaseKeyPos < imagePos) {
                        const std::size_t valueStart = json.find('"', json.find(':', phaseKeyPos) + 1);
                        const std::size_t valueEnd = valueStart != std::string::npos
                            ? json.find('"', valueStart + 1) : std::string::npos;
                        if (valueEnd != std::string::npos) {
                            phaseOk = json.compare(valueStart + 1, valueEnd - valueStart - 1,
                                                   requiredPhase) == 0;
                        }
                    }
                }
                if (imagePos != std::string::npos && phaseOk) {
                    const std::size_t imageValuePos = json.find(':', imagePos + std::string("\"image\"").size());
                    if (imageValuePos != std::string::npos) {
                        const std::size_t imageStart = json.find('"', imageValuePos + 1);
                        if (imageStart != std::string::npos) {
                            const std::size_t imageEnd = json.find('"', imageStart + 1);
                            if (imageEnd != std::string::npos) {
                                return json.substr(imageStart + 1, imageEnd - imageStart - 1);
                            }
                        }
                    }
                }
            }
            namePos = json.find(escapedName, namePos + escapedName.size());
        }

        return {};
    };

    // The phase this item actually is, taken from its own "(...)" suffix.
    // Only demanded of a base "| Doppler" candidate - the full name, when a
    // sheet happens to carry it, already identifies the phase by itself.
    std::string dopplerPhase;
    if (itemName.size() > 2 && itemName.back() == ')' &&
        itemName.find(" | Doppler") != std::string::npos) {
        const std::size_t open = itemName.rfind(" (");
        if (open != std::string::npos) {
            dopplerPhase = itemName.substr(open + 2, itemName.size() - open - 3);
        }
    }

    auto tryFindImage = [this, &tryFindImageInJson, &dopplerPhase](const std::string& name) -> std::string {
        const bool isDopplerBase = !dopplerPhase.empty() &&
                                   name.find(" | Doppler") != std::string::npos &&
                                   name.back() != ')';
        const std::string wantPhase = isDopplerBase ? dopplerPhase : std::string();
        std::string result = tryFindImageInJson(sheet_, name, wantPhase);
        if (!result.empty()) {
            return result;
        }

        if (name.find("Bayonet") == std::string::npos &&
            name.find("Knife") == std::string::npos &&
            name.find("Gloves") == std::string::npos &&
            name.find(" | ") == std::string::npos) {
            return {};
        }

        // The remote sheet is fetched AT MOST ONCE per launcher run.
        // It used to be re-downloaded for every candidate that missed -
        // several megabytes per miss, and every unresolvable item burns
        // four candidates - which got the launcher rate limited by
        // raw.githubusercontent (HTTP 429 all over the debug log). Once
        // that happens no image resolves at all, which is what "images are
        // not loading" looks like from the outside.
        static std::mutex remoteSheetMutex;
        static std::shared_ptr<const std::string> remoteSheet;
        static bool remoteSheetAttempted = false;
        std::shared_ptr<const std::string> sheet;
        {
            std::lock_guard<std::mutex> lock(remoteSheetMutex);
            if (!remoteSheetAttempted) {
                remoteSheetAttempted = true;
                const HttpResponse resp = http_get_url(
                    "https://raw.githubusercontent.com/ByMykel/CSGO-API/main/public/api/en/skins.json", 10000);
                if (resp.statusCode == 200 && !resp.body.empty()) {
                    remoteSheet = std::make_shared<const std::string>(resp.body);
                    log("find_item_image_by_name: cached the remote skin sheet (" +
                              std::to_string(resp.body.size()) + " bytes)");
                } else {
                    log("find_item_image_by_name: remote skin sheet unavailable (status=" +
                              std::to_string(resp.statusCode) +
                              "); name fallback disabled for the rest of this run");
                }
            }
            sheet = remoteSheet;
        }

        if (sheet) {
            result = tryFindImageInJson(*sheet, name, wantPhase);
        }

        return result;
    };

    std::vector<std::string> nameCandidates;
    unique_push_back(nameCandidates, itemName);

    const std::string strippedName = strip_inventory_star_prefix(itemName);
    unique_push_back(nameCandidates, strippedName);

    log(std::string("find_item_image_by_name: initial candidates for '") + itemName + "' count=" + std::to_string(nameCandidates.size()));

    const auto appendKnifeAndGloveVariants = [&](const std::string& baseName) {
        const std::vector<std::string> knifeVariants = {
            "M9 ", "Karambit ", "Flip ", "Gut ", "Bowie ", "Shadow ",
            "Falchion ", "Huntsman ", "Talon ", "Ursus ", "Navaja ", "Stiletto ",
            "Survival ", "Nomad ", "Skeleton ", "Paracord "
        };

        for (const auto& variant : knifeVariants) {
            if (baseName.find(variant) == 0) {
                const std::string variantStrip = baseName.substr(variant.size());
                unique_push_back(nameCandidates, variantStrip);
                unique_push_back(nameCandidates, build_star_name(variantStrip));
                break;
            }
        }

        unique_push_back(nameCandidates, build_star_name(baseName));
    };

    if (strippedName.find("Bayonet") != std::string::npos ||
        strippedName.find("Knife") != std::string::npos ||
        strippedName.find("Gloves") != std::string::npos) {
        appendKnifeAndGloveVariants(strippedName);
    }

    // Doppler phases carry the finish in parentheses ("Karambit | Doppler
    // (Sapphire)"), and no sheet lists a name in that shape - every phase
    // is filed under the plain "| Doppler" entry. Without the stripped
    // base the lookup fails and inventory_item_api_url falls through to a
    // raw substring scan for the def_index/paint_kit DIGITS, which happily
    // matches those digits anywhere in the JSON and returns whatever
    // "image" follows: an unrelated knife. That is the wrong-picture bug
    // on Dopplers. Phase-specific art is not available by name, so the
    // base Doppler image is the honest answer.
    // ClientState:: qualified — the helper is a static on the state class, next
    // to the file writer that already uses it, and this is a free function.
    for (const std::string& dopplerBase : ClientState::doppler_base_name_candidates(strippedName)) {
        unique_push_back(nameCandidates, dopplerBase);
        unique_push_back(nameCandidates, build_star_name(dopplerBase));
    }

    for (const auto& candidate : nameCandidates) {
        log(std::string("find_item_image_by_name: trying candidate '") + candidate + "'");
        const std::string result = tryFindImage(candidate);
        if (!result.empty()) {
            log(std::string("find_item_image_by_name: found image for candidate '") + candidate + "'" );
            return result;
        }
    }

    // Last resort for a Doppler whose phase this sheet does not carry: take
    // the base entry whatever phase it is. Deliberately after every other
    // candidate, so a phase that IS listed always wins over this - it is
    // the "some Doppler art beats a wrong guess" case, not the normal path.
    if (!dopplerPhase.empty()) {
        for (const std::string& dopplerBase : ClientState::doppler_base_name_candidates(strippedName)) {
            for (const std::string& variant : { dopplerBase, build_star_name(dopplerBase) }) {
                const std::string result = tryFindImageInJson(sheet_, variant, std::string());
                if (!result.empty()) {
                    log(std::string("find_item_image_by_name: phase '") + dopplerPhase +
                              "' not listed, using the base Doppler art for '" + itemName + "'");
                    return result;
                }
            }
        }
    }

    log(std::string("find_item_image_by_name: no candidates resolved for '") + itemName + "'");
    return {};
}

/**
 * Fetches the item sheet once, and returns whether there is one to read.
 *
 * The whole fetch happens under `sheetMutex_`, and `sheet_` is never written
 * again afterwards -- which is what lets every reader below touch it without a
 * lock. The classic client could read it unlocked because only its single
 * image worker ever called this; the bridge dispatcher has a POOL of workers,
 * so the same code became a data race on a std::string the moment it was
 * shared.
 */
void ItemImageResolver::remember(const InventoryItem& item)
{
    // Bounded so a long session cannot grow this without limit. Well above any
    // page's worth of items, and small enough to stay a rounding error.
    // 18 Oct 2026: 20,000 distinct pictures (keys are per kind of item now,
    // not per item, so a whole inventory is a few thousand at most).
    constexpr std::size_t kMaxRemembered = 20000;

    const std::string key = cache_key(item);
    std::lock_guard<std::mutex> lock(mutex_);
    if (known_.emplace(key, item).second) {
        knownOrder_.push_back(key);
        while (knownOrder_.size() > kMaxRemembered) {
            known_.erase(knownOrder_.front());
            knownOrder_.pop_front();
        }
    }
}

// Artwork for a remembered key. Empty for a key that was never seen.
std::string ItemImageResolver::url_for_key(const std::string& key)
{
    InventoryItem item;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = known_.find(key);
        if (found == known_.end()) {
            // A key this process never handed out. Nothing to resolve, and
            // nothing to say about it either.
            return {};
        }
        item = found->second;
    }
    // Copied out and resolved WITHOUT the lock: url_for blocks on the network
    // the first time, and holding the registry through that would stall every
    // other item on the page.
    return url_for(item);
}

// Makes sure the list of pictures is loaded.
bool ItemImageResolver::ensure_sheet()
{
    std::lock_guard<std::mutex> lock(sheetMutex_);
    if (sheetLoaded_) {
        return true;
    }
    // 18 Oct 2026: a failed fetch is tried again after a minute. It used to
    // be marked loaded either way, so one network blip at start-up meant no
    // pictures at all until the launcher was restarted. The minute is what
    // stops every item on a page re-downloading several megabytes.
    const auto now = std::chrono::steady_clock::now();
    if (sheetFailedAt_.time_since_epoch().count() != 0 && now - sheetFailedAt_ < std::chrono::seconds(60)) {
        return false;
    }
    const HttpResponse response = http_get_url(
        "https://raw.githubusercontent.com/ByMykel/CSGO-API/main/public/api/en/inventory.json",
        20000);
    if (response.statusCode != 200 || response.body.empty()) {
        sheetFailedAt_ = now;
        log("item sheet fetch failed, status=" + std::to_string(response.statusCode) + "; trying again in a minute");
        return false;
    }
    sheet_ = response.body;
    sheetLoaded_ = true;
    return true;
}

// The artwork URL for `item`, or empty when the sheet has none. BLOCKING on
// first use: the item sheet is fetched once, and it is a few megabytes. Never
// call this on a thread that must not stall.
std::string ItemImageResolver::url_for(const InventoryItem& item)
{
    if (item.itemName.empty()) {
        return {};
    }

    // Keyed by what the answer is worked out from -- the name, the collection
    // and the paint kit -- not by the item, so thirty copies of one case are
    // one lookup instead of thirty. The name's length goes first so no two
    // different (name, collection) pairs can spell the same key.
    const std::string cacheKey = std::to_string(item.itemName.size()) + ":" + item.itemName +
                                 item.collectionName + "|" + std::to_string(item.paintKit);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto cachedUrl = urls_.find(cacheKey);
        if (cachedUrl != urls_.end()) {
            return cachedUrl->second;
        }
    }

    // CS2 Dopplers (6 Nov 2026: "make it so cs2 dopplers just use the
    // doppler images related to their phase"). "Karambit | Doppler (CS2)
    // (Phase 2)" and "... | Gamma Doppler (CS2) (Emerald)" are our own paint
    // kits (3001 up), which no item sheet carries, so they had no picture.
    // They take the stock phase's: the same name without " (CS2)", resolved
    // as that item -- its catalog entry (doppler_phase_catalog.hpp) has the
    // stock phase's paint kit, which the sheet files by id, so each phase gets
    // its own picture. Paint kit 0 so the CS2 kit cannot win the catalog match.
    {
        static const std::string cs2Tag = " (CS2)";
        const std::size_t tagAt = item.itemName.find(cs2Tag);
        if (tagAt != std::string::npos && item.itemName.find("Doppler") != std::string::npos) {
            InventoryItem stock = item;
            stock.itemName.erase(tagAt, cs2Tag.size());
            stock.paintKit = 0;
            const std::string stockUrl = url_for(stock);
            if (!stockUrl.empty()) {
                std::lock_guard<std::mutex> lock(mutex_);
                urls_[cacheKey] = stockUrl;
            }
            return stockUrl;
        }
    }

    log(std::string("inventory_item_api_url: resolving " ) + item.itemName + " (paintKit=" + std::to_string(item.paintKit) + ", collection=" + item.collectionName + ")");

    if (!ensure_sheet()) {
        log("inventory_item_api_url: no item sheet, so no image for " + item.itemName);
        return {};
    }

    const cs::ItemCatalogEntry* entry = find_catalog_entry(item);
    if (entry != nullptr) {
        log(std::string("inventory_item_api_url: matched catalog entry for ") + item.itemName + " defIndex=" + std::to_string(entry->defIndex) + " paintKitId=" + std::to_string(entry->paintKitId));
    } else {
        log(std::string("inventory_item_api_url: no catalog entry for ") + item.itemName);
    }

    std::string imageUrl;

    // Ids first: they identify a Doppler PHASE, a name cannot.
    // A plain, unpainted gun, knife or pair of gloves (7 Oct 2026): a skin-type
    // entry with no paint kit on the item or in the catalog.
    bool plainItem = false;
    if (entry != nullptr) {
        const int paintKitToFind = item.paintKit > 0 ? item.paintKit : entry->paintKitId;
        plainItem = paintKitToFind <= 0 && entry->defIndex > 0 &&
                    entry->itemType == cs::InventoryItemType::Skin &&
                    entry->collection != std::string_view("Cases") &&
                    entry->collection != std::string_view("Tools");
        if (paintKitToFind > 0 || plainItem) {
            imageUrl = find_by_ids(entry->defIndex, paintKitToFind > 0 ? paintKitToFind : 0);
        }
        if (!imageUrl.empty()) {
            log(std::string("inventory_item_api_url: found image via def_index/paint_kit ") +
                      std::to_string(entry->defIndex) + "/" + std::to_string(paintKitToFind));
            std::lock_guard<std::mutex> lock(mutex_);
            urls_[cacheKey] = imageUrl;
            return imageUrl;
        }
    }

    // Then exact name lookup (works for all item types)
    imageUrl = find_by_name(item.itemName);
    if (!imageUrl.empty()) {
        log(std::string("inventory_item_api_url: found image via exact name lookup: ") + imageUrl);
        std::lock_guard<std::mutex> lock(mutex_);
        urls_[cacheKey] = imageUrl;
        return imageUrl;
    }

    if (entry && entry->defIndex != 0) {
        std::vector<std::string> categoryKeys;
        if (entry->itemType == cs::InventoryItemType::Key) {
            categoryKeys.push_back("keys");
        } else if (entry->itemType == cs::InventoryItemType::Case || entry->collection == std::string_view("Cases") || entry->collection == std::string_view("Tools")) {
            categoryKeys.push_back("crates");
            categoryKeys.push_back("cases");
            categoryKeys.push_back("tools");
        } else if (entry->itemType == cs::InventoryItemType::Sticker) {
            categoryKeys.push_back("stickers");
        } else if (entry->itemType == cs::InventoryItemType::MusicKit) {
            categoryKeys.push_back("music_kits");
        } else if (entry->itemType == cs::InventoryItemType::Agent) {
            categoryKeys.push_back("agents");
        } else if (entry->itemType == cs::InventoryItemType::Graffiti) {
            categoryKeys.push_back("graffiti");
        } else {
            categoryKeys.push_back("skins");
            categoryKeys.push_back("knives");
            categoryKeys.push_back("gloves");
        }

        // 7 Oct 2026: this used to look for the DIGITS of the def_index
        // anywhere after the category's name, then the digits of the paint
        // kit, and take whatever "image" came next. Digits turn up all over
        // the sheet (other items' paint kits, picture addresses), so it
        // handed back some other item's picture: a plain Karambit came out as
        // an AUG. It now only accepts the def_index as a real key directly
        // inside that category. For guns, knives and gloves there is nothing
        // more to find here that the id lookup above has not already tried,
        // so those get the plain-item sheet or no picture. No picture is
        // better than the wrong one.
        auto try_extract_image_from_category = [this, &entry, &imageUrl](const std::string& categoryKey) -> bool {
            if (categoryKey == "skins" || categoryKey == "knives" || categoryKey == "gloves") {
                return false;
            }
            std::size_t categoryBody = 0;
            const std::size_t categoryEnd = object_span_in(sheet_, categoryKey, 0, sheet_.size(), categoryBody);
            if (categoryEnd == std::string::npos) {
                return false;
            }
            std::size_t itemBody = 0;
            const std::size_t itemEnd =
                object_span_in(sheet_, std::to_string(entry->defIndex), categoryBody, categoryEnd, itemBody);
            if (itemEnd == std::string::npos) {
                return false;
            }
            imageUrl = image_value_in(sheet_, itemBody, itemEnd);
            if (!imageUrl.empty()) {
                log(std::string("inventory_item_api_url: found image in '") + categoryKey + "' for def_index " +
                    std::to_string(entry->defIndex));
            }
            return !imageUrl.empty();
        };

        for (const auto& categoryKey : categoryKeys) {
            if (try_extract_image_from_category(categoryKey)) {
                break;
            }
        }
    }

    if (imageUrl.empty() && plainItem) {
        imageUrl = base_item_image(entry->defIndex);
        if (!imageUrl.empty()) {
            log(std::string("inventory_item_api_url: found plain item picture for def_index ") +
                std::to_string(entry->defIndex));
        }
    }

    if (imageUrl.empty()) {
        log(std::string("inventory_item_api_url: trying fallback exact name lookup for '") + item.itemName + "'");
        imageUrl = find_by_name(item.itemName);
    }

    if (imageUrl.empty()) {
        log(std::string("inventory_item_api_url: no image url resolved for ") + item.itemName);
        // Remembered too: both sheets are fetched at most once per run, so
        // asking again can only walk them again to the same "no picture".
        std::lock_guard<std::mutex> lock(mutex_);
        urls_[cacheKey] = std::string();
        return {};
    }

    log(std::string("inventory_item_api_url: resolved image url for ") + item.itemName + " -> " + imageUrl);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        urls_[cacheKey] = imageUrl;
    }
    return imageUrl;
}

}  // namespace cs
