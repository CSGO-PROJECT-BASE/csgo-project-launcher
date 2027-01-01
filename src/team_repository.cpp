// Every table the teams own. What other files may use from here is listed in
// team_repository.hpp.

#include "csgo_project/team_repository.hpp"

#include "csgo_project/admin_proof.hpp"
#include "csgo_project/launcher_log.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <set>
#include <sstream>

namespace cs {

namespace {

// 10 Nov 2026 sweep: the text cut to at most maxBytes, never in the middle of
// a UTF-8 character. A plain byte cut could split a letter (an accented or
// Cyrillic one, say) in a name or note, and the database (strict mode,
// utf8mb4) then refused the whole row, so the row was lost.
std::string cut_utf8_bytes(const std::string& text, std::size_t maxBytes)
{
    if (text.size() <= maxBytes) {
        return text;
    }
    std::size_t end = maxBytes;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) {
        --end;
    }
    return text.substr(0, end);
}

long long to_ll(const std::optional<std::string>& cell)
{
    return cell ? std::strtoll(cell->c_str(), nullptr, 10) : 0LL;
}

unsigned long long to_ull(const std::optional<std::string>& cell)
{
    return cell ? std::strtoull(cell->c_str(), nullptr, 10) : 0ULL;
}

int to_int(const std::optional<std::string>& cell)
{
    return cell ? std::atoi(cell->c_str()) : 0;
}

std::string to_str(const std::optional<std::string>& cell)
{
    return cell.value_or(std::string());
}

// The shown name, everywhere a name is read: the chosen display name when
// there is one, the Steam persona otherwise. Same COALESCE the inventory
// repository uses (CS_SHOWN_NAME), spelled out because that macro is private
// to its file.
#define TEAM_SHOWN_NAME(alias) "COALESCE(NULLIF(" alias ".display_name, ''), " alias ".persona_name)"

// ---------------------------------------------------------------------------
// Schema. Every table the team mode owns. Run at connect, in order; a failure
// here is fatal for the service (it refuses every request until the next
// connect), which is the right shape for "the database is not what the code
// expects".
//
// Conventions match inventory_repository.cpp: steam ids are BIGINT UNSIGNED,
// every timestamp is epoch seconds in a BIGINT, 0 means "never"/"not yet",
// utf8mb4_unicode_ci throughout.
//
// sql/csgo_project_schema.sql carries the same tables under "-- 40. team
// mode"; edit both.
// ---------------------------------------------------------------------------
const char* const kSchemaStatements[] = {
    // Key/value host config for the mode. A key absent here reads as its
    // default from team_config.hpp, which is what makes a fresh database and
    // an upgraded one behave identically. NOT host_settings: that table is
    // one wide row per setting and this mode has forty dials.
    "CREATE TABLE IF NOT EXISTS team_config ("
    " config_key VARCHAR(64) NOT NULL,"
    " config_value VARCHAR(255) NOT NULL DEFAULT '',"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " updated_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " PRIMARY KEY (config_key)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Teams. name_key / tag_key are the uniqueness columns (lower-cased
    // name, upper-cased tag) and are set to NULL when a team disbands so the
    // name is free again while the row -- and its season record -- stays.
    "CREATE TABLE IF NOT EXISTS teams ("
    " team_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " name VARCHAR(24) NOT NULL,"
    " name_key VARCHAR(24) NULL,"
    " tag VARCHAR(5) NOT NULL DEFAULT '',"
    " tag_key VARCHAR(5) NULL,"
    " logo_path VARCHAR(190) NOT NULL DEFAULT '',"
    " logo_updated_at BIGINT NOT NULL DEFAULT 0,"
    " owner_steam_id BIGINT UNSIGNED NOT NULL,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " disbanded_at BIGINT NOT NULL DEFAULT 0,"
    " created_season_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " renamed_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (team_id),"
    " UNIQUE KEY uq_teams_name (name_key),"
    " UNIQUE KEY uq_teams_tag (tag_key),"
    " KEY ix_teams_owner (owner_steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // ACTIVE memberships only: one row per seated player, and the UNIQUE on
    // steam_id is the "one team at a time" rule enforced by the database.
    // History (joined / left / why) is team_membership_log below. MariaDB has
    // no partial unique index, so "unique where left_at is null" is modelled
    // as "this table holds only the live rows".
    "CREATE TABLE IF NOT EXISTS team_members ("
    " team_id BIGINT UNSIGNED NOT NULL,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " role VARCHAR(8) NOT NULL DEFAULT 'member',"
    " joined_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (team_id, steam_id),"
    " UNIQUE KEY uq_team_members_player (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS team_membership_log ("
    " log_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " team_id BIGINT UNSIGNED NOT NULL,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " joined_at BIGINT NOT NULL DEFAULT 0,"
    " left_at BIGINT NOT NULL DEFAULT 0,"
    " leave_reason VARCHAR(12) NOT NULL DEFAULT '',"
    " PRIMARY KEY (log_id),"
    " KEY ix_team_membership_log_player (steam_id, left_at),"
    " KEY ix_team_membership_log_team (team_id, joined_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS team_join_requests ("
    " request_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " team_id BIGINT UNSIGNED NOT NULL,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " status VARCHAR(10) NOT NULL DEFAULT 'pending',"
    " resolved_at BIGINT NOT NULL DEFAULT 0,"
    " resolved_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " PRIMARY KEY (request_id),"
    " KEY ix_team_join_requests_team (team_id, status),"
    " KEY ix_team_join_requests_player (steam_id, status)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS team_invites ("
    " invite_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " team_id BIGINT UNSIGNED NOT NULL,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " invited_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " expires_at BIGINT NOT NULL DEFAULT 0,"
    " status VARCHAR(10) NOT NULL DEFAULT 'pending',"
    " resolved_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (invite_id),"
    " KEY ix_team_invites_team (team_id, status),"
    " KEY ix_team_invites_player (steam_id, status)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // The cooldown is WRITTEN at leave time (the ladder rung is decided then,
    // from team_membership_log) rather than recomputed on every read, so an
    // admin clearing one is a DELETE and not a special case in the ladder.
    "CREATE TABLE IF NOT EXISTS team_cooldowns ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " until_at BIGINT NOT NULL DEFAULT 0,"
    " rung INT NOT NULL DEFAULT 0,"
    " reason VARCHAR(12) NOT NULL DEFAULT '',"
    " set_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS player_lft ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " enabled TINYINT(1) NOT NULL DEFAULT 0,"
    " note VARCHAR(120) NOT NULL DEFAULT '',"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Team seasons: their own 3-month cycle, separate from shop_seasons.
    // Exactly one row is 'running' at a time once the first exists; the
    // rollover (TeamService::tick) finishes it and starts the next.
    "CREATE TABLE IF NOT EXISTS team_seasons ("
    " season_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " name VARCHAR(64) NOT NULL DEFAULT '',"
    " starts_at BIGINT NOT NULL DEFAULT 0,"
    " ends_at BIGINT NOT NULL DEFAULT 0,"
    " status VARCHAR(10) NOT NULL DEFAULT 'upcoming',"
    " major_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " created_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " updated_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " PRIMARY KEY (season_id),"
    " KEY ix_team_seasons_window (starts_at, ends_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Weekly availability blocks, in UTC minutes-of-day. The launcher shows
    // and edits them in the viewer's local time.
    "CREATE TABLE IF NOT EXISTS team_availability ("
    " team_id BIGINT UNSIGNED NOT NULL,"
    " day_of_week TINYINT NOT NULL,"
    " start_minute SMALLINT NOT NULL,"
    " end_minute SMALLINT NOT NULL,"
    " set_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (team_id, day_of_week, start_minute)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Persisted launcher notifications for the mode. The existing bell
    // derives its items from live state (a pending trade IS the
    // notification); "you were kicked" has no live state to derive from, so
    // these are rows. Pruned after 30 days.
    "CREATE TABLE IF NOT EXISTS team_notifications ("
    " notification_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " kind VARCHAR(32) NOT NULL,"
    " title VARCHAR(120) NOT NULL DEFAULT '',"
    " detail VARCHAR(240) NOT NULL DEFAULT '',"
    " payload VARCHAR(512) NOT NULL DEFAULT '',"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " seen_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (notification_id),"
    " KEY ix_team_notifications_player (steam_id, created_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Logos, as base64 PNG TEXT rather than files: the host has no static
    // file route, and a logo URL that needs no identity would be a hole in
    // the release gate. 256 px for the team page, 64 px for rows; the page
    // drops them straight into a data: URL.
    "CREATE TABLE IF NOT EXISTS team_logos ("
    " team_id BIGINT UNSIGNED NOT NULL,"
    " png256 MEDIUMTEXT NOT NULL,"
    " png64 TEXT NOT NULL,"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " updated_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " PRIMARY KEY (team_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // ---- matches (step 3) -------------------------------------------------
    //
    // Which two teams are in which matchmaking lobby. Written when the team
    // queue forms a lobby; read when the Elo result for that lobby id lands,
    // which is how a map result becomes a TEAM result.
    // League matches set for a date and time (25 Oct 2026): one
    // row per proposal, kept after it closes so a team can see what happened.
    "CREATE TABLE IF NOT EXISTS team_scheduled_challenges ("
    " challenge_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " from_team_id BIGINT UNSIGNED NOT NULL,"
    " to_team_id BIGINT UNSIGNED NOT NULL,"
    " created_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " scheduled_at BIGINT NOT NULL DEFAULT 0,"
    " awaiting_team_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " status VARCHAR(16) NOT NULL DEFAULT 'pending',"
    " note VARCHAR(140) NOT NULL DEFAULT '',"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " reminded INT NOT NULL DEFAULT 0,"
    " lobby_id VARCHAR(64) NOT NULL DEFAULT '',"
    " PRIMARY KEY (challenge_id),"
    " KEY ix_team_sched_from (from_team_id, status),"
    " KEY ix_team_sched_to (to_team_id, status),"
    " KEY ix_team_sched_open (status, scheduled_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    "CREATE TABLE IF NOT EXISTS team_lobbies ("
    " lobby_id VARCHAR(64) NOT NULL,"
    " team_a_id BIGINT UNSIGNED NOT NULL,"
    " team_b_id BIGINT UNSIGNED NOT NULL,"
    " formed_at BIGINT NOT NULL DEFAULT 0,"
    " source VARCHAR(10) NOT NULL DEFAULT 'queue',"
    " major_match_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " players_a VARCHAR(512) NOT NULL DEFAULT '',"
    " players_b VARCHAR(512) NOT NULL DEFAULT '',"
    " PRIMARY KEY (lobby_id),"
    " KEY ix_team_lobbies_formed (formed_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // One row per team match (a BO1 from the queue or a challenge; a Major
    // map). server_match_id is elo_history.match_id for the same map, so
    // player figures join straight across. points_delta_* are what each
    // side scored (0 for a farmed pair or a Major map); a voided match keeps
    // its row and is skipped by every sum.
    "CREATE TABLE IF NOT EXISTS team_matches ("
    " match_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " team_season_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " team_a_id BIGINT UNSIGNED NOT NULL,"
    " team_b_id BIGINT UNSIGNED NOT NULL,"
    " map VARCHAR(64) NOT NULL DEFAULT '',"
    " rounds_a INT NOT NULL DEFAULT 0,"
    " rounds_b INT NOT NULL DEFAULT 0,"
    " winner_team_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " points_delta_a INT NOT NULL DEFAULT 0,"
    " points_delta_b INT NOT NULL DEFAULT 0,"
    " played_at BIGINT NOT NULL DEFAULT 0,"
    " source VARCHAR(10) NOT NULL DEFAULT 'queue',"
    " server_match_id VARCHAR(190) NOT NULL,"
    " lobby_id VARCHAR(64) NOT NULL DEFAULT '',"
    " farmed TINYINT(1) NOT NULL DEFAULT 0,"
    " voided_at BIGINT NOT NULL DEFAULT 0,"
    " voided_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " void_reason VARCHAR(255) NOT NULL DEFAULT '',"
    " PRIMARY KEY (match_id),"
    " UNIQUE KEY uq_team_matches_server (server_match_id),"
    " KEY ix_team_matches_season (team_season_id, played_at),"
    " KEY ix_team_matches_a (team_a_id, played_at),"
    " KEY ix_team_matches_b (team_b_id, played_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Each player's line in a team match, on the team they played FOR. What
    // the team page's player stats (K/D, ADR, HS%) are summed from.
    "CREATE TABLE IF NOT EXISTS team_match_players ("
    " match_id BIGINT UNSIGNED NOT NULL,"
    " team_id BIGINT UNSIGNED NOT NULL,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " kills INT NOT NULL DEFAULT 0,"
    " deaths INT NOT NULL DEFAULT 0,"
    " headshots INT NOT NULL DEFAULT 0,"
    " damage INT NOT NULL DEFAULT 0,"
    " rounds_won INT NOT NULL DEFAULT 0,"
    " rounds_lost INT NOT NULL DEFAULT 0,"
    " disconnected TINYINT(1) NOT NULL DEFAULT 0,"
    " PRIMARY KEY (match_id, steam_id),"
    " KEY ix_team_match_players_team (team_id, steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Denormalised leaderboard row per team per season; recomputed from
    // team_matches + team_points_adjustments on every write that touches it.
    "CREATE TABLE IF NOT EXISTS team_season_points ("
    " team_id BIGINT UNSIGNED NOT NULL,"
    " team_season_id BIGINT UNSIGNED NOT NULL,"
    " points BIGINT NOT NULL DEFAULT 0,"
    " wins INT NOT NULL DEFAULT 0,"
    " losses INT NOT NULL DEFAULT 0,"
    " round_diff INT NOT NULL DEFAULT 0,"
    " matches_played INT NOT NULL DEFAULT 0,"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (team_id, team_season_id),"
    " KEY ix_team_season_points_season (team_season_id, points)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Admin point adjustments (with reason), folded into the recompute.
    "CREATE TABLE IF NOT EXISTS team_points_adjustments ("
    " adjustment_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " team_id BIGINT UNSIGNED NOT NULL,"
    " team_season_id BIGINT UNSIGNED NOT NULL,"
    " delta INT NOT NULL DEFAULT 0,"
    " reason VARCHAR(255) NOT NULL DEFAULT '',"
    " actor_steam_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (adjustment_id),"
    " KEY ix_team_points_adjustments_team (team_id, team_season_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // Outbox for the Discord bot: the host writes, the bot (when it exists)
    // reads and marks sent. Nothing in the mode waits on it.
    "CREATE TABLE IF NOT EXISTS team_discord_outbox ("
    " event_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " kind VARCHAR(32) NOT NULL,"
    " payload VARCHAR(2048) NOT NULL DEFAULT '',"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " sent_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (event_id),"
    " KEY ix_team_discord_outbox_unsent (sent_at, event_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // League rewards (8 Oct 2026): what each placement pays, per
    // table ('league' = the season leaderboard, 'major' = the bracket). Not
    // team_config: a table of placements with item lists does not fit a
    // 255-character value. Survives the wipe, like the config does.
    "CREATE TABLE IF NOT EXISTS team_reward_tiers ("
    " kind VARCHAR(8) NOT NULL,"
    " placement INT NOT NULL,"
    " cheap INT NOT NULL DEFAULT 0,"
    " medium INT NOT NULL DEFAULT 0,"
    " expensive INT NOT NULL DEFAULT 0,"
    " money_cents BIGINT NOT NULL DEFAULT 0,"
    " pool_percent INT NOT NULL DEFAULT 0,"
    " items_json VARCHAR(2048) NOT NULL DEFAULT '',"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " updated_by BIGINT UNSIGNED NOT NULL DEFAULT 0,"
    " PRIMARY KEY (kind, placement)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // The ledger: one row per member per placed team per table per season,
    // written BEFORE anything is granted (cases_json is the roll) and flagged
    // as each half lands, so a crash mid-payout is resumed, never repeated.
    "CREATE TABLE IF NOT EXISTS team_reward_grants ("
    " team_season_id BIGINT UNSIGNED NOT NULL,"
    " kind VARCHAR(8) NOT NULL,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " team_id BIGINT UNSIGNED NOT NULL,"
    " placement INT NOT NULL DEFAULT 0,"
    " money_cents BIGINT NOT NULL DEFAULT 0,"
    " cases_json MEDIUMTEXT NOT NULL,"
    " items_json VARCHAR(2048) NOT NULL DEFAULT '',"
    " items_granted TINYINT NOT NULL DEFAULT 0,"
    " money_credited TINYINT NOT NULL DEFAULT 0,"
    " error VARCHAR(255) NOT NULL DEFAULT '',"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " completed_at BIGINT NOT NULL DEFAULT 0,"
    " items_tried_at BIGINT NOT NULL DEFAULT 0,"
    " needs_admin TINYINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (team_season_id, kind, steam_id),"
    " KEY ix_team_reward_grants_team (team_id, team_season_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",

    // The Major (10 Nov 2026): one row per season that had one, its whole
    // state as JSON (bracket, captains' times, match times and results).
    // Keyed by the season, so a season can never get two.
    "CREATE TABLE IF NOT EXISTS majors ("
    " season_id BIGINT UNSIGNED NOT NULL,"
    " status VARCHAR(16) NOT NULL DEFAULT 'times',"
    " state_json MEDIUMTEXT NOT NULL,"
    " created_at BIGINT NOT NULL DEFAULT 0,"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (season_id),"
    " KEY ix_majors_status (status)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
};

// Columns added after a table first shipped. Failures are logged, not fatal
// (the same rule as inventory_repository.cpp's kMigrationStatements).
const char* const kMigrationStatements[] = {
    // The first release of the mode has nothing to migrate; this idempotent
    // ALTER keeps the list (and the tools that read it) non-empty.
    "ALTER TABLE teams ADD COLUMN IF NOT EXISTS logo_updated_at BIGINT NOT NULL DEFAULT 0",
    // 10 Oct 2026: the Major pays money from the prize pool by percentage.
    "ALTER TABLE team_reward_tiers ADD COLUMN IF NOT EXISTS pool_percent INT NOT NULL DEFAULT 0",
    // 24 Nov 2026: the Major can give up to 500 cases a band per player, and
    // the roll is written here before it is given, so it needs more room
    // than 2048 characters (about 58 case names).
    "ALTER TABLE team_reward_grants MODIFY COLUMN cases_json MEDIUMTEXT NOT NULL",
    // 24 Dec 2026: a prize is never given twice; what is in doubt goes to an admin.
    "ALTER TABLE team_reward_grants ADD COLUMN IF NOT EXISTS items_tried_at BIGINT NOT NULL DEFAULT 0",
    "ALTER TABLE team_reward_grants ADD COLUMN IF NOT EXISTS needs_admin TINYINT NOT NULL DEFAULT 0",
};

}  // namespace

std::string team_name_key(const std::string& name)
{
    std::string key;
    key.reserve(name.size());
    for (unsigned char c : name) {
        key.push_back(static_cast<char>(std::tolower(c)));
    }
    return key;
}

// ---------------------------------------------------------------------------
// Connection and schema
// ---------------------------------------------------------------------------

void TeamRepository::configure(DatabaseSettings settings)
{
    settings_ = std::move(settings);
}

// Connects and runs the schema once; cheap when already connected.
bool TeamRepository::ensure_connected(std::string& errorOut)
{
    errorOut.clear();
    if (database_.is_connected() && schemaReady_) {
        return true;
    }
    if (!settings_.enabled) {
        errorOut = "The team mode has no database configured.";
        return false;
    }
    if (!database_.is_connected() && !database_.connect(settings_)) {
        errorOut = "Team database connection failed: " + database_.last_error();
        return false;
    }
    if (!schemaReady_ && !ensure_schema()) {
        errorOut = "Team schema setup failed: " + database_.last_error();
        return false;
    }
    return true;
}

bool TeamRepository::ensure_schema()
{
    for (const char* statement : kSchemaStatements) {
        if (!database_.execute(statement)) {
            log_error("team", "schema statement failed: " + database_.last_error());
            return false;
        }
    }
    for (const char* statement : kMigrationStatements) {
        if (!database_.execute(statement)) {
            log_warn("team", "migration statement failed (continuing): " + database_.last_error());
        }
    }
    schemaReady_ = true;
    return true;
}

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------

bool TeamRepository::load_config(std::map<std::string, std::string>& valuesOut)
{
    valuesOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT config_key, config_value FROM team_config", {}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() >= 2) {
            valuesOut[to_str(row.columns[0])] = to_str(row.columns[1]);
        }
    }
    return true;
}

bool TeamRepository::set_config(const std::string& key, const std::string& value, unsigned long long by)
{
    const long long now = static_cast<long long>(std::time(nullptr));
    return database_.execute(
        "INSERT INTO team_config (config_key, config_value, updated_at, updated_by) VALUES (?,?,?,?)"
        " ON DUPLICATE KEY UPDATE config_value=VALUES(config_value), updated_at=VALUES(updated_at),"
        " updated_by=VALUES(updated_by)",
        {key, value, now, by});
}

// ---------------------------------------------------------------------------
// Identity and the inventory's tables
// ---------------------------------------------------------------------------

bool TeamRepository::get_player_auth_token(unsigned long long steamId, std::string& tokenOut)
{
    tokenOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT auth_token FROM players WHERE steam_id = ?", {steamId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        tokenOut = to_str(rows.front().columns[0]);
    }
    return true;
}

