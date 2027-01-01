// ---------------------------------------------------------------------------
// End of season rewards: the ladder, the runs and what was paid.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

namespace cs {

// ---------------------------------------------------------------------------
// Season rewards
//
// Only SQL lives here. Which players are paid, what they are paid and in what
// order is season_rewards.cpp's business, behind SeasonRewardStore -- so the
// awkward half of this feature (idempotency, crash recovery, a competing
// launcher) is testable without a database at all.
// ---------------------------------------------------------------------------

// The current policy. Seeded rows are returned like any other; there is no
// "unset" state, because a fresh database is seeded by ensure_schema.
bool InventoryRepository::get_season_reward_tiers(std::vector<SeasonRewardTier>& tiersOut)
{
    tiersOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT tier, expensive_cases, medium_cases, cheap_cases, money_cents,"
            " updated_by, updated_at FROM season_reward_tiers",
            {}, rows)) {
        return false;
    }
    // Returned in the LADDER's order, not the table's. MariaDB would sort
    // these alphabetically -- A1, A2, ... Star -- and every surface that shows
    // them wants Star at the top, so the order is imposed here once rather
    // than re-sorted in the panel and again on the Rewards tab.
    std::vector<SeasonRewardTier> parsed;
    parsed.reserve(rows.size());
    for (const auto& row : rows) {
        SeasonRewardTier tier;
        tier.tier = row.columns[0].value_or("");
        tier.expensive = to_int(row.columns[1]);
        tier.medium = to_int(row.columns[2]);
        tier.cheap = to_int(row.columns[3]);
        tier.moneyCents = to_ll(row.columns[4]);
        tier.updatedBy = to_ull(row.columns[5]);
        tier.updatedAt = static_cast<std::time_t>(to_ll(row.columns[6]));
        parsed.push_back(std::move(tier));
    }
    for (const std::string& name : season_reward_tier_names()) {
        for (const SeasonRewardTier& tier : parsed) {
            if (tier.tier == name) {
                tiersOut.push_back(tier);
                break;
            }
        }
    }
    // A row for a tier this build does not know about is dropped rather than
    // shown: the ladder is the launcher's, and a stray row cannot add a rank.
    return true;
}

bool InventoryRepository::set_season_reward_tier(const SeasonRewardTier& tier,
                                                 unsigned long long updatedBy,
                                                 std::string& errorOut)
{
    errorOut.clear();
    // Validated again here even though the bridge already did it. The bridge
    // is one caller; this is the boundary the database is behind.
    if (!validate_reward_tier(tier, errorOut)) {
        return false;
    }
    // ON DUPLICATE KEY rather than UPDATE, so a database whose seed row is
    // missing for some reason gains it rather than silently accepting a write
    // that changed nothing.
    if (!database_.execute(
            "INSERT INTO season_reward_tiers"
            " (tier, expensive_cases, medium_cases, cheap_cases, money_cents, updated_by, updated_at)"
            " VALUES (?,?,?,?,?,?,?)"
            " ON DUPLICATE KEY UPDATE expensive_cases=VALUES(expensive_cases),"
            " medium_cases=VALUES(medium_cases), cheap_cases=VALUES(cheap_cases),"
            " money_cents=VALUES(money_cents), updated_by=VALUES(updated_by),"
            " updated_at=VALUES(updated_at)",
            {tier.tier, static_cast<long long>(tier.expensive), static_cast<long long>(tier.medium),
             static_cast<long long>(tier.cheap), tier.moneyCents, updatedBy,
             static_cast<long long>(std::time(nullptr))})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// What each rank gets at the end of a season.
bool InventoryRepository::get_season_reward_bands(std::vector<SeasonRewardBand>& bandsOut)
{
    bandsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT band, sort_order, min_cents, max_cents, updated_by, updated_at"
            " FROM season_reward_bands ORDER BY sort_order, min_cents",
            {}, rows)) {
        return false;
    }
    bandsOut.reserve(rows.size());
    for (const auto& row : rows) {
        SeasonRewardBand band;
        band.band = row.columns[0].value_or("");
        band.sortOrder = to_int(row.columns[1]);
        band.minCents = to_ll(row.columns[2]);
        band.maxCents = to_ll(row.columns[3]);
        band.updatedBy = to_ull(row.columns[4]);
        band.updatedAt = static_cast<std::time_t>(to_ll(row.columns[5]));
        bandsOut.push_back(std::move(band));
    }
    return true;
}

