// Host upkeep: float medals in the background and the dead item clear-out.
// See include/csgo_project/host_upkeep.hpp for what and why.
#include "csgo_project/host_upkeep.hpp"
#include "csgo_project/cheat_refunds.hpp"

#include "csgo_project/inventory_repository.hpp"
#include "csgo_project/report_chat.hpp"
#include "csgo_project/steam_pictures.hpp"
#include "csgo_project/stats_service.hpp"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace cs {

namespace {

constexpr std::size_t kMedalBatch = 25;       // skins ranked per statement
constexpr std::size_t kMedalWriteRows = 200;  // medal rows written per statement
// 8 Nov 2026: the clear-out was far too hungry. With 1000 items a step and a
// rest only as long as the step, the first evening removed over half a
// million items in ten minutes, and the deletes queued up behind the players'
// own requests. Now a quarter of the step, a rest of at least two seconds and
// three times the step, and a long rest whenever a step was slow, because a
// slow step means the database is busy with players.
constexpr auto kMedalPause = std::chrono::milliseconds(100);
constexpr auto kDeadPauseMin = std::chrono::seconds(2);
constexpr int kDeadPauseTimesStep = 3;
constexpr auto kDeadSlowStep = std::chrono::milliseconds(1500);
constexpr auto kDeadBusyPause = std::chrono::seconds(30);
// The upkeep's own connection may wait this long for one statement. Its jobs
// run in the background on purpose; the players' connections keep their short
// timeout.
constexpr int kUpkeepReadTimeoutSeconds = 600;
constexpr auto kSliceLength = std::chrono::minutes(10);
// 8 Nov 2026 (evening speed check): the index that lets the float medals read
// only a small index instead of every row of the 19 GB item table. Added once,
// in the quiet hours, on its own connection that may wait this long.
constexpr const char* kFloatIndexName = "ix_item_instances_float";
constexpr int kFloatIndexTimeoutSeconds = 4 * 3600;
constexpr long long kFloatIndexRetrySeconds = 20 * 3600;
// 16 Dec 2026: the clear-out no longer waits a day between scans; the gap is
// clear_rescan_minutes in the settings (30 by default).
// 14 Nov 2026: the clear-out could only just keep up. About 5 million new
// items a day were being made, and at 250 items a step with a rest of at
// least two seconds it cleared about the same, so the database grew by about
// 4 GB a day. Outside the busy evening hours it now goes faster: fastest in
// the quiet night hours (quiet_from_hour to quiet_to_hour, midnight to 9am by
// default), a bit faster in the daytime. The busy evening is unchanged: it
// does not run at all. A slow step still means players are busy, and is still
// followed by a long rest.
struct ClearPace {
    std::size_t items;                    // dead items looked at per clear-out step
    std::size_t mints;                    // mint records looked at per step
    int restTimes;                        // rest this many times as long as the step took
    std::chrono::milliseconds minRest;    // and at least this long
    std::chrono::milliseconds slowStep;   // a step this slow means the database is busy
};
const ClearPace kNightPace{1000, 4000, 1, std::chrono::milliseconds(250), std::chrono::milliseconds(6000)};
const ClearPace kDayPace{500, 2000, 2, std::chrono::milliseconds(1000), std::chrono::milliseconds(3000)};
// 16 Dec 2026: the item clear-out in the busy evening (clear_in_busy_hours=1):
// the 8 Nov pace that players never felt, a quarter step and a long rest.
const ClearPace kBusyPace{250, 1000, 3, std::chrono::milliseconds(2000), std::chrono::milliseconds(1500)};
// 16 Dec 2026: while most of what the clear-out looks at can go (the backlog
// of 129 million dead items on 16 Dec), bigger steps outside the busy evening.
// A slow step still means a long rest.
const ClearPace kNightCatchUpPace{5000, 4000, 1, std::chrono::milliseconds(100), std::chrono::milliseconds(20000)};
const ClearPace kDayCatchUpPace{2000, 2000, 2, std::chrono::milliseconds(500), std::chrono::milliseconds(8000)};
// 14 Nov 2026: a caught-up mint records clear-out looks again this often.
constexpr auto kMintRecheck = std::chrono::minutes(10);
// 19 Nov 2026: the quick sale records and dealt-with alerts clear-out uses
// the mint records' step size and pace, and looks again this often once both
// have caught up.
constexpr auto kOldRecordsRecheck = std::chrono::minutes(10);
constexpr unsigned long long kDriftWindow = 5000;          // integrity event ids looked at per step
constexpr long long kDriftKeepSeconds = 7LL * 86400;      // drift canary rows newer than this are kept
constexpr long long kDriftEverySeconds = 7LL * 86400;     // a new drift canary pass once a week
// 5 Dec 2026: the old save refusals clean-up walks the whole table once a day.
constexpr long long kRefusalsEverySeconds = 86400;
constexpr const char* kIntegrityIndexName = "ix_integrity_events_kind";
constexpr long long kIntegrityIndexRetrySeconds = 20 * 3600;

long long now_seconds()
{
    return static_cast<long long>(std::time(nullptr));
}

long long cell_ll(const std::optional<std::string>& cell)
{
    return cell ? std::strtoll(cell->c_str(), nullptr, 10) : 0;
}

unsigned long long cell_ull(const std::optional<std::string>& cell)
{
    return cell ? std::strtoull(cell->c_str(), nullptr, 10) : 0;
}

const ClearPace& pace_now(int quietFrom, int quietTo)
{
    return cs::HostUpkeep::in_busy_hours(now_seconds(), quietFrom, quietTo) ? kNightPace : kDayPace;
}

const ClearPace& catch_up_pace(int quietFrom, int quietTo)
{
    return cs::HostUpkeep::in_busy_hours(now_seconds(), quietFrom, quietTo) ? kNightCatchUpPace : kDayCatchUpPace;
}

std::chrono::milliseconds paced_rest(std::chrono::steady_clock::time_point stepStarted, const ClearPace& pace)
{
    const auto took =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - stepStarted);
    if (took >= pace.slowStep) {
        return std::chrono::milliseconds(kDeadBusyPause);
    }
    return std::max<std::chrono::milliseconds>(pace.minRest, took * pace.restTimes);
}

std::vector<DbValue> as_params(const std::vector<unsigned long long>& ids)
{
    std::vector<DbValue> params;
    params.reserve(ids.size());
    for (unsigned long long id : ids) {
        params.emplace_back(id);
    }
    return params;
}

const char* const kSchema[] = {
    // The top three copies of every skin by float, with how many copies
    // there are. Rebuilt by float_medals_pass; pass_id says which pass wrote
    // a row, so rows a pass did not write again (sold, deleted, stored, or
    // no longer top three) are cleared after it.
    "CREATE TABLE IF NOT EXISTS float_medals ("
    " item_id BIGINT UNSIGNED NOT NULL,"
    " definition_id BIGINT UNSIGNED NOT NULL,"
    " paint_kit INT NOT NULL DEFAULT 0,"
    " rk INT NOT NULL DEFAULT 0,"
    " hrk INT NOT NULL DEFAULT 0,"
    " total INT NOT NULL DEFAULT 0,"
    " pass_id BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (item_id),"
    " KEY ix_float_medals_definition (definition_id, pass_id),"
    " KEY ix_float_medals_pass (pass_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
    // 8 Nov 2026: the highest float medals too (hrk 1 to 3). A table made
    // earlier the same day gets the column here.
    "ALTER TABLE float_medals ADD COLUMN IF NOT EXISTS hrk INT NOT NULL DEFAULT 0",
    // Small numbers the upkeep keeps between restarts: whether the medals
    // table is complete, where the clear-out got to, and its totals.
    "CREATE TABLE IF NOT EXISTS host_upkeep_state ("
    " name VARCHAR(64) NOT NULL,"
    " value BIGINT NOT NULL DEFAULT 0,"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (name)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
};

}  // namespace

HostUpkeep::~HostUpkeep()
{
    stop();
}

// Reads the settings file.
HostUpkeep::Settings HostUpkeep::parse_settings(const std::string& text)
{
    Settings settings;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
            line.pop_back();
        }
        const std::size_t start = line.find_first_not_of(" \t");
        if (start == std::string::npos || line[start] == '#') {
            continue;
        }
        const std::size_t equals = line.find('=', start);
        if (equals == std::string::npos) {
            continue;
        }
        std::string key = line.substr(start, equals - start);
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) {
            key.pop_back();
        }
        const std::string value = line.substr(equals + 1);
        char* end = nullptr;
        const long number = std::strtol(value.c_str(), &end, 10);
        if (end == value.c_str()) {
            continue;  // not a number: keep the default
        }
        if (key == "dead_item_days") {
            settings.deadItemDays = static_cast<int>(std::max(0L, std::min(3650L, number)));
        } else if (key == "mint_record_days") {
            settings.mintRecordDays = static_cast<int>(std::max(0L, std::min(3650L, number)));
        } else if (key == "quick_sale_days") {
            settings.quickSaleDays = static_cast<int>(std::max(0L, std::min(3650L, number)));
        } else if (key == "done_alert_days") {
            settings.doneAlertDays = static_cast<int>(std::max(0L, std::min(3650L, number)));
        } else if (key == "open_refusal_days") {
            settings.openRefusalDays = static_cast<int>(std::max(0L, std::min(3650L, number)));
        } else if (key == "quiet_from_hour") {
            settings.quietFromHour = static_cast<int>(std::max(0L, std::min(24L, number)));
        } else if (key == "quiet_to_hour") {
            settings.quietToHour = static_cast<int>(std::max(0L, std::min(24L, number)));
        } else if (key == "float_medals_minutes") {
            settings.floatMedalsMinutes = static_cast<int>(std::max(0L, std::min(1440L, number)));
        } else if (key == "busy_from_hour") {
            settings.busyFromHour = static_cast<int>(std::max(0L, std::min(24L, number)));
        } else if (key == "busy_to_hour") {
            settings.busyToHour = static_cast<int>(std::max(0L, std::min(24L, number)));
        } else if (key == "junk_used_up_hours") {
            settings.junkUsedUpHours = static_cast<int>(std::max(0L, std::min(87600L, number)));
        } else if (key == "junk_sold_hours") {
            settings.junkSoldHours = static_cast<int>(std::max(0L, std::min(87600L, number)));
        } else if (key == "junk_max_rarity") {
            // Never Classified or better: those always keep the full days.
            settings.junkMaxRarity = static_cast<int>(std::max(-1L, std::min(3L, number)));
        } else if (key == "clear_rescan_minutes") {
            settings.clearRescanMinutes = static_cast<int>(std::max(5L, std::min(10080L, number)));
        } else if (key == "clear_in_busy_hours") {
            settings.clearInBusyHours = number != 0 ? 1 : 0;
        } else if (key == "quick_sale_merge_hours") {
            settings.quickSaleMergeHours = static_cast<int>(std::max(0L, std::min(8760L, number)));
        } else if (key == "quick_sale_merge_under_cents") {
            settings.quickSaleMergeUnderCents = static_cast<int>(std::max(0L, std::min(100000L, number)));
        }
    }
    if (settings.floatMedalsMinutes > 0 && settings.floatMedalsMinutes < 5) {
        settings.floatMedalsMinutes = 5;  // a pass reads every live skin; not more than every 5 minutes
    }
    return settings;
}

