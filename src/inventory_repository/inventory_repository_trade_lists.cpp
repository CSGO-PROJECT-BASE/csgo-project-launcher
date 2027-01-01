// ---------------------------------------------------------------------------
// Around trading: blocks, who may send offers, the Looking-for list, items marked not for trade.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

namespace cs {

namespace {

// The most Looking-for entries one player may hold.
constexpr long long kMaxWants = 10;
// The most owners listed under one want, and one catalog search's cap.
constexpr int kMaxMatchesPerWant = 25;
constexpr int kMaxDefinitionSearchRows = 25;

// The catalog entry for a (def_index, paint_kit) pair, or null. What the
// Looking-for catalog search uses to show a definition by the name the GAME
// gives it: a row the drop plugin or an older build wrote under a schema
// name ("studded_bloodhound_gloves" style) still carries the pair, and the
// pair is what the catalog is keyed on for every item the game can draw.
// Same precedence as find_catalog_entry, first one wins; pairs the catalog
// lists with a zero (cases, capsules, vanilla knives) are left out so a
// (0, 0) never resolves to the first case in the list.
const ItemCatalogEntry* find_catalog_entry_by_ids(int defIndex, int paintKit)
{
    static const std::unordered_map<long long, const ItemCatalogEntry*> lookup = [] {
        std::unordered_map<long long, const ItemCatalogEntry*> map;
        const auto add = [&map](const auto& catalog) {
            for (const auto& entry : catalog) {
                if (entry.defIndex != 0 && entry.paintKitId != 0) {
                    map.emplace((static_cast<long long>(entry.defIndex) << 32) |
                                    static_cast<unsigned int>(entry.paintKitId),
                                &entry);
                }
            }
        };
        add(ITEM_CATALOG);
        add(EXTRA_ITEM_CATALOG);
        add(MISSING_SKINS_CATALOG);
        add(DOPPLER_PHASE_CATALOG);
        add(COLLECTIBLE_CATALOG);
        add(ROLLED_ITEMS_CATALOG);
        return map;
    }();
    if (defIndex == 0 || paintKit == 0) {
        return nullptr;
    }
    const auto found = lookup.find((static_cast<long long>(defIndex) << 32) | static_cast<unsigned int>(paintKit));
    return found == lookup.end() ? nullptr : found->second;
}

}  // namespace

// One row per direction. block_player also resolves every pending offer between
// the two (cancel_reason "Blocked") and drops any pending friend request between
// them, in one transaction.
bool InventoryRepository::block_player(unsigned long long steamId64, unsigned long long targetSteamId,
                                       std::string& errorOut)
{
    errorOut.clear();
    if (steamId64 == 0 || targetSteamId == 0 || steamId64 == targetSteamId) {
        errorOut = "You cannot block yourself.";
        return false;
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT 1 FROM players WHERE steam_id = ?", {targetSteamId}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (rows.empty()) {
        errorOut = "That player has not registered with the community yet.";
        return false;
    }
    if (!database_.begin_transaction()) {
        errorOut = database_.last_error();
        return false;
    }
    const auto fail = [this, &errorOut] {
        if (errorOut.empty()) {
            errorOut = database_.last_error();
        }
        database_.rollback();
        return false;
    };
    const long long now = static_cast<long long>(std::time(nullptr));
    // INSERT IGNORE: blocking twice is not an error, it is the same block.
    if (!database_.execute(
            "INSERT IGNORE INTO player_blocks (steam_id, blocked_steam_id, created_at) VALUES (?,?,?)",
            {steamId64, targetSteamId, now})) {
        return fail();
    }
    // Every open offer between the two, in either direction, ends now. Via
    // cancel_trade_with_reason so both History tabs say why, and so the
    // items it reserved are free again.
    rows.clear();
    if (!database_.query(
            "SELECT trade_id FROM trade_history th WHERE " + pending_trade_sql("th", now) +
            " AND ((th.player_a = ? AND th.player_b = ?) OR (th.player_a = ? AND th.player_b = ?))",
            {steamId64, targetSteamId, targetSteamId, steamId64}, rows)) {
        return fail();
    }
    for (const auto& row : rows) {
        if (!cancel_trade_with_reason(to_ull(row.columns[0]), "Blocked")) {
            return fail();
        }
    }
    // A pending friend request either way is dropped; an accepted friendship
    // is left alone (the owner's decision: block is about offers, unfriend
    // is its own button).
    if (!database_.execute(
            "DELETE FROM friends WHERE status = 0 AND"
            " ((steam_id = ? AND friend_steam_id = ?) OR (steam_id = ? AND friend_steam_id = ?))",
            {steamId64, targetSteamId, targetSteamId, steamId64})) {
        return fail();
    }
    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

bool InventoryRepository::unblock_player(unsigned long long steamId64, unsigned long long targetSteamId,
                                         std::string& errorOut)
{
    errorOut.clear();
    if (!database_.execute("DELETE FROM player_blocks WHERE steam_id = ? AND blocked_steam_id = ?",
                           {steamId64, targetSteamId})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Only the rows this player created.
bool InventoryRepository::list_blocks(unsigned long long steamId64, std::vector<BlockRow>& blocksOut)
{
    blocksOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT b.blocked_steam_id, COALESCE(" CS_SHOWN_NAME("p") ", ''), b.created_at"
            " FROM player_blocks b LEFT JOIN players p ON p.steam_id = b.blocked_steam_id"
            " WHERE b.steam_id = ? ORDER BY b.created_at DESC, b.blocked_steam_id",
            {steamId64}, rows)) {
        return false;
    }
    blocksOut.reserve(rows.size());
    for (const auto& row : rows) {
        BlockRow block;
        block.steamId = to_ull(row.columns[0]);
        block.persona = row.columns[1].value_or("");
        block.createdAt = static_cast<std::time_t>(to_ll(row.columns[2]));
        blocksOut.push_back(std::move(block));
    }
    return true;
}

bool InventoryRepository::blocked_either_way(unsigned long long a, unsigned long long b)
{
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT 1 FROM player_blocks WHERE (steam_id = ? AND blocked_steam_id = ?)"
            " OR (steam_id = ? AND blocked_steam_id = ?) LIMIT 1",
            {a, b, b, a}, rows)) {
        return true;
    }
    return !rows.empty();
}

