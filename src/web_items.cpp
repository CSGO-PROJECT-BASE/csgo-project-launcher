// The website's item reads (11 Nov 2026). See
// include/csgo_project/web_items.hpp for what it is for and who may ask.
#include "csgo_project/host_market_prices.hpp"
#include "csgo_project/web_items.hpp"

#include "csgo_project/client_state.hpp"
#include "csgo_project/inventory_price_cache.hpp"
#include "csgo_project/inventory_pricing.hpp"
#include "csgo_project/json.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <random>
#include <unordered_set>
#include <utility>

namespace cs {
namespace {

std::string fail_json(const std::string& error)
{
    json::Value out = json::Value::object();
    out.set("ok", false);
    out.set("error", error);
    return out.serialize();
}

// Constant time for equal lengths, so a wrong guess learns nothing from how
// long the answer took.
bool same_password(const std::string& presented, const std::string& expected)
{
    if (presented.size() != expected.size() || expected.empty()) {
        return false;
    }
    unsigned char difference = 0;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        difference |= static_cast<unsigned char>(presented[i] ^ expected[i]);
    }
    return difference == 0;
}

bool is_loopback(const std::string& peer)
{
    return peer == "127.0.0.1" || peer == "::1" || peer == "::ffff:127.0.0.1" || peer == "localhost";
}

// Splits a request into lines.
std::unordered_map<std::string, std::string> read_lines(const std::string& body)
{
    std::unordered_map<std::string, std::string> out;
    std::size_t start = 0;
    int read = 0;
    while (start < body.size() && read < 32) {
        std::size_t end = body.find('\n', start);
        if (end == std::string::npos) {
            end = body.size();
        }
        std::string line = body.substr(start, end - start);
        start = end + 1;
        ++read;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const std::size_t equals = line.find('=');
        if (equals == std::string::npos || equals == 0) {
            continue;
        }
        out[line.substr(0, equals)] = line.substr(equals + 1);
    }
    return out;
}

bool all_digits(const std::string& text, std::size_t maxLength)
{
    return !text.empty() && text.size() <= maxLength &&
           std::all_of(text.begin(), text.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

// The pattern number the launcher shows (inventory_commands.cpp inventory/list):
// the item's own seed, or the one the game works out from the item id.
int launcher_pattern(const InventoryItem& item)
{
    return item.paintSeed > 0 ? item.paintSeed : (item.itemId % 1000) + 1;
}

struct PriceAnswer {
    long long cents = 0;
    bool known = false;
    bool pending = false;
};

// One item as the launcher's inventory/list describes it, plus the few things
// the website needs to place it (storage, base weapon).
json::Value item_json(const InventoryItem& item, const PriceAnswer& price, const InventoryPricing& pricing,
                      const WebItemsService::ImageLookup& images)
{
    json::Value row = json::Value::object();
    // As text: a host item id can outgrow what a JSON number keeps exactly.
    row.set("id", std::to_string(item.dbItemId));
    row.set("name", item.itemName);
    row.set("collection", item.collectionName);
    row.set("rarity", to_string(item.rarity));
    const InventoryItemType type = effective_item_type(item);
    row.set("itemType", to_string(type));
    row.set("statTrak", item.statTrakCount >= 0);
    row.set("statTrakKills", static_cast<long long>(item.statTrakCount >= 0 ? item.statTrakCount : 0));
    row.set("souvenir", item.souvenir);
    row.set("tournamentEventId", static_cast<long long>(item.tournamentEventId));
    row.set("nameTag", item.nameTag);
    row.set("acquiredAt", static_cast<long long>(item.acquiredAt));
    row.set("tradeLockUntil", static_cast<long long>(item.tradeLockUntil));

    // A vanilla knife or a stickered stock gun is a Skin by type and has no
    // finish: no float, no wear, no pattern. The launcher's own rule.
    const bool isSkin = type == InventoryItemType::Skin && !is_vanilla_item_name(item.itemName);
    row.set("isSkin", isSkin);
    if (isSkin) {
        row.set("floatValue", static_cast<double>(item.floatValue));
        row.set("wear", std::string(wear_name_for_float(item.floatValue)));
        row.set("pattern", static_cast<long long>(launcher_pattern(item)));
    } else {
        row.set("floatValue", json::Value());
        row.set("wear", json::Value());
        row.set("pattern", json::Value());
    }
    row.set("paintIndex", static_cast<long long>(pricing.display_paint_index(item)));
    const InventoryPricing::PatternTier tier = pricing.pattern_tier_info(item);
    row.set("patternTier", static_cast<long long>(tier.tier));
    row.set("patternLabel", tier.label);

    row.set("priceKnown", price.known);
    row.set("pricePending", price.pending);
    row.set("priceCents", price.known && price.cents > 0 ? json::Value(price.cents) : json::Value());

    row.set("image", images ? images(item) : std::string());
    row.set("isStorageUnit", is_storage_unit(item));
    row.set("storedIn", is_stored_in_unit(item) ? json::Value(std::to_string(item.casketId)) : json::Value());
    row.set("baseWeapon", is_base_weapon(item));

    json::Value stickers = json::Value::array();
    for (std::size_t slot = 0; slot < item.stickerKits.size(); ++slot) {
        const int kit = item.stickerKits[slot];
        if (kit == 0) {
            continue;  // an empty slot is not a sticker
        }
        json::Value sticker = json::Value::object();
        sticker.set("slot", static_cast<long long>(slot));
        sticker.set("kit", kit);
        const std::string name = pricing.sticker_display_name(kit);
        sticker.set("name", name);
        sticker.set("wear", static_cast<double>(slot < item.stickerWears.size() ? item.stickerWears[slot] : 0.0F));
        long long stickerCents = 0;
        std::string stickerImage;
        if (!name.empty()) {
            // The sticker on its own, priced from the same sheet the launcher
            // prices a loose sticker from.
            InventoryItem loose;
            loose.itemName = name;
            loose.collectionName = "Stickers";
            loose.itemType = InventoryItemType::Sticker;
            // 29 Dec 2026: the host's one list, as the share on the gun is.
            stickerCents = HostMarketPrices::instance().value_cents(pricing, loose);
            stickerImage = images ? images(loose) : std::string();
        }
        sticker.set("priceCents", stickerCents > 0 ? json::Value(stickerCents) : json::Value());
        sticker.set("image", stickerImage);
        stickers.push_back(std::move(sticker));
    }
    row.set("stickers", std::move(stickers));
    return row;
}

// Reads the settings, and writes an example when there are none.
std::string read_or_make_settings(const std::filesystem::path& path, WebItemsService::Settings& settings,
                                  const std::function<void(const std::string&)>& log)
{
    std::string password;
    {
        std::ifstream in(path);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.empty() || line[0] == '#') {
                continue;
            }
            const std::size_t equals = line.find('=');
            if (equals == std::string::npos) {
                continue;
            }
            const std::string key = line.substr(0, equals);
            const std::string value = line.substr(equals + 1);
            if (key == "password") {
                password = value;
            } else if (key == "allow_remote") {
                settings.allowRemote = value == "1";
            } else if (key == "live_prices") {
                settings.livePrices = value != "0";
            } else if (key == "requests_per_minute") {
                const long long n = std::atoll(value.c_str());
                if (n >= 10 && n <= 100000) {
                    settings.requestsPerMinute = static_cast<int>(n);
                }
            }
        }
    }
    if (password.size() >= 24) {
        return password;
    }
    static const char hex[] = "0123456789abcdef";
    std::random_device device;
    password.clear();
    for (int i = 0; i < 48; ++i) {
        password.push_back(hex[device() % 16]);
    }
    std::ofstream out(path, std::ios::trunc);
    out << "# The website's password for reading item prices and inventories from this host\n"
        << "# (POST /v1/stats/web_items), so the website shows the same prices as the launcher.\n"
        << "# On this VPS, in the website's database API .env (the db-api folder), put:\n"
        << "#   HOST_ITEMS_URL=http://127.0.0.1:3100\n"
        << "#   HOST_ITEMS_PASSWORD=<the password below>\n"
        << "# Only this machine may ask unless allow_remote=1.\n"
        << "password=" << password << "\n"
        << "allow_remote=0\n"
        << "live_prices=1\n"
        << "requests_per_minute=600\n";
    out.flush();
    if (!out) {
        if (log) {
            log("Could not write " + path.string() + "; the website's item route stays shut until it can.");
        }
        return std::string();
    }
    if (log) {
        log("Made a new website item password in " + path.string() + ".");
    }
    return password;
}

}  // namespace