bool TeamRepository::get_admin_flags(unsigned long long steamId, TeamAdminFlags& flagsOut)
{
    flagsOut = TeamAdminFlags{};
    std::vector<DbRow> rows;
    // can_credit_wallet is added by the inventory repository's migrations,
    // which run before this service ever connects (the inventory backend is
    // what makes a launcher a host). If a database somehow predates it, the
    // narrower read below keeps admin lookups working.
    if (!database_.query("SELECT can_spawn_items, can_ban_players, can_manage_invites,"
                         " can_moderate_reports, can_credit_wallet FROM admin_whitelist WHERE steam_id = ?",
                         {steamId}, rows)) {
        rows.clear();
        if (!database_.query("SELECT can_spawn_items, can_ban_players, can_manage_invites,"
                             " can_moderate_reports FROM admin_whitelist WHERE steam_id = ?",
                             {steamId}, rows)) {
            return false;
        }
    }
    if (rows.empty()) {
        return true;
    }
    // 22 Dec 2026: no admin rights without a sign-in proved through Steam.
    bool proved = false;
    if (!admin_proof::proved(database_, steamId, proved)) {
        return false;
    }
    if (!proved) {
        return true;
    }
    const DbRow& row = rows.front();
    flagsOut.isAdmin = true;
    flagsOut.spawnItems = to_int(row.columns[0]) != 0;
    flagsOut.banPlayers = row.columns.size() > 1 && to_int(row.columns[1]) != 0;
    flagsOut.manageInvites = row.columns.size() > 2 && to_int(row.columns[2]) != 0;
    flagsOut.moderateReports = row.columns.size() > 3 && to_int(row.columns[3]) != 0;
    flagsOut.creditWallet = row.columns.size() > 4 && to_int(row.columns[4]) != 0;
    return true;
}

bool TeamRepository::is_player_banned(unsigned long long steamId, long long now, bool& bannedOut)
{
    bannedOut = false;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT 1 FROM player_bans WHERE steam_id = ? AND lifted_at = 0"
                         " AND (expires_at = 0 OR expires_at > ?) AND scope IN ('all','launcher') LIMIT 1",
                         {steamId, now}, rows)) {
        return false;
    }
    bannedOut = !rows.empty();
    return true;
}

bool TeamRepository::player_exists(unsigned long long steamId, bool& existsOut)
{
    existsOut = false;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT 1 FROM players WHERE steam_id = ?", {steamId}, rows)) {
        return false;
    }
    existsOut = !rows.empty();
    return true;
}

bool TeamRepository::get_shown_name(unsigned long long steamId, std::string& nameOut)
{
    nameOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT " TEAM_SHOWN_NAME("p") " FROM players p WHERE p.steam_id = ?",
                         {steamId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        nameOut = to_str(rows.front().columns[0]);
    }
    return true;
}

// The names of these players, in one go.
bool TeamRepository::get_shown_names(const std::vector<unsigned long long>& steamIds,
                                     std::map<unsigned long long, std::string>& namesOut)
{
    namesOut.clear();
    if (steamIds.empty()) {
        return true;
    }
    // One read for the whole list (a match page asks for ten names), not one
    // read per player. A player with no row still gets an empty name.
    std::string placeholders;
    std::vector<DbValue> params;
    params.reserve(steamIds.size());
    for (unsigned long long steamId : steamIds) {
        placeholders += placeholders.empty() ? "?" : ",?";
        params.emplace_back(steamId);
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT p.steam_id, " TEAM_SHOWN_NAME("p") " FROM players p WHERE p.steam_id IN (" +
                             placeholders + ")",
                         params, rows)) {
        return false;
    }
    for (unsigned long long steamId : steamIds) {
        namesOut[steamId];
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() >= 2) {
            namesOut[to_ull(row.columns[0])] = to_str(row.columns[1]);
        }
    }
    return true;
}

// Matches the missions definition: elo_history rows with disconnected = 0.
bool TeamRepository::count_completed_games(unsigned long long steamId, int& gamesOut)
{
    gamesOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT COUNT(*) FROM elo_history WHERE steam_id = ? AND disconnected = 0",
                         {steamId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        gamesOut = to_int(rows.front().columns[0]);
    }
    return true;
}

bool TeamRepository::get_last_login(unsigned long long steamId, long long& lastLoginOut)
{
    lastLoginOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT GREATEST(last_login_at, last_seen_at) FROM players WHERE steam_id = ?",
                         {steamId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        lastLoginOut = to_ll(rows.front().columns[0]);
    }
    return true;
}

void TeamRepository::touch_last_seen(unsigned long long steamId, long long now)
{
    database_.execute("UPDATE players SET last_seen_at = ? WHERE steam_id = ? AND last_seen_at < ?",
                      {now, steamId, now - 30});
}

bool TeamRepository::audit_admin_action(unsigned long long actorSteamId, const std::string& action,
                                        unsigned long long targetSteamId, const std::string& detail)
{
    const bool ok = database_.execute(
        "INSERT INTO admin_audit_log (actor_steam_id, action, target_steam_id, detail, created_at)"
        " VALUES (?,?,?,?,?)",
        {actorSteamId, cut_utf8_bytes(action, 32), targetSteamId,
         cut_utf8_bytes(detail, 1024),
         static_cast<long long>(std::time(nullptr))});
    if (!ok) {
        log_error("audit", "UNAUDITED team admin action '" + action + "' by " +
                               std::to_string(actorSteamId) + ": " + database_.last_error());
    }
    return ok;
}

// ---------------------------------------------------------------------------
// Wallet (debit only; credits go through InventoryRepository::credit_wallet_cents
// or the identical shape below when a credit has to sit in a team transaction)
// ---------------------------------------------------------------------------

