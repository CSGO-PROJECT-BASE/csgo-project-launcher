// Wipes the players' items and ratings once, for a fresh start. It only runs
// with a full typed sentence (--launch-reset). What other files may use from
// here is listed in launch_reset.hpp.

#include "csgo_project/launch_reset.hpp"

#include "csgo_project/host_instance.hpp"
#include "csgo_project/database_manager.hpp"
#include "csgo_project/database_settings.hpp"
#include "csgo_project/launcher_log.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdio>
#include <ctime>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>

namespace cs {

namespace {

// The token an operator has to type in full. Long enough that it cannot be
// produced by a slip, and a sentence rather than "yes" so the command line
// that did this reads, in a shell history, like what it was.
constexpr const char* kConfirmToken = "WIPE-THE-BETA";

// The launcher's own instance mutex; the host's is in host_instance.hpp, and
// the database host may be running as either. Mirrors main.cpp; keep in step.
constexpr wchar_t kLauncherInstanceMutexName[] = L"Local\\CsgoProjectLauncherSingleInstance";

// Mirrors host_runtime.cpp's ensure_console: a GUI-subsystem binary has no
// stdio until it asks for some, and this command's entire output is stdio.
void ensure_console()
{
    if (!AttachConsole(ATTACH_PARENT_PROCESS) && !AllocConsole()) {
        return;
    }
    FILE* stream = nullptr;
    freopen_s(&stream, "CONOUT$", "w", stdout);
    freopen_s(&stream, "CONOUT$", "w", stderr);
}

void say(const std::string& line)
{
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
    log_info("launch-reset", line);
}

std::filesystem::path module_directory_local()
{
    wchar_t buffer[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (length == 0) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(buffer).parent_path();
}

/**
 * Takes a named mutex and reports whether somebody else already held it.
 * Held for the life of the command so a host started halfway through the
 * wipe is refused by main() the same way a second launcher is.
 */
class MutexClaim {
public:
    explicit MutexClaim(const wchar_t* name)
    {
        handle_ = CreateMutexW(nullptr, TRUE, name);
        alreadyHeld_ = handle_ != nullptr && GetLastError() == ERROR_ALREADY_EXISTS;
    }
    ~MutexClaim()
    {
        if (handle_ != nullptr) {
            if (!alreadyHeld_) {
                ReleaseMutex(handle_);
            }
            CloseHandle(handle_);
        }
    }
    MutexClaim(const MutexClaim&) = delete;
    MutexClaim& operator=(const MutexClaim&) = delete;
    bool already_held() const { return alreadyHeld_; }

private:
    HANDLE handle_ = nullptr;
    bool alreadyHeld_ = false;
};

/** One table (or one filtered slice of it) the wipe empties, with its count. */
struct WipeStep {
    const char* label;
    const char* countSql;
    const char* deleteSql;
};

// THE ORDER IS THE FOREIGN-KEY ORDER, children before parents, and nothing here
// relies on ON DELETE CASCADE: a cascade that exists on one host's schema and
// not another's is exactly the kind of difference that turns a wipe into a
// half-wipe. Every table that references item_instances or trade_history is
// emptied by name before the table it points at.
//
// What is NOT here is the point: players, friends, player_blocks, player_default_equips
// (stock-weapon loadout choices, not items), admin_whitelist, admin_audit_log,
// player_bans, invite_codes, invite_redemptions, player_reports, shop_seasons,
// shop_rotation, shop_flash_rounds (stock resets below), season_reward_tiers,
// season_reward_bands, mission_rewards, host_settings, economy_epoch,
// item_definitions.
const WipeStep kWipeSteps[] = {
    // Trades. Contents snapshots and offered items point at both a trade and
    // an item, so they go before either.
    {"trade unit-content snapshots", "SELECT COUNT(*) FROM trade_unit_contents",
     "DELETE FROM trade_unit_contents"},
    {"trade items", "SELECT COUNT(*) FROM trade_items", "DELETE FROM trade_items"},
    {"trades", "SELECT COUNT(*) FROM trade_history", "DELETE FROM trade_history"},
    // The Looking-for board and the not-for-trade list describe inventories
    // that are about to be empty. player_blocks is NOT here: a block is the
    // same kind of record as a friendship or a ban, and those stay.
    {"looking-for entries", "SELECT COUNT(*) FROM trade_wants", "DELETE FROM trade_wants"},
    {"not-for-trade marks", "SELECT COUNT(*) FROM trade_no_offers", "DELETE FROM trade_no_offers"},

    // Items. History, stickers, loadout slots and inventory rows all point at
    // item_instances; storage_units is pointed at by inventories (SET NULL),
    // so it goes after inventories and before item_instances.
    {"ownership history rows", "SELECT COUNT(*) FROM ownership_history",
     "DELETE FROM ownership_history"},
    {"stickers", "SELECT COUNT(*) FROM item_stickers", "DELETE FROM item_stickers"},
    {"equipped loadout slots", "SELECT COUNT(*) FROM player_loadouts",
     "DELETE FROM player_loadouts"},
    // 30 Nov 2026: the loadouts a player has switched away from. They name
    // items by id and every item is about to go, so they are emptied too
    // (nothing points at this table, so its place in the order is free).
    {"saved loadouts", "SELECT COUNT(*) FROM player_loadout_sets",
     "DELETE FROM player_loadout_sets"},
    {"inventory rows", "SELECT COUNT(*) FROM inventories", "DELETE FROM inventories"},
    {"storage units", "SELECT COUNT(*) FROM storage_units", "DELETE FROM storage_units"},
    {"items", "SELECT COUNT(*) FROM item_instances", "DELETE FROM item_instances"},

    // The shop's beta sales. The rounds themselves stay (they are config); the
    // per-unit purchase records go, and the stock counters are reset below.
    {"flash-round purchases", "SELECT COUNT(*) FROM shop_flash_purchases",
     "DELETE FROM shop_flash_purchases"},

    // Money and its ledgers. wallet_ledger holds every credit ever made,
    // including every mission claim -- emptying it is what lets everybody
    // claim the board again from scratch.
    {"season reward grants", "SELECT COUNT(*) FROM season_reward_grants",
     "DELETE FROM season_reward_grants"},
    {"season reward runs", "SELECT COUNT(*) FROM season_reward_runs",
     "DELETE FROM season_reward_runs"},
    {"wallet ledger entries (incl. mission claims)", "SELECT COUNT(*) FROM wallet_ledger",
     "DELETE FROM wallet_ledger"},

    // Ratings and match history. player_elo going too is what puts everybody
    // back into placements; elo_history going is what makes matches played,
    // matches won and every mission's progress read zero.
    {"match results (elo_history)", "SELECT COUNT(*) FROM elo_history",
     "DELETE FROM elo_history"},
    {"skill ratings (player_elo)", "SELECT COUNT(*) FROM player_elo", "DELETE FROM player_elo"},
    {"Wingman skill ratings (player_elo_wingman)", "SELECT COUNT(*) FROM player_elo_wingman",
     "DELETE FROM player_elo_wingman"},

    // The admin feeds. Beta noise: every unbox the mint ledger recorded and
    // every alert the integrity table raised happened to items that no longer
    // exist.
    {"mint events", "SELECT COUNT(*) FROM mint_events", "DELETE FROM mint_events"},
    {"integrity alerts", "SELECT COUNT(*) FROM integrity_events", "DELETE FROM integrity_events"},
};

long long count_rows(DatabaseManager& database, const char* sql, bool& okOut)
{
    std::vector<DbRow> rows;
    if (!database.query(sql, {}, rows) || rows.empty() || rows.front().columns.empty() ||
        !rows.front().columns[0]) {
        okOut = false;
        return 0;
    }
    return std::strtoll(rows.front().columns[0]->c_str(), nullptr, 10);
}

}  // namespace

bool wants_launch_reset(const std::vector<std::string>& arguments)
{
    for (const std::string& argument : arguments) {
        if (argument == "--launch-reset" || argument == "-launch-reset" ||
            argument == "/launch-reset") {
            return true;
        }
    }
    return false;
}

// Runs it. Returns the process exit code: 0 for a completed wipe or a clean dry
// run, non-zero for a refusal or a failure. Everything it has to say goes to the
// console (attached or created) and the launcher log.
int run_launch_reset(const std::vector<std::string>& arguments)
{
    ensure_console();

    bool confirmed = false;
    for (const std::string& argument : arguments) {
        if (argument == std::string("--confirm=") + kConfirmToken) {
            confirmed = true;
        }
    }

    say("CS:GO Project launch reset" + std::string(confirmed ? "" : " (DRY RUN)"));
    say("");

    // The host must not be running. It keeps inventories in memory and writes
    // them back, which would resurrect part of what this deletes. Both names
    // are tried because the database host may be either process.
    MutexClaim launcherClaim(kLauncherInstanceMutexName);
    // The host's is for the whole machine, so one in another login counts too.
    HostInstance hostClaim;
    if (launcherClaim.already_held()
        || hostClaim.acquire(std::chrono::milliseconds(0)) != HostInstance::Result::Acquired) {
        say("REFUSED: a CS:GO Project launcher or host is running on this machine. "
            "Stop it first -- a live host would write its in-memory inventories back "
            "over the wipe.");
        return 2;
    }

    const std::filesystem::path configPath = module_directory_local() / "csgo_project_db.cfg";
    DatabaseSettings settings = load_database_settings(configPath);
    if (!settings.enabled) {
        say("REFUSED: " + configPath.u8string() +
            " is missing or not enabled. This command runs on the database host, beside "
            "its config -- it does not go through the service.");
        return 2;
    }

    // AN HOUR, NOT FOUR SECONDS. DatabaseManager::connect applies the config's
    // connect timeout to reads and writes as well, and the host's default is
    // four seconds -- right for a request that must not stall a player, and
    // exactly wrong for a single DELETE over a quarter of a million items
    // that the first real run of this command timed out on ("Lost connection
    // to server during query", rolled back, nothing changed). This command
    // has nobody waiting on it but the operator watching the console.
    settings.connectTimeoutSeconds = 3600;
    DatabaseManager database;
    if (!database.connect(settings)) {
        say("REFUSED: could not connect to " + settings.host + ":" + std::to_string(settings.port) +
            "/" + settings.database + " -- " + database.last_error());
        return 2;
    }
    say("Connected to " + settings.host + ":" + std::to_string(settings.port) + "/" +
        settings.database + ".");
    say("");

    // What would go, counted first and printed whether or not this is the
    // real thing. A dry run is these lines; the real run is these lines and
    // then the deletes.
    bool countsOk = true;
    std::vector<long long> counts;
    counts.reserve(sizeof(kWipeSteps) / sizeof(kWipeSteps[0]));
    long long totalRows = 0;
    for (const WipeStep& step : kWipeSteps) {
        bool ok = true;
        const long long count = count_rows(database, step.countSql, ok);
        if (!ok) {
            say("  ?  " + std::string(step.label) + " -- could not count: " + database.last_error());
            countsOk = false;
        } else {
            say("  " + std::to_string(count) + "  " + step.label);
        }
        counts.push_back(count);
        totalRows += count;
    }
    bool playersOk = true;
    const long long players = count_rows(database, "SELECT COUNT(*) FROM players", playersOk);
    bool richOk = true;
    const long long richPlayers =
        count_rows(database, "SELECT COUNT(*) FROM players WHERE wallet_balance_cents <> 2500",
                   richOk);
    say("");
    say("  " + std::to_string(players) + " player accounts KEPT; " + std::to_string(richPlayers) +
        " wallet(s) reset to $25.00; every inventory version bumped so launchers re-sync.");
    say("  Kept as they are: friends, bios, bans, invite codes, reports, the audit log, "
        "seasons, the shop, the reward table, mission rewards, host settings.");
    say("");

    if (!countsOk || !playersOk) {
        say("REFUSED: not every table could be counted, so the wipe would not be the one "
            "described above. Fix the schema (start the host once) and run again.");
        return 3;
    }

    if (!confirmed) {
        say("Nothing was changed. To do this for real, stop the host, take a backup"
            " (mysqldump), and run:");
        say("");
        say("    CsgoProjectAdminLauncher.exe --launch-reset --confirm=" +
            std::string(kConfirmToken));
        say("");
        return 0;
    }

    // ONE TRANSACTION. Either the community is clean or it is exactly as it
    // was; there is no state in between for a launcher to sync against.
    say("Wiping " + std::to_string(totalRows) + " rows in one transaction. This can take a few "
        "minutes on a large table; every step is announced as it starts.");
    if (!database.begin_transaction()) {
        say("FAILED: could not open a transaction -- " + database.last_error());
        return 4;
    }
    const auto fail = [&database](const std::string& what) {
        const std::string error = database.last_error();
        database.rollback();
        say("FAILED at " + what + " -- " + error);
        say("Rolled back. Nothing was changed.");
        return 4;
    };

    for (std::size_t index = 0; index < sizeof(kWipeSteps) / sizeof(kWipeSteps[0]); ++index) {
        const WipeStep& step = kWipeSteps[index];
        // Said BEFORE each delete, because the big ones take a while and a
        // console that has gone quiet for two minutes reads as hung.
        say("  deleting " + std::string(step.label) + " (" + std::to_string(counts[index]) +
            ")...");
        if (!database.execute(step.deleteSql)) {
            return fail(step.label);
        }
    }
    // Flash rounds keep their schedule and lose their sales.
    if (!database.execute("UPDATE shop_flash_rounds SET stock_sold = 0")) {
        return fail("flash-round stock reset");
    }
    // The wallet, and the version. The version is BUMPED rather than zeroed:
    // a launcher compares it with the one it last saw, and "newer than mine"
    // is what makes it adopt the host's (now empty) inventory instead of
    // pushing its cached one back. wallet_credits is the retired column; it
    // is reset too so nothing that still reads it disagrees.
    if (!database.execute("UPDATE players SET wallet_balance_cents = 2500, wallet_credits = 2500,"
                          " inventory_version = inventory_version + 1")) {
        return fail("wallet reset");
    }
    // Written down, in the same transaction, by actor 0 (the system): the one
    // event in this community's history that explains why nothing predates
    // launch day.
    std::ostringstream detail;
    detail << "launch reset: " << totalRows << " rows";
    for (std::size_t index = 0; index < counts.size(); ++index) {
        if (counts[index] > 0) {
            detail << "; " << kWipeSteps[index].label << "=" << counts[index];
        }
    }
    std::string detailText = detail.str();
    if (detailText.size() > 1024) {
        detailText.resize(1024);
    }
    if (!database.execute("INSERT INTO admin_audit_log (actor_steam_id, action, target_steam_id,"
                          " detail, created_at) VALUES (0, 'launch_reset', 0, ?, ?)",
                          {detailText, static_cast<long long>(std::time(nullptr))})) {
        return fail("audit log");
    }
    if (!database.commit()) {
        say("FAILED: commit -- " + database.last_error());
        return 4;
    }

    say("Done. The community is at launch state.");
    say("Start the host again. Players pick up the empty inventory and the $25.00 wallet the "
        "next time their launcher syncs; anyone already signed in should restart it.");
    return 0;
}

}  // namespace cs