WebItemsService::WebItemsService() = default;

WebItemsService::~WebItemsService()
{
    stop();
}

void WebItemsService::set_logger(Logger logger)
{
    std::lock_guard<std::mutex> lock(mutex_);
    logger_ = std::move(logger);
}

void WebItemsService::log(const std::string& line) const
{
    Logger logger;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        logger = logger_;
    }
    if (logger) {
        logger(line);
    }
}

void WebItemsService::configure(const std::filesystem::path& hostDirectory)
{
    Settings settings;
    const Logger logger = [this](const std::string& line) { log(line); };
    settings.password = read_or_make_settings(hostDirectory / password_file_name(), settings, logger);
    std::filesystem::path assets = hostDirectory / "assets";
    std::error_code error;
    if (!std::filesystem::exists(assets / "price_sheet.tsv", error)) {
        assets = hostDirectory / ".." / "assets";
    }
    configure_with(settings, assets, hostDirectory / "csgo_project_web_prices_cache.txt");
}

void WebItemsService::configure_with(const Settings& settings, const std::filesystem::path& assetDirectory,
                                     const std::filesystem::path& priceCacheFile)
{
    std::lock_guard<std::mutex> lock(mutex_);
    settings_ = settings;
    assetDirectory_ = assetDirectory;
    priceCacheFile_ = priceCacheFile;
    inventories_.clear();
    items_.clear();
}

