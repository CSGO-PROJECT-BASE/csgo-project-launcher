// ---------------------------------------------------------------------------
// The Season Pass: Stars, tiers and redeeming.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

namespace cs {

// ===========================================================================
// THE SEASON PASS AND ITS STARS (6 Nov 2026, PASS_LINK_SPEC.md)
//
// See the header. The rules (tiers, laps, the roll) are season_pass.hpp;
// the host's conversation is src/inventory_pass.cpp. These are the tables.
// ===========================================================================

InventoryRepository::StarSeason InventoryRepository::star_season_at(long long now)
{
    // The launcher's season, exactly as the season missions count it --
    // including the one rule that window carries: the season that was
    // running when season missions went in (25 Oct 2026) is season 0 from the
    // beginning of time. Every season since starts at its own start.
    StarSeason season;
    mission_season_window(*this, now, season.number, season.startsAt, season.endsAt);
    return season;
}

// One player's Stars in one season. Plain reads; callable inside a transaction.
bool InventoryRepository::star_totals(unsigned long long steamId64, const StarSeason& season, StarTotals& totalsOut)
{
    totalsOut = StarTotals{};
    if (steamId64 == 0) {
        return false;
    }
    // Games: the same rows the missions count (disconnected = 0, inside the
    // season window). A tie or a loss is a game played all the same.
    std::vector<DbRow> rows;
    if (!database_.query("SELECT COUNT(*) FROM elo_history"
                         " WHERE steam_id=? AND disconnected=0 AND timestamp >= ? AND timestamp < ?",
                         {steamId64, season.startsAt, season.endsAt}, rows)) {
        return false;
    }
    if (!rows.empty() && !rows.front().columns.empty()) {
        totalsOut.matches = to_ll(rows.front().columns[0]);
    }
    rows.clear();
    if (!database_.query("SELECT COALESCE(SUM(earned_delta), 0), COALESCE(SUM(balance_delta), 0)"
                         " FROM star_ledger WHERE steam_id=? AND season=?",
                         {steamId64, static_cast<long long>(season.number)}, rows)) {
        return false;
    }
    long long earnedDelta = 0;
    long long balanceDelta = 0;
    if (!rows.empty() && rows.front().columns.size() >= 2) {
        earnedDelta = to_ll(rows.front().columns[0]);
        balanceDelta = to_ll(rows.front().columns[1]);
    }
    totalsOut.earned = season_pass::kStarsPerMatch * totalsOut.matches + earnedDelta;
    if (totalsOut.earned < 0) {
        totalsOut.earned = 0;  // an admin's negative grant cannot take the track below its start
    }
    totalsOut.balance = totalsOut.earned + balanceDelta;
    return true;
}

// Adds season pass Stars to a player, once for each reason.
bool InventoryRepository::credit_stars(unsigned long long steamId64, int season, long long earnedDelta,
                                       long long balanceDelta, const std::string& reason, const std::string& refKey,
                                       unsigned long long actorSteamId, const std::string& note,
                                       bool& alreadyAppliedOut, std::string& errorOut)
{
    alreadyAppliedOut = false;
    errorOut.clear();
    if (steamId64 == 0) {
        errorOut = "No player to give Stars to.";
        return false;
    }
    if (refKey.empty() || refKey.size() > 190) {
        errorOut = "A Star ledger row needs an idempotency key.";
        return false;
    }
    if (earnedDelta == 0 && balanceDelta == 0) {
        errorOut = "That moves no Stars.";
        return false;
    }
    if (!database_.execute(
            "INSERT IGNORE INTO star_ledger"
            " (steam_id, season, earned_delta, balance_delta, reason, ref_key, actor_steam_id, note, created_at)"
            " VALUES (?,?,?,?,?,?,?,?,?)",
            {steamId64, static_cast<long long>(season), earnedDelta, balanceDelta,
             cut_utf8_bytes(reason, 32), refKey, actorSteamId,
             cut_utf8_bytes(note, 255), static_cast<long long>(std::time(nullptr))})) {
        errorOut = database_.last_error();
        return false;
    }
    alreadyAppliedOut = database_.affected_rows() == 0;
    return true;
}

// The stored cases of one lap (pass_laps); `foundOut` false when the lap was
// never rolled.
bool InventoryRepository::get_pass_lap_cases(unsigned long long steamId64, int season, int lap,
                                             std::vector<std::string>& casesOut, bool& foundOut)
{
    casesOut.clear();
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT cases FROM pass_laps WHERE steam_id=? AND season=? AND lap=?",
                         {steamId64, static_cast<long long>(season), static_cast<long long>(lap)}, rows)) {
        return false;
    }
    if (rows.empty()) {
        return true;
    }
    foundOut = true;
    casesOut = season_pass::split_lap_cases(rows.front().columns.empty() ? std::string()
                                                                            : rows.front().columns[0].value_or(""));
    return true;
}