// The settings file with its normal values and a note above each.
std::string HostUpkeep::default_settings_text()
{
    return "# CS:GO Project host upkeep (8 November 2026, changed 14 and 19 November 2026).\n"
           "#\n"
           "# dead_item_days: items that were quick sold or deleted this many days ago\n"
           "# are cleared out of the database, with their ownership history. Items that\n"
           "# were ever in a trade, storage units, items in a live auction and items\n"
           "# retired by an economy reset are always kept. Admin Restore can only bring\n"
           "# back items deleted within this many days. 0 turns the clear-out off.\n"
           "dead_item_days=5\n"
           "#\n"
           "# mint_record_days: mint records (one per case opened, trade-up and so on)\n"
           "# older than this many days are cleared out. Those made with staff boosted\n"
           "# odds are always kept. 0 keeps every mint record.\n"
           "mint_record_days=5\n"
           "#\n"
           "# quick_sale_days: quick sale records older than this many days are cleared\n"
           "# out. Never fewer days than the quick sell recovery days in the auction\n"
           "# settings, or 7. 0 keeps every quick sale record.\n"
           "quick_sale_days=7\n"
           "#\n"
           "# done_alert_days: item alerts (integrity events) that staff marked as dealt\n"
           "# with more than this many days ago are cleared out. Open alerts are always\n"
           "# kept. 0 keeps every alert.\n"
           "done_alert_days=14\n"
           "#\n"
           "# open_refusal_days: lines the host wrote when it refused part of a player's\n"
           "# inventory save (the change was blocked either way) are cleared out after\n"
           "# this many days, even when nobody marked them as dealt with. Other alerts\n"
           "# are not touched. 0 keeps them all.\n"
           "open_refusal_days=30\n"
           "#\n"
           "# float_medals_minutes: how often the float medals (lowest floats on the host)\n"
           "# are worked out again. A new medal shows within this time. 0 turns it off,\n"
           "# and then medals are worked out the slow old way when an inventory opens.\n"
           "float_medals_minutes=15\n"
           "#\n"
           "# The clear-out does not run between these UK hours, when players are busiest.\n"
           "# 17 and 24 means from 5pm until midnight.\n"
           "busy_from_hour=17\n"
           "busy_to_hour=24\n"
           "#\n"
           "# The clear-outs go fastest between these UK hours, when hardly anyone plays.\n"
           "# 0 and 9 means from midnight until 9am. The rest of the day they go a bit slower.\n"
           "quiet_from_hour=0\n"
           "quiet_to_hour=9\n"
           "#\n"
           "# 16 December 2026: junk is cleared within hours. Junk is a dead item from a case,\n"
           "# the shop or a trade-up, with no name tag, stickers or souvenir. Drops, rewards,\n"
           "# Classified and better skins, knives and gloves are never junk.\n"
           "# junk_used_up_hours: opened cases and trade-up inputs go this many hours after.\n"
           "junk_used_up_hours=2\n"
           "# junk_sold_hours: quick sold skins go this many hours after (Admin Restore window).\n"
           "junk_sold_hours=12\n"
           "# junk_max_rarity: 3 is Restricted. Never more than 3. -1 means nothing is junk.\n"
           "junk_max_rarity=3\n"
           "# clear_rescan_minutes: the next clear-out scan starts this long after the last one.\n"
           "clear_rescan_minutes=30\n"
           "# clear_in_busy_hours: 1 lets the item clear-out run slowly in the busy evening too.\n"
           "clear_in_busy_hours=1\n"
           "# Cheap quick sale records are merged into one row per sale once this many hours\n"
           "# old (0 turns it off). Cheap means worth less than quick_sale_merge_under_cents.\n"
           "quick_sale_merge_hours=2\n"
           "quick_sale_merge_under_cents=500\n";
}

int HostUpkeep::junk_hours(const Settings& settings, const DeadItemFacts& item)
{
    // Only what a case, the shop or a trade-up made. Drops, season and pass
    // rewards, Armory, admin spawns and everything else keep the full days.
    const std::string& origin = item.origin;
    if (origin != "mint_purchase" && origin != "mint_unbox" && origin != "mint_tradeup" &&
        origin != "mint_red_tradeup") {
        return 0;
    }
    if (item.personalised) {
        return 0;
    }
    const std::string& reason = item.lastReason;
    if (reason == "consumed_unbox") {
        // An opened case: nothing of it is left to restore.
        return std::max(0, settings.junkUsedUpHours);
    }
    if (item.rarity > settings.junkMaxRarity || item.rarity < 0) {
        return 0;
    }
    if (reason == "consumed_tradeup" || reason == "consumed_red_tradeup") {
        return std::max(0, settings.junkUsedUpHours);
    }
    if (reason == "quick_sell") {
        return std::max(0, settings.junkSoldHours);
    }
    return 0;
}

// Groups the cheap, single rows of one sale (same player, moment and batch)
// among `rows` (in sale_id order), stopping at the first row sold at or after
// `cutoff`. `lastOut` is the last sale_id looked at (the next cursor);
// `caughtUpOut` when a row past the cutoff was reached.
std::vector<HostUpkeep::QuickSaleMerge> HostUpkeep::plan_quick_sale_merges(const std::vector<QuickSaleLite>& rows,
                                                                           long long cutoff, long long underCents,
                                                                           unsigned long long& lastOut,
                                                                           bool& caughtUpOut)
{
    caughtUpOut = false;
    std::vector<QuickSaleMerge> merges;
    // Groups in the order their first row appears; one sale's rows sit
    // together, so a short list is enough.
    struct Key {
        unsigned long long steamId;
        long long soldAt;
        std::string batchRef;
    };
    std::vector<Key> keys;
    for (const QuickSaleLite& row : rows) {
        if (row.soldAt >= cutoff) {
            caughtUpOut = true;
            break;
        }
        lastOut = row.saleId;
        if (row.itemCount != 1 || row.valueCents >= underCents || row.valueCents < 0 || row.batchRef.empty()) {
            continue;  // already merged, or worth keeping on its own line
        }
        std::size_t index = keys.size();
        for (std::size_t k = 0; k < keys.size(); ++k) {
            if (keys[k].steamId == row.steamId && keys[k].soldAt == row.soldAt && keys[k].batchRef == row.batchRef) {
                index = k;
                break;
            }
        }
        if (index == keys.size()) {
            keys.push_back(Key{row.steamId, row.soldAt, row.batchRef});
            QuickSaleMerge merge;
            merge.keepSaleId = row.saleId;
            merges.push_back(merge);
        } else {
            merges[index].dropSaleIds.push_back(row.saleId);
        }
        QuickSaleMerge& merge = merges[index];
        merge.itemCount += 1;
        merge.valueCents += row.valueCents;
        merge.paidCents += row.paidCents;
        merge.weightMilli += row.weightMilli;
    }
    // A sale of one cheap item has nothing to merge with.
    merges.erase(std::remove_if(merges.begin(), merges.end(),
                                [](const QuickSaleMerge& merge) { return merge.dropSaleIds.empty(); }),
                 merges.end());
    return merges;
}

const char* HostUpkeep::economy_history_table_sql()
{
    return "CREATE TABLE IF NOT EXISTS economy_history_hours ("
           " hour_utc BIGINT NOT NULL,"
           " direction TINYINT NOT NULL,"
           " reason VARCHAR(32) NOT NULL,"
           " rows_count BIGINT NOT NULL DEFAULT 0,"
           " PRIMARY KEY (hour_utc, direction, reason)"
           ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci";
}

// True when the UK hour at utcNow is inside [fromHour, toHour).
bool HostUpkeep::in_busy_hours(long long utcNow, int fromHour, int toHour)
{
    if (fromHour == toHour) {
        return false;  // no busy hours
    }
    const long long local = utcNow + StatsService::uk_offset_seconds(utcNow);
    const int hour = static_cast<int>(((local % 86400) + 86400) % 86400 / 3600);
    if (fromHour < toHour) {
        return hour >= fromHour && hour < toHour;
    }
    return hour >= fromHour || hour < toHour;  // wraps past midnight
}

std::string HostUpkeep::marks(std::size_t count)
{
    std::string out;
    out.reserve(count * 2);
    for (std::size_t index = 0; index < count; ++index) {
        out += index == 0 ? "?" : ",?";
    }
    return out;
}

void HostUpkeep::configure(const std::filesystem::path& configDirectory)
{
    std::lock_guard<std::mutex> lock(mutex_);
    databaseSettings_ = load_database_settings(configDirectory / "csgo_project_db.cfg");
    const std::filesystem::path path = configDirectory / "csgo_project_upkeep.cfg";
    std::ifstream in(path, std::ios::binary);
    if (in) {
        std::ostringstream text;
        text << in.rdbuf();
        settings_ = parse_settings(text.str());
    } else {
        settings_ = Settings{};
        std::ofstream out(path, std::ios::trunc);
        out << default_settings_text();
    }
}

void HostUpkeep::set_logger(Logger logger)
{
    std::lock_guard<std::mutex> lock(mutex_);
    logger_ = std::move(logger);
}


void HostUpkeep::set_two_minute_job(std::function<void()> job)
{
    std::lock_guard<std::mutex> lock(mutex_);
    twoMinuteJob_ = std::move(job);
}




void HostUpkeep::log(const std::string& line)
{
    Logger logger;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        logger = logger_;
    }
    if (logger) {
        logger("Host upkeep: " + line);
    }
}

void HostUpkeep::start()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (running_.load() || !databaseSettings_.enabled) {
        return;
    }
    running_.store(true);
    thread_ = std::thread([this] { loop(); });
}