void WebItemsService::set_sources(InventoryLoader inventory, ItemsLoader items, ImageLookup images)
{
    std::lock_guard<std::mutex> lock(mutex_);
    inventoryLoader_ = std::move(inventory);
    itemsLoader_ = std::move(items);
    imageLookup_ = std::move(images);
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void WebItemsService::set_preview_question(PreviewQuestion question)
{
    std::lock_guard<std::mutex> lock(mutex_);
    previewQuestion_ = std::move(question);
}

WebItemsService::Settings WebItemsService::settings() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return settings_;
}

void WebItemsService::stop()
{
    std::lock_guard<std::mutex> lock(pricingMutex_);
    if (prices_) {
        prices_->stop();
    }
}

// Makes sure prices can be given.
bool WebItemsService::ensure_pricing_locked()
{
    if (pricingLoaded_) {
        return pricing_ && pricing_->loaded();
    }
    std::filesystem::path assets;
    std::filesystem::path cacheFile;
    bool live = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        assets = assetDirectory_;
        cacheFile = priceCacheFile_;
        live = settings_.livePrices;
    }
    pricing_ = std::make_unique<InventoryPricing>();
    pricing_->load(assets, [this](const std::string& line) { log("web items: " + line); });
    pricingLoaded_ = true;
    if (!pricing_->loaded()) {
        log("web items: no price sheet found next to the host, so the website shows no prices.");
        return false;
    }
    if (live) {
        // The launcher's own CSFloat worker, for the items the sheet has no
        // price for: the same URLs, in the same order, read the same way.
        prices_ = std::make_unique<InventoryPriceCache>(*pricing_);
        if (!cacheFile.empty()) {
            prices_->use_disk_cache(cacheFile);
        }
    }
    return true;
}

// Every question of the website about items comes in here. Only from this
// machine.
std::string WebItemsService::handle(const std::string& method, const std::string& body, const std::string& peer)
{
    const auto lines = read_lines(body);
    const auto value_of = [&lines](const std::string& key) {
        const auto found = lines.find(key);
        return found == lines.end() ? std::string() : found->second;
    };
    bool authorised = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (settings_.password.empty()) {
            return fail_json("not_configured");
        }
        if (!settings_.allowRemote && !is_loopback(peer)) {
            return fail_json("not_allowed");
        }
        if (callers_.size() > 10000) {
            callers_.clear();
        }
        const long long minute = static_cast<long long>(std::time(nullptr)) / 60;
        Caller& caller = callers_[peer];
        if (caller.windowStart != minute) {
            caller = Caller{};
            caller.windowStart = minute;
        }
        if (caller.wrongPasswords >= settings_.wrongPasswordsPerMinute) {
            return fail_json("rate_limited");
        }
        if (same_password(value_of("password"), settings_.password)) {
            ++caller.requests;
            if (caller.requests > settings_.requestsPerMinute) {
                return fail_json("rate_limited");
            }
            authorised = true;
        } else {
            ++caller.wrongPasswords;
        }
    }
    if (!authorised) {
        log("web items: refused a request from " + (peer.empty() ? std::string("an unknown address") : peer) +
            ": wrong or missing password.");
        return fail_json("unauthorised");
    }
    if (method != "POST") {
        return fail_json("POST only");
    }
    const std::string op = value_of("op");
    if (op == "inventory") {
        return answer_inventory(value_of("steamId"));
    }
    if (op == "items") {
        return answer_items(value_of("ids"));
    }
    if (op == "currencies") {
        return answer_currencies();
    }
    if (op == "preview" || op == "preview_pass") {  // 29 Dec 2026, web_3d.hpp
        PreviewQuestion question;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            question = previewQuestion_;
        }
        return question ? question(op, value_of("itemId"), value_of("steamId")) : fail_json("off");
    }
    return fail_json("unknown op");
}