// Replaces the whole band set in one transaction. All or nothing: a half-written
// set is a price range that belongs to nothing.
bool InventoryRepository::set_season_reward_bands(const std::vector<SeasonRewardBand>& bands,
                                                  unsigned long long updatedBy,
                                                  std::string& errorOut)
{
    errorOut.clear();
    if (!validate_reward_bands(bands, errorOut)) {
        return false;
    }
    // All or nothing. A half-written band set is a price range that belongs to
    // no band, and the only symptom would be cases that stop appearing in
    // rewards -- which nobody would trace back to here.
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
    if (!database_.execute("DELETE FROM season_reward_bands")) {
        return fail();
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    for (const SeasonRewardBand& band : bands) {
        if (!database_.execute(
                "INSERT INTO season_reward_bands"
                " (band, sort_order, min_cents, max_cents, updated_by, updated_at)"
                " VALUES (?,?,?,?,?,?)",
                {band.band, static_cast<long long>(band.sortOrder), band.minCents, band.maxCents,
                 updatedBy, now})) {
            return fail();
        }
    }
    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Everybody with at least one scored map inside [startsAt, endsAt). elo_history
// is the only season-answerable record of play in this database -- match_id +
// timestamp per scored map -- so it, and not players.last_seen_at, is what
// "played this season" means.
bool InventoryRepository::get_season_participants(std::time_t startsAt, std::time_t endsAt,
                                                  std::vector<SeasonParticipant>& playersOut)
{
    playersOut.clear();
    if (endsAt <= startsAt) {
        return true;
    }
    // elo_history is the only record in this database that can answer "did
    // this account play during that window" -- one row per scored map, with
    // the timestamp the plugin reported. players.last_seen_at cannot: it moves
    // on a version poll, so it says who had a launcher open, not who played.
    //
    // The ban check is a LEFT JOIN with the same predicate get_active_ban uses
    // (not lifted, and either permanent or not yet expired) rather than a
    // second query per player, because a season has four hundred of them.
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT h.steam_id,"
            " COALESCE(e.skill_rating, 0),"
            " COALESCE(e.placement_matches_played, 0),"
            " EXISTS (SELECT 1 FROM player_bans b WHERE b.steam_id = h.steam_id"
            "         AND b.lifted_at = 0 AND (b.expires_at = 0 OR b.expires_at > ?)),"
            " COUNT(e.steam_id),"
            // The Wingman rating, for the Wingman season reset only; the
            // rewards are tiered on the competitive rating above.
            " COALESCE(w.skill_rating, 0),"
            " COUNT(w.steam_id),"
            // Games for the 25-game rule, counted the way the missions count
            // a match: every map result the player stayed to the end of
            // (disconnected = 0). Leavers do not count.
            " COALESCE(SUM(h.disconnected = 0), 0)"
            " FROM elo_history h"
            " LEFT JOIN player_elo e ON e.steam_id = h.steam_id"
            " LEFT JOIN player_elo_wingman w ON w.steam_id = h.steam_id"
            " WHERE h.timestamp >= ? AND h.timestamp < ?"
            " GROUP BY h.steam_id"
            " ORDER BY h.steam_id",
            {static_cast<long long>(std::time(nullptr)), static_cast<long long>(startsAt),
             static_cast<long long>(endsAt)},
            rows)) {
        return false;
    }
    playersOut.reserve(rows.size());
    for (const auto& row : rows) {
        SeasonParticipant player;
        player.steamId = to_ull(row.columns[0]);
        player.rating = to_int(row.columns[1]);
        player.placementMatches = to_int(row.columns[2]);
        player.banned = to_int(row.columns[3]) != 0;
        player.wingmanRating = to_ll(row.columns[6]) > 0 ? to_int(row.columns[5]) : 0;
        player.seasonGames = to_int(row.columns[7]);
        // No player_elo row at all: the join produced zeros, and a rating of
        // zero is not a rank, it is an absence. Reported as zero placements so
        // the caller skips them with a reason rather than paying them at E3.
        if (to_ll(row.columns[4]) == 0) {
            player.placementMatches = 0;
            player.rating = 0;
        }
        playersOut.push_back(player);
    }
    return true;
}