void HostUpkeep::stop()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_.exchange(false)) {
            return;
        }
    }
    wake_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
    database_.disconnect();
}

bool HostUpkeep::pause(std::chrono::milliseconds wait)
{
    std::unique_lock<std::mutex> lock(mutex_);
    wake_.wait_for(lock, wait, [this] { return !running_.load(); });
    return running_.load();
}


long long HostUpkeep::state_value(const std::string& name, long long fallback)
{
    std::vector<DbRow> rows;
    if (!database_.query("SELECT value FROM host_upkeep_state WHERE name = ?", {name}, rows) || rows.empty() ||
        rows[0].columns.empty()) {
        return fallback;
    }
    return cell_ll(rows[0].columns[0]);
}

void HostUpkeep::set_state(const std::string& name, long long value)
{
    database_.execute("REPLACE INTO host_upkeep_state (name, value, updated_at) VALUES (?,?,?)",
                      {name, value, now_seconds()});
}

// Makes the tables and columns this needs.
bool HostUpkeep::ensure_ready(std::string& errorOut)
{
    if (!database_.is_connected()) {
        schemaReady_ = false;
        DatabaseSettings settings;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            settings = databaseSettings_;
        }
        settings.readTimeoutSeconds = kUpkeepReadTimeoutSeconds;
        if (!database_.connect(settings)) {
            errorOut = "could not reach the database: " + database_.last_error();
            return false;
        }
    }
    if (!schemaReady_) {
        for (const char* statement : kSchema) {
            if (!database_.execute(statement)) {
                errorOut = "table setup failed: " + database_.last_error();
                return false;
            }
        }
        if (!database_.execute(economy_history_table_sql())) {
            errorOut = "table setup failed: " + database_.last_error();
            return false;
        }
        schemaReady_ = true;
        // 16 Dec 2026: quick_sales.item_count, for merged cheap records. Adding
        // a column at the end is instant in MariaDB; it may only wait 2
        // seconds for the table, so quick sells never queue behind it. Without
        // it the merge stays off and nothing else changes.
        if (quickSaleCountColumn_ == 0) {
            std::vector<DbRow> columnRows;
            if (database_.query("SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE()"
                                " AND TABLE_NAME = 'quick_sales' AND COLUMN_NAME = 'item_count'",
                                {}, columnRows) &&
                !columnRows.empty() && !columnRows[0].columns.empty()) {
                if (cell_ll(columnRows[0].columns[0]) > 0) {
                    quickSaleCountColumn_ = 1;
                } else {
                    database_.execute("SET SESSION lock_wait_timeout = 2");
                    const bool added = database_.execute(
                        "ALTER TABLE quick_sales ADD COLUMN IF NOT EXISTS item_count INT NOT NULL DEFAULT 1,"
                        " ALGORITHM=INSTANT");
                    const std::string why = database_.last_error();
                    database_.execute("SET SESSION lock_wait_timeout = DEFAULT");
                    if (added) {
                        quickSaleCountColumn_ = 1;
                        log("quick sale records: added item_count, so cheap records can be merged.");
                    } else {
                        quickSaleCountColumn_ = -1;
                        log("quick sale records: item_count could not be added (" + why +
                            "); cheap records are not merged until the next start.");
                    }
                }
            }
        }
        // The quick sell quote reads one player's recent sales grouped by
        // sale (auction_repository.cpp quick_sell_wear). With weight_milli
        // in the key that is read from the index alone. Built here, on the
        // upkeep's own thread, because on a big table it takes a while and
        // the host must not wait for it at start. Without it the quote still
        // works, just a little slower, so a failure is only noted.
        const auto started = std::chrono::steady_clock::now();
        const std::string addIndex =
            "ALTER TABLE quick_sales ADD INDEX IF NOT EXISTS ix_quick_sales_weight (steam_id, sold_at, weight_milli)";
        // Only the way that never blocks quick sells. The plain ALTER is tried
        // only on a MariaDB too old for that way (8 Nov 2026: it used to be
        // tried after a time-out too, which could lock the table).
        bool indexed = database_.execute(addIndex + ", ALGORITHM=INPLACE, LOCK=NONE");
        if (!indexed && database_.last_error().find("not supported") != std::string::npos) {
            indexed = database_.execute(addIndex);
        }
        if (!indexed) {
            log("the quick sell index could not be added yet (" + database_.last_error() + "); trying again next start.");
        } else {
            const auto took = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started);
            if (took.count() >= 2) {
                log("added the quick sell index in " + std::to_string(took.count()) + " seconds.");
            }
        }
    }
    return true;
}

bool HostUpkeep::float_medals_pass()
{
    const auto started = std::chrono::steady_clock::now();
    std::vector<DbRow> rows;
    // Every skin the medals cover: the same filter as the old per-player
    // statement (InventoryRepository::float_ranks_live).
    if (!database_.query("SELECT definition_id FROM item_definitions"
                         " WHERE item_type = 0 AND collection_name <> 'Base Weapons' AND display_name LIKE '% | %'"
                         " ORDER BY definition_id",
                         {}, rows)) {
        log("float medals: the skin list could not be read: " + database_.last_error());
        return false;
    }
    std::vector<unsigned long long> definitions;
    definitions.reserve(rows.size());
    for (const DbRow& row : rows) {
        if (!row.columns.empty()) {
            definitions.push_back(cell_ull(row.columns[0]));
        }
    }
    // A number no earlier pass used, so "written by this pass" is exact.
    const long long passId = std::max(lastPassId_ + 1, std::max(state_value("float_medals_pass", 0) + 1, now_seconds()));
    lastPassId_ = passId;

    for (std::size_t from = 0; from < definitions.size(); from += kMedalBatch) {
        if (!running_.load()) {
            return false;
        }
        const std::size_t to = std::min(definitions.size(), from + kMedalBatch);
        const std::vector<unsigned long long> batch(definitions.begin() + static_cast<std::ptrdiff_t>(from),
                                                    definitions.begin() + static_cast<std::ptrdiff_t>(to));
        std::vector<DbValue> params;
        params.emplace_back(passId);
        for (unsigned long long id : batch) {
            params.emplace_back(id);
        }
        // A skin is (definition, EFFECTIVE paint kit): the override when a
        // row carries one, the definition's own kit otherwise -- the rule
        // every reader applies (see the comment in float_ranks_live).
        //
        // 8 Nov 2026: the three HIGHEST floats of each skin are kept too
        // (hrk), for the cracked medal. A copy that already holds a lowest
        // float medal keeps that one and gets no highest float medal, which
        // only matters for skins with five copies or fewer.
        //
        // 8 Nov 2026 (evening speed check): the ranking is now a plain read,
        // and the few winning rows are written afterwards. It used to be one
        // REPLACE ... SELECT, and the SELECT inside a write takes a shared
        // lock on every item row it reads. One batch of popular skins took up
        // to 80 seconds, and for all that time no new copy of those skins
        // could be saved: case openings and drops waited, were stopped by the
        // database's 3.5 second limit and failed (672 slow saves of
        // item_instances in one evening's log, nearly all at 3.5 seconds). A
        // plain read takes no locks at all.
        const auto batchStarted = std::chrono::steady_clock::now();
        std::vector<DbRow> top;
        const bool ranked = database_.query(
            "SELECT ranked.item_id, ranked.definition_id, ranked.kit,"
            "       IF(ranked.rk <= 3, ranked.rk, 0),"
            "       IF(ranked.rk > 3 AND ranked.hrk <= 3, ranked.hrk, 0),"
            "       ranked.total FROM ("
            "  SELECT i.item_id, i.definition_id,"
            "         COALESCE(NULLIF(i.paint_kit_override, 0), d.paint_kit) AS kit,"
            "         ROW_NUMBER() OVER (PARTITION BY i.definition_id,"
            "                                         COALESCE(NULLIF(i.paint_kit_override, 0), d.paint_kit)"
            "                            ORDER BY i.float_value ASC, i.item_id ASC) AS rk,"
            "         ROW_NUMBER() OVER (PARTITION BY i.definition_id,"
            "                                         COALESCE(NULLIF(i.paint_kit_override, 0), d.paint_kit)"
            "                            ORDER BY i.float_value DESC, i.item_id ASC) AS hrk,"
            "         COUNT(*) OVER (PARTITION BY i.definition_id,"
            "                                     COALESCE(NULLIF(i.paint_kit_override, 0), d.paint_kit)) AS total"
            "  FROM item_instances i"
            "  JOIN item_definitions d ON d.definition_id = i.definition_id"
            "  LEFT JOIN inventories inv ON inv.item_id = i.item_id"
            "  WHERE i.deleted = 0"
            "    AND inv.storage_unit_id IS NULL"
            "    AND i.float_value > 0"
            "    AND i.definition_id IN (" + marks(batch.size()) + ")"
            ") ranked WHERE ranked.rk <= 3 OR ranked.hrk <= 3",
            as_params(batch), top);
        if (!ranked) {
            log("float medals: a batch could not be worked out: " + database_.last_error());
            return false;
        }
        // At most six rows per skin, so these writes are small and quick, and
        // they only touch the medal table.
        for (std::size_t at = 0; at < top.size(); at += kMedalWriteRows) {
            const std::size_t end = std::min(top.size(), at + kMedalWriteRows);
            std::string sql = "REPLACE INTO float_medals (item_id, definition_id, paint_kit, rk, hrk, total, pass_id) VALUES ";
            std::vector<DbValue> values;
            values.reserve((end - at) * 7);
            for (std::size_t r = at; r < end; ++r) {
                const DbRow& row = top[r];
                if (row.columns.size() < 6 || !row.columns[0]) {
                    continue;
                }
                if (!values.empty()) {
                    sql += ",";
                }
                sql += "(?,?,?,?,?,?,?)";
                values.emplace_back(cell_ull(row.columns[0]));
                values.emplace_back(cell_ull(row.columns[1]));
                values.emplace_back(cell_ll(row.columns[2]));
                values.emplace_back(cell_ll(row.columns[3]));
                values.emplace_back(cell_ll(row.columns[4]));
                values.emplace_back(cell_ll(row.columns[5]));
                values.emplace_back(passId);
            }
            if (values.empty()) {
                continue;
            }
            if (!database_.execute(sql, values)) {
                log("float medals: a batch could not be saved: " + database_.last_error());
                return false;
            }
        }
        std::vector<DbValue> clearParams = as_params(batch);
        clearParams.emplace_back(passId);
        database_.execute("DELETE FROM float_medals WHERE definition_id IN (" + marks(batch.size()) +
                              ") AND pass_id <> ?",
                          clearParams);
        // Rest half as long as the batch took (at least a tenth of a second),
        // so a pass never keeps the database busy back to back.
        const auto batchTook = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - batchStarted);
        if (!pause(std::max<std::chrono::milliseconds>(kMedalPause, batchTook / 2))) {
            return false;
        }
    }
    // Skins that stopped counting as skins since the last pass.
    database_.execute("DELETE FROM float_medals WHERE pass_id <> ?", {passId});
    set_state("float_medals_pass", passId);
    const bool firstTime = state_value("float_medals_ready", 0) != 1;
    set_state("float_medals_ready", 1);
    const auto took = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started);
    if (firstTime || took.count() >= 120) {
        log("float medals worked out for " + std::to_string(definitions.size()) + " skins in " +
            std::to_string(took.count()) + " seconds.");
    }
    return true;
}