// players.offers_from: 0 anyone, 1 friends only, 2 nobody.
bool InventoryRepository::get_offers_from(unsigned long long steamId64, int& offersFromOut)
{
    offersFromOut = 0;
    if (!player_offers_from_supported()) {
        return true;  // a host without the column: everybody accepts from anyone
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT offers_from FROM players WHERE steam_id = ?", {steamId64}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        offersFromOut = to_int(rows.front().columns[0]);
    }
    return true;
}

bool InventoryRepository::set_offers_from(unsigned long long steamId64, int offersFrom, std::string& errorOut)
{
    errorOut.clear();
    if (offersFrom < 0 || offersFrom > 2) {
        errorOut = "That is not a valid setting.";
        return false;
    }
    if (!player_offers_from_supported()) {
        errorOut = "This community host cannot store that setting yet.";
        return false;
    }
    if (!database_.execute("UPDATE players SET offers_from = ? WHERE steam_id = ?",
                           {static_cast<long long>(offersFrom), steamId64})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// players.wants_reverse_view: whether the Looking-for tab also shows who is
// looking for this player's items.
bool InventoryRepository::get_wants_reverse_view(unsigned long long steamId64, bool& enabledOut)
{
    enabledOut = false;
    if (!player_offers_from_supported()) {
        return true;  // both columns arrived in the same migration
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT wants_reverse_view FROM players WHERE steam_id = ?", {steamId64}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        enabledOut = to_int(rows.front().columns[0]) != 0;
    }
    return true;
}

bool InventoryRepository::set_wants_reverse_view(unsigned long long steamId64, bool enabled, std::string& errorOut)
{
    errorOut.clear();
    if (!player_offers_from_supported()) {
        errorOut = "This community host cannot store that setting yet.";
        return false;
    }
    if (!database_.execute("UPDATE players SET wants_reverse_view = ? WHERE steam_id = ?",
                           {static_cast<long long>(enabled ? 1 : 0), steamId64})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Finds skins by name.
bool InventoryRepository::search_definitions(const std::string& query, std::vector<DefinitionSearchRow>& rowsOut)
{
    rowsOut.clear();
    if (query.empty()) {
        return true;
    }
    std::vector<DbRow> rows;
    // Skins (item_type 0) first, then whatever else matched; base weapons
    // and the launcher's own placeholders never appear because nobody can
    // be "looking for" a stock gun. A name that STARTS with the query sorts
    // above one that merely contains it.
    if (!database_.query(
            "SELECT definition_id, display_name, item_type, rarity, def_index, paint_kit FROM item_definitions"
            " WHERE display_name LIKE CONCAT('%', ?, '%') AND collection_name <> 'Base Weapons'"
            " ORDER BY (item_type = 0) DESC, (display_name LIKE CONCAT(?, '%')) DESC, display_name"
            " LIMIT " + std::to_string(kMaxDefinitionSearchRows * 2),
            {query, query}, rows)) {
        return false;
    }
    // Shown by the name the GAME gives the item. A definition stored under a
    // schema-style name (gloves written by the drop plugin, an older build's
    // spelling) is renamed through its (def_index, paint_kit) pair when the
    // catalog knows the pair, and two rows that resolve to one name -- the
    // schema row and the catalog row for the same gloves -- are one hit.
    std::unordered_set<std::string> seen;
    rowsOut.reserve(rows.size());
    for (const auto& row : rows) {
        DefinitionSearchRow entry;
        entry.definitionId = to_ull(row.columns[0]);
        entry.displayName = row.columns[1].value_or("");
        heal_definition_name(entry.displayName);
        entry.itemType = to_int(row.columns[2]);
        entry.rarity = to_int(row.columns[3]);
        if (find_catalog_entry(entry.displayName) == nullptr) {
            if (const ItemCatalogEntry* known =
                    find_catalog_entry_by_ids(to_int(row.columns[4]), to_int(row.columns[5]))) {
                entry.displayName = std::string(known->name);
                entry.rarity = static_cast<int>(known->rarity);
            }
        }
        if (!seen.insert(entry.displayName).second) {
            continue;
        }
        rowsOut.push_back(std::move(entry));
        if (rowsOut.size() >= static_cast<std::size_t>(kMaxDefinitionSearchRows)) {
            break;
        }
    }
    return true;
}

// A player's wanted list.
bool InventoryRepository::list_wants(unsigned long long steamId64, std::vector<TradeWantRow>& wantsOut)
{
    wantsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT w.want_id, w.definition_id, d.display_name, w.wear_min, w.wear_max, w.stattrak, w.created_at,"
            " d.def_index, d.paint_kit"
            " FROM trade_wants w JOIN item_definitions d ON d.definition_id = w.definition_id"
            " WHERE w.steam_id = ? ORDER BY w.created_at, w.want_id",
            {steamId64}, rows)) {
        return false;
    }
    wantsOut.reserve(rows.size());
    for (const auto& row : rows) {
        TradeWantRow want;
        want.wantId = to_ull(row.columns[0]);
        want.definitionId = to_ull(row.columns[1]);
        want.displayName = row.columns[2].value_or("");
        heal_definition_name(want.displayName);
        if (find_catalog_entry(want.displayName) == nullptr) {
            if (const ItemCatalogEntry* known = find_catalog_entry_by_ids(to_int(row.columns[7]), to_int(row.columns[8]))) {
                want.displayName = std::string(known->name);
            }
        }
        want.wearMin = to_double(row.columns[3]);
        want.wearMax = to_double(row.columns[4]);
        want.statTrak = to_int(row.columns[5]);
        want.createdAt = static_cast<std::time_t>(to_ll(row.columns[6]));
        wantsOut.push_back(std::move(want));
    }
    return true;
}

// Adds something to a wanted list.
bool InventoryRepository::add_want(unsigned long long steamId64, unsigned long long definitionId,
                                   double wearMin, double wearMax, int statTrak,
                                   unsigned long long& wantIdOut, std::string& errorOut)
{
    wantIdOut = 0;
    errorOut.clear();
    if (!(wearMin >= 0.0 && wearMax <= 1.0 && wearMin <= wearMax)) {
        errorOut = "That wear range does not make sense.";
        return false;
    }
    if (statTrak < -1 || statTrak > 1) {
        errorOut = "That StatTrak choice does not make sense.";
        return false;
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT collection_name FROM item_definitions WHERE definition_id = ?",
                         {definitionId}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (rows.empty()) {
        errorOut = "That item is not in the catalog.";
        return false;
    }
    if (cs::is_base_weapon_collection(rows.front().columns[0].value_or(""))) {
        errorOut = "A stock weapon cannot be traded, so nobody can be looking for one.";
        return false;
    }
    rows.clear();
    if (!database_.query("SELECT COUNT(*) FROM trade_wants WHERE steam_id = ?", {steamId64}, rows) || rows.empty()) {
        errorOut = database_.last_error();
        return false;
    }
    if (to_ll(rows.front().columns[0]) >= kMaxWants) {
        errorOut = "Your list is full (" + std::to_string(kMaxWants) + " entries). Remove one to add another.";
        return false;
    }
    if (!database_.execute(
            "INSERT INTO trade_wants (steam_id, definition_id, wear_min, wear_max, stattrak, created_at)"
            " VALUES (?,?,?,?,?,?)",
            {steamId64, definitionId, wearMin, wearMax, static_cast<long long>(statTrak),
             static_cast<long long>(std::time(nullptr))})) {
        errorOut = database_.last_error();
        return false;
    }
    wantIdOut = database_.last_insert_id();
    return true;
}

bool InventoryRepository::remove_want(unsigned long long steamId64, unsigned long long wantId, std::string& errorOut)
{
    errorOut.clear();
    if (!database_.execute("DELETE FROM trade_wants WHERE steam_id = ? AND want_id = ?", {steamId64, wantId})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

namespace {

// The columns a match row carries for its item: the same set list_trades
// reads for a trade item, so the launcher draws both with one card.
constexpr const char* kMatchItemColumns =
    " ii.item_id, d.display_name, d.rarity, d.item_type, d.collection_name,"
    " ii.float_value, ii.paint_seed, ii.paint_kit_override, ii.stattrak_count,"
    " ii.nametag, ii.souvenir, ii.tournament_event_id ";
}  // namespace

// Finds who owns something on a wanted list and could trade it.
bool InventoryRepository::match_wants(unsigned long long steamId64, std::vector<TradeWantMatchRow>& matchesOut)
{
    matchesOut.clear();
    const std::time_t now = std::time(nullptr);
    const bool offersFromColumn = player_offers_from_supported();

    // One query. Every rule that decides "could this player actually send
    // that owner an offer for this item" is in the WHERE, so the board never
    // shows a match the door would refuse:
    //   - the item is live, in the owner's MAIN inventory (not stored), not
    //     trade-locked, not a stock weapon;
    //   - not reserved by a pending offer (the expiry-aware predicate);
    //   - not on the owner's not-for-trade list (joined to the live owner);
    //   - neither player has blocked the other;
    //   - the owner's offers_from admits this player.
    std::string sql =
        "SELECT w.want_id, ii.owner_steam_id, " CS_SHOWN_NAME("p") ", p.last_seen_at," + std::string(kMatchItemColumns) +
        "FROM trade_wants w"
        // The wanted definition, then every definition that IS the same item:
        // itself, or one sharing its (def_index, paint_kit) -- a schema-named
        // glove row and the catalog-named row for the same glove are two
        // definitions and one item. ix_item_definitions_def_paint makes the
        // OR cheap; the instances are then reached by definition as before.
        " JOIN item_definitions wd ON wd.definition_id = w.definition_id"
        " JOIN item_definitions d ON (d.definition_id = wd.definition_id"
        "   OR (wd.def_index <> 0 AND wd.paint_kit <> 0 AND d.def_index = wd.def_index AND d.paint_kit = wd.paint_kit))"
        " JOIN item_instances ii ON ii.definition_id = d.definition_id AND ii.deleted = 0"
        " JOIN inventories inv ON inv.item_id = ii.item_id AND inv.storage_unit_id IS NULL"
        " JOIN players p ON p.steam_id = ii.owner_steam_id"
        " WHERE w.steam_id = ?"
        " AND ii.owner_steam_id <> w.steam_id"
        " AND ii.float_value BETWEEN w.wear_min AND w.wear_max"
        " AND (w.stattrak = -1 OR (ii.stattrak_count >= 0) = (w.stattrak = 1))"
        " AND ii.trade_lock_until <= ?"
        " AND d.collection_name <> 'Base Weapons'"
        " AND NOT EXISTS (SELECT 1 FROM trade_items ti JOIN trade_history th ON th.trade_id = ti.trade_id"
        "   WHERE ti.item_id = ii.item_id AND " + pending_trade_sql("th", now) + ")"
        " AND NOT EXISTS (SELECT 1 FROM trade_no_offers nf"
        "   WHERE nf.item_id = ii.item_id AND nf.steam_id = ii.owner_steam_id)"
        " AND NOT EXISTS (SELECT 1 FROM player_blocks b"
        "   WHERE (b.steam_id = w.steam_id AND b.blocked_steam_id = ii.owner_steam_id)"
        "   OR (b.steam_id = ii.owner_steam_id AND b.blocked_steam_id = w.steam_id))";
    if (offersFromColumn) {
        sql +=
            " AND p.offers_from <> 2"
            " AND (p.offers_from <> 1 OR EXISTS (SELECT 1 FROM friends f WHERE f.status = 1 AND"
            "   ((f.steam_id = w.steam_id AND f.friend_steam_id = ii.owner_steam_id)"
            "   OR (f.steam_id = ii.owner_steam_id AND f.friend_steam_id = w.steam_id))))";
    }
    // Online first is the launcher's job (it knows live presence); the host
    // orders by last seen, then float, and caps generously so the launcher's
    // own per-want cap is applied to the freshest owners.
    sql += " ORDER BY w.want_id, p.last_seen_at DESC, ii.float_value ASC LIMIT " +
           std::to_string(kMaxMatchesPerWant * kMaxWants);

    std::vector<DbRow> rows;
    if (!database_.query(sql, {steamId64, static_cast<long long>(now)}, rows)) {
        return false;
    }
    std::unordered_map<unsigned long long, int> perWant;
    matchesOut.reserve(rows.size());
    for (const auto& row : rows) {
        TradeWantMatchRow match;
        match.wantId = to_ull(row.columns[0]);
        if (perWant[match.wantId]++ >= kMaxMatchesPerWant) {
            continue;
        }
        match.ownerSteamId = to_ull(row.columns[1]);
        match.ownerPersona = row.columns[2].value_or("");
        match.ownerLastSeenAt = static_cast<std::time_t>(to_ll(row.columns[3]));
        InventoryItem& item = match.item;
        item.dbItemId = to_ll(row.columns[4]);
        item.itemName = row.columns[5].value_or("");
        heal_definition_name(item.itemName);
        item.rarity = static_cast<RarityTier>(to_int(row.columns[6]));
        item.itemType = static_cast<InventoryItemType>(to_int(row.columns[7]));
        item.collectionName = row.columns[8].value_or("");
        item.floatValue = static_cast<float>(to_double(row.columns[9]));
        item.paintSeed = to_int(row.columns[10]);
        item.paintKit = to_int(row.columns[11]);
        item.statTrakCount = row.columns[12] ? to_int(row.columns[12]) : -1;
        item.nameTag = row.columns[13].value_or("");
        item.souvenir = to_int(row.columns[14]) != 0;
        item.tournamentEventId = to_int(row.columns[15]);
        matchesOut.push_back(std::move(match));
    }
    return true;
}

// The reverse: other players' wants that one of THIS player's items would
// satisfy, with the same filters applied from the seeker's side. Each row names
// the seeker as "owner" and the player's own item.
bool InventoryRepository::match_wanted_from_me(unsigned long long steamId64,
                                               std::vector<TradeWantMatchRow>& matchesOut)
{
    matchesOut.clear();
    const std::time_t now = std::time(nullptr);
    const bool offersFromColumn = player_offers_from_supported();

    // The mirror of match_wants: this player's items against everybody
    // else's wants. The seeker is reported in the "owner" fields, because
    // that is who the Send offer button will address. Same filters, from
    // the seeker's side: the seeker must be able to offer THIS player.
    std::string sql =
        "SELECT w.want_id, w.steam_id, " CS_SHOWN_NAME("p") ", p.last_seen_at," + std::string(kMatchItemColumns) +
        "FROM item_instances ii"
        " JOIN inventories inv ON inv.item_id = ii.item_id AND inv.storage_unit_id IS NULL"
        " JOIN item_definitions d ON d.definition_id = ii.definition_id"
        // Same rule as match_wants, from the other end: a want names this
        // item's definition, or one sharing its (def_index, paint_kit).
        " JOIN item_definitions wd ON (wd.definition_id = d.definition_id"
        "   OR (d.def_index <> 0 AND d.paint_kit <> 0 AND wd.def_index = d.def_index AND wd.paint_kit = d.paint_kit))"
        " JOIN trade_wants w ON w.definition_id = wd.definition_id AND w.steam_id <> ii.owner_steam_id"
        " JOIN players p ON p.steam_id = w.steam_id"
        " JOIN players me ON me.steam_id = ii.owner_steam_id"
        " WHERE ii.owner_steam_id = ? AND ii.deleted = 0"
        " AND ii.float_value BETWEEN w.wear_min AND w.wear_max"
        " AND (w.stattrak = -1 OR (ii.stattrak_count >= 0) = (w.stattrak = 1))"
        " AND ii.trade_lock_until <= ?"
        " AND d.collection_name <> 'Base Weapons'"
        " AND NOT EXISTS (SELECT 1 FROM trade_items ti JOIN trade_history th ON th.trade_id = ti.trade_id"
        "   WHERE ti.item_id = ii.item_id AND " + pending_trade_sql("th", now) + ")"
        " AND NOT EXISTS (SELECT 1 FROM trade_no_offers nf"
        "   WHERE nf.item_id = ii.item_id AND nf.steam_id = ii.owner_steam_id)"
        " AND NOT EXISTS (SELECT 1 FROM player_blocks b"
        "   WHERE (b.steam_id = w.steam_id AND b.blocked_steam_id = ii.owner_steam_id)"
        "   OR (b.steam_id = ii.owner_steam_id AND b.blocked_steam_id = w.steam_id))";
    if (offersFromColumn) {
        sql +=
            " AND me.offers_from <> 2"
            " AND (me.offers_from <> 1 OR EXISTS (SELECT 1 FROM friends f WHERE f.status = 1 AND"
            "   ((f.steam_id = w.steam_id AND f.friend_steam_id = ii.owner_steam_id)"
            "   OR (f.steam_id = ii.owner_steam_id AND f.friend_steam_id = w.steam_id))))";
    }
    sql += " ORDER BY p.last_seen_at DESC, ii.item_id LIMIT " + std::to_string(kMaxMatchesPerWant * 4);

    std::vector<DbRow> rows;
    if (!database_.query(sql, {steamId64, static_cast<long long>(now)}, rows)) {
        return false;
    }
    matchesOut.reserve(rows.size());
    for (const auto& row : rows) {
        TradeWantMatchRow match;
        match.wantId = to_ull(row.columns[0]);
        match.ownerSteamId = to_ull(row.columns[1]);
        match.ownerPersona = row.columns[2].value_or("");
        match.ownerLastSeenAt = static_cast<std::time_t>(to_ll(row.columns[3]));
        InventoryItem& item = match.item;
        item.dbItemId = to_ll(row.columns[4]);
        item.itemName = row.columns[5].value_or("");
        heal_definition_name(item.itemName);
        item.rarity = static_cast<RarityTier>(to_int(row.columns[6]));
        item.itemType = static_cast<InventoryItemType>(to_int(row.columns[7]));
        item.collectionName = row.columns[8].value_or("");
        item.floatValue = static_cast<float>(to_double(row.columns[9]));
        item.paintSeed = to_int(row.columns[10]);
        item.paintKit = to_int(row.columns[11]);
        item.statTrakCount = row.columns[12] ? to_int(row.columns[12]) : -1;
        item.nameTag = row.columns[13].value_or("");
        item.souvenir = to_int(row.columns[14]) != 0;
        item.tournamentEventId = to_int(row.columns[15]);
        matchesOut.push_back(std::move(match));
    }
    return true;
}

bool InventoryRepository::list_no_offers(unsigned long long steamId64, std::vector<unsigned long long>& itemIdsOut)
{
    itemIdsOut.clear();
    std::vector<DbRow> rows;
    // Joined to the live owner, so a row left behind by an item that has
    // since moved on is never reported.
    if (!database_.query(
            "SELECT nf.item_id FROM trade_no_offers nf"
            " JOIN item_instances ii ON ii.item_id = nf.item_id AND ii.owner_steam_id = nf.steam_id AND ii.deleted = 0"
            " WHERE nf.steam_id = ? ORDER BY nf.item_id",
            {steamId64}, rows)) {
        return false;
    }
    itemIdsOut.reserve(rows.size());
    for (const auto& row : rows) {
        itemIdsOut.push_back(to_ull(row.columns[0]));
    }
    return true;
}

// Saves which items take no trade offers.
bool InventoryRepository::set_no_offers(unsigned long long steamId64, const std::vector<unsigned long long>& itemIds,
                                        std::string& errorOut)
{
    errorOut.clear();
    if (!database_.begin_transaction()) {
        errorOut = database_.last_error();
        return false;
    }
    const auto fail = [this, &errorOut] {
        if (errorOut.empty()) {
            errorOut = database_.last_error();
        }
        database_.rollback();
        return false;
    };
    if (!database_.execute("DELETE FROM trade_no_offers WHERE steam_id = ?", {steamId64})) {
        return fail();
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    for (const unsigned long long itemId : itemIds) {
        // INSERT ... SELECT so an id the player does not own writes nothing,
        // silently: the list is a preference, and a stale id in it is not a
        // reason to refuse the rest.
        if (!database_.execute(
                "INSERT IGNORE INTO trade_no_offers (steam_id, item_id, created_at)"
                " SELECT ?, item_id, ? FROM item_instances WHERE item_id = ? AND owner_steam_id = ? AND deleted = 0",
                {steamId64, now, itemId, steamId64})) {
            return fail();
        }
    }
    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

}  // namespace cs
