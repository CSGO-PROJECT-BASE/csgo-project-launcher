// ---------------------------------------------------------------------------
// Season dates and names.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

namespace cs {

namespace {

// ---------------------------------------------------------------------------
// Shop: seasons, rotation, flash rounds
// ---------------------------------------------------------------------------

// One SELECT list, read one way, wherever a season is fetched. The three
// admin-window columns are LAST and read only when they are there, so the
// legacy list below can share this reader.
SeasonRow read_season(const cs::DbRow& row)
{
    SeasonRow season;
    season.seasonNumber = to_int(row.columns[0]);
    season.startsAt = static_cast<std::time_t>(to_ll(row.columns[1]));
    season.endsAt = static_cast<std::time_t>(to_ll(row.columns[2]));
    season.overridden = row.columns.size() > 3 && to_int(row.columns[3]) != 0;
    season.updatedBy = row.columns.size() > 4 ? to_ull(row.columns[4]) : 0;
    season.updatedAt =
        row.columns.size() > 5 ? static_cast<std::time_t>(to_ll(row.columns[5])) : 0;
    // Last, and read only when it is there, for the same reason the three
    // above are: a host that could not migrate reads the columns it has.
    // Empty is not a missing name -- it is the instruction to derive one.
    season.displayName = row.columns.size() > 6 ? row.columns[6].value_or("") : std::string();
    return season;
}

const char* const kSeasonColumns =
    "SELECT season_number, starts_at, ends_at, overridden, updated_by, updated_at, display_name"
    " FROM shop_seasons ";
// Without the columns the migration adds. A host that could not migrate reads
// three columns, `overridden` comes back false, and every window on it is
// derived -- which is exactly what that host's behaviour was before seasons
// became editable. The shop keeps working; only the editing is missing.
const char* const kSeasonColumnsLegacy =
    "SELECT season_number, starts_at, ends_at FROM shop_seasons ";
}  // namespace

// Every season read goes through here: the full SELECT, then the one without the
// columns the migration adds. Same reason as the flash rounds below -- a host
// that could not migrate must still be able to shop.
bool InventoryRepository::query_seasons(const std::string& suffix,
                                        const std::vector<DbValue>& params,
                                        std::vector<SeasonRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(std::string(kSeasonColumns) + suffix, params, rows) &&
        !database_.query(std::string(kSeasonColumnsLegacy) + suffix, params, rows)) {
        return false;
    }
    rowsOut.reserve(rows.size());
    for (const auto& row : rows) {
        rowsOut.push_back(read_season(row));
    }
    return true;
}

// Writes the window for `seasonNumber` if it is not already stored, then reads
// it back. Idempotent and safe to call from any request: the row is INSERT ...
bool InventoryRepository::ensure_season(const SeasonRow& season, SeasonRow& storedOut)
{
    storedOut = season;
    if (season.seasonNumber <= 0) {
        return false;
    }
    // The window for a season number is a fact about the calendar, so writing
    // it twice must be harmless. ON DUPLICATE KEY re-asserts it rather than
    // failing, which also repairs a row written by an older, wronger version of
    // the arithmetic.
    //
    // UNLESS AN ADMIN MOVED IT. The IF() is the whole of that: an overridden
    // row keeps its own edges and this statement becomes a no-op against it.
    // Without the guard, the derived window would quietly overwrite an
    // operator's edit on the very next shop request -- and the request that did
    // it would look like an ordinary read, which is the hardest kind of bug to
    // find.
    if (!database_.execute(
            "INSERT INTO shop_seasons (season_number, starts_at, ends_at, created_at) VALUES (?,?,?,?)"
            " ON DUPLICATE KEY UPDATE"
            " starts_at = IF(overridden = 0, VALUES(starts_at), starts_at),"
            " ends_at = IF(overridden = 0, VALUES(ends_at), ends_at)",
            {static_cast<long long>(season.seasonNumber),
             static_cast<long long>(season.startsAt),
             static_cast<long long>(season.endsAt),
             static_cast<long long>(std::time(nullptr))}) &&
        // A host without the override column cannot run the IF(); it also
        // cannot have an overridden row, so the original statement is exactly
        // right there.
        !database_.execute(
            "INSERT INTO shop_seasons (season_number, starts_at, ends_at, created_at) VALUES (?,?,?,?)"
            " ON DUPLICATE KEY UPDATE starts_at=VALUES(starts_at), ends_at=VALUES(ends_at)",
            {static_cast<long long>(season.seasonNumber),
             static_cast<long long>(season.startsAt),
             static_cast<long long>(season.endsAt),
             static_cast<long long>(std::time(nullptr))})) {
        return false;
    }
    std::vector<SeasonRow> rows;
    if (!query_seasons("WHERE season_number=?", {static_cast<long long>(season.seasonNumber)},
                       rows) ||
        rows.empty()) {
        return false;
    }
    storedOut = rows.front();
    return true;
}