// Adds ix_item_instances_float once, in the quiet hours, on its own thread (8
// Nov 2026 evening speed check), and reports when it ends.
void HostUpkeep::float_index_step(const Settings& settings)
{
    if (floatIndexReady_) {
        return;
    }
    // A build started earlier reports here when it ends.
    if (floatIndexBuild_) {
        const int state = floatIndexBuild_->state.load();
        if (state == 0) {
            return;  // still building
        }
        std::string error;
        long long seconds = 0;
        {
            std::lock_guard<std::mutex> lock(floatIndexBuild_->mutex);
            error = floatIndexBuild_->error;
            seconds = floatIndexBuild_->seconds;
        }
        floatIndexBuild_.reset();
        if (state == 1) {
            floatIndexReady_ = true;
            log("float medals: the new index is in (took " + std::to_string(seconds / 60) +
                " minutes). Medal passes now read the small index instead of the whole item table.");
        } else {
            log("float medals: the new index could not be added (" + error +
                "). Nothing changed; it is tried again in the quiet hours tomorrow.");
        }
        return;
    }
    if (!floatIndexChecked_) {
        std::vector<DbRow> rows;
        if (!database_.query("SELECT COUNT(*) FROM information_schema.STATISTICS WHERE TABLE_SCHEMA = DATABASE()"
                             " AND TABLE_NAME = 'item_instances' AND INDEX_NAME = ?",
                             {std::string(kFloatIndexName)}, rows) ||
            rows.empty() || rows[0].columns.empty()) {
            return;  // cannot tell yet; try next time
        }
        floatIndexChecked_ = true;
        floatIndexReady_ = cell_ll(rows[0].columns[0]) > 0;
        if (floatIndexReady_) {
            return;
        }
    }
    // Only in the quiet hours, and at most once a day: building it reads the
    // whole item table once, which would be felt in the evening.
    if (in_busy_hours(now_seconds(), settings.busyFromHour, settings.busyToHour)) {
        return;
    }
    if (now_seconds() - state_value("float_index_tried_at", 0) < kFloatIndexRetrySeconds) {
        return;
    }
    set_state("float_index_tried_at", now_seconds());
    DatabaseSettings buildSettings;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        buildSettings = databaseSettings_;
    }
    buildSettings.readTimeoutSeconds = kFloatIndexTimeoutSeconds;
    log("float medals: adding an index to the item table so the medal passes stop reading every item. "
        "On a big table this takes 10 to 60 minutes. Players can keep playing while it runs.");
    auto build = std::make_shared<FloatIndexBuild>();
    floatIndexBuild_ = build;
    std::thread([build, buildSettings]() {
        const auto started = std::chrono::steady_clock::now();
        bool ok = false;
        std::string error;
        try {
            DatabaseManager builder;
            if (!builder.connect(buildSettings)) {
                error = "could not reach the database: " + builder.last_error();
            } else {
                // Only the way that never blocks saves to the table.
                ok = builder.execute(std::string("ALTER TABLE item_instances ADD INDEX IF NOT EXISTS ") + kFloatIndexName +
                                     " (definition_id, deleted, float_value, paint_kit_override),"
                                     " ALGORITHM=INPLACE, LOCK=NONE");
                if (!ok) {
                    error = builder.last_error();
                }
                builder.disconnect();
            }
        } catch (const std::exception& exception) {
            error = exception.what();
        } catch (...) {
            error = "unexpected failure";
        }
        {
            std::lock_guard<std::mutex> lock(build->mutex);
            build->error = error;
            build->seconds = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started)
                                 .count();
        }
        build->state.store(ok ? 1 : 2);
    }).detach();
}

// Removes the next group of items that no longer belong to anybody.
bool HostUpkeep::dead_items_step(DatabaseManager& database, const Settings& settings, bool marketListingsExists,
                                 unsigned long long& cursor, std::size_t batch, long long now,
                                 DeadStepResult& resultOut, std::string& errorOut)
{
    resultOut = DeadStepResult{};
    errorOut.clear();
    batch = std::max<std::size_t>(1, batch);
    const long long cutoff = now - static_cast<long long>(std::max(0, settings.deadItemDays)) * 86400;

    // The next dead items, in id order. The economy reset's retired items
    // are left alone: Admin can still hand those back.
    std::vector<DbRow> rows;
    if (!database.query("SELECT item_id FROM item_instances WHERE item_id > ? AND deleted = 1"
                        " AND origin <> 'pre_mint_retired' ORDER BY item_id LIMIT " + std::to_string(batch),
                        {cursor}, rows)) {
        errorOut = "could not read the next items: " + database.last_error();
        return false;
    }
    if (rows.empty()) {
        // A full scan is done. The next one starts from the beginning.
        cursor = 0;
        resultOut.scanDone = true;
        return true;
    }
    std::vector<unsigned long long> ids;
    ids.reserve(rows.size());
    for (const DbRow& row : rows) {
        if (!row.columns.empty()) {
            ids.push_back(cell_ull(row.columns[0]));
        }
    }
    resultOut.looked = ids.size();
    const unsigned long long lastId = ids.empty() ? cursor : ids.back();
    const std::string in = marks(ids.size());
    const std::vector<DbValue> idParams = as_params(ids);

    // When each one was removed, and how: its newest history row. Items with
    // no history row are kept (when they went cannot be told).
    struct Ended {
        long long at = 0;
        std::string reason;
    };
    std::map<unsigned long long, Ended> ended;
    rows.clear();
    if (!database.query("SELECT item_id, MAX(changed_at),"
                        " SUBSTRING_INDEX(GROUP_CONCAT(reason ORDER BY history_id DESC SEPARATOR ','), ',', 1)"
                        " FROM ownership_history WHERE item_id IN (" + in + ") GROUP BY item_id",
                        idParams, rows)) {
        errorOut = "could not read ownership history: " + database.last_error();
        return false;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() >= 3 && row.columns[1]) {
            ended[cell_ull(row.columns[0])] = Ended{cell_ll(row.columns[1]), row.columns[2].value_or("")};
        }
    }

    // Old enough by the days, or junk old enough by its hours (16 Dec 2026).
    std::set<unsigned long long> candidates;
    std::set<unsigned long long> junk;
    std::vector<unsigned long long> maybeJunk;
    for (const auto& [itemId, end] : ended) {
        if (end.at < cutoff) {
            candidates.insert(itemId);
        } else if (end.reason == "consumed_unbox" || end.reason == "consumed_tradeup" ||
                   end.reason == "consumed_red_tradeup" || end.reason == "quick_sell") {
            maybeJunk.push_back(itemId);
        }
    }
    if (!maybeJunk.empty() && (settings.junkUsedUpHours > 0 || settings.junkSoldHours > 0)) {
        const std::string junkIn = marks(maybeJunk.size());
        const std::vector<DbValue> junkParams = as_params(maybeJunk);
        std::map<unsigned long long, DeadItemFacts> facts;
        rows.clear();
        if (!database.query("SELECT ii.item_id, ii.origin, COALESCE(d.rarity, -1),"
                            " (ii.souvenir <> 0 OR COALESCE(ii.nametag, '') <> '')"
                            " FROM item_instances ii LEFT JOIN item_definitions d ON d.definition_id = ii.definition_id"
                            " WHERE ii.item_id IN (" + junkIn + ")",
                            junkParams, rows)) {
            errorOut = "could not read the items: " + database.last_error();
            return false;
        }
        for (const DbRow& row : rows) {
            if (row.columns.size() < 4) {
                continue;
            }
            DeadItemFacts item;
            item.origin = row.columns[1].value_or("");
            item.rarity = static_cast<int>(cell_ll(row.columns[2]));
            item.personalised = cell_ll(row.columns[3]) != 0;
            facts[cell_ull(row.columns[0])] = item;
        }
        // Stickers or a charm make an item personal: never junk.
        const auto mark_personal = [&](const std::string& sql, bool tableMayBeMissing) {
            std::vector<DbRow> hits;
            if (!database.query(sql, junkParams, hits)) {
                const std::string why = database.last_error();
                if (tableMayBeMissing && why.find("doesn't exist") != std::string::npos) {
                    return;  // no charms anywhere yet
                }
                for (auto& [itemId, item] : facts) {
                    item.personalised = true;  // cannot tell: treat all as personal this step
                }
                return;
            }
            for (const DbRow& hit : hits) {
                if (!hit.columns.empty()) {
                    auto found = facts.find(cell_ull(hit.columns[0]));
                    if (found != facts.end()) {
                        found->second.personalised = true;
                    }
                }
            }
        };
        mark_personal("SELECT DISTINCT item_id FROM item_stickers WHERE item_id IN (" + junkIn + ")", false);
        mark_personal("SELECT item_id FROM item_charms WHERE item_id IN (" + junkIn + ")", true);
        for (auto& [itemId, item] : facts) {
            item.lastReason = ended[itemId].reason;
            const int hours = junk_hours(settings, item);
            if (hours > 0 && ended[itemId].at < now - static_cast<long long>(hours) * 3600) {
                candidates.insert(itemId);
                junk.insert(itemId);
            }
        }
    }

    // What must stay: anything ever in a trade, storage units, live
    // auctions, and old market listings if that table exists.
    bool excludedOk = true;
    const auto exclude = [&](const std::string& sql, std::vector<DbValue> params) {
        if (candidates.empty() || !excludedOk) {
            return;
        }
        std::vector<DbRow> hits;
        if (!database.query(sql, params, hits)) {
            excludedOk = false;
            errorOut = "a safety check failed, so nothing was removed: " + database.last_error();
            return;
        }
        for (const DbRow& hit : hits) {
            if (!hit.columns.empty()) {
                candidates.erase(cell_ull(hit.columns[0]));
            }
        }
    };
    exclude("SELECT item_id FROM trade_items WHERE item_id IN (" + in + ")", idParams);
    exclude("SELECT item_id FROM trade_unit_contents WHERE item_id IN (" + in + ")", idParams);
    exclude("SELECT unit_item_id FROM trade_unit_contents WHERE unit_item_id IN (" + in + ")", idParams);
    exclude("SELECT casket_item_id FROM storage_units WHERE casket_item_id IN (" + in + ")", idParams);
    exclude("SELECT item_id FROM auctions WHERE item_id IN (" + in + ") AND status IN ('open','settling')", idParams);
    if (marketListingsExists) {
        exclude("SELECT item_id FROM market_listings WHERE item_id IN (" + in + ")", idParams);
    }
    if (!excludedOk) {
        return false;
    }

    if (!candidates.empty()) {
        const std::vector<unsigned long long> wanted(candidates.begin(), candidates.end());
        const std::string wantedIn = marks(wanted.size());
        const std::vector<DbValue> wantedParams = as_params(wanted);
        bool ok = database.begin_transaction();
        std::vector<unsigned long long> locked;
        if (ok) {
            // Locked, and checked again: an admin restore that got there
            // first has made the item live again, and it is skipped.
            std::vector<DbRow> lockRows;
            ok = database.query("SELECT item_id FROM item_instances WHERE item_id IN (" + wantedIn +
                                    ") AND deleted = 1 FOR UPDATE",
                                wantedParams, lockRows);
            for (const DbRow& row : lockRows) {
                if (!row.columns.empty()) {
                    locked.push_back(cell_ull(row.columns[0]));
                }
            }
        }
        if (ok && !locked.empty()) {
            const std::string lockedIn = marks(locked.size());
            const std::vector<DbValue> lockedParams = as_params(locked);
            ok = database.execute(
                     "INSERT INTO economy_history_hours (hour_utc, direction, reason, rows_count)"
                     " SELECT FLOOR(changed_at / 3600), IF(previous_owner IS NULL, 1, 2), reason, COUNT(*)"
                     " FROM ownership_history WHERE item_id IN (" + lockedIn + ")"
                     " AND (previous_owner IS NULL OR previous_owner = new_owner)"
                     " GROUP BY FLOOR(changed_at / 3600), IF(previous_owner IS NULL, 1, 2), reason"
                     " ON DUPLICATE KEY UPDATE rows_count = rows_count + VALUES(rows_count)",
                     lockedParams) &&
                 // History first (it points at the item with no cascade), then
                 // anything else still naming the item, then the item itself.
                 database.execute("DELETE FROM ownership_history WHERE item_id IN (" + lockedIn + ")", lockedParams) &&
                 database.execute("DELETE FROM item_stickers WHERE item_id IN (" + lockedIn + ")", lockedParams) &&
                 database.execute("DELETE FROM inventories WHERE item_id IN (" + lockedIn + ")", lockedParams) &&
                 database.execute("DELETE FROM player_loadouts WHERE item_id IN (" + lockedIn + ")", lockedParams) &&
                 database.execute("DELETE FROM profile_showcases WHERE item_id IN (" + lockedIn + ")", lockedParams) &&
                 database.execute("DELETE FROM float_medals WHERE item_id IN (" + lockedIn + ")", lockedParams) &&
                 database.execute("DELETE FROM item_instances WHERE item_id IN (" + lockedIn + ") AND deleted = 1",
                                  lockedParams);
        }
        if (ok) {
            ok = database.commit();
        }
        if (!ok) {
            errorOut = "a batch could not be removed and was left as it was: " + database.last_error();
            database.rollback();
            return false;
        }
        resultOut.removed = locked.size();
        for (unsigned long long itemId : locked) {
            if (junk.count(itemId) != 0) {
                ++resultOut.junkRemoved;
            }
        }
    }
    cursor = lastId;
    return true;
}