// How many matches one player has played in [startsAt, endsAt) -- the number the
// payout compares with kSeasonRewardMinGames, for the Rewards tab's "12 of 25
// games" line.
bool InventoryRepository::count_season_games(unsigned long long steamId, std::time_t startsAt,
                                             std::time_t endsAt, int& gamesOut)
{
    gamesOut = 0;
    if (steamId == 0 || endsAt <= startsAt) {
        return true;
    }
    // The same count get_season_participants makes for the payout, for one
    // player, so the Rewards tab shows exactly the number the payout will use:
    // map results inside the window that the player stayed to the end of.
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT COUNT(*)"
            " FROM elo_history"
            " WHERE steam_id = ? AND disconnected = 0 AND timestamp >= ? AND timestamp < ?",
            {steamId, static_cast<long long>(startsAt), static_cast<long long>(endsAt)}, rows)) {
        return false;
    }
    if (!rows.empty() && !rows.front().columns.empty()) {
        gamesOut = to_int(rows.front().columns[0]);
    }
    return true;
}

// The run row, and the claim. `ownedOut` is the whole answer: true means this
// caller now owns the run and must do the work.
bool InventoryRepository::claim_season_reward_run(int seasonNumber, unsigned long long actor,
                                                  std::time_t now, std::time_t staleAfter,
                                                  SeasonRewardRun& runOut, bool& ownedOut,
                                                  std::string& errorOut)
{
    runOut = SeasonRewardRun{};
    runOut.seasonNumber = seasonNumber;
    ownedOut = false;
    errorOut.clear();
    if (seasonNumber <= 0) {
        errorOut = "That is not a season.";
        return false;
    }

    // THE CLAIM. INSERT IGNORE affecting one row means this caller created the
    // run and owns it; affecting zero means somebody got here first, and the
    // read below says whether they finished.
    if (!database_.execute(
            "INSERT IGNORE INTO season_reward_runs (season_number, started_at, run_by)"
            " VALUES (?,?,?)",
            {static_cast<long long>(seasonNumber), static_cast<long long>(now), actor})) {
        errorOut = database_.last_error();
        return false;
    }
    const bool inserted = database_.affected_rows() > 0;

    const auto readRun = [this, seasonNumber, &runOut, &errorOut]() -> bool {
        std::vector<DbRow> rows;
        if (!database_.query(
                "SELECT season_number, started_at, finished_at, player_count, granted_count,"
                " failed_count, skipped_count, run_by, error FROM season_reward_runs"
                " WHERE season_number=?",
                {static_cast<long long>(seasonNumber)}, rows)) {
            errorOut = database_.last_error();
            return false;
        }
        if (rows.empty()) {
            errorOut = "The reward run row vanished.";
            return false;
        }
        const auto& row = rows.front();
        runOut.seasonNumber = to_int(row.columns[0]);
        runOut.startedAt = static_cast<std::time_t>(to_ll(row.columns[1]));
        runOut.finishedAt = static_cast<std::time_t>(to_ll(row.columns[2]));
        runOut.playerCount = to_int(row.columns[3]);
        runOut.grantedCount = to_int(row.columns[4]);
        runOut.failedCount = to_int(row.columns[5]);
        runOut.skippedCount = to_int(row.columns[6]);
        runOut.runBy = to_ull(row.columns[7]);
        runOut.error = row.columns[8].value_or("");
        return true;
    };

    if (!readRun()) {
        return false;
    }
    if (inserted) {
        ownedOut = true;
        return true;
    }
    if (runOut.finishedAt != 0) {
        return true;  // already paid; ownedOut stays false
    }

    // A started-but-unfinished run that has been quiet for longer than
    // staleAfter is a CRASHED run, not a live one. Taking it over is safe only
    // because season_reward_grants makes repeating the work free -- which is
    // the whole reason that table's primary key is shaped the way it is.
    //
    // The take-over is itself a race, and the UPDATE is what resolves it: two
    // launchers both deciding the run is stale issue the same statement, and
    // the predicate on started_at means exactly one of them changes a row.
    const long long cutoff = static_cast<long long>(now) - static_cast<long long>(staleAfter);
    if (static_cast<long long>(runOut.startedAt) > cutoff) {
        return true;  // somebody is working on it right now
    }
    if (!database_.execute(
            "UPDATE season_reward_runs SET started_at=?, run_by=?, error=''"
            " WHERE season_number=? AND finished_at=0 AND started_at<=?",
            {static_cast<long long>(now), actor, static_cast<long long>(seasonNumber), cutoff})) {
        errorOut = database_.last_error();
        return false;
    }
    if (database_.affected_rows() == 0) {
        // Lost the take-over, or -- harmlessly -- `now` happened to equal the
        // stored started_at to the second, so MariaDB counted no change. Both
        // resolve the same way: leave it alone. The next observation of the
        // season boundary tries again.
        return true;
    }
    runOut.startedAt = now;
    runOut.runBy = actor;
    ownedOut = true;
    return true;
}

