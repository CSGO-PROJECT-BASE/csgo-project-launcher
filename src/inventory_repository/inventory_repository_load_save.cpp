// ---------------------------------------------------------------------------
// Loading and saving a whole inventory, item definitions and the inventory version.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

namespace cs {

// The columns load_inventory and load_items_by_ids both select, turned into
// an item: the same heals (name aliases and mojibake, catalog rarity, a stale
// Case type on a weapon skin) for both, so the website's read of an item and
// a launcher's read of it can never disagree (11 Nov 2026). Columns 0-18 of
// the SELECT in load_inventory, in that order.
void InventoryRepository::fill_loaded_item(const DbRow& row, InventoryItem& item) const
{
    const unsigned long long dbId = to_ull(row.columns[0]);
    item.dbItemId = static_cast<long long>(dbId);
    item.itemId = dbId <= static_cast<unsigned long long>(std::numeric_limits<int>::max())
        ? static_cast<int>(dbId)
        : 0;  // caller assigns a local id
    item.itemName = row.columns[1].value_or("");
    heal_definition_name(item.itemName);  // M24 (Phase 3.3)
    item.rarity = static_cast<RarityTier>(to_int(row.columns[2]));
    item.itemType = static_cast<InventoryItemType>(to_int(row.columns[3]));
    item.collectionName = row.columns[4].value_or("");
    // Rarity is catalog-authoritative (derived from items_game.txt loot
    // lists), so a stored definition that predates a catalog change is
    // stale, not a source of truth. Re-derive it from the catalog by name
    // for items we recognise -- this is what moves an M4A4 | Howl saved as
    // Covert to Contraband, and heals any knife/glove row written before
    // the gold tier existed. The definition rewrites itself on the next
    // save (upsert_definition refreshes rarity).
    if (const ItemCatalogEntry* catalogEntry = find_catalog_entry(item.itemName)) {
        item.rarity = catalogEntry->rarity;
    }
    // Heal a stale Case type for weapon skins (e.g. "AK-47 | Case Hardened"):
    // the " | " separator, which real containers never contain, proves the
    // row is a skin. Without this the float/pattern and pattern-based price
    // are lost every time the DB inventory is adopted on launcher reopen.
    // The corrected type is written back on the next save (upsert_definition
    // refreshes item_type), so the definition heals itself over time.
    if (item.itemType == InventoryItemType::Case &&
        item.itemName.find(" | ") != std::string::npos) {
        item.itemType = InventoryItemType::Skin;
    }
    // A gun, knife or glove skin saved as an agent or graffiti (11 Nov 2026).
    if (item.itemType != InventoryItemType::Skin && is_weapon_skin_name(item.itemName)) {
        item.itemType = InventoryItemType::Skin;
    }
    item.floatValue = static_cast<float>(to_double(row.columns[5]));
    item.paintSeed = to_int(row.columns[6]);
    item.paintKit = to_int(row.columns[7]);
    item.souvenir = to_int(row.columns[8]) != 0;
    item.tournamentEventId = to_int(row.columns[9]);
    item.statTrakCount = row.columns[10] ? to_int(row.columns[10]) : -1;
    item.nameTag = row.columns[11].value_or("");
    item.acquiredAt = static_cast<std::time_t>(to_ll(row.columns[12]));
    item.tradeLockUntil = static_cast<std::time_t>(to_ll(row.columns[13]));
    // Storage link: the casket's database id doubles as its derived local
    // id (same rule as item ids), so the link survives the round-trip.
    item.casketId = to_ll(row.columns[14]);
    item.clientUid = row.columns[15].value_or("");
    // C2: the GC binding survives the round-trip; 0 = never seen by the game.
    item.gcItemId = to_ull(row.columns[17]);
    // M23: the padlock is the row's now, so it survives a loss and a restore.
    item.locked = row.columns.size() > 18 && to_int(row.columns[18]) != 0;
    // Provenance round-trip: the stored reason maps back to the csgo_gc
    // origin so a launcher reopen still writes "Found in a Crate" /
    // "Crafted" into inventory.txt instead of relabelling the item.
    {
        const std::string reason = row.columns[16].value_or("");
        if (reason == "case_opening") {
            item.origin = 8;
        } else if (reason == "trade_up") {
            item.origin = 4;
        } else if (reason == "purchased") {
            item.origin = 2;
        } else if (reason == "trade") {
            item.origin = 3;
        } else if (reason == "drop") {
            item.origin = 1;
        } else if (reason == "admin_spawn") {
            item.origin = 25;
        } else if (reason == "base_item") {
            item.origin = 22;
        } else if (reason == "season_reward") {
            item.origin = 26;
        } else if (reason == "referral_reward") {
            item.origin = 27;
        } else {
            item.origin = 0;  // "launcher", unknown
        }
    }
}

// Loads the player's main inventory (storage units excluded), ordered by
// position, including per-item equip state (player_loadouts) and the player's
// default_equips.
bool InventoryRepository::load_inventory(unsigned long long steamId64,
                                         std::vector<InventoryItem>& itemsOut,
                                         std::vector<DefaultEquip>& defaultEquipsOut)
{
    itemsOut.clear();
    defaultEquipsOut.clear();

    // M24 (1.7): `inventories` is LEFT-joined, not inner-joined. The inner
    // join made a live `item_instances` row with no `inventories` link -- the
    // shape every hand-written restore (M22's SQL, the HeidiSQL one-liners)
    // produces when it re-inserts the instance and forgets the link, and the
    // shape a half-applied delete leaves behind -- silently invisible: owned,
    // undeleted, and never loaded. The row is loaded now, and the link is
    // put back below (self-heal), so one load repairs what a restore missed.
    // Restore template, for the record: an instance row alone is enough --
    // set gc_item_id = 0 so the game re-adopts it, and the link heals here.
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT ii.item_id, d.display_name, d.rarity, d.item_type, d.collection_name,"
            " ii.float_value, ii.paint_seed, ii.paint_kit_override, ii.souvenir,"
            " ii.tournament_event_id, ii.stattrak_count, ii.nametag, ii.created_at, ii.trade_lock_until,"
            " su.casket_item_id, ii.client_uid, ii.origin, ii.gc_item_id, ii.locked,"
            " inv.item_id, inv.steam_id "
            "FROM item_instances ii "
            "JOIN item_definitions d ON d.definition_id = ii.definition_id "
            "LEFT JOIN inventories inv ON inv.item_id = ii.item_id "
            "LEFT JOIN storage_units su ON su.storage_unit_id = inv.storage_unit_id "
            "WHERE ii.owner_steam_id = ? AND ii.deleted = 0 "
            "ORDER BY inv.position IS NULL, inv.position, ii.item_id",
            {steamId64}, rows)) {
        return false;
    }

    std::vector<unsigned long long> unlinkedIds;   // no inventories row at all
    std::vector<unsigned long long> mislinkedIds;  // an inventories row under another steam id
    std::unordered_map<unsigned long long, std::size_t> indexByDbId;
    itemsOut.reserve(rows.size());
    for (const auto& row : rows) {
        InventoryItem item;
        const unsigned long long dbId = to_ull(row.columns[0]);
        if (row.columns.size() > 20) {
            if (!row.columns[19]) {
                unlinkedIds.push_back(dbId);
            } else if (to_ull(row.columns[20]) != steamId64) {
                mislinkedIds.push_back(dbId);
            }
        }
        fill_loaded_item(row, item);
        indexByDbId[dbId] = itemsOut.size();
        itemsOut.push_back(std::move(item));
    }

    // M24 (1.7) self-heal: put the `inventories` link back for every live row
    // that lacked one, at the end of the player's ordering, and re-point a
    // link that still names a previous owner (a trade or transfer whose
    // second statement never landed). Best effort and outside any
    // transaction: the load already succeeded, and a heal that fails just
    // runs again on the next load. Logged so an operator can see what a
    // restore had left behind, and recorded as an integrity event so the
    // count is visible from the admin page rather than only in a log file.
    if (!unlinkedIds.empty() || !mislinkedIds.empty()) {
        std::vector<DbRow> positionRows;
        long long nextPosition = 0;
        if (database_.query("SELECT COALESCE(MAX(position), -1) FROM inventories WHERE steam_id=?",
                            {steamId64}, positionRows) && !positionRows.empty()) {
            nextPosition = to_ll(positionRows.front().columns[0]) + 1;
        }
        int healed = 0;
        for (const unsigned long long dbId : unlinkedIds) {
            if (database_.execute("INSERT IGNORE INTO inventories (steam_id, item_id, position) VALUES (?,?,?)",
                                  {steamId64, dbId, nextPosition})) {
                ++nextPosition;
                ++healed;
            }
        }
        for (const unsigned long long dbId : mislinkedIds) {
            if (database_.execute(
                    "UPDATE inventories SET steam_id=?, position=?, storage_unit_id=NULL WHERE item_id=?",
                    {steamId64, nextPosition, dbId})) {
                ++nextPosition;
                ++healed;
            }
        }
        const std::string detail = "unlinked=" + std::to_string(unlinkedIds.size()) +
                                   " mislinked=" + std::to_string(mislinkedIds.size()) +
                                   " healed=" + std::to_string(healed);
        log_warn("invsvc", "load for " + std::to_string(steamId64) +
                               " found item rows without a proper inventories link (" + detail + ")");
        record_integrity_event(steamId64, "inventory_link_healed", detail);
    }

    // Attach stickers, with where each was placed.
    std::vector<DbRow> stickerRows;
    if (!database_.query(
            "SELECT s.item_id, s.slot, s.sticker_def, s.wear, s.rotation, s.offset_x, s.offset_y, s.scale"
            " FROM item_stickers s "
            "JOIN item_instances ii ON ii.item_id = s.item_id "
            "WHERE ii.owner_steam_id = ? AND ii.deleted = 0 "
            "ORDER BY s.item_id, s.slot",
            {steamId64}, stickerRows)) {
        return false;
    }
    for (const auto& row : stickerRows) {
        const auto found = indexByDbId.find(to_ull(row.columns[0]));
        if (found == indexByDbId.end()) {
            continue;
        }
        InventoryItem& item = itemsOut[found->second];
        const int slot = to_int(row.columns[1]);
        if (slot < 0 || slot >= kGcStickerSlots) {
            continue;
        }
        reserve_sticker_slot(item, slot);
        item.stickerKits[static_cast<std::size_t>(slot)] = to_int(row.columns[2]);
        item.stickerWears[static_cast<std::size_t>(slot)] = static_cast<float>(to_double(row.columns[3]));
        item.stickerPlacements[static_cast<std::size_t>(slot)] = sticker_placement_of(row, 4);
    }

    // Attach equip state (player_loadouts rows -> item.equippedState).
    std::vector<DbRow> loadoutRows;
    if (!database_.query("SELECT item_id, team, slot_name FROM player_loadouts WHERE steam_id=?",
                         {steamId64}, loadoutRows)) {
        return false;
    }
    for (const auto& row : loadoutRows) {
        const auto found = indexByDbId.find(to_ull(row.columns[0]));
        if (found == indexByDbId.end()) {
            continue;
        }
        EquippedSlot slot;
        slot.classId = to_int(row.columns[1]);
        slot.slotId = std::atoi(row.columns[2].value_or("0").c_str());
        itemsOut[found->second].equippedState.push_back(slot);
    }

    // Player-level default equips.
    std::vector<DbRow> defaultRows;
    if (!database_.query("SELECT item_definition, class_id, slot_id FROM player_default_equips WHERE steam_id=?",
                         {steamId64}, defaultRows)) {
        return false;
    }
    for (const auto& row : defaultRows) {
        DefaultEquip defaultEquip;
        defaultEquip.itemDefinition = to_int(row.columns[0]);
        defaultEquip.classId = to_int(row.columns[1]);
        defaultEquip.slotId = to_int(row.columns[2]);
        defaultEquipsOut.push_back(defaultEquip);
    }

    return true;
}