// The stored season whose window contains `when`, if there is one. THIS IS WHAT
// MAKES AN EDITED WINDOW REAL.
bool InventoryRepository::resolve_season_at(std::time_t when, SeasonRow& seasonOut, bool& foundOut)
{
    foundOut = false;
    std::vector<SeasonRow> rows;
    // Half-open [starts_at, ends_at), the same convention the calendar uses and
    // the same one the reward bands use: the boundary second belongs to the new
    // season, on one side only.
    //
    // ORDER BY season_number DESC picks the newest if the table has somehow got
    // into an overlapping state -- which set_season_window will not produce, but
    // a hand-edited database might, and answering "the later one" is far better
    // than answering arbitrarily.
    if (!query_seasons("WHERE starts_at <= ? AND ends_at > ? ORDER BY season_number DESC LIMIT 1",
                       {static_cast<long long>(when), static_cast<long long>(when)}, rows)) {
        return false;
    }
    if (rows.empty()) {
        return true;  // nothing stored covers it; the caller uses the calendar
    }
    seasonOut = rows.front();
    foundOut = true;
    return true;
}

// One stored season by number. `foundOut` false = never recorded.
bool InventoryRepository::get_season(int seasonNumber, SeasonRow& seasonOut, bool& foundOut)
{
    foundOut = false;
    std::vector<SeasonRow> rows;
    if (!query_seasons("WHERE season_number=?", {static_cast<long long>(seasonNumber)}, rows)) {
        return false;
    }
    if (rows.empty()) {
        return true;
    }
    seasonOut = rows.front();
    foundOut = true;
    return true;
}

bool InventoryRepository::list_seasons(int fromNumber, int toNumber,
                                       std::vector<SeasonRow>& seasonsOut)
{
    return query_seasons("WHERE season_number BETWEEN ? AND ? ORDER BY season_number ASC",
                         {static_cast<long long>(fromNumber), static_cast<long long>(toNumber)},
                         seasonsOut);
}

bool InventoryRepository::season_rewards_are_paid(int seasonNumber, bool& paidOut)
{
    int paidPlayers = 0;
    if (!season_rewards_paid_count(seasonNumber, paidPlayers)) {
        paidOut = false;
        return false;
    }
    paidOut = paidPlayers > 0;
    return true;
}

// How many players hold a paid grant for this season; 0 = nobody.
bool InventoryRepository::season_rewards_paid_count(int seasonNumber, int& paidPlayersOut)
{
    paidPlayersOut = 0;
    std::vector<DbRow> rows;
    // THE LEDGER, NOT THE RUN ROW. This used to ask season_reward_runs for a
    // finished_at, which is the wrong question: a run that could not read the
    // reward table, or found nobody to pay because the season had not been
    // played yet, still writes finished_at (with its error) -- and that froze
    // the window of a season nobody had been paid for. The freeze exists to
    // protect what players were GIVEN for a window; where nothing was given
    // there is nothing to protect, and an operator re-dating a season whose
    // run paid nobody is scheduling, not falsifying a receipt.
    //
    // A grant counts once anything of it has landed -- items, money, or the
    // row marked complete -- because "the cases arrived and the money did
    // not" is still a player who was paid for this window.
    if (!database_.query(
            "SELECT COUNT(*) FROM season_reward_grants WHERE season_number=?"
            " AND (items_granted=1 OR money_credited=1 OR status=1)",
            {static_cast<long long>(seasonNumber)}, rows)) {
        return false;
    }
    if (!rows.empty() && !rows.front().columns.empty()) {
        paidPlayersOut = to_int(rows.front().columns[0]);
    }
    return true;
}

// The highest stored season number; 0 when the table is empty.
bool InventoryRepository::newest_season_number(int& numberOut)
{
    numberOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT COALESCE(MAX(season_number), 0) FROM shop_seasons", {}, rows)) {
        return false;
    }
    if (!rows.empty() && !rows.front().columns.empty()) {
        numberOut = to_int(rows.front().columns[0]);
    }
    return true;
}

