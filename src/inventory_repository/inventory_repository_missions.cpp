// ---------------------------------------------------------------------------
// Missions: progress, claims and what each pays.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

namespace cs {

// Maps played and won, from elo_history, for one player. WHERE disconnected = 0
// on both counts: a player who left before the map ended has neither played it
// nor won it as far as the board is concerned.
bool InventoryRepository::mission_progress(unsigned long long steamId64, MissionProgress& progressOut)
{
    progressOut = MissionProgress{};
    if (steamId64 == 0) {
        return false;
    }
    // 25 Oct 2026: the thirty season missions count this season's matches
    // only, so the board starts again at every new season.
    mission_season_window(*this, static_cast<long long>(std::time(nullptr)), progressOut.seasonNumber,
                          progressOut.seasonStartsAt, progressOut.seasonEndsAt);
    std::vector<DbRow> rows;
    // Both figures in one pass over the player's index. disconnected = 0 on
    // both: a map somebody left counts for nothing here, so joining and
    // leaving cannot walk the PLAY track. A tie is played and not won, which
    // is also what the leaderboard says about it.
    if (!database_.query(
            "SELECT COUNT(*), COALESCE(SUM(rounds_won > rounds_lost), 0)"
            " FROM elo_history WHERE steam_id=? AND disconnected=0 AND timestamp >= ? AND timestamp < ?",
            {steamId64, progressOut.seasonStartsAt, progressOut.seasonEndsAt}, rows)) {
        return false;
    }
    if (!rows.empty() && rows.front().columns.size() >= 2) {
        progressOut.played = to_int(rows.front().columns[0]);
        progressOut.won = to_int(rows.front().columns[1]);
    }

    // The current UK day and week, for the repeating missions. The same
    // disconnected = 0 rule; a week's "different maps" counts maps WON on.
    const long long now = static_cast<long long>(std::time(nullptr));
    const long long dayStart = mission_period_start(MissionPeriod::Daily, now);
    const long long weekStart = mission_period_start(MissionPeriod::Weekly, now);
    rows.clear();
    if (!database_.query(
            "SELECT COALESCE(SUM(timestamp >= ?), 0), COALESCE(SUM(timestamp >= ? AND rounds_won > rounds_lost), 0),"
            " COUNT(*), COALESCE(SUM(rounds_won > rounds_lost), 0),"
            " COUNT(DISTINCT CASE WHEN rounds_won > rounds_lost AND map_name <> '' THEN map_name END)"
            " FROM elo_history WHERE steam_id=? AND disconnected=0 AND timestamp >= ?",
            {dayStart, dayStart, steamId64, weekStart}, rows)) {
        return false;
    }
    if (!rows.empty() && rows.front().columns.size() >= 5) {
        progressOut.dayPlayed = to_int(rows.front().columns[0]);
        progressOut.dayWon = to_int(rows.front().columns[1]);
        progressOut.weekPlayed = to_int(rows.front().columns[2]);
        progressOut.weekWon = to_int(rows.front().columns[3]);
        progressOut.weekWinMaps = to_int(rows.front().columns[4]);
    }
    return true;
}

// Mission ids this player has already been paid for -- the ledger's ref_keys.
bool InventoryRepository::mission_claimed_ids(unsigned long long steamId64, std::vector<int>& idsOut)
{
    idsOut.clear();
    if (steamId64 == 0) {
        return false;
    }
    // A repeating mission's claim only counts for the day or week it was
    // made in: yesterday's First Win Of The Day is not today's. A season
    // mission's claim only counts in its season (25 Oct 2026).
    const long long now = static_cast<long long>(std::time(nullptr));
    int seasonNumber = 0;
    long long seasonStartsAt = 0;
    long long seasonEndsAt = 0;
    mission_season_window(*this, now, seasonNumber, seasonStartsAt, seasonEndsAt);
    // The ledger IS the claims table. 19 Dec 2026: asked for by the exact keys
    // a claim can have now, each found straight away by uq_wallet_ledger_ref.
    // By player and reason it read every money record the player had, 30,000
    // for a busy one, holding the host's lock for 20 ms or more each time.
    std::vector<DbValue> values{steamId64, std::string(mission_claim_reason())};
    std::string marks;
    for (std::string& key : mission_claim_keys_now(steamId64, now, seasonNumber)) {
        marks += marks.empty() ? "?" : ",?";
        values.emplace_back(std::move(key));
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT ref_key, created_at FROM wallet_ledger WHERE steam_id=? AND reason=?"
                         " AND ref_key IN (" + marks + ")",
                         values, rows)) {
        return false;
    }
    for (const auto& row : rows) {
        const long long createdAt = row.columns.size() >= 2 ? to_ll(row.columns[1]) : 0;
        const int id = mission_claim_counts_now(row.columns[0].value_or(""), now, seasonNumber, createdAt,
                                                seasonStartsAt);
        if (id > 0) {
            idsOut.push_back(id);
        }
    }
    return true;
}