std::string WebItemsService::answer_currencies() const
{
    json::Value out = json::Value::object();
    out.set("ok", true);
    json::Value list = json::Value::array();
    for (const CurrencyDefinition& currency : supported_currencies()) {
        json::Value entry = json::Value::object();
        entry.set("code", currency.code);
        entry.set("name", currency.name);
        entry.set("symbol", currency.symbol);
        entry.set("rateFromUsd", currency.rateFromUsd);
        entry.set("decimals", currency.decimals);
        list.push_back(std::move(entry));
    }
    out.set("currencies", std::move(list));
    return out.serialize();
}

// Answers: a player's whole inventory.
std::string WebItemsService::answer_inventory(const std::string& steamText)
{
    if (!all_digits(steamText, 20)) {
        return fail_json("bad steamId");
    }
    const unsigned long long steamId = std::strtoull(steamText.c_str(), nullptr, 10);
    const auto now = std::chrono::steady_clock::now();
    InventoryLoader loader;
    ImageLookup images;
    int keepSeconds = 20;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto cached = inventories_.find(steamText);
        if (cached != inventories_.end() && cached->second.until > now) {
            return cached->second.json;
        }
        loader = inventoryLoader_;
        images = imageLookup_;
        keepSeconds = settings_.inventorySeconds;
    }
    if (!loader) {
        return fail_json("The host is still starting.");
    }
    std::vector<InventoryItem> items;
    std::string error;
    if (!loader(steamId, items, error)) {
        return fail_json(error.empty() ? std::string("The inventory could not be read.") : error);
    }

    std::lock_guard<std::mutex> pricingLock(pricingMutex_);
    const bool priced = ensure_pricing_locked();
    InventoryPricing& pricing = *pricing_;
    if (priced && prices_) {
        prices_->request(items);
    }
    const auto price_of = [&](const InventoryItem& item) {
        PriceAnswer answer;
        if (!priced) {
            return answer;
        }
        // 20 Dec 2026: on the host, the one CSFloat-first list quick sell and
        // the launchers use (the sheet when CSFloat has none).
        if (HostMarketPrices::instance().configured()) {
            answer.known = true;
            answer.cents = HostMarketPrices::instance().value_cents(pricing, item);
            return answer;
        }
        if (prices_) {
            const InventoryPriceCache::Price price = prices_->lookup(item);
            answer.cents = price.cents;
            answer.known = price.known;
            answer.pending = price.pending;
            return answer;
        }
        const long long base = pricing.local_cents(item);
        answer.known = true;
        answer.cents = base > 0 ? pricing.display_value_cents(item, base) : 0;
        return answer;
    };

    // What each storage unit holds, keyed by the unit's host id, which is what
    // a stored item's casketId holds on the host.
    std::unordered_map<long long, std::vector<const InventoryItem*>> storedByUnit;
    for (const InventoryItem& item : items) {
        if (is_stored_in_unit(item)) {
            storedByUnit[item.casketId].push_back(&item);
        }
    }

    json::Value rows = json::Value::array();
    long long totalCents = 0;
    int pendingPrices = 0;
    int shown = 0;
    bool anyPending = false;
    for (const InventoryItem& item : items) {
        const PriceAnswer price = price_of(item);
        json::Value row = item_json(item, price, pricing, images);
        // The launcher's grid leaves stored items and stock guns out
        // (ClientState::sorted_inventory) and counts a unit's contents in the
        // unit's own badge and in the grand total. The same here.
        const bool inGrid = !is_stored_in_unit(item) && !is_base_weapon(item);
        row.set("shown", inGrid);
        if (price.pending) {
            anyPending = true;
        }
        if (inGrid) {
            ++shown;
            if (price.known && price.cents > 0) {
                totalCents += price.cents;
            }
            if (!price.known) {
                ++pendingPrices;
            }
        }
        if (is_storage_unit(item)) {
            long long storedCents = 0;
            int storedPending = 0;
            int storedCount = 0;
            const auto contents = storedByUnit.find(item.dbItemId);
            if (contents != storedByUnit.end()) {
                storedCount = static_cast<int>(contents->second.size());
                for (const InventoryItem* stored : contents->second) {
                    const PriceAnswer storedPrice = price_of(*stored);
                    if (storedPrice.known) {
                        storedCents += storedPrice.cents;
                    } else {
                        ++storedPending;
                        anyPending = true;
                    }
                }
            }
            row.set("storedCount", storedCount);
            row.set("storedPending", storedPending);
            row.set("storedValueCents",
                    storedCount > 0 && storedPending == 0 ? json::Value(storedCents) : json::Value());
            if (inGrid) {
                totalCents += storedCents;
                pendingPrices += storedPending;
            }
        }
        rows.push_back(std::move(row));
    }

    json::Value out = json::Value::object();
    out.set("ok", true);
    out.set("steamId", steamText);
    out.set("items", std::move(rows));
    out.set("shownCount", shown);
    out.set("totalCents", totalCents);
    out.set("pendingPrices", pendingPrices);
    out.set("pricesAvailable", priced);
    out.set("fetchedAt", static_cast<long long>(std::time(nullptr)));
    const std::string answer = out.serialize();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (inventories_.size() > 2000) {
            inventories_.clear();
        }
        // A price still being looked up is asked for again soon, so the next
        // page load can show it.
        inventories_[steamText] =
            CachedInventory{answer, now + std::chrono::seconds(anyPending ? 5 : std::max(1, keepSeconds))};
    }
    return answer;
}