// Stores a lap's roll unless one is there already (INSERT IGNORE: the first roll
// stays).
bool InventoryRepository::store_pass_lap_cases(unsigned long long steamId64, int season, int lap,
                                               const std::vector<std::string>& cases)
{
    std::string joined = season_pass::join_lap_cases(cases);
    if (joined.size() > 1024) {
        joined.resize(1024);
    }
    return database_.execute(
        "INSERT IGNORE INTO pass_laps (steam_id, season, lap, cases, created_at) VALUES (?,?,?,?,?)",
        {steamId64, static_cast<long long>(season), static_cast<long long>(lap), joined,
         static_cast<long long>(std::time(nullptr))});
}

// Every lap of the season with something claimed: lap -> claimed bit mask
// (season_pass::claimed_bit).
bool InventoryRepository::pass_claimed_masks(unsigned long long steamId64, int season,
                                             std::map<int, std::uint32_t>& masksOut)
{
    masksOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT lap, tier FROM pass_claims WHERE steam_id=? AND season=?",
                         {steamId64, static_cast<long long>(season)}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() < 2) {
            continue;
        }
        masksOut[to_int(row.columns[0])] |= season_pass::claimed_bit(to_int(row.columns[1]));
    }
    return true;
}

// Adds the new track's three CS2 case slots to a lap stored with six (20 Dec
// 2026). Only while the row still holds `before`, so a lap is filled once and
// the first fill stays.
bool InventoryRepository::add_pass_lap_cs2_cases(unsigned long long steamId64, int season, int lap,
                                                 const std::vector<std::string>& before,
                                                 const std::vector<std::string>& filled)
{
    std::string joined = season_pass::join_lap_cases(filled);
    if (joined.size() > 1024) {
        return false;  // never cut a roll short: the caller uses `filled` as it is
    }
    return database_.execute("UPDATE pass_laps SET cases=? WHERE steam_id=? AND season=? AND lap=? AND cases=?",
                             {joined, steamId64, static_cast<long long>(season), static_cast<long long>(lap),
                              season_pass::join_lap_cases(before)});
}

// host_settings.new_pass_from_season (20 Dec 2026): the first normal season with
// the new pass track and the new mission Stars.
bool InventoryRepository::new_pass_from_season(int currentSeason, int& fromOut)
{
    fromOut = 0;
    const auto read = [&]() {
        std::vector<DbRow> rows;
        if (!database_.query("SELECT new_pass_from_season FROM host_settings WHERE settings_id = 1", {}, rows)) {
            return false;
        }
        if (!rows.empty() && !rows.front().columns.empty()) {
            fromOut = static_cast<int>(to_ll(rows.front().columns[0]));
        }
        return true;
    };
    if (!read()) {
        fromOut = 0;
        return false;
    }
    if (fromOut > 0 || currentSeason <= 0) {
        return true;
    }
    // Not set yet: the next season to start. Written only while still 0, so
    // two requests at once agree, and an admin's own number is never moved.
    const long long now = static_cast<long long>(std::time(nullptr));
    if (!database_.execute("INSERT INTO host_settings (settings_id, new_pass_from_season, updated_at, updated_by)"
                           " VALUES (1,?,?,0)"
                           " ON DUPLICATE KEY UPDATE new_pass_from_season ="
                           " IF(new_pass_from_season = 0, VALUES(new_pass_from_season), new_pass_from_season)",
                           {static_cast<long long>(currentSeason + 1), now}) ||
        !read()) {
        fromOut = 0;
        return false;
    }
    return true;
}

// host_settings.season_pass_everyone: the pass is live for every player, not
// only admins.
bool InventoryRepository::season_pass_everyone(bool& onOut)
{
    onOut = false;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT season_pass_everyone FROM host_settings WHERE settings_id = 1", {}, rows)) {
        return false;
    }
    if (!rows.empty() && !rows.front().columns.empty()) {
        onOut = to_ll(rows.front().columns[0]) != 0;
    }
    return true;  // no row yet: off, the default (admins only)
}

bool InventoryRepository::set_season_pass_everyone(bool on, unsigned long long adminSteamId)
{
    const long long now = static_cast<long long>(std::time(nullptr));
    if (!database_.execute(
            "INSERT INTO host_settings (settings_id, season_pass_everyone, updated_at, updated_by)"
            " VALUES (1,?,?,?)"
            " ON DUPLICATE KEY UPDATE season_pass_everyone = VALUES(season_pass_everyone),"
            " updated_at = VALUES(updated_at), updated_by = VALUES(updated_by)",
            {static_cast<long long>(on ? 1 : 0), now, adminSteamId})) {
        return false;
    }
    audit_admin_action(adminSteamId, "season_pass_everyone", 0,
                       on ? "Season Pass live for EVERYONE" : "Season Pass live for admins only");
    return true;
}