// Every admin-set reward. Absent ids pay the catalog default.
bool InventoryRepository::get_mission_rewards(std::vector<MissionRewardRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    // reward_stars is NULL for "the catalog's" (6 Nov 2026). A host whose
    // migration has not run yet (MySQL without the column) reads the money
    // alone, as before, rather than failing the whole board.
    bool withStars = true;
    if (!database_.query("SELECT mission_id, reward_cents, updated_by, updated_at, reward_stars"
                         " FROM mission_rewards ORDER BY mission_id",
                         {}, rows)) {
        withStars = false;
        rows.clear();
        if (!database_.query("SELECT mission_id, reward_cents, updated_by, updated_at"
                             " FROM mission_rewards ORDER BY mission_id",
                             {}, rows)) {
            return false;
        }
    }
    rowsOut.reserve(rows.size());
    for (const auto& row : rows) {
        MissionRewardRow entry;
        entry.missionId = to_int(row.columns[0]);
        entry.rewardCents = to_ll(row.columns[1]);
        entry.updatedBy = to_ull(row.columns[2]);
        entry.updatedAt = static_cast<std::time_t>(to_ll(row.columns[3]));
        entry.rewardStars = withStars && row.columns.size() > 4 && row.columns[4] ? to_int(row.columns[4]) : -1;
        rowsOut.push_back(entry);
    }
    return true;
}