bool TeamRepository::debit_wallet_locked(unsigned long long steamId, long long cents,
                                         const std::string& reason, const std::string& refKey,
                                         unsigned long long actor, const std::string& note,
                                         long long now, long long& balanceAfterOut,
                                         std::string& errorOut)
{
    // Requires an open transaction. The balance is read FOR UPDATE and
    // written in the same statement pair the trade repository uses, so two
    // fees landing at once cannot both read the same starting figure.
    balanceAfterOut = -1;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT wallet_balance_cents FROM players WHERE steam_id = ? FOR UPDATE",
                         {steamId}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (rows.empty()) {
        errorOut = "That player is not registered with this community.";
        return false;
    }
    const long long balance = to_ll(rows.front().columns[0]);
    if (cents <= 0) {
        balanceAfterOut = balance;
        return true;
    }
    if (balance < cents) {
        errorOut = "Your wallet does not hold enough for this.";
        return false;
    }
    const long long after = balance - cents;
    if (!database_.execute("UPDATE players SET wallet_balance_cents = ? WHERE steam_id = ?",
                           {after, steamId})) {
        errorOut = database_.last_error();
        return false;
    }
    if (!database_.execute(
            "INSERT INTO wallet_ledger"
            " (steam_id, delta_cents, balance_after, reason, ref_key, actor_steam_id, note, created_at)"
            " VALUES (?,?,?,?,?,?,?,?)",
            {steamId, -cents, after, cut_utf8_bytes(reason, 32),
             cut_utf8_bytes(refKey, 64), actor,
             cut_utf8_bytes(note, 255), now})) {
        errorOut = database_.last_error();
        return false;
    }
    balanceAfterOut = after;
    return true;
}

// ---------------------------------------------------------------------------
// Teams
// ---------------------------------------------------------------------------

namespace {
const char* const kTeamColumns =
    "t.team_id, t.name, t.tag, t.logo_path, t.owner_steam_id, t.created_at, t.disbanded_at,"
    " t.created_season_id, t.renamed_at, t.logo_updated_at,"
    " (SELECT COUNT(*) FROM team_members m WHERE m.team_id = t.team_id)";

TeamRow team_from_row(const DbRow& row)
{
    TeamRow team;
    if (row.columns.size() < 11) {
        return team;
    }
    team.teamId = to_ull(row.columns[0]);
    team.name = to_str(row.columns[1]);
    team.tag = to_str(row.columns[2]);
    team.logoPath = to_str(row.columns[3]);
    team.ownerSteamId = to_ull(row.columns[4]);
    team.createdAt = to_ll(row.columns[5]);
    team.disbandedAt = to_ll(row.columns[6]);
    team.createdSeasonId = to_ull(row.columns[7]);
    team.renamedAt = to_ll(row.columns[8]);
    team.logoUpdatedAt = to_ll(row.columns[9]);
    team.memberCount = to_int(row.columns[10]);
    return team;
}
}  // namespace

bool TeamRepository::read_team_rows(const std::string& sql, const std::vector<DbValue>& params,
                                    std::vector<TeamRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(sql, params, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        rowsOut.push_back(team_from_row(row));
    }
    return true;
}

// Creates the team, charges the fee and seats the owner, in ONE transaction. A
// fee of 0 writes no ledger row. `errorOut` is a sentence for the player when
// the wallet is short or the name/tag is taken.
bool TeamRepository::create_team(const std::string& name, const std::string& tag,
                                 unsigned long long ownerSteamId, unsigned long long seasonId,
                                 long long feeCents, long long now, TeamRow& teamOut,
                                 long long& balanceAfterOut, std::string& errorOut)
{
    errorOut.clear();
    balanceAfterOut = -1;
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

    // The membership UNIQUE is the "one team at a time" guard, but a clear
    // sentence beats a duplicate-key error: check first, inside the
    // transaction, so the answer cannot change under us.
    std::vector<DbRow> rows;
    if (!database_.query("SELECT team_id FROM team_members WHERE steam_id = ? FOR UPDATE",
                         {ownerSteamId}, rows)) {
        return fail();
    }
    if (!rows.empty()) {
        errorOut = "You are already on a team.";
        return fail();
    }

    const std::string nameKey = team_name_key(name);
    std::string tagKey;
    for (unsigned char c : tag) {
        tagKey.push_back(static_cast<char>(std::toupper(c)));
    }
    if (!database_.query("SELECT team_id FROM teams WHERE name_key = ? OR tag_key = ? LIMIT 1",
                         {nameKey, tagKey}, rows)) {
        return fail();
    }
    if (!rows.empty()) {
        errorOut = "That team name or tag is already taken.";
        return fail();
    }

    if (!database_.execute(
            "INSERT INTO teams (name, name_key, tag, tag_key, owner_steam_id, created_at,"
            " created_season_id) VALUES (?,?,?,?,?,?,?)",
            {name, nameKey, tag, tagKey, ownerSteamId, now, seasonId})) {
        return fail();
    }
    const unsigned long long teamId = database_.last_insert_id();

    if (!database_.execute("INSERT INTO team_members (team_id, steam_id, role, joined_at) VALUES (?,?,?,?)",
                           {teamId, ownerSteamId, std::string("owner"), now}) ||
        !database_.execute(
            "INSERT INTO team_membership_log (team_id, steam_id, joined_at) VALUES (?,?,?)",
            {teamId, ownerSteamId, now})) {
        return fail();
    }

    // Creating a team ends every open request/invite the owner had, and
    // switches their LFT flag off: they are no longer looking.
    if (!database_.execute("UPDATE team_join_requests SET status='cancelled', resolved_at=? WHERE steam_id=? AND status='pending'",
                           {now, ownerSteamId}) ||
        !database_.execute("UPDATE team_invites SET status='cancelled', resolved_at=? WHERE steam_id=? AND status='pending'",
                           {now, ownerSteamId}) ||
        !database_.execute("UPDATE player_lft SET enabled=0, updated_at=? WHERE steam_id=? AND enabled=1",
                           {now, ownerSteamId})) {
        return fail();
    }

    if (!debit_wallet_locked(ownerSteamId, feeCents, "team_create", "team_create:" + std::to_string(teamId),
                             ownerSteamId, "Created team " + name, now, balanceAfterOut, errorOut)) {
        return fail();
    }

    if (!database_.commit()) {
        return fail();
    }
    bool found = false;
    return get_team(teamId, teamOut, found) && found;
}