// Works through the clear-out until the deadline; true when a full scan
// finished.
bool HostUpkeep::dead_items_slice(std::chrono::steady_clock::time_point deadline)
{
    Settings settings;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        settings = settings_;
    }
    if (settings.deadItemDays <= 0) {
        return false;
    }
    if (!marketListingsChecked_) {
        std::vector<DbRow> rows;
        if (database_.query("SELECT COUNT(*) FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE()"
                            " AND TABLE_NAME = 'market_listings'",
                            {}, rows) &&
            !rows.empty() && !rows[0].columns.empty()) {
            marketListingsExists_ = cell_ll(rows[0].columns[0]) > 0;
            marketListingsChecked_ = true;
        } else {
            return false;  // cannot tell yet; try next time
        }
    }

    unsigned long long cursor = static_cast<unsigned long long>(std::max(0LL, state_value("dead_items_cursor", 0)));
    long long removedThisSlice = 0;
    long long junkThisSlice = 0;
    while (running_.load() && std::chrono::steady_clock::now() < deadline) {
        // 16 Dec 2026: in the busy evening only when clear_in_busy_hours=1,
        // and then slowly (kBusyPace), so the evening's junk does not pile up.
        const bool busy = in_busy_hours(now_seconds(), settings.busyFromHour, settings.busyToHour);
        if (busy && settings.clearInBusyHours == 0) {
            break;
        }
        const auto stepStarted = std::chrono::steady_clock::now();
        const ClearPace& pace = busy ? kBusyPace
                                     : (clearCatchingUp_ ? catch_up_pace(settings.quietFromHour, settings.quietToHour)
                                                         : pace_now(settings.quietFromHour, settings.quietToHour));
        DeadStepResult step;
        std::string error;
        if (!dead_items_step(database_, settings, marketListingsExists_, cursor, pace.items, now_seconds(), step,
                             error)) {
            log("clear-out: " + error);
            break;
        }
        if (step.removed > 0) {
            removedThisSlice += static_cast<long long>(step.removed);
            junkThisSlice += static_cast<long long>(step.junkRemoved);
            set_state("dead_items_removed_total",
                      state_value("dead_items_removed_total", 0) + static_cast<long long>(step.removed));
            if (step.junkRemoved > 0) {
                set_state("junk_items_removed_total",
                          state_value("junk_items_removed_total", 0) + static_cast<long long>(step.junkRemoved));
            }
        }
        if (step.scanDone) {
            set_state("dead_items_cursor", 0);
            set_state("dead_items_scan_done_at", now_seconds());
            clearCatchingUp_ = false;
            if (removedThisSlice > 0) {
                log("clear-out finished a full scan: " + std::to_string(removedThisSlice) + " items removed in this part (" +
                    std::to_string(junkThisSlice) + " of them junk), " +
                    std::to_string(state_value("dead_items_removed_total", 0)) +
                    " since the clear-out was first turned on.");
            }
            return true;
        }
        set_state("dead_items_cursor", static_cast<long long>(cursor));
        // 16 Dec 2026: while most of what a step looks at can go (a backlog),
        // take bigger steps outside the busy evening.
        clearCatchingUp_ = !busy && step.looked >= 100 && step.removed * 10 >= step.looked * 8;

        // 14 Nov 2026: rest as the time of day says (see ClearPace): in the
        // night as long as the step took, in the daytime twice as long, and
        // much longer after a slow step either way: the players come first.
        if (!pause(paced_rest(stepStarted, pace))) {
            break;
        }
    }
    if (removedThisSlice > 0) {
        log("clear-out removed " + std::to_string(removedThisSlice) + " old quick sold, opened or deleted items (" +
            std::to_string(junkThisSlice) + " of them junk); it carries on later.");
    }
    return false;
}

// One step of the drift canary clean-up: deletes unresolved drift_canary rows
// (steam_id 0) older than `cutoff` with event ids in (cursor, cursor + window],
// never past `lastId`, and moves the cursor on.
bool HostUpkeep::mint_records_step(DatabaseManager& database, unsigned long long& cursor, long long cutoff,
                                   std::size_t batch, long long& removedOut, long long& clearedUpToOut,
                                   bool& caughtUpOut, std::string& errorOut)
{
    removedOut = 0;
    clearedUpToOut = 0;
    caughtUpOut = false;
    errorOut.clear();
    batch = std::max<std::size_t>(1, batch);
    // The next records by the primary key. created_at only ever goes up with
    // mint_id, so the first one newer than the cutoff means the rest are too.
    std::vector<DbRow> rows;
    if (!database.query("SELECT mint_id, created_at FROM mint_events WHERE mint_id > ? ORDER BY mint_id LIMIT " +
                            std::to_string(batch),
                        {cursor}, rows)) {
        errorOut = database.last_error();
        return false;
    }
    unsigned long long lastOld = cursor;
    for (const DbRow& row : rows) {
        if (row.columns.size() < 2) {
            continue;
        }
        const long long createdAt = cell_ll(row.columns[1]);
        if (createdAt >= cutoff) {
            caughtUpOut = true;
            break;
        }
        lastOld = cell_ull(row.columns[0]);
        clearedUpToOut = createdAt;
    }
    if (rows.size() < batch) {
        caughtUpOut = true;  // reached the newest record
    }
    if (lastOld > cursor) {
        // One range of the primary key: touches only these old rows, never the
        // new ones being written at the end. Records made with staff boosted
        // odds stay, so "who was on boosted odds when that knife appeared"
        // can always be answered.
        if (!database.execute("DELETE FROM mint_events WHERE mint_id > ? AND mint_id <= ? AND created_at < ?"
                              " AND odds_profile <> 'admin2x'",
                              {cursor, lastOld, cutoff})) {
            errorOut = database.last_error();
            return false;
        }
        removedOut = static_cast<long long>(database.affected_rows());
        cursor = lastOld;
    }
    return true;
}