bool InventoryRepository::finish_season_reward_run(const SeasonRewardRun& run,
                                                   std::string& errorOut)
{
    errorOut.clear();
    if (!database_.execute(
            "UPDATE season_reward_runs SET finished_at=?, player_count=?, granted_count=?,"
            " failed_count=?, skipped_count=?, run_by=?, error=? WHERE season_number=?",
            {static_cast<long long>(run.finishedAt), static_cast<long long>(run.playerCount),
             static_cast<long long>(run.grantedCount), static_cast<long long>(run.failedCount),
             static_cast<long long>(run.skippedCount), run.runBy,
             cut_utf8_bytes(run.error, 255),
             static_cast<long long>(run.seasonNumber)})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Everyone with a competitive or Wingman rating above zero, for the season reset
// (4 Dec 2026: the reset covers everyone with a rank).
bool InventoryRepository::list_rated_players(std::vector<SeasonRatingReset>& playersOut)
{
    playersOut.clear();
    for (const bool wingman : {false, true}) {
        std::vector<DbRow> rows;
        if (!database_.query(std::string("SELECT steam_id, skill_rating FROM ") +
                                 (wingman ? "player_elo_wingman" : "player_elo") +
                                 " WHERE skill_rating > 0",
                             {}, rows)) {
            return false;
        }
        playersOut.reserve(playersOut.size() + rows.size());
        for (const auto& row : rows) {
            SeasonRatingReset entry;
            entry.steamId = to_ull(row.columns[0]);
            entry.rating = to_int(row.columns[1]);
            entry.wingman = wingman;
            playersOut.push_back(entry);
        }
    }
    return true;
}

// The season reset: each player's rounded rating written and their placements
// cleared, in ONE transaction.
bool InventoryRepository::reset_season_ratings(const std::vector<SeasonRatingReset>& resets,
                                               std::string& errorOut)
{
    errorOut.clear();
    if (resets.empty()) {
        return true;
    }
    // ONE transaction, all or nothing. A season half-reset leaves a ladder
    // where some players kept their old rating and some did not; a rolled-back
    // failure leaves the old ratings intact and a retry re-rounds the same
    // close ratings to the same result.
    if (!database_.begin_transaction()) {
        errorOut = database_.last_error();
        return false;
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    for (const SeasonRatingReset& reset : resets) {
        // The Wingman rating resets by the same rule, in its own table.
        const bool ok = reset.wingman
            ? database_.execute(
                  "UPDATE player_elo_wingman SET skill_rating=?, placement_matches_played=0,"
                  " last_updated=? WHERE steam_id=?",
                  {static_cast<long long>(reset.rating), now, reset.steamId})
            : database_.execute(
                  "UPDATE player_elo SET skill_rating=?, placement_matches_played=0,"
                  " last_updated=? WHERE steam_id=?",
                  {static_cast<long long>(reset.rating), now, reset.steamId});
        if (!ok) {
            errorOut = database_.last_error();
            database_.rollback();
            return false;
        }
    }
    if (!database_.commit()) {
        errorOut = database_.last_error();
        database_.rollback();
        return false;
    }
    return true;
}

// Whether a season already has a run row, and whether that run finished. Read by
// the automatic rollover check so it only starts a run for a season that has not
// been paid yet.
bool InventoryRepository::get_season_reward_run_state(int seasonNumber, bool& existsOut,
                                                      bool& finishedOut)
{
    existsOut = false;
    finishedOut = false;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT finished_at FROM season_reward_runs WHERE season_number = ?",
                         {static_cast<long long>(seasonNumber)}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        existsOut = true;
        finishedOut = to_ll(rows.front().columns[0]) != 0;
    }
    return true;
}

// The seasons that were paid.
bool InventoryRepository::list_season_reward_runs(int limit, std::vector<SeasonRewardRun>& runsOut)
{
    runsOut.clear();
    const long long capped = std::clamp<long long>(limit, 1, 60);
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT season_number, started_at, finished_at, player_count, granted_count,"
            " failed_count, skipped_count, run_by, error FROM season_reward_runs"
            " ORDER BY season_number DESC LIMIT " + std::to_string(capped),
            {}, rows)) {
        return false;
    }
    runsOut.reserve(rows.size());
    for (const auto& row : rows) {
        SeasonRewardRun run;
        run.seasonNumber = to_int(row.columns[0]);
        run.startedAt = static_cast<std::time_t>(to_ll(row.columns[1]));
        run.finishedAt = static_cast<std::time_t>(to_ll(row.columns[2]));
        run.playerCount = to_int(row.columns[3]);
        run.grantedCount = to_int(row.columns[4]);
        run.failedCount = to_int(row.columns[5]);
        run.skippedCount = to_int(row.columns[6]);
        run.runBy = to_ull(row.columns[7]);
        run.error = row.columns[8].value_or("");
        runsOut.push_back(std::move(run));
    }
    return true;
}