bool TeamRepository::get_team(unsigned long long teamId, TeamRow& teamOut, bool& foundOut)
{
    foundOut = false;
    std::vector<TeamRow> rows;
    if (!read_team_rows(std::string("SELECT ") + kTeamColumns + " FROM teams t WHERE t.team_id = ?",
                        {teamId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        teamOut = rows.front();
        foundOut = true;
    }
    return true;
}

bool TeamRepository::find_team_by_name(const std::string& name, TeamRow& teamOut, bool& foundOut)
{
    foundOut = false;
    std::vector<TeamRow> rows;
    if (!read_team_rows(std::string("SELECT ") + kTeamColumns + " FROM teams t WHERE t.name_key = ?",
                        {team_name_key(name)}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        teamOut = rows.front();
        foundOut = true;
    }
    return true;
}

bool TeamRepository::find_team_by_tag(const std::string& tag, TeamRow& teamOut, bool& foundOut)
{
    foundOut = false;
    std::string tagKey;
    for (unsigned char c : tag) {
        tagKey.push_back(static_cast<char>(std::toupper(c)));
    }
    std::vector<TeamRow> rows;
    if (!read_team_rows(std::string("SELECT ") + kTeamColumns + " FROM teams t WHERE t.tag_key = ?",
                        {tagKey}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        teamOut = rows.front();
        foundOut = true;
    }
    return true;
}

bool TeamRepository::list_teams(const std::string& search, bool includeDisbanded, int limit,
                                std::vector<TeamRow>& teamsOut)
{
    std::string sql = std::string("SELECT ") + kTeamColumns + " FROM teams t WHERE 1=1";
    std::vector<DbValue> params;
    if (!includeDisbanded) {
        sql += " AND t.disbanded_at = 0";
    }
    if (!search.empty()) {
        sql += " AND (t.name LIKE ? OR t.tag LIKE ?)";
        params.emplace_back("%" + search + "%");
        params.emplace_back("%" + search + "%");
    }
    sql += " ORDER BY t.disbanded_at = 0 DESC, t.created_at DESC LIMIT " +
           std::to_string(limit < 1 ? 1 : (limit > 500 ? 500 : limit));
    return read_team_rows(sql, params, teamsOut);
}

bool TeamRepository::count_active_teams(long long& countOut)
{
    countOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT COUNT(*) FROM teams WHERE disbanded_at = 0", {}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        countOut = to_ll(rows.front().columns[0]);
    }
    return true;
}

// Rename (and re-tag) inside a transaction that also charges `feeCents`.
bool TeamRepository::rename_team(unsigned long long teamId, const std::string& name, const std::string& tag,
                                 unsigned long long payerSteamId, long long feeCents, long long now,
                                 long long& balanceAfterOut, std::string& errorOut)
{
    errorOut.clear();
    balanceAfterOut = -1;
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
    const std::string nameKey = team_name_key(name);
    std::string tagKey;
    for (unsigned char c : tag) {
        tagKey.push_back(static_cast<char>(std::toupper(c)));
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT team_id FROM teams WHERE (name_key = ? OR tag_key = ?) AND team_id <> ? LIMIT 1",
                         {nameKey, tagKey, teamId}, rows)) {
        return fail();
    }
    if (!rows.empty()) {
        errorOut = "That team name or tag is already taken.";
        return fail();
    }
    if (!database_.execute("UPDATE teams SET name=?, name_key=?, tag=?, tag_key=?, renamed_at=? WHERE team_id=? AND disbanded_at=0",
                           {name, nameKey, tag, tagKey, now, teamId})) {
        return fail();
    }
    if (database_.affected_rows() == 0) {
        // Either no such team, or the same name again. Both are fine to
        // report as "nothing changed" but neither should be charged for.
        errorOut = "Nothing changed.";
        return fail();
    }
    if (payerSteamId != 0 &&
        !debit_wallet_locked(payerSteamId, feeCents, "team_rename",
                             "team_rename:" + std::to_string(teamId) + ":" + std::to_string(now),
                             payerSteamId, "Renamed team to " + name, now, balanceAfterOut, errorOut)) {
        return fail();
    }
    if (!database_.commit()) {
        return fail();
    }
    return true;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool TeamRepository::set_team_logo(unsigned long long teamId, const std::string& logoPath, long long now)
{
    return database_.execute("UPDATE teams SET logo_path=?, logo_updated_at=? WHERE team_id=?",
                             {logoPath, now, teamId});
}

// Makes somebody else the owner of a team.
bool TeamRepository::set_team_owner(unsigned long long teamId, unsigned long long newOwner,
                                    unsigned long long previousOwner, long long now)
{
    (void)now;
    if (!database_.begin_transaction()) {
        return false;
    }
    const bool ok =
        database_.execute("UPDATE teams SET owner_steam_id=? WHERE team_id=?", {newOwner, teamId}) &&
        database_.execute("UPDATE team_members SET role='owner' WHERE team_id=? AND steam_id=?",
                          {teamId, newOwner}) &&
        (previousOwner == 0 ||
         database_.execute("UPDATE team_members SET role='manager' WHERE team_id=? AND steam_id=? AND role='owner'",
                           {teamId, previousOwner}));
    if (!ok) {
        database_.rollback();
        return false;
    }
    return database_.commit();
}

// Marks the team disbanded and moves every member to the log (no cooldown).
bool TeamRepository::disband_team(unsigned long long teamId, long long now, std::string& errorOut)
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
    if (!database_.execute("UPDATE teams SET disbanded_at=?, name_key=NULL, tag_key=NULL WHERE team_id=? AND disbanded_at=0",
                           {now, teamId})) {
        return fail();
    }
    if (database_.affected_rows() == 0) {
        errorOut = "That team is already disbanded.";
        return fail();
    }
    // Every member's open log row closes with 'disbanded' -- no cooldown,
    // they did not choose to leave.
    if (!database_.execute("UPDATE team_membership_log SET left_at=?, leave_reason='disbanded' WHERE team_id=? AND left_at=0",
                           {now, teamId}) ||
        !database_.execute("DELETE FROM team_members WHERE team_id=?", {teamId}) ||
        !database_.execute("UPDATE team_join_requests SET status='cancelled', resolved_at=? WHERE team_id=? AND status='pending'",
                           {now, teamId}) ||
        !database_.execute("UPDATE team_invites SET status='cancelled', resolved_at=? WHERE team_id=? AND status='pending'",
                           {now, teamId}) ||
        !database_.execute("DELETE FROM team_availability WHERE team_id=?", {teamId})) {
        return fail();
    }
    if (!database_.commit()) {
        return fail();
    }
    return true;
}

// ---------------------------------------------------------------------------
// Logos
// ---------------------------------------------------------------------------

bool TeamRepository::set_logo(unsigned long long teamId, const std::string& png256Base64,
                              const std::string& png64Base64, unsigned long long by, long long now)
{
    if (!database_.begin_transaction()) {
        return false;
    }
    const bool ok =
        database_.execute(
            "INSERT INTO team_logos (team_id, png256, png64, updated_at, updated_by) VALUES (?,?,?,?,?)"
            " ON DUPLICATE KEY UPDATE png256=VALUES(png256), png64=VALUES(png64), updated_at=VALUES(updated_at),"
            " updated_by=VALUES(updated_by)",
            {teamId, png256Base64, png64Base64, now, by}) &&
        database_.execute("UPDATE teams SET logo_path='db', logo_updated_at=? WHERE team_id=?", {now, teamId});
    if (!ok) {
        database_.rollback();
        return false;
    }
    return database_.commit();
}

bool TeamRepository::clear_logo(unsigned long long teamId, long long now)
{
    if (!database_.begin_transaction()) {
        return false;
    }
    const bool ok = database_.execute("DELETE FROM team_logos WHERE team_id=?", {teamId}) &&
                    database_.execute("UPDATE teams SET logo_path='', logo_updated_at=? WHERE team_id=?", {now, teamId});
    if (!ok) {
        database_.rollback();
        return false;
    }
    return database_.commit();
}

// The 256 px logo, or empty when the team has none.
bool TeamRepository::get_logo(unsigned long long teamId, std::string& png256Base64Out)
{
    png256Base64Out.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT png256 FROM team_logos WHERE team_id=?", {teamId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        png256Base64Out = to_str(rows.front().columns[0]);
    }
    return true;
}

bool TeamRepository::get_logo_thumbs(const std::vector<unsigned long long>& teamIds,
                                     std::map<unsigned long long, std::string>& thumbsOut)
{
    thumbsOut.clear();
    // One statement per chunk rather than one per team: the leaderboard and
    // team list ask for every team on the page at once.
    constexpr std::size_t kChunk = 200;
    for (std::size_t from = 0; from < teamIds.size(); from += kChunk) {
        const std::size_t to = std::min(teamIds.size(), from + kChunk);
        std::string sql = "SELECT team_id, png64 FROM team_logos WHERE team_id IN (";
        std::vector<DbValue> params;
        params.reserve(to - from);
        for (std::size_t i = from; i < to; ++i) {
            sql += i == from ? "?" : ",?";
            params.push_back(teamIds[i]);
        }
        sql += ")";
        std::vector<DbRow> rows;
        if (!database_.query(sql, params, rows)) {
            return false;
        }
        for (const DbRow& row : rows) {
            if (row.columns.size() >= 2 && row.columns[0]) {
                thumbsOut[to_ull(row.columns[0])] = to_str(row.columns[1]);
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Other players
// ---------------------------------------------------------------------------

bool TeamRepository::search_players(const std::string& query, int limit,
                                    std::vector<std::pair<unsigned long long, std::string>>& playersOut)
{
    playersOut.clear();
    std::vector<DbRow> rows;
    const std::string like = "%" + query + "%";
    if (!database_.query("SELECT p.steam_id, " TEAM_SHOWN_NAME("p") " FROM players p"
                         " WHERE p.display_name LIKE ? OR p.persona_name LIKE ? OR CAST(p.steam_id AS CHAR) = ?"
                         " ORDER BY p.last_seen_at DESC LIMIT " + std::to_string(limit < 1 ? 1 : (limit > 50 ? 50 : limit)),
                         {like, like, query}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() >= 2) {
            playersOut.emplace_back(to_ull(row.columns[0]), to_str(row.columns[1]));
        }
    }
    return true;
}

bool TeamRepository::get_wallet_balance(unsigned long long steamId, long long& centsOut)
{
    centsOut = -1;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT wallet_balance_cents FROM players WHERE steam_id = ?", {steamId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        centsOut = to_ll(rows.front().columns[0]);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Members
// ---------------------------------------------------------------------------

namespace {
const char* const kMemberColumns =
    "m.team_id, m.steam_id, m.role, m.joined_at, " TEAM_SHOWN_NAME("p") ", p.last_seen_at, p.last_login_at,"
    " COALESCE(e.skill_rating, 0), COALESCE(e.placement_matches_played, 0)";
const char* const kMemberJoins =
    " LEFT JOIN players p ON p.steam_id = m.steam_id"
    " LEFT JOIN player_elo e ON e.steam_id = m.steam_id";

TeamMemberRow member_from_row(const DbRow& row)
{
    TeamMemberRow member;
    if (row.columns.size() < 9) {
        return member;
    }
    member.teamId = to_ull(row.columns[0]);
    member.steamId = to_ull(row.columns[1]);
    member.role = to_str(row.columns[2]);
    member.joinedAt = to_ll(row.columns[3]);
    member.shownName = to_str(row.columns[4]);
    member.lastSeenAt = to_ll(row.columns[5]);
    member.lastLoginAt = to_ll(row.columns[6]);
    member.skillRating = to_int(row.columns[7]);
    member.placementMatches = to_int(row.columns[8]);
    return member;
}
}  // namespace

bool TeamRepository::list_members(unsigned long long teamId, std::vector<TeamMemberRow>& membersOut)
{
    membersOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kMemberColumns + " FROM team_members m" + kMemberJoins +
                             " WHERE m.team_id = ? ORDER BY FIELD(m.role,'owner','manager','member'), m.joined_at",
                         {teamId}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        membersOut.push_back(member_from_row(row));
    }
    return true;
}

// The player's active membership, if any.
bool TeamRepository::membership_of(unsigned long long steamId, TeamMemberRow& memberOut, bool& foundOut)
{
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kMemberColumns + " FROM team_members m" + kMemberJoins +
                             " WHERE m.steam_id = ?",
                         {steamId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        memberOut = member_from_row(rows.front());
        foundOut = true;
    }
    return true;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool TeamRepository::count_members(unsigned long long teamId, int& countOut)
{
    countOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT COUNT(*) FROM team_members WHERE team_id = ?", {teamId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        countOut = to_int(rows.front().columns[0]);
    }
    return true;
}

bool TeamRepository::count_role(unsigned long long teamId, const std::string& role, int& countOut)
{
    countOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT COUNT(*) FROM team_members WHERE team_id = ? AND role = ?",
                         {teamId, role}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        countOut = to_int(rows.front().columns[0]);
    }
    return true;
}

// Seats a player: membership row + log row, and cancels every other pending
// request and invite the player holds, in one transaction.
bool TeamRepository::add_member(unsigned long long teamId, unsigned long long steamId,
                                const std::string& role, long long now, std::string& errorOut)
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
    std::vector<DbRow> rows;
    if (!database_.query("SELECT team_id FROM team_members WHERE steam_id = ? FOR UPDATE", {steamId}, rows)) {
        return fail();
    }
    if (!rows.empty()) {
        errorOut = "That player is already on a team.";
        return fail();
    }
    if (!database_.execute("INSERT INTO team_members (team_id, steam_id, role, joined_at) VALUES (?,?,?,?)",
                           {teamId, steamId, role, now}) ||
        !database_.execute("INSERT INTO team_membership_log (team_id, steam_id, joined_at) VALUES (?,?,?)",
                           {teamId, steamId, now}) ||
        !database_.execute("UPDATE team_join_requests SET status='cancelled', resolved_at=? WHERE steam_id=? AND status='pending'",
                           {now, steamId}) ||
        !database_.execute("UPDATE team_invites SET status='cancelled', resolved_at=? WHERE steam_id=? AND status='pending'",
                           {now, steamId}) ||
        !database_.execute("UPDATE player_lft SET enabled=0, updated_at=? WHERE steam_id=? AND enabled=1",
                           {now, steamId})) {
        return fail();
    }
    if (!database_.commit()) {
        return fail();
    }
    return true;
}

// Removes a player: closes the log row with `reason` (left | kicked | disbanded
// | admin), and writes the cooldown row when `cooldownUntil` is non-zero -- one
// transaction.
bool TeamRepository::remove_member(unsigned long long teamId, unsigned long long steamId,
                                   const std::string& reason, long long now, long long cooldownUntil,
                                   int cooldownRung, std::string& errorOut)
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
    if (!database_.execute("DELETE FROM team_members WHERE team_id=? AND steam_id=?", {teamId, steamId})) {
        return fail();
    }
    if (database_.affected_rows() == 0) {
        errorOut = "That player is not on this team.";
        return fail();
    }
    if (!database_.execute("UPDATE team_membership_log SET left_at=?, leave_reason=? WHERE team_id=? AND steam_id=? AND left_at=0",
                           {now, reason, teamId, steamId})) {
        return fail();
    }
    if (cooldownUntil > now) {
        if (!database_.execute(
                "INSERT INTO team_cooldowns (steam_id, until_at, rung, reason, set_at) VALUES (?,?,?,?,?)"
                " ON DUPLICATE KEY UPDATE until_at=GREATEST(until_at, VALUES(until_at)), rung=VALUES(rung),"
                " reason=VALUES(reason), set_at=VALUES(set_at)",
                {steamId, cooldownUntil, static_cast<long long>(cooldownRung), reason, now})) {
            return fail();
        }
    }
    if (!database_.commit()) {
        return fail();
    }
    return true;
}

bool TeamRepository::set_member_role(unsigned long long teamId, unsigned long long steamId,
                                     const std::string& role)
{
    return database_.execute("UPDATE team_members SET role=? WHERE team_id=? AND steam_id=?",
                             {role, teamId, steamId});
}

// Log rows for a player, newest first (the cooldown ladder reads these).
bool TeamRepository::count_leaves_since(unsigned long long steamId, long long since, int& leavesOut)
{
    leavesOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT COUNT(*) FROM team_membership_log WHERE steam_id=? AND left_at>=?"
                         " AND leave_reason IN ('left','kicked')",
                         {steamId, since}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        leavesOut = to_int(rows.front().columns[0]);
    }
    return true;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool TeamRepository::membership_history(unsigned long long steamId, int limit,
                                        std::vector<TeamMemberRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT l.team_id, l.steam_id, l.leave_reason, l.joined_at, t.name, l.left_at"
                         " FROM team_membership_log l LEFT JOIN teams t ON t.team_id = l.team_id"
                         " WHERE l.steam_id=? ORDER BY l.joined_at DESC LIMIT " +
                             std::to_string(limit < 1 ? 1 : limit),
                         {steamId}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        TeamMemberRow member;
        member.teamId = to_ull(row.columns[0]);
        member.steamId = to_ull(row.columns[1]);
        member.role = to_str(row.columns[2]);        // the leave reason, here
        member.joinedAt = to_ll(row.columns[3]);
        member.shownName = to_str(row.columns[4]);   // the team name, here
        member.lastSeenAt = to_ll(row.columns[5]);   // left_at, here
        rowsOut.push_back(member);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Join requests
// ---------------------------------------------------------------------------

namespace {
const char* const kRequestColumns =
    "r.request_id, r.team_id, r.steam_id, r.created_at, r.status, " TEAM_SHOWN_NAME("p") ", t.name, t.tag";
const char* const kRequestJoins =
    " LEFT JOIN players p ON p.steam_id = r.steam_id LEFT JOIN teams t ON t.team_id = r.team_id";

TeamJoinRequestRow request_from_row(const DbRow& row)
{
    TeamJoinRequestRow request;
    if (row.columns.size() < 8) {
        return request;
    }
    request.requestId = to_ull(row.columns[0]);
    request.teamId = to_ull(row.columns[1]);
    request.steamId = to_ull(row.columns[2]);
    request.createdAt = to_ll(row.columns[3]);
    request.status = to_str(row.columns[4]);
    request.shownName = to_str(row.columns[5]);
    request.teamName = to_str(row.columns[6]);
    request.teamTag = to_str(row.columns[7]);
    return request;
}
}  // namespace

// Saves that a player asks to join a team.
bool TeamRepository::create_join_request(unsigned long long teamId, unsigned long long steamId, long long now,
                                         unsigned long long& requestIdOut, std::string& errorOut)
{
    errorOut.clear();
    requestIdOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT request_id FROM team_join_requests WHERE team_id=? AND steam_id=? AND status='pending' LIMIT 1",
                         {teamId, steamId}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (!rows.empty()) {
        errorOut = "You already asked to join this team.";
        return false;
    }
    if (!database_.execute("INSERT INTO team_join_requests (team_id, steam_id, created_at) VALUES (?,?,?)",
                           {teamId, steamId, now})) {
        errorOut = database_.last_error();
        return false;
    }
    requestIdOut = database_.last_insert_id();
    return true;
}

bool TeamRepository::list_join_requests_for_team(unsigned long long teamId,
                                                 std::vector<TeamJoinRequestRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kRequestColumns + " FROM team_join_requests r" + kRequestJoins +
                             " WHERE r.team_id=? AND r.status='pending' ORDER BY r.created_at",
                         {teamId}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        rowsOut.push_back(request_from_row(row));
    }
    return true;
}

bool TeamRepository::list_join_requests_for_player(unsigned long long steamId,
                                                   std::vector<TeamJoinRequestRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kRequestColumns + " FROM team_join_requests r" + kRequestJoins +
                             " WHERE r.steam_id=? AND r.status='pending' ORDER BY r.created_at",
                         {steamId}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        rowsOut.push_back(request_from_row(row));
    }
    return true;
}

bool TeamRepository::get_join_request(unsigned long long requestId, TeamJoinRequestRow& rowOut, bool& foundOut)
{
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kRequestColumns + " FROM team_join_requests r" + kRequestJoins +
                             " WHERE r.request_id=?",
                         {requestId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        rowOut = request_from_row(rows.front());
        foundOut = true;
    }
    return true;
}

bool TeamRepository::count_pending_requests(unsigned long long steamId, int& countOut)
{
    countOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT COUNT(*) FROM team_join_requests WHERE steam_id=? AND status='pending'",
                         {steamId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        countOut = to_int(rows.front().columns[0]);
    }
    return true;
}

bool TeamRepository::resolve_join_request(unsigned long long requestId, const std::string& status,
                                          unsigned long long resolvedBy, long long now)
{
    return database_.execute("UPDATE team_join_requests SET status=?, resolved_at=?, resolved_by=? WHERE request_id=? AND status='pending'",
                             {status, now, resolvedBy, requestId}) &&
           database_.affected_rows() > 0;
}

// ---------------------------------------------------------------------------
// Invites
// ---------------------------------------------------------------------------

namespace {
const char* const kInviteColumns =
    "i.invite_id, i.team_id, i.steam_id, i.invited_by, i.created_at, i.expires_at, i.status,"
    " " TEAM_SHOWN_NAME("p") ", " TEAM_SHOWN_NAME("b") ", t.name, t.tag";
const char* const kInviteJoins =
    " LEFT JOIN players p ON p.steam_id = i.steam_id LEFT JOIN players b ON b.steam_id = i.invited_by"
    " LEFT JOIN teams t ON t.team_id = i.team_id";

TeamInviteRow invite_from_row(const DbRow& row)
{
    TeamInviteRow invite;
    if (row.columns.size() < 11) {
        return invite;
    }
    invite.inviteId = to_ull(row.columns[0]);
    invite.teamId = to_ull(row.columns[1]);
    invite.steamId = to_ull(row.columns[2]);
    invite.invitedBy = to_ull(row.columns[3]);
    invite.createdAt = to_ll(row.columns[4]);
    invite.expiresAt = to_ll(row.columns[5]);
    invite.status = to_str(row.columns[6]);
    invite.shownName = to_str(row.columns[7]);
    invite.invitedByName = to_str(row.columns[8]);
    invite.teamName = to_str(row.columns[9]);
    invite.teamTag = to_str(row.columns[10]);
    return invite;
}
}  // namespace

// Saves that a team invites a player.
bool TeamRepository::create_invite(unsigned long long teamId, unsigned long long steamId,
                                   unsigned long long invitedBy, long long now, long long expiresAt,
                                   unsigned long long& inviteIdOut, std::string& errorOut)
{
    errorOut.clear();
    inviteIdOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT invite_id FROM team_invites WHERE team_id=? AND steam_id=? AND status='pending' AND expires_at>? LIMIT 1",
                         {teamId, steamId, now}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (!rows.empty()) {
        errorOut = "That player already has an open invite from this team.";
        return false;
    }
    if (!database_.execute("INSERT INTO team_invites (team_id, steam_id, invited_by, created_at, expires_at) VALUES (?,?,?,?,?)",
                           {teamId, steamId, invitedBy, now, expiresAt})) {
        errorOut = database_.last_error();
        return false;
    }
    inviteIdOut = database_.last_insert_id();
    return true;
}

bool TeamRepository::list_invites_for_team(unsigned long long teamId, std::vector<TeamInviteRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kInviteColumns + " FROM team_invites i" + kInviteJoins +
                             " WHERE i.team_id=? AND i.status='pending' ORDER BY i.created_at",
                         {teamId}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        rowsOut.push_back(invite_from_row(row));
    }
    return true;
}