// 14 Nov 2026: works through the mint records clear-out until the deadline; true
// when it has caught up.
bool HostUpkeep::mint_records_slice(std::chrono::steady_clock::time_point deadline)
{
    int days = 0;
    int busyFrom = 0;
    int busyTo = 0;
    int quietFrom = 0;
    int quietTo = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        days = settings_.mintRecordDays;
        busyFrom = settings_.busyFromHour;
        busyTo = settings_.busyToHour;
        quietFrom = settings_.quietFromHour;
        quietTo = settings_.quietToHour;
    }
    if (days <= 0) {
        return false;
    }
    unsigned long long cursor = static_cast<unsigned long long>(std::max(0LL, state_value("mint_clear_cursor", 0)));
    long long removedThisSlice = 0;
    bool caughtUp = false;
    while (running_.load() && std::chrono::steady_clock::now() < deadline) {
        if (in_busy_hours(now_seconds(), busyFrom, busyTo)) {
            break;
        }
        const auto stepStarted = std::chrono::steady_clock::now();
        const ClearPace& pace = pace_now(quietFrom, quietTo);
        const long long cutoff = now_seconds() - static_cast<long long>(days) * 86400;
        const unsigned long long before = cursor;
        long long removed = 0;
        long long clearedUpTo = 0;
        std::string error;
        if (!mint_records_step(database_, cursor, cutoff, pace.mints, removed, clearedUpTo, caughtUp, error)) {
            log("mint records clear-out: a step failed and was left as it was: " + error);
            break;
        }
        if (cursor != before) {
            set_state("mint_clear_cursor", static_cast<long long>(cursor));
        }
        if (clearedUpTo > 0) {
            set_state("mint_cleared_upto", clearedUpTo);
        }
        if (removed > 0) {
            removedThisSlice += removed;
            set_state("mint_removed_total", state_value("mint_removed_total", 0) + removed);
        }
        if (caughtUp) {
            break;
        }
        if (!pause(paced_rest(stepStarted, pace))) {
            break;
        }
    }
    if (removedThisSlice > 0) {
        log("mint records clear-out removed " + std::to_string(removedThisSlice) + " records over " +
            std::to_string(days) + " days old" + (caughtUp ? "; it has caught up." : "; it carries on later."));
    }
    return caughtUp;
}

int HostUpkeep::quick_sale_keep_days(int quickSaleDays, int recoveryDays)
{
    if (quickSaleDays <= 0) {
        return 0;
    }
    return std::max(quickSaleDays, std::max(7, recoveryDays));
}

// 19 Nov 2026: one step of the quick sale records clear-out: deletes up to
// `batch` quick_sales rows sold before `cutoff`, oldest first. `caughtUpOut`
// when fewer than `batch` were left to delete.
bool HostUpkeep::quick_sales_step(DatabaseManager& database, long long cutoff, std::size_t batch,
                                  long long& removedOut, bool& caughtUpOut, std::string& errorOut)
{
    removedOut = 0;
    caughtUpOut = false;
    errorOut.clear();
    batch = std::max<std::size_t>(1, batch);
    // Oldest first along ix_quick_sales_time (sold_at). New sales are written
    // with the time now, far past the cutoff, so a step never waits on them.
    if (!database.execute("DELETE FROM quick_sales WHERE sold_at < ? ORDER BY sold_at LIMIT " + std::to_string(batch),
                          {cutoff})) {
        errorOut = database.last_error();
        return false;
    }
    removedOut = static_cast<long long>(database.affected_rows());
    caughtUpOut = removedOut < static_cast<long long>(batch);
    return true;
}

// 16 Dec 2026: one step of the cheap quick sale records merge: up to `batch`
// records after `cursor`, merged as plan_quick_sale_merges says.
bool HostUpkeep::quick_sales_merge_step(DatabaseManager& database, unsigned long long& cursor, long long cutoff,
                                        long long underCents, std::size_t batch, long long& foldedOut,
                                        bool& caughtUpOut, std::string& errorOut)
{
    foldedOut = 0;
    caughtUpOut = false;
    errorOut.clear();
    batch = std::max<std::size_t>(1, batch);
    // Along the primary key: sale_id and sold_at only ever go up together,
    // and new sales are written at the end, far past the cutoff.
    std::vector<DbRow> rows;
    if (!database.query("SELECT sale_id, steam_id, sold_at, batch_ref, value_cents, paid_cents, weight_milli, item_count"
                        " FROM quick_sales WHERE sale_id > ? ORDER BY sale_id LIMIT " + std::to_string(batch),
                        {cursor}, rows)) {
        errorOut = database.last_error();
        return false;
    }
    std::vector<QuickSaleLite> lites;
    lites.reserve(rows.size());
    for (const DbRow& row : rows) {
        if (row.columns.size() < 8) {
            continue;
        }
        QuickSaleLite lite;
        lite.saleId = cell_ull(row.columns[0]);
        lite.steamId = cell_ull(row.columns[1]);
        lite.soldAt = cell_ll(row.columns[2]);
        lite.batchRef = row.columns[3].value_or("");
        lite.valueCents = cell_ll(row.columns[4]);
        lite.paidCents = cell_ll(row.columns[5]);
        lite.weightMilli = cell_ll(row.columns[6]);
        lite.itemCount = row.columns[7] ? cell_ll(row.columns[7]) : 1;
        lites.push_back(std::move(lite));
    }
    unsigned long long last = cursor;
    bool pastCutoff = false;
    const std::vector<QuickSaleMerge> merges = plan_quick_sale_merges(lites, cutoff, underCents, last, pastCutoff);
    caughtUpOut = pastCutoff || rows.size() < batch;
    if (!merges.empty()) {
        if (!database.begin_transaction()) {
            errorOut = database.last_error();
            return false;
        }
        bool ok = true;
        for (const QuickSaleMerge& merge : merges) {
            if (!ok) {
                break;
            }
            const long long rateBp = merge.valueCents > 0 ? merge.paidCents * 10000 / merge.valueCents : 0;
            const std::string name = std::to_string(merge.itemCount) + " cheap items, quick sold together";
            ok = database.execute("UPDATE quick_sales SET item_count = ?, value_cents = ?, paid_cents = ?,"
                                  " weight_milli = ?, rate_bp = ?, item_name = ? WHERE sale_id = ? AND item_count = 1",
                                  {merge.itemCount, merge.valueCents, merge.paidCents, merge.weightMilli, rateBp, name,
                                   merge.keepSaleId});
            if (ok && database.affected_rows() == 0) {
                continue;  // changed since it was read: leave this sale alone
            }
            if (ok) {
                ok = database.execute("DELETE FROM quick_sales WHERE sale_id IN (" + marks(merge.dropSaleIds.size()) +
                                          ") AND item_count = 1",
                                      as_params(merge.dropSaleIds));
                if (ok) {
                    foldedOut += static_cast<long long>(database.affected_rows());
                }
            }
        }
        if (ok) {
            ok = database.commit();
        }
        if (!ok) {
            errorOut = database.last_error();
            database.rollback();
            foldedOut = 0;
            return false;
        }
    }
    cursor = last;
    return true;
}

// 19 Nov 2026: the same for integrity events staff marked as dealt with before
// `cutoff`. Open events (resolved_at 0) are never deleted.
bool HostUpkeep::done_alerts_step(DatabaseManager& database, long long cutoff, std::size_t batch,
                                  long long& removedOut, bool& caughtUpOut, std::string& errorOut)
{
    removedOut = 0;
    caughtUpOut = false;
    errorOut.clear();
    batch = std::max<std::size_t>(1, batch);
    // Along ix_integrity_events_open (resolved_at, created_at). resolved_at 0
    // means still open: those are never in the range, and new alerts (written
    // open) and alerts being marked as dealt with now (resolved_at = now) are
    // outside it too.
    if (!database.execute("DELETE FROM integrity_events WHERE resolved_at > 0 AND resolved_at < ?"
                          " ORDER BY resolved_at LIMIT " + std::to_string(batch),
                          {cutoff})) {
        errorOut = database.last_error();
        return false;
    }
    removedOut = static_cast<long long>(database.affected_rows());
    caughtUpOut = removedOut < static_cast<long long>(batch);
    return true;
}

// 9 Dec 2026: the same for chat messages (chat_messages, report_chat.hpp) typed
// before `cutoff`. Always on: chat is kept 7 days, never longer. The copies on
// chat reports (player_report_chat) are not touched.
bool HostUpkeep::old_chat_step(DatabaseManager& database, long long cutoff, std::size_t batch,
                               long long& removedOut, bool& caughtUpOut, std::string& errorOut)
{
    removedOut = 0;
    caughtUpOut = false;
    errorOut.clear();
    batch = std::max<std::size_t>(1, batch);
    // Oldest first along ix_chat_messages_at. New lines are written with the
    // time now, far past the cutoff.
    if (!database.execute("DELETE FROM chat_messages WHERE at < ? ORDER BY at LIMIT " + std::to_string(batch),
                          {cutoff})) {
        errorOut = database.last_error();
        return false;
    }
    removedOut = static_cast<long long>(database.affected_rows());
    caughtUpOut = removedOut < static_cast<long long>(batch);
    return true;
}