// Renames one season, or clears the name back to the derived one. ALLOWED ON A
// PAID SEASON, unlike moving its window.
bool InventoryRepository::set_season_name(int seasonNumber, const std::string& name,
                                          unsigned long long updatedBy, std::string& errorOut)
{
    errorOut.clear();
    if (seasonNumber <= 0) {
        errorOut = "That is not a season.";
        return false;
    }

    // Trimmed here rather than at the edge, so every caller gets the same rule
    // and a name of three spaces clears rather than being stored.
    std::string trimmed = name;
    const auto notSpace = [](unsigned char c) { return std::isspace(c) == 0; };
    trimmed.erase(trimmed.begin(),
                  std::find_if(trimmed.begin(), trimmed.end(), notSpace));
    trimmed.erase(std::find_if(trimmed.rbegin(), trimmed.rend(), notSpace).base(), trimmed.end());
    // The column is VARCHAR(64). Truncated rather than refused: a name is
    // cosmetic, and rejecting a save over its length is a worse experience
    // than storing what fits.
    if (trimmed.size() > 64) {
        trimmed.resize(64);
    }

    const long long now = static_cast<long long>(std::time(nullptr));

    // The row may never have been written -- naming a season nobody has
    // shopped in yet is exactly when this is used -- so it is materialised
    // from the calendar first. Deliberately NOT marked overridden: the window
    // this inserts IS the calendar's, and flagging it would freeze a derived
    // window against a later correction to the arithmetic.
    const SeasonWindow derived = season_window_for_number(seasonNumber);
    if (!database_.execute(
            "INSERT IGNORE INTO shop_seasons (season_number, starts_at, ends_at, created_at)"
            " VALUES (?,?,?,?)",
            {static_cast<long long>(seasonNumber), static_cast<long long>(derived.startsAt),
             static_cast<long long>(derived.endsAt), now})) {
        errorOut = database_.last_error();
        return false;
    }
    if (!database_.execute(
            "UPDATE shop_seasons SET display_name=?, updated_by=?, updated_at=?"
            " WHERE season_number=?",
            {trimmed, updatedBy, now, static_cast<long long>(seasonNumber)})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Adds a season to the END of the chain. ONLY AT THE END, and starting exactly
// where the last one finishes.
bool InventoryRepository::create_season(int days, const std::string& name,
                                        unsigned long long updatedBy, SeasonRow& createdOut,
                                        std::string& errorOut)
{
    errorOut.clear();
    if (days <= 0) {
        errorOut = "How long should the season run?";
        return false;
    }

    // Where the chain currently ends. Both halves matter: the newest STORED
    // number gives the new season its number, and that season's end gives it
    // its start -- which is what makes the pair contiguous by construction
    // rather than by a check afterwards.
    int newest = 0;
    if (!newest_season_number(newest)) {
        errorOut = database_.last_error();
        return false;
    }

    std::time_t startsAt = 0;
    if (newest <= 0) {
        // An empty table. There is no chain to extend, so the calendar's own
        // answer for right now is the only sensible anchor -- and the season
        // being created is the one AFTER it, not a rewrite of it.
        const SeasonWindow live = season_for(std::time(nullptr));
        newest = live.number;
        startsAt = live.endsAt;
    } else {
        SeasonRow last;
        bool found = false;
        if (!get_season(newest, last, found)) {
            errorOut = database_.last_error();
            return false;
        }
        if (!found) {
            errorOut = "The newest season could not be read.";
            return false;
        }
        startsAt = last.endsAt;
    }

    const int number = newest + 1;
    // The end, from the start the chain dictates and the length the operator
    // chose. validate_season_window still runs over the pair: `days` is only a
    // convenient way to express a window, not a way around the bounds.
    const std::time_t endsAt =
        startsAt + static_cast<std::time_t>(static_cast<long long>(days) * 86400LL);
    if (!validate_season_window(startsAt, endsAt, errorOut)) {
        return false;
    }

    // Refuse rather than overwrite. A row already at this number means the
    // table moved under this call, and quietly rewriting somebody else's
    // season is not what "create" was asked to do.
    SeasonRow existing;
    bool exists = false;
    if (!get_season(number, existing, exists)) {
        errorOut = database_.last_error();
        return false;
    }
    if (exists) {
        errorOut = "Season " + std::to_string(number) + " already exists. Refresh and try again.";
        return false;
    }

    const long long now = static_cast<long long>(std::time(nullptr));
    // overridden=1: this window is somebody's decision, and the calendar must
    // never re-assert its own arithmetic over it. Without the flag,
    // ensure_season would silently restore the derived window the next time
    // anybody opened the shop.
    if (!database_.execute(
            "INSERT INTO shop_seasons (season_number, starts_at, ends_at, created_at,"
            " overridden, updated_by, updated_at, display_name) VALUES (?,?,?,?,1,?,?,?)",
            {static_cast<long long>(number), static_cast<long long>(startsAt),
             static_cast<long long>(endsAt), now, updatedBy, now,
             cut_utf8_bytes(name, 64)})) {
        errorOut = database_.last_error();
        return false;
    }

    bool found = false;
    if (!get_season(number, createdOut, found) || !found) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Removes the newest season, when nothing has happened in it yet. DELETING A
// SEASON IS UNSCHEDULING ONE.
bool InventoryRepository::delete_season(int seasonNumber, std::string& errorOut)
{
    errorOut.clear();
    if (seasonNumber <= 0) {
        errorOut = "That is not a season.";
        return false;
    }

    SeasonRow season;
    bool found = false;
    if (!get_season(seasonNumber, season, found)) {
        errorOut = database_.last_error();
        return false;
    }
    if (!found) {
        // Nothing stored. Not an error worth failing over -- the caller asked
        // for it to be gone and it is -- but said plainly rather than reported
        // as a successful deletion of something that never existed.
        errorOut = "That season was never stored, so there is nothing to remove.";
        return false;
    }

    // Only the last one. Removing from the middle leaves the gap that
    // set_season_window exists to prevent, and every season after it would
    // have to be renumbered to close it -- which rewrites the key that every
    // season-scoped row in the database hangs off.
    int newest = 0;
    if (!newest_season_number(newest)) {
        errorOut = database_.last_error();
        return false;
    }
    if (seasonNumber != newest) {
        errorOut = "Only the last season can be removed. Season " + std::to_string(newest) +
                   " comes after this one, and deleting from the middle would leave a gap that "
                   "belongs to no season.";
        return false;
    }

    const std::time_t now = std::time(nullptr);
    if (season.startsAt <= now) {
        errorOut = "That season has already started. A season players have been in can be "
                   "renamed or re-dated, but not unscheduled.";
        return false;
    }

    bool paid = false;
    if (!season_rewards_are_paid(seasonNumber, paid)) {
        errorOut = database_.last_error();
        return false;
    }
    if (paid) {
        // Belt and braces: a paid season is necessarily a started one, so the
        // check above should already have caught it. Kept because the ledger
        // is the thing that must not be orphaned, and a clock that has been
        // wound backwards should not be all that stands between it and a
        // DELETE.
        errorOut = "That season's rewards have been paid; its row is what the ledger refers to.";
        return false;
    }

    // Anything hanging off the number. A shelf or a flash round means an
    // operator has already stocked it, and removing the season would leave
    // rows naming a season that does not exist.
    std::vector<DbRow> rows;
    if (!database_.query("SELECT 1 FROM shop_rotation WHERE season_number=? LIMIT 1",
                         {static_cast<long long>(seasonNumber)}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (!rows.empty()) {
        errorOut = "That season has a shop rotation saved against it. Clear the shelf first.";
        return false;
    }
    if (!database_.query("SELECT 1 FROM shop_flash_rounds WHERE season_number=? LIMIT 1",
                         {static_cast<long long>(seasonNumber)}, rows)) {
        // A host whose flash-round table predates season_number cannot answer
        // this. Treated as "no rounds" rather than as a failure: the column is
        // the only thing missing, and refusing every deletion on an older
        // schema would be a worse answer than the one this check protects.
        rows.clear();
    }
    if (!rows.empty()) {
        errorOut = "That season has flash rounds scheduled in it. Remove them first.";
        return false;
    }

    if (!database_.execute("DELETE FROM shop_seasons WHERE season_number=?",
                           {static_cast<long long>(seasonNumber)})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Moves one season's window, and its neighbours' edges to match. CONTIGUOUS OR
// NOTHING.
bool InventoryRepository::set_season_window(int seasonNumber, std::time_t startsAt,
                                            std::time_t endsAt, unsigned long long updatedBy,
                                            std::string& errorOut)
{
    errorOut.clear();
    if (seasonNumber <= 0) {
        errorOut = "That is not a season.";
        return false;
    }
    if (!validate_season_window(startsAt, endsAt, errorOut)) {
        return false;
    }

    // A season that has already paid out is FROZEN. The reward ledger records
    // what each player got for a window; moving that window afterwards changes
    // which matches counted, and the ledger stops describing a window that
    // exists. Editing the future is scheduling. Editing the past is falsifying
    // a receipt.
    //
    // The neighbours are checked too, because making this season contiguous
    // moves their edges -- so extending season 8 backwards would silently
    // re-cut season 7, which is the same falsification wearing a disguise.
    for (const int candidate : {seasonNumber - 1, seasonNumber, seasonNumber + 1}) {
        if (candidate <= 0) {
            continue;
        }
        int paidPlayers = 0;
        if (!season_rewards_paid_count(candidate, paidPlayers)) {
            errorOut = database_.last_error();
            return false;
        }
        if (paidPlayers <= 0) {
            continue;
        }
        // The count is in the sentence so an operator can tell a season the
        // community was paid for from one a test run paid to a single
        // account -- and knows exactly which ledger rows are holding it.
        const std::string paidText = std::to_string(paidPlayers) + " player" +
                                     (paidPlayers == 1 ? "" : "s");
        if (candidate == seasonNumber) {
            errorOut = "Season " + std::to_string(seasonNumber) +
                       " has already paid its rank rewards to " + paidText +
                       ", so its window is fixed.";
            return false;
        }
        // Only a refusal if this edit would actually move that neighbour.
        SeasonRow neighbour;
        bool found = false;
        if (!get_season(candidate, neighbour, found)) {
            errorOut = database_.last_error();
            return false;
        }
        const bool moves = candidate < seasonNumber ? (!found || neighbour.endsAt != startsAt)
                                                    : (!found || neighbour.startsAt != endsAt);
        if (moves) {
            errorOut = "That would move season " + std::to_string(candidate) +
                       ", which has already paid its rank rewards to " + paidText + ".";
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

    // The row itself. INSERT ... ON DUPLICATE KEY rather than an UPDATE,
    // because an admin may well be editing a season nobody has shopped in yet
    // and whose row has therefore never been written -- and the values being
    // inserted are the operator's, not the calendar's, so there is nothing to
    // derive here.
    if (!database_.execute(
            "INSERT INTO shop_seasons (season_number, starts_at, ends_at, created_at,"
            " overridden, updated_by, updated_at) VALUES (?,?,?,?,1,?,?)"
            " ON DUPLICATE KEY UPDATE starts_at=VALUES(starts_at), ends_at=VALUES(ends_at),"
            " overridden=1, updated_by=VALUES(updated_by), updated_at=VALUES(updated_at)",
            {static_cast<long long>(seasonNumber), static_cast<long long>(startsAt),
             static_cast<long long>(endsAt), now, updatedBy, now})) {
        return fail();
    }

    // The neighbours, made contiguous. Each is materialised from the calendar
    // if it has never been stored, THEN clamped to this season's edge -- doing
    // it in one statement would leave a season that had never been recorded
    // with a start and no end.
    const auto tieNeighbour = [&](int number, bool isPrevious) -> bool {
        if (number <= 0) {
            return true;
        }
        const SeasonWindow neighbourDerived = season_window_for_number(number);
        if (!database_.execute(
                "INSERT IGNORE INTO shop_seasons (season_number, starts_at, ends_at, created_at)"
                " VALUES (?,?,?,?)",
                {static_cast<long long>(number),
                 static_cast<long long>(neighbourDerived.startsAt),
                 static_cast<long long>(neighbourDerived.endsAt), now})) {
            return false;
        }
        // Marked overridden as well: its edge is now a consequence of somebody
        // else's decision, and letting the calendar re-assert it later would
        // silently reopen the gap this statement just closed.
        const char* sql = isPrevious
            ? "UPDATE shop_seasons SET ends_at=?, overridden=1, updated_by=?, updated_at=?"
              " WHERE season_number=?"
            : "UPDATE shop_seasons SET starts_at=?, overridden=1, updated_by=?, updated_at=?"
              " WHERE season_number=?";
        return database_.execute(sql, {static_cast<long long>(isPrevious ? startsAt : endsAt),
                                       updatedBy, now, static_cast<long long>(number)});
    };
    if (!tieNeighbour(seasonNumber - 1, /*isPrevious=*/true) ||
        !tieNeighbour(seasonNumber + 1, /*isPrevious=*/false)) {
        return fail();
    }

    // A neighbour clamped to this season's edge can end up inside out -- move
    // season 9 to start before season 8 did and season 8 now ends before it
    // begins. Refused rather than stored: the operator asked for something the
    // calendar cannot express, and telling them so is better than leaving two
    // broken rows behind.
    std::vector<SeasonRow> touched;
    if (!query_seasons("WHERE season_number BETWEEN ? AND ?",
                       {static_cast<long long>(seasonNumber - 1),
                        static_cast<long long>(seasonNumber + 1)},
                       touched)) {
        return fail();
    }
    for (const SeasonRow& row : touched) {
        std::string windowError;
        if (!validate_season_window(row.startsAt, row.endsAt, windowError)) {
            errorOut = "That would leave season " + std::to_string(row.seasonNumber) + " invalid: " +
                       windowError;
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