// The ledger. claim_season_reward_grant INSERT IGNOREs and, when the insert
// loses, REPLACES rowInOut with the stored row -- including its recorded roll,
// which a retry must re-grant rather than re-roll.
bool InventoryRepository::claim_season_reward_grant(SeasonRewardGrant& rowInOut,
                                                    bool& insertedOut, std::string& errorOut)
{
    insertedOut = false;
    errorOut.clear();
    if (rowInOut.seasonNumber <= 0 || rowInOut.steamId == 0) {
        errorOut = "A reward row needs a season and a player.";
        return false;
    }
    // The target must exist as a player row before anything is hung off it --
    // an account that has played but never completed a launcher login is a
    // real case, and the foreign keys on item_instances would refuse the grant
    // that follows this.
    int ignoredVersion = 0;
    if (!upsert_player(rowInOut.steamId, std::string(), ignoredVersion)) {
        errorOut = database_.last_error();
        return false;
    }

    if (!database_.execute(
            "INSERT IGNORE INTO season_reward_grants"
            " (season_number, steam_id, tier, rating_at_close, money_cents, cases_json, status,"
            "  items_granted, money_credited, error, created_at, completed_at)"
            " VALUES (?,?,?,?,?,?,?,?,?,?,?,?)",
            {static_cast<long long>(rowInOut.seasonNumber), rowInOut.steamId, rowInOut.tier,
             static_cast<long long>(rowInOut.ratingAtClose), rowInOut.moneyCents,
             rowInOut.casesJson, static_cast<long long>(static_cast<int>(rowInOut.status)),
             static_cast<long long>(rowInOut.itemsGranted ? 1 : 0),
             static_cast<long long>(rowInOut.moneyCredited ? 1 : 0),
             cut_utf8_bytes(rowInOut.error, 255),
             static_cast<long long>(rowInOut.createdAt),
             static_cast<long long>(rowInOut.completedAt)})) {
        errorOut = database_.last_error();
        return false;
    }
    if (database_.affected_rows() > 0) {
        insertedOut = true;
        return true;
    }

    // Lost the insert. The stored row REPLACES the caller's, roll and all --
    // that is the point of reading it back rather than merely noticing the
    // collision. A retry pays the bundle already recorded against this player,
    // not the one it just rolled.
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT tier, rating_at_close, money_cents, cases_json, status, items_granted,"
            " money_credited, error, created_at, completed_at FROM season_reward_grants"
            " WHERE season_number=? AND steam_id=?",
            {static_cast<long long>(rowInOut.seasonNumber), rowInOut.steamId}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (rows.empty()) {
        errorOut = "The reward row could not be read back.";
        return false;
    }
    const auto& row = rows.front();
    rowInOut.tier = row.columns[0].value_or("");
    rowInOut.ratingAtClose = to_int(row.columns[1]);
    rowInOut.moneyCents = to_ll(row.columns[2]);
    rowInOut.casesJson = row.columns[3].value_or("");
    rowInOut.status = static_cast<SeasonRewardStatus>(to_int(row.columns[4]));
    rowInOut.itemsGranted = to_int(row.columns[5]) != 0;
    rowInOut.moneyCredited = to_int(row.columns[6]) != 0;
    rowInOut.error = row.columns[7].value_or("");
    rowInOut.createdAt = static_cast<std::time_t>(to_ll(row.columns[8]));
    rowInOut.completedAt = static_cast<std::time_t>(to_ll(row.columns[9]));
    return true;
}