// Gives one tier, in ONE transaction: the pass_claims row first (a duplicate key
// is `alreadyClaimedOut`, a success that gives nothing), then the items like a
// mint (insert_minted_rows, a mint_events row of kind "pass"), the +5 Stars row,
// the version bump.
bool InventoryRepository::grant_pass_tier(const PassGrant& grant, std::vector<MintedRow>& itemsInOut,
                                          bool& alreadyClaimedOut, int& versionOut, std::string& errorOut)
{
    alreadyClaimedOut = false;
    versionOut = 0;
    errorOut.clear();
    if (grant.steamId64 == 0 || grant.tier < 1 || grant.tier > season_pass::kTiers || grant.lap < 0) {
        errorOut = "That is not a tier of the pass.";
        return false;
    }
    for (const MintedRow& row : itemsInOut) {
        if (row.item.clientUid.size() != 32 || row.ownerSteamId != grant.steamId64) {
            errorOut = "internal error: a pass item needs its derived uid and the claimer as owner";
            return false;
        }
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

    // ---- the claim row FIRST ------------------------------------------------
    //
    // Winning this insert is what earns the grant, inside the transaction --
    // the same order credit_wallet_cents keeps. Losing it means the tier was
    // given already (here, on the other page, or by the lap's auto-claim):
    // nothing is written and the caller answers "already claimed".
    if (!database_.execute(
            "INSERT IGNORE INTO pass_claims (steam_id, season, lap, tier, kind, auto, created_at)"
            " VALUES (?,?,?,?,?,?,?)",
            {grant.steamId64, static_cast<long long>(grant.season), static_cast<long long>(grant.lap),
             static_cast<long long>(grant.tier), cut_utf8_bytes(grant.kind, 16),
             static_cast<long long>(grant.automatic ? 1 : 0), now})) {
        return fail();
    }
    if (database_.affected_rows() == 0) {
        database_.rollback();
        alreadyClaimedOut = true;
        get_inventory_version(grant.steamId64, versionOut);
        return true;
    }

    // ---- the items, like a mint ----------------------------------------------
    if (!itemsInOut.empty()) {
        // The uids are derived from the grant (season_pass::grant_item_uid),
        // so rows already holding them are this very grant's. With no claim
        // row that cannot happen through this function; if somebody deleted
        // the claim by hand, the items stand and are adopted rather than
        // minted a second time. Some but not all is a broken grant: refused.
        std::vector<std::string> uids;
        uids.reserve(itemsInOut.size());
        for (const MintedRow& row : itemsInOut) {
            uids.push_back(row.item.clientUid);
        }
        std::unordered_map<std::string, long long> found;
        if (!find_client_uids(uids, found)) {
            return fail();
        }
        if (found.size() == itemsInOut.size()) {
            for (MintedRow& row : itemsInOut) {
                row.item.dbItemId = found[row.item.clientUid];
            }
        } else if (!found.empty()) {
            errorOut = "some of this tier's items already exist and some do not; nothing was given";
            return fail();
        } else {
            std::vector<MintedRow*> rows;
            std::vector<std::string> kinds;
            int topRarity = 0;
            for (MintedRow& row : itemsInOut) {
                rows.push_back(&row);
                kinds.push_back("pass");
                topRarity = std::max(topRarity, static_cast<int>(row.item.rarity));
            }
            if (!insert_minted_rows(rows, kinds, now, errorOut)) {
                return fail();
            }
            if (!database_.execute(
                    "INSERT INTO mint_events (steam_id, kind, odds_profile, consumed_count, produced_count,"
                    " top_rarity, client_uid, price_cents, detail, created_at) VALUES (?,?,?,?,?,?,?,?,?,?)",
                    {grant.steamId64, std::string("pass"), std::string("base"), 0LL,
                     static_cast<long long>(itemsInOut.size()), static_cast<long long>(topRarity),
                     itemsInOut.front().item.clientUid, 0LL,
                     cut_utf8_bytes(grant.detail, 255), now})) {
                return fail();
            }
        }
    }

    // ---- +5 Stars: balance only, so the pass cannot feed itself -------------
    if (grant.bonusStars > 0) {
        if (grant.bonusRefKey.empty() || grant.bonusRefKey.size() > 190) {
            errorOut = "internal error: a Stars tier needs its ledger key";
            return fail();
        }
        if (!database_.execute(
                "INSERT IGNORE INTO star_ledger"
                " (steam_id, season, earned_delta, balance_delta, reason, ref_key, actor_steam_id, note, created_at)"
                " VALUES (?,?,?,?,?,?,?,?,?)",
                {grant.steamId64, static_cast<long long>(grant.season), 0LL, grant.bonusStars,
                 std::string("pass_bonus"), grant.bonusRefKey, grant.steamId64,
                 cut_utf8_bytes(grant.detail, 255), now})) {
            return fail();
        }
    }

    // ---- the version: the launcher and the game read the change -------------
    if (!database_.execute("UPDATE players SET inventory_version = inventory_version + 1 WHERE steam_id=?",
                           {grant.steamId64})) {
        return fail();
    }
    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }
    get_inventory_version(grant.steamId64, versionOut);
    return true;
}

