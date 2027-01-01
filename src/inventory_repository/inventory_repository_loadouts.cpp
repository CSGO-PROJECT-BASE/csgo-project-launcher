// ---------------------------------------------------------------------------
// The three loadouts a player can switch between.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

namespace cs {

// ---------------------------------------------------------------------------
// Three loadouts to switch between (30 Nov 2026) -- see loadout_sets.hpp.
// ---------------------------------------------------------------------------
bool InventoryRepository::get_loadout_sets(unsigned long long steamId64, int& activeOut,
                                           std::vector<LoadoutSetRow>& usedOut, bool& pendingOut,
                                           std::string& pendingEquipsOut, std::string& pendingDefaultsOut)
{
    activeOut = 1;
    usedOut.clear();
    pendingOut = false;
    pendingEquipsOut.clear();
    pendingDefaultsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT set_no, is_active, pending_apply, equips, default_equips, used, name "
                         "FROM player_loadout_sets WHERE steam_id = ? ORDER BY set_no",
                         {steamId64}, rows)) {
        return false;
    }
    bool activeFound = false;
    for (const auto& row : rows) {
        if (row.columns.size() < 7) {
            continue;
        }
        const int number = to_int(row.columns[0]);
        if (!valid_loadout_set(number)) {
            continue;
        }
        const std::string equips = row.columns[3].value_or("");
        LoadoutSetRow used;
        used.number = number;
        used.itemCount = loadout_equips_item_count(equips);
        used.used = to_int(row.columns[5]) != 0;
        used.name = row.columns[6].value_or("");
        usedOut.push_back(used);
        if (to_int(row.columns[1]) != 0 && !activeFound) {
            activeFound = true;
            activeOut = number;
            if (to_int(row.columns[2]) != 0) {
                pendingOut = true;
                pendingEquipsOut = equips;
                pendingDefaultsOut = row.columns[4].value_or("");
            }
        }
    }
    return true;
}

