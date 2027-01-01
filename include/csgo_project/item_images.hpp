#pragma once

// ---------------------------------------------------------------------------
// Item artwork URLs.
//
// Resolving one is not a string concatenation: the public CS:GO item sheet is
// nested by def_index and paint kit, and a Doppler phase can only be found by
// walking that nesting -- looking one up by NAME hands every phase whichever
// the sheet happened to list first (which used to make every Doppler a Ruby).
//
// Extracted from GraphicalClient so the web inventory resolves artwork the same
// way rather than guessing a filename, which is the mistake section 24 already
// records once.
//
// It resolves URLs and caches them. It does not download images: the classic
// client decodes them into GDI+ bitmaps, and the web front end hands the URL to
// the page and lets WebView2's own HTTP cache hold the decoded result.
// ---------------------------------------------------------------------------

#include "csgo_project/models.hpp"

#include <chrono>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>

namespace cs {

struct ItemCatalogEntry;

class ItemImageResolver {
public:
    /**
     * The artwork URL for `item`, or empty when the sheet has none.
     *
     * BLOCKING on first use: the item sheet is fetched once, and it is a few
     * megabytes. Never call this on a thread that must not stall.
     */
    std::string url_for(const InventoryItem& item);

    /** Cache/dedupe key. Two items with the same identity share a URL. */
    static std::string cache_key(const InventoryItem& item);

    /**
     * Remembers an item so its artwork can be asked for later BY KEY.
     *
     * The page is shown items from three places -- your inventory, a trade
     * partner's, and the items attached to an offer -- and only the first has
     * ids this process can look up. Rather than have the page describe an item
     * back (which would let it ask for artwork for anything it liked), every
     * item crosses with the opaque key it was registered under, and that key is
     * all `url_for_key` accepts.
     *
     * Bounded: the registry holds the most recent items and forgets the rest,
     * because a page that has scrolled past something no longer needs it.
     */
    void remember(const InventoryItem& item);

    /** Artwork for a remembered key. Empty for a key that was never seen. */
    std::string url_for_key(const std::string& key);

    void set_logger(std::function<void(const std::string&)> logger);

private:
    bool ensure_sheet();
    std::string find_by_ids(int defIndex, int paintKit) const;
    std::string find_by_name(const std::string& itemName);
    const ItemCatalogEntry* find_catalog_entry(const InventoryItem& item) const;
    void log(const std::string& line) const;

    // Two locks, because they guard different lifetimes. `sheetMutex_` covers a
    // write-once fetch; `mutex_` covers the URL cache, which is written for
    // every item. Sharing one would have every cache write wait behind a
    // multi-megabyte download.
    std::mutex sheetMutex_;
    std::string sheet_;
    bool sheetLoaded_ = false;
    std::chrono::steady_clock::time_point sheetFailedAt_{};  // last failed fetch (18 Oct 2026)

    mutable std::mutex mutex_;
    // Items the page has been shown, so it can ask for their artwork by key.
    std::unordered_map<std::string, InventoryItem> known_;
    std::deque<std::string> knownOrder_;
    std::unordered_map<std::string, std::string> urls_;
    std::function<void(const std::string&)> logger_;
};

}  // namespace cs