// Answers: some items.
std::string WebItemsService::answer_items(const std::string& idsText)
{
    std::vector<unsigned long long> wanted;
    std::unordered_set<unsigned long long> seen;
    std::size_t start = 0;
    while (start <= idsText.size()) {
        std::size_t end = idsText.find(',', start);
        if (end == std::string::npos) {
            end = idsText.size();
        }
        const std::string part = idsText.substr(start, end - start);
        start = end + 1;
        if (part.empty()) {
            continue;
        }
        if (!all_digits(part, 20)) {
            return fail_json("bad ids");
        }
        const unsigned long long id = std::strtoull(part.c_str(), nullptr, 10);
        if (id != 0 && seen.insert(id).second) {
            wanted.push_back(id);
        }
        if (wanted.size() > kMaxIdsPerRequest) {
            return fail_json("too many ids");
        }
    }

    const auto now = std::chrono::steady_clock::now();
    std::vector<std::string> answered;
    std::vector<unsigned long long> missing;
    ItemsLoader loader;
    ImageLookup images;
    int keepSeconds = 60;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const unsigned long long id : wanted) {
            const auto cached = items_.find(id);
            if (cached != items_.end() && cached->second.until > now) {
                answered.push_back(cached->second.json);
            } else {
                missing.push_back(id);
            }
        }
        loader = itemsLoader_;
        images = imageLookup_;
        keepSeconds = settings_.itemSeconds;
    }

    bool priced = true;
    if (!missing.empty()) {
        if (!loader) {
            return fail_json("The host is still starting.");
        }
        std::vector<InventoryItem> items;
        std::string error;
        if (!loader(missing, items, error)) {
            return fail_json(error.empty() ? std::string("The items could not be read.") : error);
        }
        std::lock_guard<std::mutex> pricingLock(pricingMutex_);
        priced = ensure_pricing_locked();
        InventoryPricing& pricing = *pricing_;
        if (priced && prices_) {
            prices_->request(items);
        }
        std::vector<std::pair<unsigned long long, CachedItem>> fresh;
        for (const InventoryItem& item : items) {
            PriceAnswer price;
            if (priced && HostMarketPrices::instance().configured()) {
                price.known = true;  // 20 Dec 2026: the host's one list
                price.cents = HostMarketPrices::instance().value_cents(pricing, item);
            } else if (priced && prices_) {
                const InventoryPriceCache::Price p = prices_->lookup(item);
                price.cents = p.cents;
                price.known = p.known;
                price.pending = p.pending;
            } else if (priced) {
                const long long base = pricing.local_cents(item);
                price.known = true;
                price.cents = base > 0 ? pricing.display_value_cents(item, base) : 0;
            }
            const std::string json = item_json(item, price, pricing, images).serialize();
            answered.push_back(json);
            fresh.emplace_back(static_cast<unsigned long long>(item.dbItemId),
                               CachedItem{json, now + std::chrono::seconds(price.pending ? 5 : std::max(1, keepSeconds))});
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (items_.size() > 50000) {
            items_.clear();
        }
        for (auto& entry : fresh) {
            items_[entry.first] = std::move(entry.second);
        }
    }

    // The items are already serialised one by one (that is what is kept), so
    // the answer is put together around them.
    std::string out = "{\"ok\":true,\"pricesAvailable\":";
    out += priced ? "true" : "false";
    out += ",\"items\":[";
    for (std::size_t i = 0; i < answered.size(); ++i) {
        if (i > 0) {
            out += ',';
        }
        out += answered[i];
    }
    out += "]}";
    return out;
}

}  // namespace cs