// 19 Nov 2026: works through the old quick sale records and dealt-with alerts
// until the deadline; true when both have caught up.
bool HostUpkeep::old_records_slice(std::chrono::steady_clock::time_point deadline)
{
    int saleDays = 0;
    int alertDays = 0;
    int mergeHours = 0;
    long long mergeUnderCents = 0;
    int busyFrom = 0;
    int busyTo = 0;
    int quietFrom = 0;
    int quietTo = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        saleDays = settings_.quickSaleDays;
        alertDays = settings_.doneAlertDays;
        mergeHours = settings_.quickSaleMergeHours;
        mergeUnderCents = settings_.quickSaleMergeUnderCents;
        busyFrom = settings_.busyFromHour;
        busyTo = settings_.busyToHour;
        quietFrom = settings_.quietFromHour;
        quietTo = settings_.quietToHour;
    }
    if (saleDays > 0) {
        // The quick sell rate fading reads this many days back; read fresh
        // each slice, because staff can change it in the auction settings.
        int recoveryDays = 7;
        std::vector<DbRow> rows;
        if (database_.query("SELECT config_value FROM auction_config WHERE config_key = 'quicksell_recovery_days'", {},
                            rows) &&
            !rows.empty() && !rows[0].columns.empty() && rows[0].columns[0]) {
            const long long stored = cell_ll(rows[0].columns[0]);
            if (stored > 0) {
                recoveryDays = static_cast<int>(std::min(3650LL, stored));
            }
        }
        saleDays = quick_sale_keep_days(saleDays, recoveryDays);
    }
    bool salesDone = saleDays <= 0;
    bool alertsDone = alertDays <= 0;
    // 16 Dec 2026: cheap quick sale records merged per sale (only once
    // quick_sales.item_count is there, see ensure_ready).
    bool mergeDone = mergeHours <= 0 || mergeUnderCents <= 0 || quickSaleCountColumn_ != 1;
    unsigned long long mergeCursor =
        static_cast<unsigned long long>(std::max(0LL, state_value("quick_sales_merge_cursor", 0)));
    long long foldedThisSlice = 0;
    // 9 Dec 2026: chat messages over 7 days old (report_chat.hpp). Always on.
    if (!chatTableMade_) {
        chatTableMade_ = database_.execute(report_chat::kChatTableSql);
    }
    bool chatDone = !chatTableMade_;
    long long salesThisSlice = 0;
    long long alertsThisSlice = 0;
    long long chatThisSlice = 0;
    while (running_.load() && std::chrono::steady_clock::now() < deadline &&
           !(mergeDone && salesDone && alertsDone && chatDone)) {
        if (in_busy_hours(now_seconds(), busyFrom, busyTo)) {
            break;
        }
        const auto stepStarted = std::chrono::steady_clock::now();
        const ClearPace& pace = pace_now(quietFrom, quietTo);
        long long removed = 0;
        std::string error;
        if (!mergeDone) {
            const unsigned long long before = mergeCursor;
            if (!quick_sales_merge_step(database_, mergeCursor,
                                        now_seconds() - static_cast<long long>(mergeHours) * 3600, mergeUnderCents,
                                        pace.mints, removed, mergeDone, error)) {
                log("quick sale records merge: a step failed and was left as it was: " + error);
                mergeDone = true;  // try again on the next slice
            } else {
                if (mergeCursor != before) {
                    set_state("quick_sales_merge_cursor", static_cast<long long>(mergeCursor));
                }
                if (removed > 0) {
                    foldedThisSlice += removed;
                    set_state("quick_sales_folded_total", state_value("quick_sales_folded_total", 0) + removed);
                }
            }
        } else if (!salesDone) {
            if (!quick_sales_step(database_, now_seconds() - static_cast<long long>(saleDays) * 86400, pace.mints,
                                  removed, salesDone, error)) {
                log("quick sale records clear-out: a step failed and was left as it was: " + error);
                salesDone = true;  // try again on the next slice
            } else {
                set_state("quick_sales_keep_days", saleDays);
                if (removed > 0) {
                    salesThisSlice += removed;
                    set_state("quick_sales_removed_total", state_value("quick_sales_removed_total", 0) + removed);
                }
                if (salesDone) {
                    set_state("quick_sales_caught_up_at", now_seconds());
                }
            }
        } else if (!alertsDone) {
            if (!done_alerts_step(database_, now_seconds() - static_cast<long long>(alertDays) * 86400, pace.mints,
                                  removed, alertsDone, error)) {
                log("dealt-with alerts clear-out: a step failed and was left as it was: " + error);
                alertsDone = true;
            } else {
                set_state("done_alerts_keep_days", alertDays);
                if (removed > 0) {
                    alertsThisSlice += removed;
                    set_state("done_alerts_removed_total", state_value("done_alerts_removed_total", 0) + removed);
                }
                if (alertsDone) {
                    set_state("done_alerts_caught_up_at", now_seconds());
                }
            }
        } else {
            if (!old_chat_step(database_, now_seconds() - static_cast<long long>(report_chat::kKeepDays) * 86400,
                               pace.mints, removed, chatDone, error)) {
                log("old chat messages clear-out: a step failed and was left as it was: " + error);
                chatDone = true;
            } else if (removed > 0) {
                chatThisSlice += removed;
                set_state("old_chat_removed_total", state_value("old_chat_removed_total", 0) + removed);
            }
        }
        if (!pause(paced_rest(stepStarted, pace))) {
            break;
        }
    }
    if (foldedThisSlice > 0) {
        log("quick sale records merge folded " + std::to_string(foldedThisSlice) +
            " cheap records into one line per sale" + (mergeDone ? "; it has caught up." : "; it carries on later."));
    }
    if (salesThisSlice > 0) {
        log("quick sale records clear-out removed " + std::to_string(salesThisSlice) + " records over " +
            std::to_string(saleDays) + " days old" + (salesDone ? "; it has caught up." : "; it carries on later."));
    }
    if (alertsThisSlice > 0) {
        log("dealt-with alerts clear-out removed " + std::to_string(alertsThisSlice) + " alerts dealt with over " +
            std::to_string(alertDays) + " days ago" + (alertsDone ? "; it has caught up." : "; it carries on later."));
    }
    if (chatThisSlice > 0) {
        log("old chat messages clear-out removed " + std::to_string(chatThisSlice) + " messages over " +
            std::to_string(report_chat::kKeepDays) + " days old" + (chatDone ? "; it has caught up." : "; it carries on later."));
    }
    return mergeDone && salesDone && alertsDone && chatDone;
}

// Checks a few items at a time for a skin that changed by itself, which must
// never happen.
bool HostUpkeep::drift_canary_step(DatabaseManager& database, unsigned long long& cursor, unsigned long long lastId,
                                   long long cutoff, unsigned long long window, long long& removedOut, bool& doneOut,
                                   std::string& errorOut)
{
    removedOut = 0;
    doneOut = false;
    errorOut.clear();
    if (cursor >= lastId) {
        doneOut = true;
        return true;
    }
    const unsigned long long to = std::min(lastId, cursor + std::max<unsigned long long>(1, window));
    // By the primary key, a window of ids at a time: each step touches only
    // the rows in its window, so it never holds the table up.
    if (!database.execute("DELETE FROM integrity_events WHERE event_id > ? AND event_id <= ?"
                          " AND kind = 'drift_canary' AND steam_id = 0 AND resolved_at = 0 AND created_at < ?",
                          {cursor, to, cutoff})) {
        errorOut = database.last_error();
        return false;
    }
    removedOut = static_cast<long long>(database.affected_rows());
    cursor = to;
    doneOut = cursor >= lastId;
    return true;
}

const char* HostUpkeep::open_refusal_kinds_sql()
{
    return "('refused_attr_change','refused_new_item','save_omitted_rows','refused_balance')";
}

// 5 Dec 2026: one step of the old save refusals clean-up.
bool HostUpkeep::open_refusals_step(DatabaseManager& database, unsigned long long& cursor, unsigned long long lastId,
                                    long long cutoff, unsigned long long window, long long& removedOut, bool& doneOut,
                                    std::string& errorOut)
{
    removedOut = 0;
    doneOut = false;
    errorOut.clear();
    if (cursor >= lastId) {
        doneOut = true;
        return true;
    }
    const unsigned long long to = std::min(lastId, cursor + std::max<unsigned long long>(1, window));
    // By the primary key, a window of ids at a time, like the drift canary
    // clean-up: each step only touches the rows in its window.
    if (!database.execute(std::string("DELETE FROM integrity_events WHERE event_id > ? AND event_id <= ?"
                                      " AND resolved_at = 0 AND created_at < ? AND kind IN ") +
                              open_refusal_kinds_sql(),
                          {cursor, to, cutoff})) {
        errorOut = database.last_error();
        return false;
    }
    removedOut = static_cast<long long>(database.affected_rows());
    cursor = to;
    doneOut = cursor >= lastId;
    return true;
}

bool HostUpkeep::rest_after(std::chrono::steady_clock::time_point stepStarted)
{
    // The clear-out's rule: three times as long as the step took (at least two
    // seconds), and much longer after a slow step: the players come first.
    const auto took =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - stepStarted);
    const std::chrono::milliseconds rest = took >= kDeadSlowStep
                                               ? std::chrono::milliseconds(kDeadBusyPause)
                                               : std::max<std::chrono::milliseconds>(kDeadPauseMin,
                                                                                     took * kDeadPauseTimesStep);
    return pause(rest);
}


// Does that check until its time is up.
bool HostUpkeep::drift_canary_slice(std::chrono::steady_clock::time_point deadline)
{
    int busyFrom = 0;
    int busyTo = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        busyFrom = settings_.busyFromHour;
        busyTo = settings_.busyToHour;
    }
    if (state_value("drift_cleanup_running", 0) != 1) {
        if (now_seconds() - state_value("drift_cleanup_done_at", 0) < kDriftEverySeconds) {
            return false;
        }
        // Where this pass ends: the newest row there is now. Rows written
        // after it are the newest canaries, which are kept anyway.
        std::vector<DbRow> rows;
        if (!database_.query("SELECT COALESCE(MAX(event_id), 0) FROM integrity_events", {}, rows) || rows.empty() ||
            rows[0].columns.empty()) {
            log("drift canary clean-up: could not read the newest integrity event: " + database_.last_error());
            return false;
        }
        set_state("drift_cleanup_last_id", cell_ll(rows[0].columns[0]));
        set_state("drift_cleanup_cursor", 0);
        set_state("drift_cleanup_running", 1);
    }
    const unsigned long long lastId =
        static_cast<unsigned long long>(std::max(0LL, state_value("drift_cleanup_last_id", 0)));
    unsigned long long cursor = static_cast<unsigned long long>(std::max(0LL, state_value("drift_cleanup_cursor", 0)));
    long long removedThisSlice = 0;
    while (running_.load() && std::chrono::steady_clock::now() < deadline) {
        if (in_busy_hours(now_seconds(), busyFrom, busyTo)) {
            break;
        }
        const auto stepStarted = std::chrono::steady_clock::now();
        long long removed = 0;
        bool done = false;
        std::string error;
        if (!drift_canary_step(database_, cursor, lastId, now_seconds() - kDriftKeepSeconds, kDriftWindow, removed, done,
                               error)) {
            log("drift canary clean-up: a step could not be done and was left as it was: " + error);
            break;
        }
        if (removed > 0) {
            removedThisSlice += removed;
            set_state("drift_cleanup_removed_total", state_value("drift_cleanup_removed_total", 0) + removed);
        }
        set_state("drift_cleanup_cursor", static_cast<long long>(cursor));
        if (done) {
            set_state("drift_cleanup_running", 0);
            set_state("drift_cleanup_done_at", now_seconds());
            log("drift canary clean-up finished: " + std::to_string(removedThisSlice) + " old repeats deleted in this part, " +
                std::to_string(state_value("drift_cleanup_removed_total", 0)) + " in all.");
            return true;
        }
        if (!rest_after(stepStarted)) {
            break;
        }
    }
    if (removedThisSlice > 0) {
        log("drift canary clean-up deleted " + std::to_string(removedThisSlice) + " old repeats; it carries on later.");
    }
    return false;
}