bool InventoryRepository::update_season_reward_grant(const SeasonRewardGrant& row,
                                                     std::string& errorOut)
{
    errorOut.clear();
    // cases_json is NOT written here, deliberately. The roll is decided once,
    // when the row is created, and an update path that could rewrite it is an
    // update path that could quietly re-roll a bundle a player has already
    // been told about.
    if (!database_.execute(
            "UPDATE season_reward_grants SET tier=?, rating_at_close=?, money_cents=?, status=?,"
            " items_granted=?, money_credited=?, error=?, completed_at=?"
            " WHERE season_number=? AND steam_id=?",
            {row.tier, static_cast<long long>(row.ratingAtClose), row.moneyCents,
             static_cast<long long>(static_cast<int>(row.status)),
             static_cast<long long>(row.itemsGranted ? 1 : 0),
             static_cast<long long>(row.moneyCredited ? 1 : 0),
             cut_utf8_bytes(row.error, 255),
             static_cast<long long>(row.completedAt),
             static_cast<long long>(row.seasonNumber), row.steamId})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Who got what in one season.
bool InventoryRepository::list_season_reward_grants(int seasonNumber,
                                                    std::vector<SeasonRewardGrant>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT steam_id, tier, rating_at_close, money_cents, cases_json, status,"
            " items_granted, money_credited, error, created_at, completed_at"
            " FROM season_reward_grants WHERE season_number=? ORDER BY steam_id",
            {static_cast<long long>(seasonNumber)}, rows)) {
        return false;
    }
    rowsOut.reserve(rows.size());
    for (const auto& row : rows) {
        SeasonRewardGrant grant;
        grant.seasonNumber = seasonNumber;
        grant.steamId = to_ull(row.columns[0]);
        grant.tier = row.columns[1].value_or("");
        grant.ratingAtClose = to_int(row.columns[2]);
        grant.moneyCents = to_ll(row.columns[3]);
        grant.casesJson = row.columns[4].value_or("");
        grant.status = static_cast<SeasonRewardStatus>(to_int(row.columns[5]));
        grant.itemsGranted = to_int(row.columns[6]) != 0;
        grant.moneyCredited = to_int(row.columns[7]) != 0;
        grant.error = row.columns[8].value_or("");
        grant.createdAt = static_cast<std::time_t>(to_ll(row.columns[9]));
        grant.completedAt = static_cast<std::time_t>(to_ll(row.columns[10]));
        rowsOut.push_back(std::move(grant));
    }
    return true;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool InventoryRepository::get_latest_stored_season(int& seasonNumberOut)
{
    seasonNumberOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT COALESCE(MAX(season_number), 0) FROM shop_seasons", {}, rows) ||
        rows.empty()) {
        return false;
    }
    seasonNumberOut = to_int(rows.front().columns[0]);
    return true;
}

}  // namespace cs