// Spends Stars on one Armory item, in ONE transaction: the balance re-read under
// the player's row lock and checked, the star_ledger debit (ref "armory:<uid>"),
// the item (mint_events kind "armory"), the version bump.
bool InventoryRepository::redeem_armory(const ArmoryRedeem& redeem, MintedRow& itemInOut, bool& replayOut,
                                        int& versionOut, std::string& errorOut)
{
    replayOut = false;
    versionOut = 0;
    errorOut.clear();
    if (redeem.steamId64 == 0 || redeem.points <= 0) {
        errorOut = "That is not an Armory purchase.";
        return false;
    }
    if (itemInOut.item.clientUid.size() != 32 || itemInOut.ownerSteamId != redeem.steamId64) {
        errorOut = "An Armory purchase needs a 32-character idempotency key.";
        return false;
    }
    const std::string refKey = "armory:" + itemInOut.item.clientUid;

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

    // ---- replay: the game sent the same uid again ----------------------------
    //
    // The lost-answer case. The first attempt's item is the answer, and the
    // Stars were taken once, with it.
    {
        std::unordered_map<std::string, long long> found;
        if (!find_client_uids({itemInOut.item.clientUid}, found)) {
            return fail();
        }
        if (!found.empty()) {
            database_.rollback();
            replayOut = true;
            itemInOut.item.dbItemId = found.begin()->second;
            get_inventory_version(redeem.steamId64, versionOut);
            return true;
        }
    }

    // ---- the balance, under the player's row lock ----------------------------
    //
    // Two spends cannot both read the same balance: the second waits here
    // until the first commits, then reads the balance it left.
    {
        std::vector<DbRow> locked;
        if (!database_.query("SELECT steam_id FROM players WHERE steam_id=? FOR UPDATE", {redeem.steamId64},
                             locked)) {
            return fail();
        }
        if (locked.empty()) {
            errorOut = "That player is not registered on this backend.";
            return fail();
        }
    }
    StarTotals totals;
    if (!star_totals(redeem.steamId64, redeem.season, totals)) {
        return fail();
    }
    if (totals.balance < redeem.points) {
        errorOut = "You need " + std::to_string(redeem.points) + " Stars for that and have " +
                   std::to_string(totals.balance < 0 ? 0 : totals.balance) + ". Nothing was spent.";
        return fail();
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    if (!database_.execute(
            "INSERT INTO star_ledger"
            " (steam_id, season, earned_delta, balance_delta, reason, ref_key, actor_steam_id, note, created_at)"
            " VALUES (?,?,?,?,?,?,?,?,?)",
            {redeem.steamId64, static_cast<long long>(redeem.season.number), 0LL, -redeem.points,
             std::string("armory"), refKey, redeem.steamId64,
             cut_utf8_bytes(redeem.detail, 255), now})) {
        return fail();
    }

    // ---- the item, like a mint -----------------------------------------------
    {
        std::vector<MintedRow*> rows{&itemInOut};
        std::vector<std::string> kinds{"armory"};
        if (!insert_minted_rows(rows, kinds, now, errorOut)) {
            return fail();
        }
    }
    if (!database_.execute(
            "INSERT INTO mint_events (steam_id, kind, odds_profile, consumed_count, produced_count,"
            " top_rarity, client_uid, price_cents, detail, created_at) VALUES (?,?,?,?,?,?,?,?,?,?)",
            {redeem.steamId64, std::string("armory"), std::string("base"), 0LL, 1LL,
             static_cast<long long>(itemInOut.item.rarity), itemInOut.item.clientUid, 0LL,
             cut_utf8_bytes(redeem.detail + " for " + std::to_string(redeem.points) + " Stars", 255), now})) {
        return fail();
    }
    if (!database_.execute("UPDATE players SET inventory_version = inventory_version + 1 WHERE steam_id=?",
                           {redeem.steamId64})) {
        return fail();
    }
    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }
    get_inventory_version(redeem.steamId64, versionOut);
    return true;
}

}  // namespace cs