// 5 Dec 2026: old open save refusals; true when a full pass finished.
bool HostUpkeep::open_refusals_slice(std::chrono::steady_clock::time_point deadline)
{
    int busyFrom = 0;
    int busyTo = 0;
    int keepDays = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        busyFrom = settings_.busyFromHour;
        busyTo = settings_.busyToHour;
        keepDays = settings_.openRefusalDays;
    }
    if (keepDays <= 0) {
        return false;
    }
    if (state_value("open_refusals_running", 0) != 1) {
        if (now_seconds() - state_value("open_refusals_done_at", 0) < kRefusalsEverySeconds) {
            return false;
        }
        std::vector<DbRow> rows;
        if (!database_.query("SELECT COALESCE(MAX(event_id), 0) FROM integrity_events", {}, rows) || rows.empty() ||
            rows[0].columns.empty()) {
            log("old save refusals clean-up: could not read the newest integrity event: " + database_.last_error());
            return false;
        }
        set_state("open_refusals_last_id", cell_ll(rows[0].columns[0]));
        set_state("open_refusals_cursor", 0);
        set_state("open_refusals_running", 1);
    }
    set_state("open_refusals_keep_days", keepDays);
    const unsigned long long lastId =
        static_cast<unsigned long long>(std::max(0LL, state_value("open_refusals_last_id", 0)));
    unsigned long long cursor =
        static_cast<unsigned long long>(std::max(0LL, state_value("open_refusals_cursor", 0)));
    const long long cutoff = now_seconds() - static_cast<long long>(keepDays) * 86400;
    long long removedThisSlice = 0;
    while (running_.load() && std::chrono::steady_clock::now() < deadline) {
        if (in_busy_hours(now_seconds(), busyFrom, busyTo)) {
            break;
        }
        const auto stepStarted = std::chrono::steady_clock::now();
        long long removed = 0;
        bool done = false;
        std::string error;
        if (!open_refusals_step(database_, cursor, lastId, cutoff, kDriftWindow, removed, done, error)) {
            log("old save refusals clean-up: a step could not be done and was left as it was: " + error);
            break;
        }
        if (removed > 0) {
            removedThisSlice += removed;
            set_state("open_refusals_removed_total", state_value("open_refusals_removed_total", 0) + removed);
        }
        set_state("open_refusals_cursor", static_cast<long long>(cursor));
        if (done) {
            set_state("open_refusals_running", 0);
            set_state("open_refusals_done_at", now_seconds());
            log("old save refusals clean-up finished a pass: " + std::to_string(removedThisSlice) +
                " lines over " + std::to_string(keepDays) + " days old deleted in this part, " +
                std::to_string(state_value("open_refusals_removed_total", 0)) + " in all.");
            return true;
        }
        if (!rest_after(stepStarted)) {
            break;
        }
    }
    if (removedThisSlice > 0) {
        log("old save refusals clean-up deleted " + std::to_string(removedThisSlice) +
            " lines; it carries on later.");
    }
    return false;
}

// Makes the look-up index for the checks, when it is quiet.
void HostUpkeep::integrity_index_step()
{
    if (integrityIndexReady_ || state_value("drift_cleanup_done_at", 0) == 0) {
        return;
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT COUNT(*) FROM information_schema.STATISTICS WHERE TABLE_SCHEMA = DATABASE()"
                         " AND TABLE_NAME = 'integrity_events' AND INDEX_NAME = ?",
                         {std::string(kIntegrityIndexName)}, rows) ||
        rows.empty() || rows[0].columns.empty()) {
        return;
    }
    if (cell_ll(rows[0].columns[0]) > 0) {
        integrityIndexReady_ = true;
        set_state("integrity_index_ready", 1);
        return;
    }
    if (now_seconds() - state_value("integrity_index_tried_at", 0) < kIntegrityIndexRetrySeconds) {
        return;
    }
    set_state("integrity_index_tried_at", now_seconds());
    const auto started = std::chrono::steady_clock::now();
    if (!database_.execute(std::string("ALTER TABLE integrity_events ADD INDEX IF NOT EXISTS ") + kIntegrityIndexName +
                           " (resolved_at, kind), ALGORITHM=INPLACE, LOCK=NONE")) {
        log("the integrity events index could not be added yet (" + database_.last_error() + "); tried again tomorrow.");
        return;
    }
    integrityIndexReady_ = true;
    set_state("integrity_index_ready", 1);
    log("added the integrity events index for the numbers dashboard in " +
        std::to_string(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started).count()) +
        " seconds.");
}

void HostUpkeep::loop()
{
    // Give the host a minute to start up and the players to reconnect first.
    if (!pause(std::chrono::seconds(60))) {
        return;
    }
    auto nextMedals = std::chrono::steady_clock::now();
    bool announcedError = false;
    bool medalsOffNoted = false;
    while (running_.load()) {
        // A bare std::thread: anything thrown out of here would end the host.
        try {
            std::string error;
            if (!ensure_ready(error)) {
                if (!announcedError) {
                    log(error + " (trying again every minute)");
                    announcedError = true;
                }
            } else {
                announcedError = false;
                Settings settings;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    settings = settings_;
                }
                // 6 Dec 2026: a cheater banned since the last look: the rating
                // they took from players this season goes back (and a lifted
                // ban is undone). Every two minutes, at any hour.
                if (std::chrono::steady_clock::now() >= nextCheatRefunds_) {
                    std::string refundError;
                    if (!cheat_refunds_pass(database_, [this](const std::string& line) { log(line); }, refundError)) {
                        log("cheater bans: could not look at the bans: " + refundError);
                    }
                    std::function<void()> job;
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        job = twoMinuteJob_;
                    }
                    if (job) {
                        job();
                    }
                    // 23 Dec 2026: where the players' Steam pictures are, for the website.
                    if (now_seconds() >= steamPicturesRestUntil_) {
                        const steam_pictures::PassResult pictures = steam_pictures::pass(
                            database_, steam_pictures::ask_steam, [this] { return running_.load(); }, now_seconds());
                        if (!pictures.error.empty()) {
                            log("Steam pictures: could not be saved, tried again in an hour: " + pictures.error);
                        }
                        steamPicturesRestUntil_ =
                            now_seconds() + (pictures.error.empty() ? pictures.restSeconds : 3600);
                    }
                    nextCheatRefunds_ = std::chrono::steady_clock::now() + std::chrono::minutes(2);
                }
                if (settings.floatMedalsMinutes > 0) {
                    float_index_step(settings);
                }
                const auto now = std::chrono::steady_clock::now();
                if (settings.floatMedalsMinutes > 0 && now >= nextMedals) {
                    float_medals_pass();
                    nextMedals = std::chrono::steady_clock::now() + std::chrono::minutes(settings.floatMedalsMinutes);
                } else if (settings.floatMedalsMinutes <= 0 && !medalsOffNoted) {
                    // Off: the inventory falls back to working them out itself.
                    set_state("float_medals_ready", 0);
                    medalsOffNoted = true;
                }
                if (!in_busy_hours(now_seconds(), settings.busyFromHour, settings.busyToHour)) {
                    drift_canary_slice(std::min(std::chrono::steady_clock::now() + std::chrono::minutes(3),
                                                std::max(nextMedals, std::chrono::steady_clock::now() +
                                                                         std::chrono::minutes(1))));
                    integrity_index_step();
                    // 5 Dec 2026: old open save refusals, the same way.
                    if (settings.openRefusalDays > 0) {
                        open_refusals_slice(std::min(std::chrono::steady_clock::now() + std::chrono::minutes(3),
                                                     std::max(nextMedals, std::chrono::steady_clock::now() +
                                                                              std::chrono::minutes(1))));
                    }
                }
                // 14 Nov 2026: mint records over mint_record_days old, in
                // slices of up to 3 minutes; once caught up it looks again
                // every 10 minutes.
                if (settings.mintRecordDays > 0 && std::chrono::steady_clock::now() >= nextMints_ &&
                    !in_busy_hours(now_seconds(), settings.busyFromHour, settings.busyToHour)) {
                    if (mint_records_slice(std::min(std::chrono::steady_clock::now() + std::chrono::minutes(3),
                                                    std::max(nextMedals, std::chrono::steady_clock::now() +
                                                                             std::chrono::minutes(1))))) {
                        nextMints_ = std::chrono::steady_clock::now() + kMintRecheck;
                    }
                }
                // 19 Nov 2026: quick sale records over quick_sale_days old and
                // alerts dealt with over done_alert_days ago, the same way.
                // 9 Dec 2026: chat messages over 7 days old too, so this runs
                // even when both of those are switched off.
                if (std::chrono::steady_clock::now() >= nextOldRecords_ &&
                    !in_busy_hours(now_seconds(), settings.busyFromHour, settings.busyToHour)) {
                    if (old_records_slice(std::min(std::chrono::steady_clock::now() + std::chrono::minutes(3),
                                                   std::max(nextMedals, std::chrono::steady_clock::now() +
                                                                            std::chrono::minutes(1))))) {
                        nextOldRecords_ = std::chrono::steady_clock::now() + kOldRecordsRecheck;
                    }
                }
                // 16 Dec 2026: the next scan starts clear_rescan_minutes after the
                // last one finished (it was a day), and with clear_in_busy_hours=1
                // it also runs, slowly, in the busy evening.
                if (settings.deadItemDays > 0 &&
                    (settings.clearInBusyHours != 0 ||
                     !in_busy_hours(now_seconds(), settings.busyFromHour, settings.busyToHour))) {
                    const long long cursor = state_value("dead_items_cursor", 0);
                    const long long doneAt = state_value("dead_items_scan_done_at", 0);
                    const long long rescanSeconds = std::max(5LL, static_cast<long long>(settings.clearRescanMinutes)) * 60;
                    if (cursor > 0 || now_seconds() - doneAt >= rescanSeconds) {
                        // Never past the next medal pass by much.
                        dead_items_slice(std::min(std::chrono::steady_clock::now() + kSliceLength,
                                                  std::max(nextMedals, std::chrono::steady_clock::now() +
                                                                           std::chrono::minutes(1))));
                    }
                }
            }
        } catch (const std::exception& exception) {
            log(std::string("a pass failed and was skipped: ") + exception.what());
        } catch (...) {
            log("a pass failed and was skipped.");
        }
        if (!pause(std::chrono::seconds(30))) {
            break;
        }
    }
}

}  // namespace cs