bool InventoryRepository::load_items_by_ids(const std::vector<unsigned long long>& itemIds,
                                            std::vector<InventoryItem>& itemsOut)
{
    // The website's Skins Database (11 Nov 2026): the same columns and the
    // same heals as load_inventory (fill_loaded_item), for a list of host
    // item ids rather than one owner, so a price the website shows for an
    // item is worked out from exactly what a launcher would load for it.
    // Read only: none of load_inventory's link self-heal, which is about one
    // owner's own rows. Deleted items are left out.
    itemsOut.clear();
    if (itemIds.empty()) {
        return true;
    }
    std::string placeholders;
    std::vector<DbValue> params;
    params.reserve(itemIds.size());
    for (const unsigned long long id : itemIds) {
        placeholders += placeholders.empty() ? "?" : ",?";
        params.emplace_back(id);
    }
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT ii.item_id, d.display_name, d.rarity, d.item_type, d.collection_name,"
            " ii.float_value, ii.paint_seed, ii.paint_kit_override, ii.souvenir,"
            " ii.tournament_event_id, ii.stattrak_count, ii.nametag, ii.created_at, ii.trade_lock_until,"
            " su.casket_item_id, ii.client_uid, ii.origin, ii.gc_item_id, ii.locked,"
            " inv.item_id, inv.steam_id "
            "FROM item_instances ii "
            "JOIN item_definitions d ON d.definition_id = ii.definition_id "
            "LEFT JOIN inventories inv ON inv.item_id = ii.item_id "
            "LEFT JOIN storage_units su ON su.storage_unit_id = inv.storage_unit_id "
            "WHERE ii.item_id IN (" + placeholders + ") AND ii.deleted = 0 "
            "ORDER BY ii.item_id",
            params, rows)) {
        return false;
    }
    std::unordered_map<unsigned long long, std::size_t> indexByDbId;
    itemsOut.reserve(rows.size());
    for (const auto& row : rows) {
        InventoryItem item;
        fill_loaded_item(row, item);
        indexByDbId[static_cast<unsigned long long>(item.dbItemId)] = itemsOut.size();
        itemsOut.push_back(std::move(item));
    }
    if (itemsOut.empty()) {
        return true;
    }

    std::vector<DbRow> stickerRows;
    if (!database_.query(
            "SELECT s.item_id, s.slot, s.sticker_def, s.wear, s.rotation, s.offset_x, s.offset_y, s.scale"
            " FROM item_stickers s "
            "WHERE s.item_id IN (" + placeholders + ") "
            "ORDER BY s.item_id, s.slot",
            params, stickerRows)) {
        return false;
    }
    for (const auto& row : stickerRows) {
        const auto found = indexByDbId.find(to_ull(row.columns[0]));
        if (found == indexByDbId.end()) {
            continue;
        }
        InventoryItem& item = itemsOut[found->second];
        const int slot = to_int(row.columns[1]);
        if (slot < 0 || slot >= kGcStickerSlots) {
            continue;
        }
        reserve_sticker_slot(item, slot);
        item.stickerKits[static_cast<std::size_t>(slot)] = to_int(row.columns[2]);
        item.stickerWears[static_cast<std::size_t>(slot)] = static_cast<float>(to_double(row.columns[3]));
        item.stickerPlacements[static_cast<std::size_t>(slot)] = sticker_placement_of(row, 4);
    }
    return true;
}

const ItemCatalogEntry* InventoryRepository::catalog_entry(const std::string& displayName)
{
    return find_catalog_entry(displayName);
}

// Gives an item its right name when an older version stored it wrong.
void InventoryRepository::heal_definition_name(std::string& displayName) const
{
    if (!definitionAliases_.empty()) {
        const auto alias = definitionAliases_.find(displayName);
        if (alias != definitionAliases_.end() && !alias->second.empty()) {
            displayName = alias->second;
        }
    }
    // A terminal somebody owns, or one an older launcher still sends (20 Dec 2026).
    if (std::string renamed = renamed_container(displayName); !renamed.empty()) {
        displayName = std::move(renamed);
        return;
    }
    // Mojibake heal (2026-09-13): a name whose non-ASCII characters were
    // double-encoded ("MjÃ¶lnir", "Sunset Storm å¼\x90") is decoded back to
    // what it spelt ("Mjölnir", "Sunset Storm 弐"). Only names the catalogs do
    // not recognise as-is are touched, and only when the decoded form is
    // well-formed UTF-8 (text_encoding.hpp) -- a correctly stored name can
    // never pass that test. Every reader downstream (the launcher's
    // write_gc_inventory, the voucher's gc_look_of, the definition repair)
    // keys on the exact name, so healing it here, at the one place rows
    // enter the process, is what puts the item in front of the game.
    if (find_catalog_entry(displayName) == nullptr) {
        std::string healed = undo_utf8_mojibake(displayName);
        if (!healed.empty()) {
            displayName = std::move(healed);
        }
    }
}

