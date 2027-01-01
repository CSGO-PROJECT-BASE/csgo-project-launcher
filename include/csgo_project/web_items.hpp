#pragma once

// ---------------------------------------------------------------------------
// The website's item reads (11 Nov 2026): POST /v1/stats/web_items.
//
// WHY THIS EXISTS. The website used to work out skin prices and item details
// itself, from its own copy of the price sheet (a JSON file copied out of the
// launcher in September), its own copy of the item names and rarities, and
// its own CSFloat lookups with their own cache. Every one of those could
// drift from what the launcher shows, and they did: players saw one price in
// the launcher and another on the website for the same knife.
//
// So the website now asks the host, and the host answers with exactly the
// launcher's own rules:
//
//   * the items come from the host's own read of the inventory (the read
//     `pinv` hands every launcher), with its heals -- name aliases, catalog
//     rarity, a stale Case type on a weapon skin;
//   * the price is InventoryPricing's (assets/price_sheet.tsv, the pattern
//     premiums, StatTrak, Souvenir and sticker uplift), and for an item the
//     sheet has no price for, InventoryPriceCache's CSFloat lookup -- the same
//     class, the same URLs in the same order, as the launcher's own;
//   * the pattern number is the launcher's (the item's seed, or the one the
//     game works out from the item id), and so is the pattern badge;
//   * the money table is the launcher's own fixed rates (supported_currencies).
//
// WHO MAY ASK. Only a caller with the password in
// csgo_project_web_items.cfg beside the host (made on first start), and
// by default only from this machine: the website's database API runs on the
// same VPS and asks over 127.0.0.1, so the password never crosses the
// internet. allow_remote=1 in the file lifts the address rule.
//
// Reads only. Limited per caller address, wrong passwords counted separately,
// and answers kept for a short while so a busy page does not reload the same
// inventory over and over.
//
// The request body is plain key=value lines (the stats route carries no
// Authorization header):
//
//   password=<the password>
//   op=inventory      steamId=<SteamID64>
//   op=items          ids=<host item id>,<host item id>,...   (at most 1000)
//   op=currencies
//
// Every answer is JSON with "ok". See web_items.cpp for the item fields.
// ---------------------------------------------------------------------------

#include "csgo_project/models.hpp"

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace cs {

class InventoryPricing;
class InventoryPriceCache;

class WebItemsService {
public:
    using InventoryLoader =
        std::function<bool(unsigned long long steamId, std::vector<InventoryItem>& itemsOut, std::string& errorOut)>;
    using ItemsLoader = std::function<bool(const std::vector<unsigned long long>& itemIds,
                                           std::vector<InventoryItem>& itemsOut, std::string& errorOut)>;
    using ImageLookup = std::function<std::string(const InventoryItem& item)>;
    using Logger = std::function<void(const std::string& line)>;

    struct Settings {
        std::string password;             // empty = the route stays shut
        bool allowRemote = false;         // false = only 127.0.0.1 / ::1 may ask
        int requestsPerMinute = 600;      // per caller address
        int wrongPasswordsPerMinute = 10; // per caller address; then refused for the minute
        int inventorySeconds = 20;        // how long one inventory answer is kept
        int itemSeconds = 60;             // how long one item's answer is kept
        bool livePrices = true;           // CSFloat for what the sheet lacks, like the launcher
    };

    static constexpr std::size_t kMaxIdsPerRequest = 1000;

    WebItemsService();
    ~WebItemsService();

    WebItemsService(const WebItemsService&) = delete;
    WebItemsService& operator=(const WebItemsService&) = delete;

    void set_logger(Logger logger);

    void configure(const std::filesystem::path& hostDirectory);

    /** The same, with everything given directly (the tests). */
    void configure_with(const Settings& settings, const std::filesystem::path& assetDirectory,
                        const std::filesystem::path& priceCacheFile);

    void set_sources(InventoryLoader inventory, ItemsLoader items, ImageLookup images);

    /** 29 Dec 2026: op=preview and op=preview_pass, the website's 3D view (web_3d.hpp). */
    using PreviewQuestion =
        std::function<std::string(const std::string& op, const std::string& itemId, const std::string& steamId)>;
    void set_preview_question(PreviewQuestion question);

    /** One request. Always returns a JSON body. */
    std::string handle(const std::string& method, const std::string& body, const std::string& peer);

    /** Stops the CSFloat worker, if one was started. */
    void stop();

    Settings settings() const;

    /** The password file's name, beside the host. */
    static const char* password_file_name() { return "csgo_project_web_items.cfg"; }

private:
    struct Answer;
    struct CachedItem {
        std::string json;  // one serialised item
        std::chrono::steady_clock::time_point until{};
    };
    struct CachedInventory {
        std::string json;  // the whole answer
        std::chrono::steady_clock::time_point until{};
    };
    struct Caller {
        long long windowStart = 0;
        int requests = 0;
        int wrongPasswords = 0;
    };

    std::string answer_inventory(const std::string& steamText);
    std::string answer_items(const std::string& idsText);
    std::string answer_currencies() const;

    bool ensure_pricing_locked();
    void log(const std::string& line) const;

    mutable std::mutex mutex_;  // settings, sources, callers, caches
    Settings settings_;
    std::filesystem::path assetDirectory_;
    std::filesystem::path priceCacheFile_;
    InventoryLoader inventoryLoader_;
    ItemsLoader itemsLoader_;
    ImageLookup imageLookup_;
    PreviewQuestion previewQuestion_;
    Logger logger_;
    std::unordered_map<std::string, Caller> callers_;
    std::unordered_map<std::string, CachedInventory> inventories_;
    std::unordered_map<unsigned long long, CachedItem> items_;

    std::mutex pricingMutex_;  // the tables and the CSFloat cache, loaded on first use
    bool pricingLoaded_ = false;
    std::unique_ptr<InventoryPricing> pricing_;
    std::unique_ptr<InventoryPriceCache> prices_;
};

}  // namespace cs
