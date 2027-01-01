// ---------------------------------------------------------------------------
// The record of every launcher sign-in given out. See account_claims.hpp.
// ---------------------------------------------------------------------------

#include "csgo_project/account_claims.hpp"

#include "csgo_project/database_manager.hpp"
#include "csgo_project/identity_tickets.hpp"

#include <atomic>
#include <vector>

namespace cs {
namespace account_claim {

namespace {

std::atomic<bool> tableReady{false};

const char* const kTable =
    "CREATE TABLE IF NOT EXISTS account_claims ("
    " claim_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " claimed_at BIGINT NOT NULL DEFAULT 0,"
    " proof VARCHAR(8) NOT NULL DEFAULT '' COMMENT 'none | steam | staff | vps',"
    " account_before VARCHAR(8) NOT NULL DEFAULT '' COMMENT 'new | empty | other | same',"
    " outcome VARCHAR(8) NOT NULL DEFAULT '' COMMENT 'given | refused',"
    " why VARCHAR(40) NOT NULL DEFAULT '',"
    " is_admin TINYINT(1) NOT NULL DEFAULT 0,"
    " install_id VARCHAR(64) NOT NULL DEFAULT '' COMMENT 'as the launcher said, so a hint',"
    " launcher_version VARCHAR(32) NOT NULL DEFAULT '',"
    " peer_address VARCHAR(64) NOT NULL DEFAULT '' COMMENT 'wiped after keep_address_days',"
    " PRIMARY KEY (claim_id),"
    " KEY ix_account_claims_steam (steam_id, claimed_at),"
    " KEY ix_account_claims_at (claimed_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci";

const char* const kSettingsTable =
    "CREATE TABLE IF NOT EXISTS account_claim_settings ("
    " settings_id TINYINT UNSIGNED NOT NULL,"
    " file_text TEXT NOT NULL,"
    " saved_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (settings_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci";

}  // namespace

// The settings last read without a mistake, kept in the database so a lost or
// broken file does not quietly go back to the first step, also after a restart.
bool load_last_good(DatabaseManager& database, Settings& settingsOut, bool& foundOut, std::string& errorOut)
{
    foundOut = false;
    std::vector<DbRow> rows;
    if (!database.execute(kSettingsTable) ||
        !database.query("SELECT file_text FROM account_claim_settings WHERE settings_id = 1", {}, rows)) {
        errorOut = database.last_error();
        return false;
    }
    if (!rows.empty()) {
        std::string problem;
        const Settings kept = parse_settings(rows.front().columns[0].value_or(""), &problem);
        if (problem.empty()) {
            settingsOut = kept;
            foundOut = true;
        }
    }
    return true;
}

bool save_last_good(DatabaseManager& database, const Settings& settings, std::time_t now, std::string& errorOut)
{
    if (!database.execute("REPLACE INTO account_claim_settings (settings_id, file_text, saved_at) VALUES (1, ?, ?)",
                          {settings_file(settings), static_cast<long long>(now)})) {
        errorOut = database.last_error();
        return false;
    }
    return true;
}

// Saves who an account belongs to.
bool save_record(DatabaseManager& database, const Record& record, std::time_t now, std::string& errorOut)
{
    errorOut.clear();
    if (!tableReady.load()) {
        if (!database.execute(kTable)) {
            errorOut = database.last_error();
            return false;
        }
        tableReady.store(true);
    }
    using identity_tickets::clean_text;
    if (!database.execute("INSERT INTO account_claims (steam_id, claimed_at, proof, account_before, outcome, why,"
                          " is_admin, install_id, launcher_version, peer_address) VALUES (?,?,?,?,?,?,?,?,?,?)",
                          {record.steamId, static_cast<long long>(now), record.proof, record.before, record.outcome,
                           clean_text(record.why, 40), static_cast<long long>(record.admin ? 1 : 0),
                           clean_text(record.installId, 64), clean_text(record.launcherVersion, 32),
                           clean_text(record.address, 64)})) {
        errorOut = database.last_error();
        return false;
    }
    return true;
}

void wipe_old_addresses(DatabaseManager& database, int keepAddressDays, std::time_t now)
{
    // Unlock requests too. A day at least: the hour's count needs them.
    std::string error;
    if (identity_tickets::ensure_tables(database, error)) {
        database.execute("UPDATE identity_tickets SET peer_address = '' WHERE created_at < ? AND peer_address <> ''"
                         " LIMIT 5000",
                         {static_cast<long long>(now) - (keepAddressDays > 1 ? keepAddressDays : 1) * 86400LL});
    }
    if (!tableReady.load()) {
        return;  // nobody has claimed anything since the host started
    }
    database.execute("UPDATE account_claims SET peer_address = '' WHERE claimed_at < ? AND peer_address <> ''"
                     " LIMIT 5000",
                     {static_cast<long long>(now) - static_cast<long long>(keepAddressDays) * 86400LL});
}

}  // namespace account_claim
}  // namespace cs