bool InventoryRepository::upsert_definition(const InventoryItem& item, unsigned long long& definitionIdOut, bool allowUpdate)
{
    // The stored name is the healed one: a launcher still pushing a
    // double-encoded name (one that adopted the row before this host build)
    // must not re-create the mangled definition the repair just merged away.
    std::string displayName = item.itemName;
    heal_definition_name(displayName);
    int defIndex = 0;
    int paintKit = 0;
    if (const ItemCatalogEntry* entry = find_catalog_entry(displayName)) {
        defIndex = entry->defIndex;
        paintKit = entry->paintKitId;
    }

    // LAST_INSERT_ID(definition_id) makes last_insert_id() return the existing
    // row's id when the display name is already present. With allowUpdate the
    // UPDATE clause also refreshes the classified attributes so a definition
    // first stored with a wrong type (e.g. a weapon skin saved as Case by an
    // older build) heals as soon as a corrected item is saved. Peer saves run
    // WITHOUT it: insert-if-absent only (D2).
    // M24 (Phase 3.1): the refresh never writes a ZERO over a known number.
    // A save from a build whose catalog lacked the item resolved (0, 0) and
    // used to overwrite the def_index / paint_kit a newer build had stored --
    // one old launcher's save un-healed the definition for everybody.
    const char* statement = allowUpdate
        ? "INSERT INTO item_definitions (display_name, def_index, paint_kit, rarity, item_type, collection_name) "
          "VALUES (?,?,?,?,?,?) "
          "ON DUPLICATE KEY UPDATE definition_id = LAST_INSERT_ID(definition_id),"
          " def_index = COALESCE(NULLIF(VALUES(def_index), 0), def_index),"
          " paint_kit = COALESCE(NULLIF(VALUES(paint_kit), 0), paint_kit),"
          " rarity = VALUES(rarity), item_type = VALUES(item_type),"
          " collection_name = VALUES(collection_name)"
        : "INSERT INTO item_definitions (display_name, def_index, paint_kit, rarity, item_type, collection_name) "
          "VALUES (?,?,?,?,?,?) "
          "ON DUPLICATE KEY UPDATE definition_id = LAST_INSERT_ID(definition_id)";
    if (!database_.execute(
            statement,
            {displayName,
             static_cast<long long>(defIndex),
             static_cast<long long>(paintKit),
             static_cast<long long>(static_cast<int>(item.rarity)),
             static_cast<long long>(static_cast<int>(item.itemType)),
             item.collectionName})) {
        return false;
    }
    definitionIdOut = database_.last_insert_id();
    return definitionIdOut != 0;
}