bool TeamRepository::list_invites_for_player(unsigned long long steamId, long long now,
                                             std::vector<TeamInviteRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kInviteColumns + " FROM team_invites i" + kInviteJoins +
                             " WHERE i.steam_id=? AND i.status='pending' AND i.expires_at>? ORDER BY i.created_at",
                         {steamId, now}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        rowsOut.push_back(invite_from_row(row));
    }
    return true;
}

bool TeamRepository::get_invite(unsigned long long inviteId, TeamInviteRow& rowOut, bool& foundOut)
{
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kInviteColumns + " FROM team_invites i" + kInviteJoins +
                             " WHERE i.invite_id=?",
                         {inviteId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        rowOut = invite_from_row(rows.front());
        foundOut = true;
    }
    return true;
}

bool TeamRepository::resolve_invite(unsigned long long inviteId, const std::string& status, long long now)
{
    return database_.execute("UPDATE team_invites SET status=?, resolved_at=? WHERE invite_id=? AND status='pending'",
                             {status, now, inviteId}) &&
           database_.affected_rows() > 0;
}

bool TeamRepository::expire_invites(long long now, int& expiredOut)
{
    expiredOut = 0;
    if (!database_.execute("UPDATE team_invites SET status='expired', resolved_at=? WHERE status='pending' AND expires_at<=?",
                           {now, now})) {
        return false;
    }
    expiredOut = static_cast<int>(database_.affected_rows());
    return true;
}

// ---------------------------------------------------------------------------
// Cooldowns
// ---------------------------------------------------------------------------

bool TeamRepository::get_cooldown(unsigned long long steamId, TeamCooldownRow& rowOut, bool& foundOut)
{
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT steam_id, until_at, rung, reason, set_at FROM team_cooldowns WHERE steam_id=?",
                         {steamId}, rows)) {
        return false;
    }
    if (!rows.empty() && rows.front().columns.size() >= 5) {
        const DbRow& row = rows.front();
        rowOut.steamId = to_ull(row.columns[0]);
        rowOut.untilAt = to_ll(row.columns[1]);
        rowOut.rung = to_int(row.columns[2]);
        rowOut.reason = to_str(row.columns[3]);
        rowOut.setAt = to_ll(row.columns[4]);
        foundOut = true;
    }
    return true;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool TeamRepository::set_cooldown(const TeamCooldownRow& row)
{
    return database_.execute(
        "INSERT INTO team_cooldowns (steam_id, until_at, rung, reason, set_at) VALUES (?,?,?,?,?)"
        " ON DUPLICATE KEY UPDATE until_at=VALUES(until_at), rung=VALUES(rung), reason=VALUES(reason),"
        " set_at=VALUES(set_at)",
        {row.steamId, row.untilAt, static_cast<long long>(row.rung), row.reason, row.setAt});
}

bool TeamRepository::clear_cooldown(unsigned long long steamId)
{
    return database_.execute("DELETE FROM team_cooldowns WHERE steam_id=?", {steamId});
}

// ---------------------------------------------------------------------------
// Looking for a team
// ---------------------------------------------------------------------------

namespace {
const char* const kLftColumns =
    "l.steam_id, l.enabled, l.note, l.updated_at, " TEAM_SHOWN_NAME("p") ", p.last_login_at, p.last_seen_at,"
    " COALESCE(e.skill_rating, 0), COALESCE(e.placement_matches_played, 0),"
    " (SELECT COUNT(*) FROM elo_history h WHERE h.steam_id = l.steam_id AND h.disconnected = 0)";
const char* const kLftJoins =
    " LEFT JOIN players p ON p.steam_id = l.steam_id LEFT JOIN player_elo e ON e.steam_id = l.steam_id";

PlayerLftRow lft_from_row(const DbRow& row)
{
    PlayerLftRow lft;
    if (row.columns.size() < 10) {
        return lft;
    }
    lft.steamId = to_ull(row.columns[0]);
    lft.enabled = to_int(row.columns[1]) != 0;
    lft.note = to_str(row.columns[2]);
    lft.updatedAt = to_ll(row.columns[3]);
    lft.shownName = to_str(row.columns[4]);
    lft.lastLoginAt = to_ll(row.columns[5]);
    lft.lastSeenAt = to_ll(row.columns[6]);
    lft.skillRating = to_int(row.columns[7]);
    lft.placementMatches = to_int(row.columns[8]);
    lft.gamesPlayed = to_int(row.columns[9]);
    return lft;
}
}  // namespace

bool TeamRepository::get_lft(unsigned long long steamId, PlayerLftRow& rowOut)
{
    rowOut = PlayerLftRow{};
    rowOut.steamId = steamId;
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kLftColumns + " FROM player_lft l" + kLftJoins +
                             " WHERE l.steam_id=?",
                         {steamId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        rowOut = lft_from_row(rows.front());
    }
    return true;
}

bool TeamRepository::set_lft(unsigned long long steamId, bool enabled, const std::string& note, long long now)
{
    return database_.execute(
        "INSERT INTO player_lft (steam_id, enabled, note, updated_at) VALUES (?,?,?,?)"
        " ON DUPLICATE KEY UPDATE enabled=VALUES(enabled), note=VALUES(note), updated_at=VALUES(updated_at)",
        {steamId, static_cast<long long>(enabled ? 1 : 0), cut_utf8_bytes(note, 120), now});
}

// Every enabled LFT player with the profile columns the Players tab shows.
bool TeamRepository::list_lft(long long now, std::vector<PlayerLftRow>& rowsOut)
{
    (void)now;
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kLftColumns + " FROM player_lft l" + kLftJoins +
                             " WHERE l.enabled=1 AND NOT EXISTS (SELECT 1 FROM team_members m WHERE m.steam_id = l.steam_id)"
                             " ORDER BY p.last_seen_at DESC LIMIT 500",
                         {}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        rowsOut.push_back(lft_from_row(row));
    }
    return true;
}

// Switches off LFT for players whose last login is older than `cutoff`.
bool TeamRepository::expire_lft(long long cutoff, long long now, int& expiredOut)
{
    expiredOut = 0;
    if (!database_.execute("UPDATE player_lft l JOIN players p ON p.steam_id = l.steam_id"
                           " SET l.enabled=0, l.updated_at=?"
                           " WHERE l.enabled=1 AND GREATEST(p.last_login_at, p.last_seen_at) < ?",
                           {now, cutoff})) {
        return false;
    }
    expiredOut = static_cast<int>(database_.affected_rows());
    return true;
}

// ---------------------------------------------------------------------------
// Availability
// ---------------------------------------------------------------------------

// The times a team can play.
bool TeamRepository::get_availability(unsigned long long teamId, std::vector<TeamAvailabilityRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT day_of_week, start_minute, end_minute FROM team_availability WHERE team_id=?"
                         " ORDER BY day_of_week, start_minute",
                         {teamId}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() < 3) {
            continue;
        }
        TeamAvailabilityRow block;
        block.dayOfWeek = to_int(row.columns[0]);
        block.startMinute = to_int(row.columns[1]);
        block.endMinute = to_int(row.columns[2]);
        rowsOut.push_back(block);
    }
    return true;
}

// Saves those times.
bool TeamRepository::replace_availability(unsigned long long teamId,
                                          const std::vector<TeamAvailabilityRow>& rows,
                                          unsigned long long setBy, long long now)
{
    if (!database_.begin_transaction()) {
        return false;
    }
    bool ok = database_.execute("DELETE FROM team_availability WHERE team_id=?", {teamId});
    for (const TeamAvailabilityRow& block : rows) {
        if (!ok) {
            break;
        }
        ok = database_.execute(
            "INSERT INTO team_availability (team_id, day_of_week, start_minute, end_minute, set_by, updated_at)"
            " VALUES (?,?,?,?,?,?)",
            {teamId, static_cast<long long>(block.dayOfWeek), static_cast<long long>(block.startMinute),
             static_cast<long long>(block.endMinute), setBy, now});
    }
    if (!ok) {
        database_.rollback();
        return false;
    }
    return database_.commit();
}

// ---------------------------------------------------------------------------
// Team seasons
// ---------------------------------------------------------------------------

namespace {
const char* const kSeasonColumns =
    "season_id, name, starts_at, ends_at, status, major_id, created_at, created_by, updated_at, updated_by";

TeamSeasonRow season_from_row(const DbRow& row)
{
    TeamSeasonRow season;
    if (row.columns.size() < 10) {
        return season;
    }
    season.seasonId = to_ull(row.columns[0]);
    season.name = to_str(row.columns[1]);
    season.startsAt = to_ll(row.columns[2]);
    season.endsAt = to_ll(row.columns[3]);
    season.status = to_str(row.columns[4]);
    season.majorId = to_ull(row.columns[5]);
    season.createdAt = to_ll(row.columns[6]);
    season.createdBy = to_ull(row.columns[7]);
    season.updatedAt = to_ll(row.columns[8]);
    season.updatedBy = to_ull(row.columns[9]);
    return season;
}
}  // namespace

bool TeamRepository::list_seasons(std::vector<TeamSeasonRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kSeasonColumns + " FROM team_seasons ORDER BY starts_at DESC, season_id DESC",
                         {}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        rowsOut.push_back(season_from_row(row));
    }
    return true;
}

bool TeamRepository::get_season(unsigned long long seasonId, TeamSeasonRow& rowOut, bool& foundOut)
{
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kSeasonColumns + " FROM team_seasons WHERE season_id=?",
                         {seasonId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        rowOut = season_from_row(rows.front());
        foundOut = true;
    }
    return true;
}

bool TeamRepository::current_season(long long now, TeamSeasonRow& rowOut, bool& foundOut)
{
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kSeasonColumns +
                             " FROM team_seasons WHERE status='running' AND starts_at<=? AND ends_at>?"
                             " ORDER BY starts_at DESC LIMIT 1",
                         {now, now}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        rowOut = season_from_row(rows.front());
        foundOut = true;
    }
    return true;
}

// The latest season by ends_at, whatever its status.
bool TeamRepository::latest_season(TeamSeasonRow& rowOut, bool& foundOut)
{
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kSeasonColumns +
                             " FROM team_seasons ORDER BY ends_at DESC, season_id DESC LIMIT 1",
                         {}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        rowOut = season_from_row(rows.front());
        foundOut = true;
    }
    return true;
}

bool TeamRepository::create_season(const std::string& name, long long startsAt, long long endsAt,
                                   const std::string& status, unsigned long long createdBy, long long now,
                                   TeamSeasonRow& rowOut, std::string& errorOut)
{
    errorOut.clear();
    if (!database_.execute(
            "INSERT INTO team_seasons (name, starts_at, ends_at, status, created_at, created_by, updated_at, updated_by)"
            " VALUES (?,?,?,?,?,?,?,?)",
            {name, startsAt, endsAt, status, now, createdBy, now, createdBy})) {
        errorOut = database_.last_error();
        return false;
    }
    bool found = false;
    if (!get_season(database_.last_insert_id(), rowOut, found) || !found) {
        errorOut = "The season was written but could not be read back.";
        return false;
    }
    return true;
}

bool TeamRepository::update_season(unsigned long long seasonId, const std::string& name, long long startsAt,
                                   long long endsAt, unsigned long long updatedBy, long long now)
{
    return database_.execute("UPDATE team_seasons SET name=?, starts_at=?, ends_at=?, updated_at=?, updated_by=? WHERE season_id=?",
                             {name, startsAt, endsAt, now, updatedBy, seasonId});
}