// Sets what one mission pays. Bounds-checked by validate_mission_reward; refused
// for an id the catalog does not have.
bool InventoryRepository::set_mission_reward(int missionId, long long rewardCents,
                                             unsigned long long updatedBy, std::string& errorOut)
{
    errorOut.clear();
    if (find_mission(missionId) == nullptr) {
        errorOut = "That mission does not exist.";
        return false;
    }
    if (!validate_mission_reward(rewardCents, errorOut)) {
        return false;
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    if (!database_.execute(
            "INSERT INTO mission_rewards (mission_id, reward_cents, updated_by, updated_at)"
            " VALUES (?,?,?,?)"
            " ON DUPLICATE KEY UPDATE reward_cents=VALUES(reward_cents),"
            " updated_by=VALUES(updated_by), updated_at=VALUES(updated_at)",
            {static_cast<long long>(missionId), rewardCents, updatedBy, now})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Removes the money override, putting the mission back on the catalog figure. A
// Stars override on the same row stays (6 Nov 2026): the row is only deleted
// once neither is set.
bool InventoryRepository::clear_mission_reward(int missionId, std::string& errorOut)
{
    errorOut.clear();
    if (find_mission(missionId) == nullptr) {
        errorOut = "That mission does not exist.";
        return false;
    }
    // The money back to the catalog's (0); the row goes only when no Stars
    // override is left on it either (6 Nov 2026). A host without the
    // reward_stars column yet answers the second statement with an error, and
    // the plain DELETE that always ran here does the job instead.
    if (!database_.execute("UPDATE mission_rewards SET reward_cents=0 WHERE mission_id=?",
                           {static_cast<long long>(missionId)})) {
        errorOut = database_.last_error();
        return false;
    }
    if (!database_.execute("DELETE FROM mission_rewards WHERE mission_id=? AND reward_stars IS NULL",
                           {static_cast<long long>(missionId)}) &&
        !database_.execute("DELETE FROM mission_rewards WHERE mission_id=?",
                           {static_cast<long long>(missionId)})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// 6 Nov 2026: sets what one mission pays in Season Pass Stars
// (mission_rewards.reward_stars). `stars` 0..kMaxMissionStars is stored -- 0
// meaning "no Stars", which is a setting, not the default -- and a negative
// `stars` clears it back to NULL, the catalog's figure.
bool InventoryRepository::set_mission_reward_stars(int missionId, int stars, unsigned long long updatedBy,
                                                   std::string& errorOut)
{
    errorOut.clear();
    if (find_mission(missionId) == nullptr) {
        errorOut = "That mission does not exist.";
        return false;
    }
    if (stars >= 0 && !validate_mission_stars(stars, errorOut)) {
        return false;
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    if (stars < 0) {
        // Back to the catalog's Stars; the row goes when no money override
        // is left on it either.
        if (!database_.execute("UPDATE mission_rewards SET reward_stars=NULL, updated_by=?, updated_at=?"
                               " WHERE mission_id=?",
                               {updatedBy, now, static_cast<long long>(missionId)}) ||
            !database_.execute("DELETE FROM mission_rewards WHERE mission_id=? AND reward_cents<=0"
                               " AND reward_stars IS NULL",
                               {static_cast<long long>(missionId)})) {
            errorOut = database_.last_error();
            return false;
        }
        return true;
    }
    // reward_cents 0 on a new row: "the catalog's money" (effective_mission_reward
    // ignores <= 0), so setting Stars never pins the money by accident.
    if (!database_.execute(
            "INSERT INTO mission_rewards (mission_id, reward_cents, reward_stars, updated_by, updated_at)"
            " VALUES (?,?,?,?,?)"
            " ON DUPLICATE KEY UPDATE reward_stars=VALUES(reward_stars),"
            " updated_by=VALUES(updated_by), updated_at=VALUES(updated_at)",
            {static_cast<long long>(missionId), 0LL, static_cast<long long>(stars), updatedBy, now})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

bool InventoryRepository::claim_mission(unsigned long long steamId64, int missionId,
                                        long long& awardedCentsOut, long long& balanceAfterOut,
                                        bool& alreadyClaimedOut, std::string& errorOut,
                                        long long* awardedStarsOut)
{
    if (awardedStarsOut != nullptr) {
        *awardedStarsOut = 0;
    }
    awardedCentsOut = 0;
    balanceAfterOut = -1;
    alreadyClaimedOut = false;
    errorOut.clear();
    if (steamId64 == 0) {
        errorOut = "You are not signed in.";
        return false;
    }
    const MissionDef* mission = find_mission(missionId);
    if (mission == nullptr) {
        errorOut = "That mission does not exist.";
        return false;
    }

    // The host's own count, never the client's. A launcher can ask; it cannot
    // tell this function how many matches it has played.
    MissionProgress progress;
    if (!mission_progress(steamId64, progress)) {
        errorOut = "Match history could not be read: " + database_.last_error();
        return false;
    }
    if (!mission_is_complete(*mission, progress)) {
        errorOut = "That mission is not finished yet.";
        return false;
    }

    std::vector<MissionRewardRow> overrides;
    if (!get_mission_rewards(overrides)) {
        errorOut = "Mission rewards could not be read: " + database_.last_error();
        return false;
    }
    const long long reward = effective_mission_reward(*mission, overrides);
    const long long claimedAt = static_cast<long long>(std::time(nullptr));
    // 20 Dec 2026: from the season host_settings.new_pass_from_season names,
    // every mission pays Stars (the new rules). A season's rule is decided by
    // that season, never by today's: see the repair below.
    const int claimSeason = star_season_at(claimedAt).number;
    int newRulesFrom = 0;
    new_pass_from_season(claimSeason, newRulesFrom);  // a failed read: the old rules
    const auto stars_in_season = [&](int season) -> long long {
        return effective_mission_stars(*mission, overrides, season_pass::new_track_for(season, newRulesFrom));
    };
    // 6 Nov 2026: and the Season Pass Stars, under the claim's own key.
    const long long stars = stars_in_season(claimSeason);
    const std::string walletRef = mission_claim_ref_at(steamId64, *mission, claimedAt, progress.seasonNumber);
    const std::string starNote = mission->title + " (" + mission->description + ")";
    // The Stars row for this claim, written AFTER the money (credit_wallet_cents
    // is its own transaction, so "the same transaction" is not on offer here;
    // PASS_LINK_SPEC.md allows the fallback). INSERT IGNORE under
    // "star:<wallet ref>", so it lands once whichever path writes it -- and the
    // already-claimed paths below call it too, which heals a claim whose money
    // landed and whose Stars did not (a host stopped between the two).
    //
    // 20 Dec 2026, the repair: Stars are paid again only under the rule of
    // the season the claim's money was paid in (its wallet_ledger row), and
    // into that season. A season mission claimed before the new rules, when
    // it paid no Stars, so never gets Stars afterwards.
    const auto pay_stars = [&](bool onlyIfPaid) -> long long {
        long long due = stars;
        int season = claimSeason;
        if (onlyIfPaid) {
            std::vector<DbRow> paid;
            if (!database_.query("SELECT created_at FROM wallet_ledger WHERE ref_key=?", {walletRef}, paid) ||
                paid.empty()) {
                return 0;
            }
            const long long paidAt =
                paid.front().columns.empty() ? 0 : to_ll(paid.front().columns[0]);
            if (paidAt <= 0) {
                return 0;  // no date to decide the season by: no repair
            }
            season = star_season_at(paidAt).number;
            due = stars_in_season(season);
        }
        if (due <= 0) {
            return 0;
        }
        bool starsAlready = false;
        std::string starsError;
        if (!credit_stars(steamId64, season, due, 0, "mission",
                          mission_star_ref(walletRef), steamId64, starNote, starsAlready, starsError)) {
            log_error("missions", "Stars for " + walletRef + " were not written: " + starsError);
            return 0;
        }
        return starsAlready ? 0 : due;
    };

    // 25 Oct 2026: a season mission claimed this season under the old
    // once-ever key has a different key from this season's, so the ledger's
    // UNIQUE alone would not stop a second payment. Ask the same rule the
    // board uses first. Two claims racing past this still share one key.
    {
        std::vector<int> claimedNow;
        if (!mission_claimed_ids(steamId64, claimedNow)) {
            errorOut = "Mission ledger could not be read: " + database_.last_error();
            return false;
        }
        if (std::find(claimedNow.begin(), claimedNow.end(), missionId) != claimedNow.end()) {
            pay_stars(/*onlyIfPaid=*/true);
            alreadyClaimedOut = true;
            errorOut = "That reward has already been claimed.";
            return false;
        }
    }

    // The ledger decides whether this has been paid. A second claim collides
    // with the first on ref_key and comes back alreadyApplied, which is the
    // one answer a double click and a replayed request should both get.
    bool alreadyApplied = false;
    if (!credit_wallet_cents(steamId64, reward, mission_claim_reason(), walletRef, steamId64, starNote,
                             balanceAfterOut, alreadyApplied, errorOut)) {
        return false;
    }
    if (alreadyApplied) {
        pay_stars(/*onlyIfPaid=*/true);
        alreadyClaimedOut = true;
        errorOut = "That reward has already been claimed.";
        return false;
    }
    awardedCentsOut = reward;
    const long long paidStars = pay_stars(/*onlyIfPaid=*/false);
    if (awardedStarsOut != nullptr) {
        *awardedStarsOut = paidStars;
    }
    return true;
}

}  // namespace cs