// ---------------------------------------------------------------------------
// What a save may change, and what it may not.
//
// This function used to be the hole. It INSERTED any item that carried a
// client_uid, and for rows that already existed it rewrote float_value,
// paint_seed, paint_kit_override, stattrak_count, souvenir,
// tournament_event_id and created_at from whatever the client sent -- with
// the client's own valid identity token, over the ordinary save path. A
// cheater never needed to touch the RNG: they pushed the knife, or a 0.000
// float on a skin they already owned, straight through here.
//
// `trustedDefinitions` now means what its name always implied. When it is
// false (every player save):
//
//   * no new instances. An ITEM line whose dbItemId is not a live row of this
//     owner is REFUSED and named in refusalsOut, not silently dropped;
//   * no new definitions either;
//   * the immutable columns are simply not in the UPDATE. stattrak_count may
//     only increase, and only by the kill-count path;
//   * a save that TRIES to change one is refused and recorded rather than
//     quietly corrected -- correction would let a cheater probe the boundary
//     for free.
//
// What a player save legitimately still carries: position, equipped state,
// casket membership, name tags, sticker layout and StatTrak increments. That
// is the list in the register's Phase 0 table and nothing else.
// ---------------------------------------------------------------------------
bool InventoryRepository::save_inventory(unsigned long long steamId64,
                                         std::vector<InventoryItem>& items,
                                         const std::vector<DefaultEquip>& defaultEquips,
                                         std::vector<std::pair<int, long long>>& assignedIdsOut,
                                         int& inventoryVersionOut,
                                         bool trustedDefinitions,
                                         std::vector<SaveRefusal>* refusalsOut,
                                         std::vector<long long>* omittedRowsOut,
                                         bool applyLocks,
                                         std::vector<std::pair<int, long long>>* deadRowsOut)
{
    if (deadRowsOut) {
        deadRowsOut->clear();
    }
    assignedIdsOut.clear();
    if (omittedRowsOut) {
        omittedRowsOut->clear();
    }
    if (refusalsOut) {
        refusalsOut->clear();
    }
    const bool clientSave = !trustedDefinitions;

    const auto refuse = [&refusalsOut](const char* kind, const std::string& uid,
                                       long long dbItemId, const std::string& detail, bool quiet = false) {
        if (refusalsOut) {
            SaveRefusal refusal;
            refusal.kind = kind;
            refusal.clientUid = uid;
            refusal.dbItemId = dbItemId;
            refusal.detail = detail;
            refusal.quiet = quiet;
            refusalsOut->push_back(std::move(refusal));
        }
    };

    if (!database_.begin_transaction()) {
        return false;
    }

    const auto fail = [this] {
        database_.rollback();
        return false;
    };

    // Current live rows for this owner, WITH the columns a client may not
    // change. Reading them here is what turns "refuse a mutation" from an
    // intention into a comparison.
    struct StoredImmutable {
        unsigned long long definitionId = 0;
        double floatValue = 0.0;
        long long paintSeed = 0;
        long long paintKit = 0;
        long long definitionPaintKit = 0;  // 5 Dec 2026: the kit paint_kit_override 0 stands for
        long long statTrakCount = -1;
        long long souvenir = 0;
        long long tournamentEventId = 0;
        long long createdAt = 0;
        long long tradeLockUntil = 0;
        // The columns a save MAY change, read so an unchanged one is skipped.
        std::string nametag;
        bool hasClientUid = false;
        unsigned long long gcItemId = 0;
        bool locked = false;  // M23
        long long position = -1;
        bool hasStorageUnit = false;
        unsigned long long storageUnitId = 0;
        struct StoredSticker {
            int slot = 0;
            long long def = 0;
            double wear = 0.0;
            StickerPlacement placement;
        };
        std::vector<StoredSticker> stickers;  // by slot
    };

    std::vector<DbRow> existingRows;
    if (!database_.query(
            "SELECT ii.item_id, ii.client_uid, ii.definition_id, ii.float_value, ii.paint_seed,"
            " ii.paint_kit_override, ii.stattrak_count, ii.souvenir, ii.tournament_event_id, ii.created_at,"
            " ii.trade_lock_until, ii.nametag, ii.gc_item_id, ii.locked, COALESCE(d.paint_kit, 0)"
            " FROM item_instances ii LEFT JOIN item_definitions d ON d.definition_id = ii.definition_id"
            " WHERE ii.owner_steam_id = ? AND ii.deleted = 0",
            {steamId64}, existingRows)) {
        return fail();
    }
    std::set<unsigned long long> existingIds;
    std::unordered_map<std::string, unsigned long long> liveIdByUid;
    std::unordered_map<unsigned long long, StoredImmutable> storedById;
    for (const auto& row : existingRows) {
        const unsigned long long liveId = to_ull(row.columns[0]);
        existingIds.insert(liveId);
        const std::string uid = row.columns[1].value_or("");
        if (!uid.empty()) {
            liveIdByUid.emplace(uid, liveId);
        }
        StoredImmutable stored;
        stored.definitionId = to_ull(row.columns[2]);
        stored.floatValue = std::atof(row.columns[3].value_or("0").c_str());
        stored.paintSeed = to_ll(row.columns[4]);
        stored.paintKit = to_ll(row.columns[5]);
        stored.statTrakCount = to_ll(row.columns[6]);
        stored.souvenir = to_ll(row.columns[7]);
        stored.tournamentEventId = to_ll(row.columns[8]);
        stored.createdAt = to_ll(row.columns[9]);
        stored.tradeLockUntil = to_ll(row.columns[10]);
        stored.nametag = row.columns[11].value_or("");
        stored.hasClientUid = !uid.empty();
        stored.gcItemId = to_ull(row.columns[12]);
        stored.locked = row.columns.size() > 13 && to_ll(row.columns[13]) != 0;
        stored.definitionPaintKit = row.columns.size() > 14 ? to_ll(row.columns[14]) : 0;
        storedById.emplace(liveId, stored);
    }

    // ---- what is already there, so an unchanged row costs no statement ----
    //
    // A save used to rewrite every row it was sent: an UPDATE, a position
    // UPDATE, a sticker DELETE and re-INSERT, a storage-unit UPDATE -- five
    // or six statements per item, times the inventory, per save, per player,
    // all under the host's one lock. The launcher saves after every unbox
    // and every game sync, and nearly all of those rows are exactly as
    // stored. Three reads here turn that into "touch what moved".
    {
        std::vector<DbRow> placementRows;
        if (!database_.query("SELECT item_id, position, storage_unit_id FROM inventories WHERE steam_id=?",
                             {steamId64}, placementRows)) {
            return fail();
        }
        for (const auto& row : placementRows) {
            const auto stored = storedById.find(to_ull(row.columns[0]));
            if (stored == storedById.end()) {
                continue;
            }
            stored->second.position = to_ll(row.columns[1]);
            stored->second.hasStorageUnit = row.columns[2].has_value();
            stored->second.storageUnitId = row.columns[2].has_value() ? to_ull(row.columns[2]) : 0;
        }
        std::vector<DbRow> stickerRows;
        if (!database_.query(
                "SELECT s.item_id, s.slot, s.sticker_def, s.wear, s.rotation, s.offset_x, s.offset_y, s.scale"
                " FROM item_stickers s"
                " JOIN item_instances i ON i.item_id = s.item_id"
                " WHERE i.owner_steam_id = ? AND i.deleted = 0 ORDER BY s.item_id, s.slot",
                {steamId64}, stickerRows)) {
            return fail();
        }
        for (const auto& row : stickerRows) {
            const auto stored = storedById.find(to_ull(row.columns[0]));
            if (stored == storedById.end()) {
                continue;
            }
            StoredImmutable::StoredSticker sticker;
            sticker.slot = static_cast<int>(to_ll(row.columns[1]));
            sticker.def = to_ll(row.columns[2]);
            sticker.wear = std::atof(row.columns[3].value_or("0").c_str());
            sticker.placement = sticker_placement_of(row, 4);
            stored->second.stickers.push_back(sticker);
        }
    }
    // Set when any row actually changed. A save that changed nothing does
    // not bump inventory_version either -- a bump the launcher then reads
    // back as "something moved" and answers with a full reload.
    bool wrote = false;
    const auto write = [this, &wrote](const std::string& sql, const std::vector<DbValue>& params) {
        wrote = true;
        return database_.execute(sql, params);
    };
    const auto stickers_unchanged = [](const InventoryItem& item, const StoredImmutable& stored) {
        std::vector<StoredImmutable::StoredSticker> incoming;
        for (std::size_t slot = 0; slot < item.stickerKits.size(); ++slot) {
            if (item.stickerKits[slot] == 0) {
                continue;
            }
            StoredImmutable::StoredSticker sticker;
            sticker.slot = static_cast<int>(slot);
            sticker.def = static_cast<long long>(item.stickerKits[slot]);
            sticker.wear = slot < item.stickerWears.size() ? static_cast<double>(item.stickerWears[slot]) : 0.0;
            sticker.placement = slot < item.stickerPlacements.size() ? item.stickerPlacements[slot] : StickerPlacement{};
            incoming.push_back(sticker);
        }
        if (incoming.size() != stored.stickers.size()) {
            return false;
        }
        for (std::size_t i = 0; i < incoming.size(); ++i) {
            if (incoming[i].slot != stored.stickers[i].slot
                || incoming[i].def != stored.stickers[i].def
                || std::fabs(incoming[i].wear - stored.stickers[i].wear) > 1e-6
                || !sticker_placements_equal(incoming[i].placement, stored.stickers[i].placement)) {
                return false;
            }
        }
        return true;
    };
    // The host's own save (trustedDefinitions) may write every column; it
    // still skips a row whose every column is as stored.
    const auto trusted_row_unchanged = [](const InventoryItem& item, unsigned long long definitionId,
                                          const StoredImmutable& stored, const std::string& clientUid) {
        return definitionId == stored.definitionId
            && std::fabs(static_cast<double>(item.floatValue) - stored.floatValue) <= 1e-6
            && static_cast<long long>(item.paintSeed) == stored.paintSeed
            && static_cast<long long>(item.paintKit) == stored.paintKit
            && static_cast<long long>(item.statTrakCount) == stored.statTrakCount
            && item.nameTag == stored.nametag
            && static_cast<long long>(item.souvenir ? 1 : 0) == stored.souvenir
            && static_cast<long long>(item.tournamentEventId) == stored.tournamentEventId
            && static_cast<long long>(item.acquiredAt) == stored.createdAt
            && static_cast<long long>(item.tradeLockUntil) == stored.tradeLockUntil
            && (stored.hasClientUid || clientUid.empty())
            && (item.gcItemId == 0 || item.gcItemId == stored.gcItemId)
            && item.locked == stored.locked;
    };

    const long long now = static_cast<long long>(std::time(nullptr));
    std::unordered_map<std::string, unsigned long long> definitionCache;
    std::set<unsigned long long> seenIds;
    std::set<std::string> consumedUids;  // guards against a duplicated uid in one payload

    std::vector<std::pair<unsigned long long, long long>> positionUpdates;  // M30
    for (std::size_t position = 0; position < items.size(); ++position) {
        InventoryItem& item = items[position];

        // Keys are never persisted. They are derived at write time from the
        // cases a player holds (see write_gc_inventory), so a stored key can
        // only ever become an orphan that outlives every case it opens.
        if (item.itemType == InventoryItemType::Key) {
            continue;
        }

        unsigned long long definitionId = 0;
        const auto cached = definitionCache.find(item.itemName);
        // A row that is live and the player's keeps the definition it was
        // stored with -- the client cannot rename a definition, and going
        // through the name lookup for it meant a display name the launcher
        // spells differently (a Doppler phase, a StatTrak prefix) was refused
        // as "unknown item definition" and, while a save could still delete,
        // then deleted as absent (M19 / F1).
        const unsigned long long liveKnownId =
            item.dbItemId > 0 && existingIds.count(static_cast<unsigned long long>(item.dbItemId)) != 0
                ? static_cast<unsigned long long>(item.dbItemId) : 0;
        if (liveKnownId != 0) {
            definitionId = storedById[liveKnownId].definitionId;
        } else if (cached != definitionCache.end()) {
            definitionId = cached->second;
        } else if (clientSave) {
            // D2's other half, and the hardening `trustedDefinitions` always
            // implied: a player save may look a definition UP, never create
            // one. A name nothing has ever minted is a name no player owns.
            std::vector<DbRow> definitionRows;
            if (!database_.query("SELECT definition_id FROM item_definitions WHERE display_name=?",
                                 {item.itemName}, definitionRows)) {
                return fail();
            }
            if (definitionRows.empty()) {
                // THE ONE EXCEPTION: a base weapon. The game itself creates
                // an item for a stock gun the moment a sticker or a name tag
                // goes on it (csgo_gc ApplySticker / NameBaseItem, origin
                // 22), and no host ever minted "AK-47" -- so its definition
                // is looked up in the catalog compiled into this host rather
                // than refused. The gun is worth nothing on its own; what is
                // on it (the stickers, the name) is already a player-writable
                // column on every item, so this admits no value a save could
                // not already describe.
                const cs::ItemCatalogEntry* baseEntry = nullptr;
                for (const auto& entry : cs::BASE_ITEM_CATALOG) {
                    if (entry.name == item.itemName && cs::is_base_weapon_collection(entry.collection)) {
                        baseEntry = &entry;
                        break;
                    }
                }
                if (baseEntry == nullptr) {
                    refuse("refused_new_item", item.clientUid, item.dbItemId,
                           "unknown item definition '" + item.itemName + "'");
                    continue;
                }
                if (!upsert_definition(item, definitionId, /*allowUpdate=*/false)) {
                    return fail();
                }
            } else {
                definitionId = to_ull(definitionRows.front().columns[0]);
            }
            definitionCache[item.itemName] = definitionId;
        } else {
            if (!upsert_definition(item, definitionId, trustedDefinitions)) {
                return fail();
            }
            definitionCache[item.itemName] = definitionId;
        }

        const std::string clientUid =
            (!item.clientUid.empty() && consumedUids.insert(item.clientUid).second) ? item.clientUid : std::string();
        const DbValue nametagValue = item.nameTag.empty() ? DbValue(nullptr) : DbValue(item.nameTag);
        const DbValue clientUidValue = clientUid.empty() ? DbValue(nullptr) : DbValue(clientUid);
        unsigned long long knownDbId = item.dbItemId > 0 ? static_cast<unsigned long long>(item.dbItemId) : 0;

        // The launcher only learns an item's permanent id from the response to
        // the save that created it. When that response is lost (host dropout)
        // the item stays at dbItemId == 0 locally and is pushed again — which
        // used to insert a second copy. Matching the client uid against the
        // rows already stored resolves the push back onto the original row and
        // hands the id back so the launcher stops re-sending it as new.
        if ((knownDbId == 0 || existingIds.count(knownDbId) == 0) && !clientUid.empty()) {
            const auto byUid = liveIdByUid.find(clientUid);
            if (byUid != liveIdByUid.end() && byUid->second != knownDbId) {
                knownDbId = byUid->second;
                item.dbItemId = static_cast<long long>(knownDbId);
                assignedIdsOut.emplace_back(item.itemId, item.dbItemId);
            }
        }

        if (knownDbId != 0 && existingIds.count(knownDbId) > 0) {
            if (clientSave) {
                // ---- the immutable set --------------------------------------
                //
                // Compared, not overwritten. A save that tries to move one of
                // these is refused and recorded; the rest of the save (its
                // position, its stickers, its name tag) still lands, because
                // dropping a whole legitimate save over one bad line would
                // give a cheater a denial-of-service on their own account and
                // teach us nothing.
                const StoredImmutable& stored = storedById[knownDbId];
                std::string changed;
                const auto note = [&changed](const std::string& what) {
                    changed += (changed.empty() ? "" : "; ") + what;
                };

                if (definitionId != stored.definitionId) {
                    note("definition " + std::to_string(stored.definitionId) + " -> "
                         + std::to_string(definitionId));
                }
                if (std::fabs(static_cast<double>(item.floatValue) - stored.floatValue) > 1e-6) {
                    note("float " + std::to_string(stored.floatValue) + " -> "
                         + std::to_string(item.floatValue));
                }
                const bool paintedSkin = stored.definitionPaintKit > 0 || stored.paintKit > 0;
                long long healedSeed = 0;
                bool quietSeed = false;
                if (static_cast<long long>(item.paintSeed) != stored.paintSeed) {
                    const long long hostSeed = static_cast<long long>(knownDbId % 1000) + 1;
                    if (stored.paintSeed == 0 && paintedSkin && item.paintSeed > 0) {
                        if (static_cast<long long>(item.paintSeed) == hostSeed) {
                            healedSeed = hostSeed;
                        } else {
                            quietSeed = true;
                        }
                    } else {
                        note("paint_seed " + std::to_string(stored.paintSeed) + " -> "
                             + std::to_string(item.paintSeed));
                    }
                }
                // 5 Dec 2026: paint_kit_override 0 means "the definition's own
                // kit", and the launcher fills that kit in. Only a different
                // kit is a change.
                const bool kitIsTheDefinitions = stored.paintKit == 0 && stored.definitionPaintKit != 0 &&
                                                 static_cast<long long>(item.paintKit) == stored.definitionPaintKit;
                if (static_cast<long long>(item.paintKit) != stored.paintKit && !kitIsTheDefinitions) {
                    note("paint_kit " + std::to_string(stored.paintKit) + " -> "
                         + std::to_string(item.paintKit));
                }
                if (static_cast<long long>(item.souvenir ? 1 : 0) != stored.souvenir) {
                    note("souvenir " + std::to_string(stored.souvenir) + " -> "
                         + std::to_string(item.souvenir ? 1 : 0));
                }
                if (static_cast<long long>(item.tournamentEventId) != stored.tournamentEventId) {
                    note("tournament_event " + std::to_string(stored.tournamentEventId) + " -> "
                         + std::to_string(item.tournamentEventId));
                }
                // StatTrak may only INCREASE, and only through the kill-count
                // path. A decrease is a rewrite; a jump is a rewrite with
                // ambition. Both are refused; the stored value stands.
                if (static_cast<long long>(item.statTrakCount) < stored.statTrakCount) {
                    note("stattrak " + std::to_string(stored.statTrakCount) + " -> "
                         + std::to_string(item.statTrakCount) + " (decrease)");
                }

                long long acceptedStatTrak = stored.statTrakCount;
                if (stored.statTrakCount >= 0
                    && static_cast<long long>(item.statTrakCount) > stored.statTrakCount) {
                    acceptedStatTrak = static_cast<long long>(item.statTrakCount);
                }

                const std::string quietSeedNote =
                    quietSeed ? "paint_seed 0 -> " + std::to_string(item.paintSeed) : std::string();
                if (!changed.empty()) {
                    // Something real changed too: the whole line is written, pattern included.
                    refuse("refused_attr_change", item.clientUid, static_cast<long long>(knownDbId),
                           changed + (quietSeed ? "; " + quietSeedNote : std::string()));
                } else if (quietSeed) {
                    refuse("refused_attr_change", item.clientUid, static_cast<long long>(knownDbId),
                           quietSeedNote, /*quiet=*/true);
                }
                if (healedSeed != 0 &&
                    !write("UPDATE item_instances SET paint_seed=? WHERE item_id=? AND owner_steam_id=? AND paint_seed=0",
                           {healedSeed, static_cast<long long>(knownDbId), steamId64})) {
                    return fail();
                }

                // The UPDATE a player is allowed: the name tag, the uid
                // backfill, the GC binding, and a StatTrak count that only
                // ever went up. Every other column is absent, which is a
                // stronger guarantee than validating it.
                const bool uidBackfill = !stored.hasClientUid && !clientUid.empty();
                const bool bindingChange = item.gcItemId != 0 && item.gcItemId != stored.gcItemId;
                // M23: the padlock is the player's to set, and a save from a
                // launcher that SENDS locks (`locks=1`) carries every item's.
                // A launcher that does not -- an older build, whose ITEM lines
                // have no lock field and read back as "unlocked" -- must not
                // silently unlock everything on its first save; without the
                // flag the stored lock stands and the caller's copy is
                // corrected to it below.
                const bool lockChange = applyLocks && item.locked != stored.locked;
                const bool rowUnchanged = item.nameTag == stored.nametag
                    && acceptedStatTrak == stored.statTrakCount
                    && !uidBackfill && !bindingChange && !lockChange;
                const long long lockedValue = (applyLocks ? item.locked : stored.locked) ? 1 : 0;
                if (!rowUnchanged && !write(
                        "UPDATE item_instances SET nametag=?, stattrak_count=?,"
                        " client_uid=COALESCE(client_uid, ?),"
                        // C2: a nonzero incoming binding wins; zero keeps the stored one
                        // (the launcher may transiently lack it and must not erase it)
                        " gc_item_id=IF(? = 0, gc_item_id, ?), locked=? "
                        "WHERE item_id=? AND owner_steam_id=?",
                        {nametagValue,
                         acceptedStatTrak,
                         clientUidValue,
                         item.gcItemId,
                         item.gcItemId,
                         lockedValue,
                         knownDbId,
                         steamId64})) {
                    return fail();
                }
                if (!applyLocks) {
                    item.locked = stored.locked;
                }

                // The caller's copy is corrected to what the database holds,
                // so the response the launcher adopts is the truth rather than
                // what it asked for.
                item.floatValue = static_cast<float>(stored.floatValue);
                item.paintSeed = static_cast<int>(healedSeed != 0 ? healedSeed : stored.paintSeed);
                item.paintKit = static_cast<int>(stored.paintKit);
                item.statTrakCount = static_cast<int>(acceptedStatTrak);
                item.souvenir = stored.souvenir != 0;
                item.tournamentEventId = static_cast<int>(stored.tournamentEventId);
                item.acquiredAt = static_cast<std::time_t>(stored.createdAt);
                item.tradeLockUntil = static_cast<std::time_t>(stored.tradeLockUntil);
            } else if (!trusted_row_unchanged(item, definitionId, storedById[knownDbId], clientUid) && !write(
                    "UPDATE item_instances SET definition_id=?, float_value=?, paint_seed=?, paint_kit_override=?,"
                    " stattrak_count=?, nametag=?, souvenir=?, tournament_event_id=?, created_at=?, trade_lock_until=?,"
                    " client_uid=COALESCE(client_uid, ?),"
                    // C2: a nonzero incoming binding wins; zero keeps the stored one
                    // (the launcher may transiently lack it and must not erase it)
                    " gc_item_id=IF(? = 0, gc_item_id, ?), locked=? "
                    "WHERE item_id=? AND owner_steam_id=?",
                    {definitionId,
                     static_cast<double>(item.floatValue),
                     static_cast<long long>(item.paintSeed),
                     static_cast<long long>(item.paintKit),
                     static_cast<long long>(item.statTrakCount),
                     nametagValue,
                     static_cast<long long>(item.souvenir ? 1 : 0),
                     static_cast<long long>(item.tournamentEventId),
                     static_cast<long long>(item.acquiredAt),
                     static_cast<long long>(item.tradeLockUntil),
                     clientUidValue,
                     item.gcItemId,
                     item.gcItemId,
                     static_cast<long long>(item.locked ? 1 : 0),
                     knownDbId,
                     steamId64})) {
                return fail();
            }
            if (storedById[knownDbId].position != static_cast<long long>(position)) {
                // M30: collected, written in batches after the loop. See there.
                positionUpdates.emplace_back(knownDbId, static_cast<long long>(position));
            }
            seenIds.insert(knownDbId);
        } else {
            if (clientSave) {
                // ---- no new instances from clients, at all -------------------
                //
                // This is THE fix. D7's comment claimed "their new items are
                // refused" and it was true only of uid-less pushes; a hostile
                // client simply stamped a uid, and the INSERT below created
                // whatever it described. Now every unrecognised line from a
                // player is refused, uid or not, and the uid is named in the
                // response so the launcher can drop its local copy instead of
                // pushing it again forever.
                //
                // Not silently, either: silence is what let the old hole run
                // for as long as it did.
                //
                // The one shape that is NOT hostile and NOT an insert is the
                // lost-response replay, and it is handled below: a uid that
                // already exists resolves onto its row.
                std::vector<DbRow> uidRows;
                if (!clientUid.empty()) {
                    if (!database_.query("SELECT item_id FROM item_instances WHERE client_uid = ?",
                                         {clientUid}, uidRows)) {
                        return fail();
                    }
                }
                if (!uidRows.empty()) {
                    // Known uid, not a live row of this owner: deleted, traded
                    // away or consumed server-side while the launcher still
                    // held a copy. Reported as DEAD (M31) so the launcher drops
                    // it now -- "let the next adopt drop it" never happened
                    // when nothing else changed the version, and one launcher
                    // re-sent 1,200 such rows on every save. The ASSIGNED line
                    // stays for older launchers. Re-inserting would resurrect it.
                    item.dbItemId = static_cast<long long>(to_ull(uidRows[0].columns[0]));
                    assignedIdsOut.emplace_back(item.itemId, item.dbItemId);
                    if (deadRowsOut) {
                        deadRowsOut->emplace_back(item.itemId, item.dbItemId);
                    }
                    continue;
                }

                // A base weapon (see the definition lookup above) is the one
                // row a player's save may insert: the game made it, out of a
                // stock gun, when a sticker or a name tag went on. Stamped
                // with its true origin whatever the client said, so it can
                // never be passed off as anything minted.
                bool baseWeapon = false;
                for (const auto& entry : cs::BASE_ITEM_CATALOG) {
                    if (entry.name == item.itemName && cs::is_base_weapon_collection(entry.collection)) {
                        baseWeapon = true;
                        break;
                    }
                }
                if (!baseWeapon || clientUid.empty()) {
                    refuse("refused_new_item", clientUid, item.dbItemId,
                           "client tried to create '" + item.itemName + "'");
                    continue;
                }
                item.origin = 22;
            }

            if (clientUid.empty()) {
                // D7: a uid-less insert would bypass idempotency (NULL passes the
                // unique index) — every replay became a fresh row. The launcher
                // stamps every push via ensure_client_uids, so only hostile or
                // pre-uid peers reach this; their new items are refused.
                continue;
            }

            // The uid exists but not as a live row of this owner: the item
            // was deleted or traded away server-side while the launcher
            // still held an unsynced copy. Re-inserting would resurrect it
            // (and collide with the unique index), so report the id instead
            // and let the next inventory adoption drop the stale copy.
            std::vector<DbRow> uidRows;
            if (!database_.query("SELECT item_id FROM item_instances WHERE client_uid = ?",
                                 {clientUid}, uidRows)) {
                return fail();
            }
            if (!uidRows.empty()) {
                item.dbItemId = static_cast<long long>(to_ull(uidRows[0].columns[0]));
                assignedIdsOut.emplace_back(item.itemId, item.dbItemId);
                if (deadRowsOut) {
                    deadRowsOut->emplace_back(item.itemId, item.dbItemId);  // M31
                }
                continue;
            }

            // New instance: the database assigns the permanent unique id.
            if (!write(
                    "INSERT INTO item_instances (definition_id, owner_steam_id, float_value, paint_seed,"
                    " paint_kit_override, stattrak_count, nametag, souvenir, tournament_event_id, created_at,"
                    " trade_lock_until, origin, client_uid, gc_item_id) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                    {definitionId,
                     steamId64,
                     static_cast<double>(item.floatValue),
                     static_cast<long long>(item.paintSeed),
                     static_cast<long long>(item.paintKit),
                     static_cast<long long>(item.statTrakCount),
                     nametagValue,
                     static_cast<long long>(item.souvenir ? 1 : 0),
                     static_cast<long long>(item.tournamentEventId),
                     static_cast<long long>(item.acquiredAt != 0 ? item.acquiredAt : now),
                     static_cast<long long>(item.tradeLockUntil),
                     origin_reason(item.origin),
                     clientUidValue,
                     item.gcItemId})) {
                return fail();
            }
            const unsigned long long newId = database_.last_insert_id();
            if (newId == 0) {
                return fail();
            }
            if (!write("INSERT INTO inventories (steam_id, item_id, position) VALUES (?,?,?)",
                                   {steamId64, newId, static_cast<long long>(position)})) {
                return fail();
            }
            if (!write(
                    "INSERT INTO ownership_history (item_id, previous_owner, new_owner, changed_at, reason) "
                    "VALUES (?,NULL,?,?,?)",
                    {newId, steamId64, now, origin_reason(item.origin)})) {
                return fail();
            }
            assignedIdsOut.emplace_back(item.itemId, static_cast<long long>(newId));
            item.dbItemId = static_cast<long long>(newId);
            seenIds.insert(newId);
        }

        // Replace the sticker layout for this instance -- unless it is the
        // layout already stored.
        const unsigned long long stickerItemId = static_cast<unsigned long long>(item.dbItemId);
        {
            const auto stored = storedById.find(stickerItemId);
            // A save from a launcher that predates placements says nothing
            // about them: a placed sticker it carries (traded to that player,
            // say) keeps the placement stored for it, matched by slot and kit.
            if (!item.stickerPlacementsKnown && stored != storedById.end()) {
                // ... and nothing about the added sticker slots either (the
                // seventh and up, csgo_gc's own): such a launcher's item has
                // six, so a sticker the host holds there is not one it took
                // off -- it is one it never saw. They stay. (21 Oct 2026: a
                // old launcher's save took a crafted AK's seventh-slot
                // sticker off, and a current launcher starting from that
                // launcher's state file took three more, with their
                // placements; the state file now marks such lines too, see
                // client_state.hpp.)
                int keptAdded = 0;
                for (const auto& sticker : stored->second.stickers) {
                    if (sticker.slot < kLegacyStickerSlots || sticker.slot >= kGcStickerSlots || sticker.def <= 0) {
                        continue;
                    }
                    const auto slot = static_cast<std::size_t>(sticker.slot);
                    if (item.stickerKits.size() <= slot) {
                        item.stickerKits.resize(slot + 1, 0);
                    }
                    if (item.stickerWears.size() < item.stickerKits.size()) {
                        item.stickerWears.resize(item.stickerKits.size(), 0.0F);
                    }
                    if (item.stickerKits[slot] == 0) {
                        item.stickerKits[slot] = static_cast<int>(sticker.def);
                        item.stickerWears[slot] = static_cast<float>(sticker.wear);
                        ++keptAdded;
                    }
                }
                if (keptAdded > 0) {
                    log_info("db", "inventory save: kept " + std::to_string(keptAdded) + " sticker(s) in the added slots of item "
                             + std::to_string(stickerItemId)
                             + " that a save from a launcher without sticker placements left out");
                }
                item.stickerPlacements.assign(item.stickerKits.size(), StickerPlacement{});
                for (const auto& sticker : stored->second.stickers) {
                    const auto slot = static_cast<std::size_t>(sticker.slot);
                    if (sticker.slot >= 0 && slot < item.stickerKits.size()
                        && static_cast<long long>(item.stickerKits[slot]) == sticker.def) {
                        item.stickerPlacements[slot] = sticker.placement;
                    }
                }
                item.stickerPlacementsKnown = true;
            }
            if (stored != storedById.end() && stickers_unchanged(item, stored->second)) {
                continue;
            }
        }
        if (!write("DELETE FROM item_stickers WHERE item_id=?", {stickerItemId})) {
            return fail();
        }
        for (std::size_t slot = 0; slot < item.stickerKits.size(); ++slot) {
            if (item.stickerKits[slot] == 0) {
                continue;
            }
            std::vector<DbValue> params{stickerItemId, static_cast<long long>(slot),
                                        static_cast<long long>(item.stickerKits[slot])};
            append_sticker_params(params, item, slot);
            if (!write(std::string("INSERT INTO item_stickers ") + kStickerInsertColumns + " VALUES " + kStickerInsertValues,
                       params)) {
                return fail();
            }
        }
    }

    // M30: THE POSITION WRITES, BATCHED. The host log showed a 555-item save
    // running 520-590 statements (350-650 ms on the database) where an
    // unchanged inventory needs twenty: the launcher's list order rarely
    // matches the stored positions exactly, and every displaced row was one
    // `UPDATE inventories SET position` round trip. The same displacement is
    // now one multi-row upsert per 400 rows -- the rows already exist (they
    // were read into storedById above), so ON DUPLICATE KEY only ever
    // updates, and steam_id is repeated for the INSERT half's NOT NULL.
    for (std::size_t from = 0; from < positionUpdates.size(); from += 400) {
        const std::size_t to = std::min(positionUpdates.size(), from + 400);
        std::string sql = "INSERT INTO inventories (steam_id, item_id, position) VALUES ";
        std::vector<DbValue> params;
        params.reserve((to - from) * 3);
        for (std::size_t i = from; i < to; ++i) {
            sql += i == from ? "(?,?,?)" : ",(?,?,?)";
            params.emplace_back(steamId64);
            params.emplace_back(positionUpdates[i].first);
            params.emplace_back(positionUpdates[i].second);
        }
        sql += " ON DUPLICATE KEY UPDATE position = VALUES(position)";
        if (!write(sql, params)) {
            return fail();
        }
    }

    // Rows the sent list does not mention are NOT deleted any more (M19,
    // see the loop below and delete_items). Ids stay permanent either way.
    //
    // Storage units whose CONTENTS change in this save -- an item put in,
    // taken out, or removed while inside. A pending trade carrying one of
    // these units was offered on contents that no longer hold, and it cancels
    // itself below (owner's decision: cancel, not refuse-at-accept). Collected
    // here, acted on once, and only when a link actually moved -- an
    // unchanged save costs nothing extra.
    std::vector<unsigned long long> unitsWithChangedContents;
    const auto note_unit_changed = [&unitsWithChangedContents](unsigned long long storageUnitId) {
        if (storageUnitId != 0 &&
            std::find(unitsWithChangedContents.begin(), unitsWithChangedContents.end(), storageUnitId) ==
                unitsWithChangedContents.end()) {
            unitsWithChangedContents.push_back(storageUnitId);
        }
    };

    // M19: rows the sent list OMITS are reported, never deleted. See
    // delete_items for the only removal path. The 120s grace that used to sit
    // here narrowed one window of the old rule; the rule itself is gone.
    for (const unsigned long long removedId : existingIds) {
        if (seenIds.count(removedId) > 0) {
            continue;
        }
        if (omittedRowsOut) {
            omittedRowsOut->push_back(static_cast<long long>(removedId));
        }
    }

    // Storage-unit links: ensure a storage_units row exists per casket item
    // and point every stored item's inventories row at it.
    {
        // local itemId -> database id, for resolving casket references
        std::unordered_map<long long, long long> dbIdByLocalId;
        std::unordered_map<long long, std::string> nameByLocalId;
        for (const auto& item : items) {
            dbIdByLocalId[item.itemId] = item.dbItemId;
            nameByLocalId[item.itemId] = item.nameTag;
        }

        const long long nowStamp = static_cast<long long>(std::time(nullptr));
        std::unordered_map<long long, unsigned long long> unitIdByCasketDbId;
        int unresolvedUnitRefs = 0;
        for (const auto& item : items) {
            if (item.dbItemId <= 0) {
                continue;
            }
            // 7 Oct 2026: only rows this save proved are the player's own
            // live rows. A line that was refused, or reported DEAD (traded
            // away, deleted), still carries a database id -- the one the
            // launcher sent, or the one its uid resolved to -- and the
            // UPDATEs below name the row by item_id alone. So a stale
            // launcher's save took an item it had traded away back out of
            // its NEW owner's storage unit (and wrote and bumped the version
            // on every save), and a crafted save could do that to any id.
            if (seenIds.count(static_cast<unsigned long long>(item.dbItemId)) == 0) {
                continue;
            }

            long long casketDbId = 0;
            if (item.casketId != 0) {
                const auto found = dbIdByLocalId.find(item.casketId);
                // 7 Oct 2026: and the unit itself must be one of those rows,
                // for the same reason -- storage_units is looked up by
                // casket_item_id with no owner on it.
                if (found != dbIdByLocalId.end() && found->second > 0 &&
                    seenIds.count(static_cast<unsigned long long>(found->second)) != 0) {
                    casketDbId = found->second;
                }
            }

            const auto storedPlacement = storedById.find(static_cast<unsigned long long>(item.dbItemId));
            // 29 Nov 2026: the save says the item IS in a unit, but that unit
            // is not one of the rows this save proved (its line was left out,
            // refused, or not bound to a database row yet). That is not the
            // player taking the item out -- taking out sends casketId 0 -- so
            // the stored link is left exactly as it is. It used to be cleared
            // here, which is how items "fell out" of storage units: one save
            // that could not resolve the unit emptied it, for good.
            if (casketDbId == 0 && item.casketId != 0) {
                ++unresolvedUnitRefs;
                continue;
            }
            if (casketDbId == 0) {
                const bool alreadyLoose = storedPlacement != storedById.end() && !storedPlacement->second.hasStorageUnit;
                if (!alreadyLoose) {
                    if (storedPlacement != storedById.end() && storedPlacement->second.hasStorageUnit) {
                        note_unit_changed(storedPlacement->second.storageUnitId);  // taken out
                    }
                    if (!write("UPDATE inventories SET storage_unit_id=NULL WHERE item_id=?",
                               {static_cast<unsigned long long>(item.dbItemId)})) {
                        return fail();
                    }
                }
                continue;
            }

            unsigned long long unitId = 0;
            const auto cachedUnit = unitIdByCasketDbId.find(casketDbId);
            if (cachedUnit != unitIdByCasketDbId.end()) {
                unitId = cachedUnit->second;
            } else {
                std::vector<DbRow> unitRows;
                if (!database_.query("SELECT storage_unit_id FROM storage_units WHERE casket_item_id=?",
                                     {static_cast<unsigned long long>(casketDbId)}, unitRows)) {
                    return fail();
                }
                std::string unitName = "Storage Unit";
                const auto casketName = nameByLocalId.find(item.casketId);
                if (casketName != nameByLocalId.end() && !casketName->second.empty()) {
                    unitName = casketName->second;
                }
                if (!unitRows.empty()) {
                    unitId = to_ull(unitRows.front().columns[0]);
                    if (!write("UPDATE storage_units SET unit_name=? WHERE storage_unit_id=?",
                                           {unitName, unitId})) {
                        return fail();
                    }
                } else {
                    if (!write(
                            "INSERT INTO storage_units (owner_steam_id, unit_name, created_at, casket_item_id) "
                            "VALUES (?,?,?,?)",
                            {steamId64, unitName, nowStamp, static_cast<unsigned long long>(casketDbId)})) {
                        return fail();
                    }
                    unitId = database_.last_insert_id();
                }
                unitIdByCasketDbId[casketDbId] = unitId;
            }

            const bool alreadyStoredThere = storedPlacement != storedById.end()
                && storedPlacement->second.hasStorageUnit && storedPlacement->second.storageUnitId == unitId;
            if (!alreadyStoredThere) {
                note_unit_changed(unitId);  // put in
                if (storedPlacement != storedById.end() && storedPlacement->second.hasStorageUnit) {
                    note_unit_changed(storedPlacement->second.storageUnitId);  // moved between units
                }
                if (!write("UPDATE inventories SET storage_unit_id=? WHERE item_id=?",
                           {unitId, static_cast<unsigned long long>(item.dbItemId)})) {
                    return fail();
                }
            }
        }

        if (unresolvedUnitRefs > 0) {
            log_info("db", "inventory save for " + std::to_string(steamId64) + ": " +
                                     std::to_string(unresolvedUnitRefs) +
                                     " stored item(s) named a storage unit this save did not prove; "
                                     "their storage links were left as they were");
        }

        // The proactive half of the self-cancel. cancel_trades_touching_units
        // is one indexed read per unit that actually changed, so a save that
        // moved nothing in or out of a unit never pays for it.
        if (!unitsWithChangedContents.empty() && !cancel_trades_touching_units(unitsWithChangedContents)) {
            return fail();
        }
    }

    // Rewrite the equip state: player_loadouts from each item's equippedState
    // and player_default_equips from the player-level defaults -- each only
    // when the stored set differs from the one sent.
    // 7 Oct 2026: only for rows this save proved are the player's own live
    // rows (seenIds) -- the same rule as the storage unit links above. A line
    // that was refused or reported dead still carries a database id, and its
    // equip marks used to be written as loadout rows pointing at an item
    // that is not this player's (and rewrote the whole loadout, and bumped
    // the version, to do it).
    const auto provenOwn = [&seenIds](const InventoryItem& item) {
        return item.dbItemId > 0 && seenIds.count(static_cast<unsigned long long>(item.dbItemId)) != 0;
    };
    std::set<std::tuple<long long, std::string, unsigned long long>> incomingLoadouts;
    for (const auto& item : items) {
        if (!provenOwn(item)) {
            continue;
        }
        for (const auto& equipped : item.equippedState) {
            incomingLoadouts.emplace(static_cast<long long>(equipped.classId),
                                     std::to_string(equipped.slotId),
                                     static_cast<unsigned long long>(item.dbItemId));
        }
    }
    std::set<std::tuple<long long, std::string, unsigned long long>> storedLoadouts;
    {
        std::vector<DbRow> rows;
        if (!database_.query("SELECT team, slot_name, item_id FROM player_loadouts WHERE steam_id=?",
                             {steamId64}, rows)) {
            return fail();
        }
        for (const auto& row : rows) {
            storedLoadouts.emplace(to_ll(row.columns[0]), row.columns[1].value_or(""), to_ull(row.columns[2]));
        }
    }
    if (incomingLoadouts != storedLoadouts) {
    if (!write("DELETE FROM player_loadouts WHERE steam_id=?", {steamId64})) {
        return fail();
    }
    for (const auto& item : items) {
        if (!provenOwn(item)) {
            continue;
        }
        for (const auto& equipped : item.equippedState) {
            if (!write(
                    "INSERT INTO player_loadouts (steam_id, team, slot_name, item_id) VALUES (?,?,?,?) "
                    "ON DUPLICATE KEY UPDATE item_id = VALUES(item_id)",
                    {steamId64,
                     static_cast<long long>(equipped.classId),
                     std::to_string(equipped.slotId),
                     static_cast<unsigned long long>(item.dbItemId)})) {
                return fail();
            }
        }
    }
    }  // loadouts differed
    std::set<std::tuple<long long, long long, long long>> incomingDefaults;
    for (const auto& defaultEquip : defaultEquips) {
        incomingDefaults.emplace(static_cast<long long>(defaultEquip.itemDefinition),
                                 static_cast<long long>(defaultEquip.classId),
                                 static_cast<long long>(defaultEquip.slotId));
    }
    std::set<std::tuple<long long, long long, long long>> storedDefaults;
    {
        std::vector<DbRow> rows;
        if (!database_.query("SELECT item_definition, class_id, slot_id FROM player_default_equips WHERE steam_id=?",
                             {steamId64}, rows)) {
            return fail();
        }
        for (const auto& row : rows) {
            storedDefaults.emplace(to_ll(row.columns[0]), to_ll(row.columns[1]), to_ll(row.columns[2]));
        }
    }
    if (incomingDefaults != storedDefaults) {
    if (!write("DELETE FROM player_default_equips WHERE steam_id=?", {steamId64})) {
        return fail();
    }
    for (const auto& defaultEquip : defaultEquips) {
        if (!write(
                "INSERT INTO player_default_equips (steam_id, item_definition, class_id, slot_id) VALUES (?,?,?,?) "
                "ON DUPLICATE KEY UPDATE item_definition = VALUES(item_definition)",
                {steamId64,
                 static_cast<long long>(defaultEquip.itemDefinition),
                 static_cast<long long>(defaultEquip.classId),
                 static_cast<long long>(defaultEquip.slotId)})) {
            return fail();
        }
    }
    }  // defaults differed

    // Bump the change-notification counter -- only when something changed.
    // An unchanged save answers with the current version and commits an
    // empty transaction.
    if (wrote && !database_.execute("UPDATE players SET inventory_version = inventory_version + 1 WHERE steam_id=?",
                                    {steamId64})) {
        return fail();
    }
    std::vector<DbRow> versionRows;
    if (!database_.query("SELECT inventory_version FROM players WHERE steam_id=?", {steamId64}, versionRows) ||
        versionRows.empty()) {
        return fail();
    }
    inventoryVersionOut = to_int(versionRows.front().columns[0]);

    return database_.commit();
}