bool TeamRepository::set_season_status(unsigned long long seasonId, const std::string& status,
                                       unsigned long long updatedBy, long long now)
{
    return database_.execute("UPDATE team_seasons SET status=?, updated_at=?, updated_by=? WHERE season_id=?",
                             {status, now, updatedBy, seasonId});
}

bool TeamRepository::set_season_major(unsigned long long seasonId, unsigned long long majorId)
{
    return database_.execute("UPDATE team_seasons SET major_id=? WHERE season_id=?", {majorId, seasonId});
}

// ---------------------------------------------------------------------------
// The Major (10 Nov 2026)
// ---------------------------------------------------------------------------

// One row per season that had a Major, its whole state as JSON (the bracket, the
// captains' times, each match's time and result), the way the Weekly Cup keeps
// its cups. The Major's id IS the season's id.
bool TeamRepository::list_normal_seasons(int fromNumber, std::map<int, SeasonWindow>& windowsOut)
{
    windowsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT season_number, starts_at, ends_at FROM shop_seasons WHERE season_number>=?",
                         {static_cast<long long>(fromNumber)}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() < 3) {
            continue;
        }
        SeasonWindow window;
        window.number = to_int(row.columns[0]);
        window.startsAt = static_cast<std::time_t>(to_ll(row.columns[1]));
        window.endsAt = static_cast<std::time_t>(to_ll(row.columns[2]));
        windowsOut[window.number] = window;
    }
    return true;
}

bool TeamRepository::insert_major(unsigned long long seasonId, const std::string& status,
                                  const std::string& stateJson, long long now, bool& createdOut)
{
    createdOut = false;
    if (!database_.execute("INSERT IGNORE INTO majors (season_id, status, state_json, created_at, updated_at)"
                           " VALUES (?,?,?,?,?)",
                           {seasonId, status, stateJson, now, now})) {
        return false;
    }
    createdOut = database_.affected_rows() > 0;
    return true;
}

bool TeamRepository::save_major(unsigned long long seasonId, const std::string& status, const std::string& stateJson,
                                long long now)
{
    return database_.execute("UPDATE majors SET status=?, state_json=?, updated_at=? WHERE season_id=?",
                             {status, stateJson, now, seasonId});
}

bool TeamRepository::get_major(unsigned long long seasonId, std::string& stateJsonOut, std::string& statusOut,
                               bool& foundOut)
{
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT state_json, status FROM majors WHERE season_id=?", {seasonId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        stateJsonOut = to_str(rows.front().columns[0]);
        statusOut = to_str(rows.front().columns[1]);
        foundOut = true;
    }
    return true;
}

// Every Major that is not finished or cancelled: (season id, state JSON).
bool TeamRepository::list_open_majors(std::vector<std::pair<unsigned long long, std::string>>& out)
{
    out.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT season_id, state_json FROM majors WHERE status NOT IN ('finished','cancelled')"
                         " ORDER BY season_id",
                         {}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        out.emplace_back(to_ull(row.columns[0]), to_str(row.columns[1]));
    }
    return true;
}

// The newest Major of any status.
bool TeamRepository::latest_major(unsigned long long& seasonIdOut, std::string& stateJsonOut, bool& foundOut)
{
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT season_id, state_json FROM majors ORDER BY created_at DESC, season_id DESC LIMIT 1",
                         {}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        seasonIdOut = to_ull(rows.front().columns[0]);
        stateJsonOut = to_str(rows.front().columns[1]);
        foundOut = true;
    }
    return true;
}

bool TeamRepository::delete_season(unsigned long long seasonId, std::string& errorOut)
{
    errorOut.clear();
    if (!database_.execute("DELETE FROM team_seasons WHERE season_id=? AND status<>'running'", {seasonId})) {
        errorOut = database_.last_error();
        return false;
    }
    if (database_.affected_rows() == 0) {
        errorOut = "That season is running, or does not exist.";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Notifications and the Discord outbox
// ---------------------------------------------------------------------------

bool TeamRepository::add_notification(unsigned long long steamId, const std::string& kind,
                                      const std::string& title, const std::string& detail,
                                      const std::string& payload, long long now)
{
    return database_.execute(
        "INSERT INTO team_notifications (steam_id, kind, title, detail, payload, created_at) VALUES (?,?,?,?,?,?)",
        {steamId, cut_utf8_bytes(kind, 32), cut_utf8_bytes(title, 120),
         cut_utf8_bytes(detail, 240),
         cut_utf8_bytes(payload, 512), now});
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool TeamRepository::list_notifications(unsigned long long steamId, int limit,
                                        std::vector<TeamNotificationRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT notification_id, steam_id, kind, title, detail, payload, created_at, seen_at"
                         " FROM team_notifications WHERE steam_id=? ORDER BY created_at DESC, notification_id DESC LIMIT " +
                             std::to_string(limit < 1 ? 1 : (limit > 200 ? 200 : limit)),
                         {steamId}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() < 8) {
            continue;
        }
        TeamNotificationRow note;
        note.notificationId = to_ull(row.columns[0]);
        note.steamId = to_ull(row.columns[1]);
        note.kind = to_str(row.columns[2]);
        note.title = to_str(row.columns[3]);
        note.detail = to_str(row.columns[4]);
        note.payload = to_str(row.columns[5]);
        note.createdAt = to_ll(row.columns[6]);
        note.seenAt = to_ll(row.columns[7]);
        rowsOut.push_back(note);
    }
    return true;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool TeamRepository::mark_notifications_seen(unsigned long long steamId, long long now)
{
    return database_.execute("UPDATE team_notifications SET seen_at=? WHERE steam_id=? AND seen_at=0", {now, steamId});
}

bool TeamRepository::prune_notifications(long long cutoff, int& removedOut)
{
    removedOut = 0;
    if (!database_.execute("DELETE FROM team_notifications WHERE created_at<? LIMIT 5000", {cutoff})) {
        return false;
    }
    removedOut = static_cast<int>(database_.affected_rows());
    return true;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool TeamRepository::enqueue_discord(const std::string& kind, const std::string& payload, long long now)
{
    return database_.execute("INSERT INTO team_discord_outbox (kind, payload, created_at) VALUES (?,?,?)",
                             {cut_utf8_bytes(kind, 32),
                              cut_utf8_bytes(payload, 2048), now});
}

// ---------------------------------------------------------------------------
// Team matches (step 3)
// ---------------------------------------------------------------------------

namespace {

std::string join_ids(const std::vector<unsigned long long>& ids)
{
    std::string out;
    for (unsigned long long id : ids) {
        if (!out.empty()) out.push_back(',');
        out += std::to_string(id);
    }
    return out;
}

std::vector<unsigned long long> split_ids(const std::string& text)
{
    std::vector<unsigned long long> ids;
    std::string current;
    for (char c : text) {
        if (c == ',') {
            if (!current.empty()) ids.push_back(std::strtoull(current.c_str(), nullptr, 10));
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    if (!current.empty()) ids.push_back(std::strtoull(current.c_str(), nullptr, 10));
    return ids;
}

const char* const kMatchColumns =
    "m.match_id, m.team_season_id, m.team_a_id, m.team_b_id, m.map, m.rounds_a, m.rounds_b, m.winner_team_id,"
    " m.points_delta_a, m.points_delta_b, m.played_at, m.source, m.server_match_id, m.lobby_id, m.farmed,"
    " m.voided_at, m.voided_by, m.void_reason, ta.name, ta.tag, tb.name, tb.tag";
const char* const kMatchJoins =
    " LEFT JOIN teams ta ON ta.team_id = m.team_a_id LEFT JOIN teams tb ON tb.team_id = m.team_b_id";

// Reads one team match from the database.
TeamMatchRow match_from_row(const DbRow& row)
{
    TeamMatchRow match;
    if (row.columns.size() < 22) {
        return match;
    }
    match.matchId = to_ull(row.columns[0]);
    match.seasonId = to_ull(row.columns[1]);
    match.teamAId = to_ull(row.columns[2]);
    match.teamBId = to_ull(row.columns[3]);
    match.map = to_str(row.columns[4]);
    match.roundsA = to_int(row.columns[5]);
    match.roundsB = to_int(row.columns[6]);
    match.winnerTeamId = to_ull(row.columns[7]);
    match.pointsDeltaA = to_int(row.columns[8]);
    match.pointsDeltaB = to_int(row.columns[9]);
    match.playedAt = to_ll(row.columns[10]);
    match.source = to_str(row.columns[11]);
    match.serverMatchId = to_str(row.columns[12]);
    match.lobbyId = to_str(row.columns[13]);
    match.farmed = to_int(row.columns[14]) != 0;
    match.voidedAt = to_ll(row.columns[15]);
    match.voidedBy = to_ull(row.columns[16]);
    match.voidReason = to_str(row.columns[17]);
    match.teamAName = to_str(row.columns[18]);
    match.teamATag = to_str(row.columns[19]);
    match.teamBName = to_str(row.columns[20]);
    match.teamBTag = to_str(row.columns[21]);
    return match;
}

}  // namespace

// ---------------------------------------------------------------------------
// Scheduled challenges (25 Oct 2026)
// ---------------------------------------------------------------------------

namespace {

constexpr const char* kScheduledColumns =
    "challenge_id, from_team_id, to_team_id, created_by, scheduled_at, awaiting_team_id, status, note,"
    " created_at, updated_at, reminded, lobby_id";

// Reads one planned match from the database.
TeamScheduledChallengeRow scheduled_from_row(const DbRow& row)
{
    TeamScheduledChallengeRow out;
    if (row.columns.size() < 12) {
        return out;
    }
    out.challengeId = to_ull(row.columns[0]);
    out.fromTeamId = to_ull(row.columns[1]);
    out.toTeamId = to_ull(row.columns[2]);
    out.createdBy = to_ull(row.columns[3]);
    out.scheduledAt = to_ll(row.columns[4]);
    out.awaitingTeamId = to_ull(row.columns[5]);
    out.status = to_str(row.columns[6]);
    out.note = to_str(row.columns[7]);
    out.createdAt = to_ll(row.columns[8]);
    out.updatedAt = to_ll(row.columns[9]);
    out.reminded = static_cast<int>(to_ll(row.columns[10]));
    out.lobbyId = to_str(row.columns[11]);
    return out;
}

}  // namespace

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool TeamRepository::insert_scheduled_challenge(TeamScheduledChallengeRow& row)
{
    if (!database_.execute(
            "INSERT INTO team_scheduled_challenges (from_team_id, to_team_id, created_by, scheduled_at,"
            " awaiting_team_id, status, note, created_at, updated_at, reminded, lobby_id)"
            " VALUES (?,?,?,?,?,?,?,?,?,?,?)",
            {row.fromTeamId, row.toTeamId, row.createdBy, row.scheduledAt, row.awaitingTeamId, row.status,
             cut_utf8_bytes(row.note, 140), row.createdAt, row.updatedAt,
             static_cast<long long>(row.reminded), row.lobbyId})) {
        return false;
    }
    row.challengeId = database_.last_insert_id();
    return true;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool TeamRepository::update_scheduled_challenge(const TeamScheduledChallengeRow& row)
{
    return database_.execute(
        "UPDATE team_scheduled_challenges SET scheduled_at=?, awaiting_team_id=?, status=?, note=?, updated_at=?,"
        " reminded=?, lobby_id=? WHERE challenge_id=?",
        {row.scheduledAt, row.awaitingTeamId, row.status, cut_utf8_bytes(row.note, 140),
         row.updatedAt, static_cast<long long>(row.reminded), row.lobbyId, row.challengeId});
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool TeamRepository::get_scheduled_challenge(unsigned long long challengeId, TeamScheduledChallengeRow& rowOut,
                                             bool& foundOut)
{
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kScheduledColumns +
                             " FROM team_scheduled_challenges WHERE challenge_id=?",
                         {challengeId}, rows)) {
        return false;
    }
    if (rows.empty()) {
        return true;
    }
    rowOut = scheduled_from_row(rows.front());
    foundOut = rowOut.challengeId != 0;
    return true;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool TeamRepository::list_open_scheduled_challenges(std::vector<TeamScheduledChallengeRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kScheduledColumns +
                             " FROM team_scheduled_challenges WHERE status IN ('pending','accepted')"
                             " ORDER BY scheduled_at, challenge_id LIMIT 500",
                         {}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        rowsOut.push_back(scheduled_from_row(row));
    }
    return true;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool TeamRepository::list_team_scheduled_challenges(unsigned long long teamId, long long closedSince,
                                                    std::vector<TeamScheduledChallengeRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kScheduledColumns +
                             " FROM team_scheduled_challenges WHERE (from_team_id=? OR to_team_id=?)"
                             " AND (status IN ('pending','accepted') OR updated_at>=?)"
                             " ORDER BY scheduled_at, challenge_id LIMIT 50",
                         {teamId, teamId, closedSince}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        rowsOut.push_back(scheduled_from_row(row));
    }
    return true;
}

bool TeamRepository::insert_lobby(const TeamLobbyRow& lobby)
{
    return database_.execute(
        "INSERT INTO team_lobbies (lobby_id, team_a_id, team_b_id, formed_at, source, major_match_id, players_a, players_b)"
        " VALUES (?,?,?,?,?,?,?,?)"
        " ON DUPLICATE KEY UPDATE team_a_id=VALUES(team_a_id), team_b_id=VALUES(team_b_id), formed_at=VALUES(formed_at),"
        " source=VALUES(source), major_match_id=VALUES(major_match_id), players_a=VALUES(players_a), players_b=VALUES(players_b)",
        {lobby.lobbyId, lobby.teamAId, lobby.teamBId, lobby.formedAt, lobby.source, lobby.majorMatchId,
         join_ids(lobby.playersA), join_ids(lobby.playersB)});
}

// Reads one team lobby from the database.
bool TeamRepository::get_lobby(const std::string& lobbyId, TeamLobbyRow& lobbyOut, bool& foundOut)
{
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT lobby_id, team_a_id, team_b_id, formed_at, source, major_match_id, players_a, players_b"
                         " FROM team_lobbies WHERE lobby_id=?",
                         {lobbyId}, rows)) {
        return false;
    }
    if (rows.empty() || rows.front().columns.size() < 8) {
        return true;
    }
    const DbRow& row = rows.front();
    lobbyOut.lobbyId = to_str(row.columns[0]);
    lobbyOut.teamAId = to_ull(row.columns[1]);
    lobbyOut.teamBId = to_ull(row.columns[2]);
    lobbyOut.formedAt = to_ll(row.columns[3]);
    lobbyOut.source = to_str(row.columns[4]);
    lobbyOut.majorMatchId = to_ull(row.columns[5]);
    lobbyOut.playersA = split_ids(to_str(row.columns[6]));
    lobbyOut.playersB = split_ids(to_str(row.columns[7]));
    foundOut = true;
    return true;
}

bool TeamRepository::match_exists(const std::string& serverMatchId, bool& existsOut)
{
    existsOut = false;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT 1 FROM team_matches WHERE server_match_id=?", {serverMatchId}, rows)) {
        return false;
    }
    existsOut = !rows.empty();
    return true;
}

// Scored (non-farmed, non-voided) matches between two teams since `since`.
bool TeamRepository::count_pair_matches_since(unsigned long long teamA, unsigned long long teamB, long long since,
                                              int& countOut)
{
    countOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT COUNT(*) FROM team_matches WHERE played_at>=? AND voided_at=0 AND farmed=0"
                         " AND source<>'major' AND ((team_a_id=? AND team_b_id=?) OR (team_a_id=? AND team_b_id=?))",
                         {since, teamA, teamB, teamB, teamA}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        countOut = to_int(rows.front().columns[0]);
    }
    return true;
}

// Writes the match and its player lines, then recomputes both teams' season
// rows. One transaction.
bool TeamRepository::record_match(TeamMatchRow& match, const std::vector<TeamMatchPlayerRow>& players,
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
    if (!database_.execute(
            "INSERT INTO team_matches (team_season_id, team_a_id, team_b_id, map, rounds_a, rounds_b, winner_team_id,"
            " points_delta_a, points_delta_b, played_at, source, server_match_id, lobby_id, farmed)"
            " VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
            {match.seasonId, match.teamAId, match.teamBId, match.map, static_cast<long long>(match.roundsA),
             static_cast<long long>(match.roundsB), match.winnerTeamId, static_cast<long long>(match.pointsDeltaA),
             static_cast<long long>(match.pointsDeltaB), match.playedAt, match.source, match.serverMatchId,
             match.lobbyId, static_cast<long long>(match.farmed ? 1 : 0)})) {
        return fail();
    }
    match.matchId = database_.last_insert_id();
    for (const TeamMatchPlayerRow& player : players) {
        if (!database_.execute(
                "INSERT INTO team_match_players (match_id, team_id, steam_id, kills, deaths, headshots, damage,"
                " rounds_won, rounds_lost, disconnected) VALUES (?,?,?,?,?,?,?,?,?,?)",
                {match.matchId, player.teamId, player.steamId, static_cast<long long>(player.kills),
                 static_cast<long long>(player.deaths), static_cast<long long>(player.headshots),
                 static_cast<long long>(player.damage), static_cast<long long>(player.roundsWon),
                 static_cast<long long>(player.roundsLost), static_cast<long long>(player.disconnected ? 1 : 0)})) {
            return fail();
        }
    }
    if (!database_.commit()) {
        return fail();
    }
    if (match.seasonId != 0) {
        recompute_season_points(match.teamAId, match.seasonId);
        recompute_season_points(match.teamBId, match.seasonId);
    }
    return true;
}

bool TeamRepository::get_match(unsigned long long matchId, TeamMatchRow& matchOut, bool& foundOut)
{
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kMatchColumns + " FROM team_matches m" + kMatchJoins +
                             " WHERE m.match_id=?",
                         {matchId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        matchOut = match_from_row(rows.front());
        foundOut = true;
    }
    return true;
}

// Marks a match void and recomputes both teams.
bool TeamRepository::void_match(unsigned long long matchId, unsigned long long by, const std::string& reason,
                                long long now, std::string& errorOut)
{
    errorOut.clear();
    TeamMatchRow match;
    bool found = false;
    if (!get_match(matchId, match, found)) {
        errorOut = database_.last_error();
        return false;
    }
    if (!found) {
        errorOut = "That match does not exist.";
        return false;
    }
    if (match.voidedAt != 0) {
        errorOut = "That match is already void.";
        return false;
    }
    if (!database_.execute("UPDATE team_matches SET voided_at=?, voided_by=?, void_reason=? WHERE match_id=?",
                           {now, by, cut_utf8_bytes(reason, 255), matchId})) {
        errorOut = database_.last_error();
        return false;
    }
    if (match.seasonId != 0) {
        recompute_season_points(match.teamAId, match.seasonId);
        recompute_season_points(match.teamBId, match.seasonId);
    }
    return true;
}

bool TeamRepository::add_points_adjustment(unsigned long long teamId, unsigned long long seasonId, long long delta,
                                           const std::string& reason, unsigned long long actor, long long now)
{
    if (!database_.execute(
            "INSERT INTO team_points_adjustments (team_id, team_season_id, delta, reason, actor_steam_id, created_at)"
            " VALUES (?,?,?,?,?,?)",
            {teamId, seasonId, delta, cut_utf8_bytes(reason, 255), actor, now})) {
        return false;
    }
    return recompute_season_points(teamId, seasonId);
}

// team_season_points from team_matches + adjustments. Idempotent.
bool TeamRepository::recompute_season_points(unsigned long long teamId, unsigned long long seasonId)
{
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT COALESCE(SUM(CASE WHEN team_a_id=? THEN points_delta_a ELSE points_delta_b END),0),"
            " COALESCE(SUM(CASE WHEN winner_team_id=? THEN 1 ELSE 0 END),0),"
            " COALESCE(SUM(CASE WHEN winner_team_id<>0 AND winner_team_id<>? THEN 1 ELSE 0 END),0),"
            " COALESCE(SUM(CASE WHEN team_a_id=? THEN rounds_a-rounds_b ELSE rounds_b-rounds_a END),0),"
            " COUNT(*)"
            " FROM team_matches WHERE team_season_id=? AND voided_at=0 AND source<>'major'"
            " AND (team_a_id=? OR team_b_id=?)",
            {teamId, teamId, teamId, teamId, seasonId, teamId, teamId}, rows)) {
        return false;
    }
    long long points = 0;
    int wins = 0, losses = 0, roundDiff = 0, played = 0;
    if (!rows.empty() && rows.front().columns.size() >= 5) {
        points = to_ll(rows.front().columns[0]);
        wins = to_int(rows.front().columns[1]);
        losses = to_int(rows.front().columns[2]);
        roundDiff = to_int(rows.front().columns[3]);
        played = to_int(rows.front().columns[4]);
    }
    rows.clear();
    if (database_.query("SELECT COALESCE(SUM(delta),0) FROM team_points_adjustments WHERE team_id=? AND team_season_id=?",
                        {teamId, seasonId}, rows) && !rows.empty()) {
        points += to_ll(rows.front().columns[0]);
    }
    return database_.execute(
        "INSERT INTO team_season_points (team_id, team_season_id, points, wins, losses, round_diff, matches_played, updated_at)"
        " VALUES (?,?,?,?,?,?,?,?)"
        " ON DUPLICATE KEY UPDATE points=VALUES(points), wins=VALUES(wins), losses=VALUES(losses),"
        " round_diff=VALUES(round_diff), matches_played=VALUES(matches_played), updated_at=VALUES(updated_at)",
        {teamId, seasonId, points, static_cast<long long>(wins), static_cast<long long>(losses),
         static_cast<long long>(roundDiff), static_cast<long long>(played),
         static_cast<long long>(std::time(nullptr))});
}