// Changes loadout: saves the one in use and puts the other on.
bool InventoryRepository::switch_loadout_set(unsigned long long steamId64, int to, const std::string& currentEquips,
                                             const std::string& currentDefaults, int& activeOut, bool& freshOut,
                                             bool& applyOut, std::string& equipsOut, std::string& defaultsOut,
                                             std::string& errorOut)
{
    activeOut = 1;
    freshOut = false;
    applyOut = false;
    equipsOut.clear();
    defaultsOut.clear();
    errorOut.clear();
    if (steamId64 == 0) {
        errorOut = "That player could not be identified.";
        return false;
    }
    if (!valid_loadout_set(to)) {
        errorOut = "There is no loadout with that number.";
        return false;
    }
    // Only well-formed pieces within the limits are ever stored.
    const std::string cleanEquips = clean_loadout_equips_text(currentEquips);
    const std::string cleanDefaults = clean_loadout_defaults_text(currentDefaults);
    const long long now = static_cast<long long>(std::time(nullptr));

    if (!database_.begin_transaction()) {
        errorOut = database_.last_error();
        return false;
    }
    const auto fail = [this, &errorOut]() {
        if (errorOut.empty()) {
            errorOut = database_.last_error();
        }
        database_.rollback();
        return false;
    };

    std::vector<DbRow> rows;
    if (!database_.query("SELECT set_no, is_active, pending_apply, equips, default_equips, used "
                         "FROM player_loadout_sets WHERE steam_id = ? ORDER BY set_no FOR UPDATE",
                         {steamId64}, rows)) {
        return fail();
    }
    int active = 1;
    bool activeFound = false;
    bool activePending = false;
    bool targetFound = false;
    std::string targetEquips;
    std::string targetDefaults;
    for (const auto& row : rows) {
        if (row.columns.size() < 6) {
            continue;
        }
        const int number = to_int(row.columns[0]);
        if (to_int(row.columns[1]) != 0 && !activeFound && valid_loadout_set(number)) {
            activeFound = true;
            active = number;
            activePending = to_int(row.columns[2]) != 0;
        }
        // A row that only holds a name (used = 0) is not a loadout yet: the
        // one it names still starts as a copy of what is on.
        if (number == to && to_int(row.columns[5]) != 0) {
            targetFound = true;
            targetEquips = row.columns[3].value_or("");
            targetDefaults = row.columns[4].value_or("");
        }
    }

    if (to == active) {
        // Already on. If the launcher never confirmed it put this one on,
        // hand the text back so it can do so now; otherwise nothing to do.
        activeOut = active;
        if (activePending && targetFound) {
            applyOut = true;
            equipsOut = targetEquips;
            defaultsOut = targetDefaults;
        }
        return database_.commit();
    }

    // Keep what is on now under the loadout being left -- unless the launcher
    // never put that loadout on (its row still says pending), in which case
    // what is on now is NOT that loadout and its stored text is the real one.
    if (activePending) {
        if (!database_.execute("UPDATE player_loadout_sets SET is_active = 0, pending_apply = 0, updated_at = ? "
                               "WHERE steam_id = ? AND set_no = ?",
                               {now, steamId64, static_cast<long long>(active)})) {
            return fail();
        }
    } else {
        if (!database_.execute(
                "INSERT INTO player_loadout_sets (steam_id, set_no, is_active, pending_apply, equips, default_equips, "
                "updated_at) VALUES (?,?,0,0,?,?,?) "
                "ON DUPLICATE KEY UPDATE is_active = 0, pending_apply = 0, used = 1, equips = VALUES(equips), "
                "default_equips = VALUES(default_equips), updated_at = VALUES(updated_at)",
                {steamId64, static_cast<long long>(active), cleanEquips, cleanDefaults, now})) {
            return fail();
        }
    }

    if (targetFound) {
        // A loadout used before: the launcher puts its text on, then confirms.
        if (!database_.execute("UPDATE player_loadout_sets SET is_active = 1, pending_apply = 1, updated_at = ? "
                               "WHERE steam_id = ? AND set_no = ?",
                               {now, steamId64, static_cast<long long>(to)})) {
            return fail();
        }
        applyOut = true;
        equipsOut = targetEquips;
        defaultsOut = targetDefaults;
    } else {
        // Never used: it starts as a copy of what is on now, so there is
        // nothing for the launcher to put on. (Its row may already exist,
        // holding only a name; the name is kept.)
        if (!database_.execute(
                "INSERT INTO player_loadout_sets (steam_id, set_no, is_active, pending_apply, equips, default_equips, "
                "updated_at) VALUES (?,?,1,0,?,?,?) "
                "ON DUPLICATE KEY UPDATE is_active = 1, pending_apply = 0, used = 1, equips = VALUES(equips), "
                "default_equips = VALUES(default_equips), updated_at = VALUES(updated_at)",
                {steamId64, static_cast<long long>(to), cleanEquips, cleanDefaults, now})) {
            return fail();
        }
        freshOut = true;
    }
    // Only ever one loadout on.
    if (!database_.execute("UPDATE player_loadout_sets SET is_active = 0, pending_apply = 0 "
                           "WHERE steam_id = ? AND set_no <> ? AND is_active <> 0",
                           {steamId64, static_cast<long long>(to)})) {
        return fail();
    }
    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }
    activeOut = to;
    return true;
}

// Gives a loadout another name.
bool InventoryRepository::rename_loadout_set(unsigned long long steamId64, int number, const std::string& name,
                                             std::string& cleanNameOut, std::string& errorOut)
{
    cleanNameOut.clear();
    errorOut.clear();
    if (steamId64 == 0) {
        errorOut = "That player could not be identified.";
        return false;
    }
    if (!valid_loadout_set(number)) {
        errorOut = "There is no loadout with that number.";
        return false;
    }
    const std::string clean = clean_loadout_set_name(name);
    const long long now = static_cast<long long>(std::time(nullptr));
    // A loadout with no row yet gets one that holds only the name (used = 0),
    // so naming a loadout does not count as using it.
    if (!database_.execute(
            "INSERT INTO player_loadout_sets (steam_id, set_no, is_active, pending_apply, used, name, updated_at) "
            "VALUES (?,?,0,0,0,?,?) ON DUPLICATE KEY UPDATE name = VALUES(name)",
            {steamId64, static_cast<long long>(number), clean, now})) {
        errorOut = database_.last_error();
        return false;
    }
    cleanNameOut = clean;
    return true;
}

bool InventoryRepository::confirm_loadout_set(unsigned long long steamId64, int number)
{
    if (steamId64 == 0 || !valid_loadout_set(number)) {
        return true;
    }
    return database_.execute("UPDATE player_loadout_sets SET pending_apply = 0 "
                             "WHERE steam_id = ? AND set_no = ? AND is_active <> 0",
                             {steamId64, static_cast<long long>(number)});
}

}  // namespace cs
