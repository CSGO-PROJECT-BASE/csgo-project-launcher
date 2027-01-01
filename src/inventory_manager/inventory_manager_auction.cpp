// ---------------------------------------------------------------------------
// Checks before an item can go in the auction house.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

// --- Auction house (10 Oct 2026) --------------------------------------------

// The item as `owner` holds it, if it may be auctioned: theirs, live, not trade-
// locked, not stored, not in a pending trade (load_items_for_mint's own tests),
// and neither a key nor a storage unit. `itemOut` is the full description
// (stickers, name tag) the listing is drawn from.
bool InventoryManager::auction_check_listable(unsigned long long owner, long long dbItemId, InventoryItem& itemOut,
                                              std::string& errorOut)
{
    itemOut = InventoryItem{};
    errorOut.clear();
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        errorOut = "Only the database host can run auctions.";
        return false;
    }
    // The mint path's own tests: owner, liveness, trade lock, storage unit,
    // pending trade -- the same reasons a trade-up refuses an item.
    std::vector<InventoryItem> checked;
    if (!repository_->load_items_for_mint(owner, {dbItemId}, checked, errorOut) || checked.empty()) {
        if (errorOut.empty()) {
            errorOut = "That item is not yours, or is not on the host yet.";
        }
        return false;
    }
    if (!repository_->load_minted_item(owner, dbItemId, itemOut, errorOut)) {
        return false;
    }
    // client_state.hpp's is_storage_unit / effective_item_type, spelled out:
    // that header is the launcher's and this file does not include it.
    if (itemOut.itemName == "Storage Unit") {
        errorOut = "A storage unit cannot be auctioned.";
        return false;
    }
    const std::string& name = itemOut.itemName;
    const bool namedKey = name.size() >= 4 && name.compare(name.size() - 4, 4, " Key") == 0;
    if (itemOut.itemType == InventoryItemType::Key || namedKey) {
        errorOut = "A key cannot be auctioned.";
        return false;
    }
    return true;
}

// Says for each item whether it can be put in the auction house.
void InventoryManager::auction_check_listable_many(unsigned long long owner, const std::vector<long long>& dbItemIds,
                                                   std::vector<InventoryItem>& itemsOut,
                                                   std::vector<std::string>& errorsOut)
{
    itemsOut.assign(dbItemIds.size(), InventoryItem{});
    errorsOut.assign(dbItemIds.size(), std::string());
    const auto fail_all = [&](const std::string& why) {
        for (std::string& error : errorsOut) {
            error = why;
        }
    };
    // auction_check_listable's own refusals, item by item.
    const auto refuse_unlistable = [&]() {
        for (std::size_t index = 0; index < dbItemIds.size(); ++index) {
            if (!errorsOut[index].empty()) {
                continue;
            }
            const InventoryItem& item = itemsOut[index];
            const std::string& name = item.itemName;
            const bool namedKey = name.size() >= 4 && name.compare(name.size() - 4, 4, " Key") == 0;
            if (name == "Storage Unit") {
                errorsOut[index] = "A storage unit cannot be auctioned.";
            } else if (item.itemType == InventoryItemType::Key || namedKey) {
                errorsOut[index] = "A key cannot be auctioned.";
            }
        }
    };
    // 22 Oct 2026 (evening): a pure read, so on the auction house's own
    // connection rather than behind backendMutex_. Selling stays safe: the
    // sale's own transaction locks the rows (FOR UPDATE) and refuses any that
    // stopped being the player's in between, exactly as it did when this
    // check let go of backendMutex_ before the sale began.
    {
        std::lock_guard<std::mutex> listing(listingReadMutex_);
        if (listingReadEnabled_) {
            if (listingReadRepository_ && !listingReadDatabase_.is_connected()) {
                listingReadRepository_.reset();
            }
            if (!listingReadRepository_ &&
                (listingReadDatabase_.is_connected() || listingReadDatabase_.connect(listingReadSettings_))) {
                listingReadRepository_ = std::make_unique<InventoryRepository>(listingReadDatabase_);
                listingReadRepository_->load_definition_aliases();
            }
            if (listingReadRepository_) {
                std::string readError;
                if (!listingReadRepository_->load_items_for_listing(owner, dbItemIds, itemsOut, errorsOut,
                                                                    readError)) {
                    fail_all(readError.empty() ? std::string("That item is not yours, or is not on the host yet.")
                                               : readError);
                    return;
                }
                refuse_unlistable();
                return;
            }
            // Could not connect: the old way below, rather than refusing.
        }
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        fail_all("Only the database host can run auctions.");
        return;
    }
    std::string readError;
    if (!repository_->load_items_for_listing(owner, dbItemIds, itemsOut, errorsOut, readError)) {
        fail_all(readError.empty() ? std::string("That item is not yours, or is not on the host yet.") : readError);
        return;
    }
    refuse_unlistable();
}

}  // namespace cs