namespace {
const char* const kPointsColumns =
    "p.team_id, p.team_season_id, p.points, p.wins, p.losses, p.round_diff, p.matches_played, p.updated_at,"
    " t.name, t.tag, t.created_at, t.disbanded_at, (SELECT COUNT(*) FROM team_members m WHERE m.team_id = t.team_id)";

// Reads one change of points from the database.
TeamSeasonPointsRow points_from_row(const DbRow& row)
{
    TeamSeasonPointsRow points;
    if (row.columns.size() < 13) {
        return points;
    }
    points.teamId = to_ull(row.columns[0]);
    points.seasonId = to_ull(row.columns[1]);
    points.points = to_ll(row.columns[2]);
    points.wins = to_int(row.columns[3]);
    points.losses = to_int(row.columns[4]);
    points.roundDiff = to_int(row.columns[5]);
    points.matchesPlayed = to_int(row.columns[6]);
    points.updatedAt = to_ll(row.columns[7]);
    points.name = to_str(row.columns[8]);
    points.tag = to_str(row.columns[9]);
    points.createdAt = to_ll(row.columns[10]);
    points.disbandedAt = to_ll(row.columns[11]);
    points.memberCount = to_int(row.columns[12]);
    return points;
}
}  // namespace

bool TeamRepository::get_season_points(unsigned long long teamId, unsigned long long seasonId,
                                       TeamSeasonPointsRow& rowOut, bool& foundOut)
{
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kPointsColumns +
                             " FROM team_season_points p JOIN teams t ON t.team_id = p.team_id"
                             " WHERE p.team_id=? AND p.team_season_id=?",
                         {teamId, seasonId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        rowOut = points_from_row(rows.front());
        foundOut = true;
    }
    return true;
}

// Every team with a row for the season, joined with the team. Unordered; the
// service sorts.
bool TeamRepository::list_season_points(unsigned long long seasonId, std::vector<TeamSeasonPointsRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    // 8 Oct 2026: every team, not only the ones with a points row. The
    // leaderboard shows a team from the day it is made ("show all teams
    // regardless of games played"), so this starts from `teams` and LEFT
    // JOINs the season's points; a team with no row reads as 0-0 with no
    // points. Disbanded teams stay only if they played this season.
    if (!database_.query(
            "SELECT t.team_id, COALESCE(p.team_season_id, 0), COALESCE(p.points, 0), COALESCE(p.wins, 0),"
            " COALESCE(p.losses, 0), COALESCE(p.round_diff, 0), COALESCE(p.matches_played, 0),"
            " COALESCE(p.updated_at, 0), t.name, t.tag, t.created_at, t.disbanded_at,"
            " (SELECT COUNT(*) FROM team_members m WHERE m.team_id = t.team_id)"
            " FROM teams t LEFT JOIN team_season_points p ON p.team_id = t.team_id AND p.team_season_id=?"
            " WHERE t.disbanded_at = 0 OR p.team_id IS NOT NULL",
            {seasonId}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        TeamSeasonPointsRow points = points_from_row(row);
        points.seasonId = seasonId;
        rowsOut.push_back(std::move(points));
    }
    return true;
}

// A team's matches, newest first; seasonId 0 = every season.
bool TeamRepository::list_matches(unsigned long long teamId, unsigned long long seasonId, int offset, int limit,
                                  std::vector<TeamMatchRow>& rowsOut, int& totalOut)
{
    rowsOut.clear();
    totalOut = 0;
    std::string where = " WHERE (m.team_a_id=? OR m.team_b_id=?)";
    std::vector<DbValue> params{teamId, teamId};
    if (seasonId != 0) {
        where += " AND m.team_season_id=?";
        params.emplace_back(seasonId);
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT COUNT(*) FROM team_matches m" + where, params, rows)) {
        return false;
    }
    if (!rows.empty()) {
        totalOut = to_int(rows.front().columns[0]);
    }
    rows.clear();
    if (!database_.query(std::string("SELECT ") + kMatchColumns + " FROM team_matches m" + kMatchJoins + where +
                             " ORDER BY m.played_at DESC, m.match_id DESC LIMIT " +
                             std::to_string(limit < 1 ? 1 : (limit > 200 ? 200 : limit)) + " OFFSET " +
                             std::to_string(offset < 0 ? 0 : offset),
                         params, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        rowsOut.push_back(match_from_row(row));
    }
    return true;
}

// How a team does on each map.
bool TeamRepository::map_stats(unsigned long long teamId, unsigned long long seasonId, std::vector<TeamMapStat>& statsOut)
{
    statsOut.clear();
    std::string where = " WHERE (team_a_id=? OR team_b_id=?) AND voided_at=0";
    std::vector<DbValue> params{teamId, teamId, teamId};
    if (seasonId != 0) {
        where += " AND team_season_id=?";
        params.emplace_back(seasonId);
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT map, COUNT(*), COALESCE(SUM(CASE WHEN winner_team_id=? THEN 1 ELSE 0 END),0)"
                         " FROM team_matches" + where + " GROUP BY map",
                         params, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() < 3) continue;
        TeamMapStat stat;
        stat.map = to_str(row.columns[0]);
        stat.games = to_int(row.columns[1]);
        stat.wins = to_int(row.columns[2]);
        statsOut.push_back(stat);
    }
    return true;
}

// How each player of a team does.
bool TeamRepository::player_stats(unsigned long long teamId, unsigned long long seasonId,
                                  std::vector<TeamPlayerStat>& statsOut)
{
    statsOut.clear();
    std::string where = " WHERE p.team_id=? AND m.voided_at=0";
    std::vector<DbValue> params{teamId};
    if (seasonId != 0) {
        where += " AND m.team_season_id=?";
        params.emplace_back(seasonId);
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT p.steam_id, COUNT(*), SUM(p.kills), SUM(p.deaths), SUM(p.headshots), SUM(p.damage),"
                         " SUM(p.rounds_won + p.rounds_lost)"
                         " FROM team_match_players p JOIN team_matches m ON m.match_id = p.match_id" + where +
                         " GROUP BY p.steam_id",
                         params, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() < 7) continue;
        TeamPlayerStat stat;
        stat.steamId = to_ull(row.columns[0]);
        stat.matches = to_int(row.columns[1]);
        stat.kills = to_int(row.columns[2]);
        stat.deaths = to_int(row.columns[3]);
        stat.headshots = to_int(row.columns[4]);
        stat.damage = to_int(row.columns[5]);
        stat.rounds = to_int(row.columns[6]);
        statsOut.push_back(stat);
    }
    return true;
}