bool InventoryRepository::load_loadout(unsigned long long steamId64, std::vector<LoadoutSlotRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT team, slot_name, item_id FROM player_loadouts WHERE steam_id=? ORDER BY team, slot_name",
                         {steamId64}, rows)) {
        return false;
    }
    rowsOut.reserve(rows.size());
    for (const auto& row : rows) {
        LoadoutSlotRow slot;
        slot.team = to_int(row.columns[0]);
        slot.slotName = row.columns[1].value_or("");
        slot.itemInstanceId = to_ull(row.columns[2]);
        rowsOut.push_back(std::move(slot));
    }
    return true;
}

bool InventoryRepository::load_storage_units(unsigned long long steamId64, std::vector<StorageUnitRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT storage_unit_id, unit_name, created_at FROM storage_units WHERE owner_steam_id=? ORDER BY storage_unit_id",
                         {steamId64}, rows)) {
        return false;
    }
    rowsOut.reserve(rows.size());
    for (const auto& row : rows) {
        StorageUnitRow unit;
        unit.storageUnitId = to_ull(row.columns[0]);
        unit.unitName = row.columns[1].value_or("");
        unit.createdAt = static_cast<std::time_t>(to_ll(row.columns[2]));
        rowsOut.push_back(std::move(unit));
    }
    return true;
}

// Current inventory_version without touching anything else (cheap change
// detection for remote launchers). Version 0 when the player is unknown.
bool InventoryRepository::get_inventory_version(unsigned long long steamId64, int& versionOut)
{
    versionOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT inventory_version FROM players WHERE steam_id=?", {steamId64}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        versionOut = to_int(rows.front().columns[0]);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Players / credits / presence
// ---------------------------------------------------------------------------

// Duplication canary: excess live rows sharing (owner, definition, seed, kit,
// float). Non-zero means something is minting copies of physical items.
bool InventoryRepository::count_duplicate_rows(long long& duplicateRowsOut)
{
    duplicateRowsOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT COALESCE(SUM(c - 1), 0) FROM ("
            "SELECT COUNT(*) c FROM item_instances"
            " WHERE deleted = 0"
            " GROUP BY owner_steam_id, definition_id, paint_seed, paint_kit_override, float_value"
            " HAVING c > 1) dup",
            {}, rows)
        || rows.empty()) {
        return false;
    }
    duplicateRowsOut = to_ll(rows.front().columns[0]);
    return true;
}

}  // namespace cs