// Every player line of one match (both sides), for the match page.
bool TeamRepository::list_match_players(unsigned long long matchId, std::vector<TeamMatchPlayerRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT match_id, team_id, steam_id, kills, deaths, headshots, damage, rounds_won, rounds_lost,"
                         " disconnected FROM team_match_players WHERE match_id=? ORDER BY team_id, kills DESC, steam_id",
                         {matchId}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() < 10) continue;
        TeamMatchPlayerRow player;
        player.matchId = to_ull(row.columns[0]);
        player.teamId = to_ull(row.columns[1]);
        player.steamId = to_ull(row.columns[2]);
        player.kills = to_int(row.columns[3]);
        player.deaths = to_int(row.columns[4]);
        player.headshots = to_int(row.columns[5]);
        player.damage = to_int(row.columns[6]);
        player.roundsWon = to_int(row.columns[7]);
        player.roundsLost = to_int(row.columns[8]);
        player.disconnected = to_int(row.columns[9]) != 0;
        rowsOut.push_back(player);
    }
    return true;
}

// What a match did to each player's rating.
bool TeamRepository::elo_changes_for_match(const std::string& serverMatchId,
                                           std::map<unsigned long long, EloChange>& changesOut)
{
    changesOut.clear();
    if (serverMatchId.empty()) {
        return true;
    }
    std::vector<DbRow> rows;
    // elo_history is EloService's table on the same database; a missing
    // column set on an old host reads as no changes, never as a failure.
    if (!database_.query("SELECT steam_id, elo_before, elo_after, elo_delta, was_placement_match"
                         " FROM elo_history WHERE match_id=?",
                         {serverMatchId}, rows)) {
        return true;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() < 5) continue;
        EloChange change;
        change.before = to_int(row.columns[1]);
        change.after = to_int(row.columns[2]);
        change.delta = to_int(row.columns[3]);
        change.placement = to_int(row.columns[4]) != 0;
        changesOut[to_ull(row.columns[0])] = change;
    }
    return true;
}

// played_at of the team's matches since `since` (for the activity heatmap).
bool TeamRepository::played_at_since(unsigned long long teamId, long long since, std::vector<long long>& timesOut)
{
    timesOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT played_at FROM team_matches WHERE (team_a_id=? OR team_b_id=?) AND voided_at=0"
                         " AND played_at>=? ORDER BY played_at DESC LIMIT 2000",
                         {teamId, teamId, since}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        timesOut.push_back(to_ll(row.columns[0]));
    }
    return true;
}

// The newest scored match involving any of `steamIds`' teams, if played after
// `since`.
bool TeamRepository::latest_match_for_team(unsigned long long teamId, long long since, TeamMatchRow& matchOut,
                                           bool& foundOut)
{
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kMatchColumns + " FROM team_matches m" + kMatchJoins +
                             " WHERE (m.team_a_id=? OR m.team_b_id=?) AND m.played_at>=?"
                             " ORDER BY m.played_at DESC, m.match_id DESC LIMIT 1",
                         {teamId, teamId, since}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        matchOut = match_from_row(rows.front());
        foundOut = true;
    }
    return true;
}

// ---------------------------------------------------------------------------
// League rewards (8 Oct 2026)
// ---------------------------------------------------------------------------

namespace {

const char* const kRewardTierColumns =
    "kind, placement, cheap, medium, expensive, money_cents, items_json, updated_at, updated_by, pool_percent";

TeamRewardTier reward_tier_from_row(const DbRow& row)
{
    TeamRewardTier tier;
    if (row.columns.size() < 9) {
        return tier;
    }
    tier.kind = to_str(row.columns[0]);
    tier.placement = to_int(row.columns[1]);
    tier.cheap = to_int(row.columns[2]);
    tier.medium = to_int(row.columns[3]);
    tier.expensive = to_int(row.columns[4]);
    tier.moneyCents = to_ll(row.columns[5]);
    tier.items = decode_team_reward_items(to_str(row.columns[6]));
    tier.updatedAt = to_ll(row.columns[7]);
    tier.updatedBy = to_ull(row.columns[8]);
    tier.poolPercent = row.columns.size() > 9 ? to_int(row.columns[9]) : 0;
    return tier;
}

const char* const kRewardGrantColumns =
    "team_season_id, kind, steam_id, team_id, placement, money_cents, cases_json, items_json,"
    " items_granted, money_credited, error, created_at, completed_at, items_tried_at, needs_admin";

// Reads one team reward from the database.
TeamRewardGrantRow reward_grant_from_row(const DbRow& row)
{
    TeamRewardGrantRow grant;
    if (row.columns.size() < 15) {
        return grant;
    }
    grant.seasonId = to_ull(row.columns[0]);
    grant.kind = to_str(row.columns[1]);
    grant.steamId = to_ull(row.columns[2]);
    grant.teamId = to_ull(row.columns[3]);
    grant.placement = to_int(row.columns[4]);
    grant.moneyCents = to_ll(row.columns[5]);
    grant.casesJson = to_str(row.columns[6]);
    grant.itemsJson = to_str(row.columns[7]);
    grant.itemsGranted = to_int(row.columns[8]) != 0;
    grant.moneyCredited = to_int(row.columns[9]) != 0;
    grant.error = to_str(row.columns[10]);
    grant.createdAt = to_ll(row.columns[11]);
    grant.completedAt = to_ll(row.columns[12]);
    grant.itemsTriedAt = to_ll(row.columns[13]);
    grant.needsAdmin = to_int(row.columns[14]) != 0;
    return grant;
}

}  // namespace

// The placements of one table (`league` | `major`), by placement.
bool TeamRepository::list_reward_tiers(const std::string& kind, std::vector<TeamRewardTier>& tiersOut)
{
    tiersOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kRewardTierColumns +
                             " FROM team_reward_tiers WHERE kind=? ORDER BY placement",
                         {kind}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        tiersOut.push_back(reward_tier_from_row(row));
    }
    return true;
}

// Replaces every row of `kind` with `tiers`, in one transaction.
bool TeamRepository::replace_reward_tiers(const std::string& kind, const std::vector<TeamRewardTier>& tiers,
                                          unsigned long long by, long long now, std::string& errorOut)
{
    errorOut.clear();
    if (!database_.begin_transaction()) {
        errorOut = database_.last_error();
        return false;
    }
    if (!database_.execute("DELETE FROM team_reward_tiers WHERE kind=?", {kind})) {
        errorOut = database_.last_error();
        database_.rollback();
        return false;
    }
    for (const TeamRewardTier& tier : tiers) {
        if (!database_.execute(
                "INSERT INTO team_reward_tiers (kind, placement, cheap, medium, expensive, money_cents,"
                " items_json, updated_at, updated_by, pool_percent) VALUES (?,?,?,?,?,?,?,?,?,?)",
                {kind, static_cast<long long>(tier.placement), static_cast<long long>(tier.cheap),
                 static_cast<long long>(tier.medium), static_cast<long long>(tier.expensive), tier.moneyCents,
                 encode_team_reward_items(tier.items), now, by, static_cast<long long>(tier.poolPercent)})) {
            errorOut = database_.last_error();
            database_.rollback();
            return false;
        }
    }
    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// INSERT IGNORE, then read back: afterwards `rowInOut` is the STORED row, which
// on a retry carries the roll and the flags of the first attempt.
bool TeamRepository::claim_reward_grant(TeamRewardGrantRow& rowInOut, bool& insertedOut)
{
    insertedOut = false;
    if (!database_.execute(
            "INSERT IGNORE INTO team_reward_grants (team_season_id, kind, steam_id, team_id, placement,"
            " money_cents, cases_json, items_json, items_granted, money_credited, error, created_at, completed_at)"
            " VALUES (?,?,?,?,?,?,?,?,0,0,'',?,0)",
            {rowInOut.seasonId, rowInOut.kind, rowInOut.steamId, rowInOut.teamId,
             static_cast<long long>(rowInOut.placement), rowInOut.moneyCents, rowInOut.casesJson,
             rowInOut.itemsJson, rowInOut.createdAt})) {
        return false;
    }
    insertedOut = database_.affected_rows() > 0;
    std::vector<DbRow> rows;
    if (!database_.query(std::string("SELECT ") + kRewardGrantColumns +
                             " FROM team_reward_grants WHERE team_season_id=? AND kind=? AND steam_id=?",
                         {rowInOut.seasonId, rowInOut.kind, rowInOut.steamId}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        rowInOut = reward_grant_from_row(rows.front());
    }
    return true;
}

bool TeamRepository::update_reward_grant(const TeamRewardGrantRow& row)
{
    return database_.execute(
        "UPDATE team_reward_grants SET placement=?, money_cents=?, cases_json=?, items_json=?, items_granted=?,"
        " money_credited=?, error=?, completed_at=?, items_tried_at=?, needs_admin=?"
        " WHERE team_season_id=? AND kind=? AND steam_id=?",
        {static_cast<long long>(row.placement), row.moneyCents, row.casesJson, row.itemsJson,
         static_cast<long long>(row.itemsGranted ? 1 : 0), static_cast<long long>(row.moneyCredited ? 1 : 0),
         cut_utf8_bytes(row.error, 255), row.completedAt, row.itemsTriedAt,
         static_cast<long long>(row.needsAdmin ? 1 : 0), row.seasonId, row.kind, row.steamId});
}

// Every ledger row of a season; `kind` empty = both tables.
bool TeamRepository::list_reward_grants(unsigned long long seasonId, const std::string& kind,
                                        std::vector<TeamRewardGrantRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    std::string sql = std::string("SELECT ") + kRewardGrantColumns + " FROM team_reward_grants WHERE team_season_id=?";
    std::vector<DbValue> params{seasonId};
    if (!kind.empty()) {
        sql += " AND kind=?";
        params.emplace_back(kind);
    }
    sql += " ORDER BY kind, placement, team_id, steam_id";
    if (!database_.query(sql, params, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        rowsOut.push_back(reward_grant_from_row(row));
    }
    return true;
}

// ---------------------------------------------------------------------------
// The wipe
// ---------------------------------------------------------------------------

// Empties every team-mode table except team_config. One transaction.
bool TeamRepository::wipe_all(TeamWipeSummary& summaryOut, std::string& errorOut)
{
    errorOut.clear();
    summaryOut = TeamWipeSummary{};
    const auto count = [this](const char* sql, long long& out) {
        std::vector<DbRow> rows;
        if (database_.query(sql, {}, rows) && !rows.empty()) {
            out = to_ll(rows.front().columns[0]);
        }
    };
    count("SELECT COUNT(*) FROM teams", summaryOut.teams);
    count("SELECT COUNT(*) FROM team_members", summaryOut.members);
    count("SELECT COUNT(*) FROM team_join_requests", summaryOut.requests);
    count("SELECT COUNT(*) FROM team_invites", summaryOut.invites);
    count("SELECT COUNT(*) FROM team_seasons", summaryOut.seasons);
    count("SELECT COUNT(*) FROM team_notifications", summaryOut.notifications);

    if (!database_.begin_transaction()) {
        errorOut = database_.last_error();
        return false;
    }
    // Every table but team_config, which holds the gate itself. Tables that
    // later steps add (matches, majors) are wiped by the same list once they
    // exist; a DELETE against a table that is not there yet is skipped, not
    // fatal, so this stays correct across partial deployments.
    static const char* const kWipeTables[] = {
        "team_members", "team_membership_log", "team_join_requests", "team_invites", "team_cooldowns",
        "player_lft", "team_availability", "team_notifications", "team_discord_outbox", "team_logos",
        "team_lobbies", "team_scheduled_challenges", "team_match_players", "team_points_adjustments",
        "team_matches", "team_season_points", "team_reward_grants", "major_match_maps", "major_match_messages",
        "major_match_lobby", "major_matches", "majors", "team_seasons", "teams",
        "league_lobby_sides", "league_results", "league_scores", "league_lobby_ends",
    };
    for (const char* table : kWipeTables) {
        std::vector<DbRow> exists;
        if (!database_.query("SELECT 1 FROM information_schema.tables WHERE table_schema = DATABASE() AND table_name = ?",
                             {std::string(table)}, exists)) {
            errorOut = database_.last_error();
            database_.rollback();
            return false;
        }
        if (exists.empty()) {
            continue;
        }
        if (!database_.execute(std::string("DELETE FROM ") + table)) {
            errorOut = database_.last_error();
            database_.rollback();
            return false;
        }
        if (std::string(table) == "team_matches") {
            summaryOut.matches = static_cast<long long>(database_.affected_rows());
        } else if (std::string(table) == "majors") {
            summaryOut.majors = static_cast<long long>(database_.affected_rows());
        }
    }
    // 24 Dec 2026: the seasons are gone, so are their "closing" marks.
    if (!database_.execute("DELETE FROM team_config WHERE config_key LIKE 'league!_season!_close!_%' ESCAPE '!'")) {
        errorOut = database_.last_error();
        database_.rollback();
        return false;
    }
    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

}  // namespace cs
