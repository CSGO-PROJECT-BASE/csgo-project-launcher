// Host upkeep (8 Nov 2026): two background jobs that keep the host quick.
//
// 1. Float medals. A player's medals (No.1, No.2, No.3 lowest float of a
//    skin on the host) used to be worked out every time an inventory was
//    opened, by ranking every copy of every skin that player owned against
//    the whole server: 4 to 9 seconds a time on a 49 million item database,
//    and the database was stuck behind it for everyone (host speed check, 7
//    Nov 2026). Now this job ranks every skin in the background, a few at a
//    time, and keeps only the top three of each in the float_medals table.
//    Opening an inventory reads that table: a few milliseconds.
//
// 2. The clear-out. Items that were quick sold or deleted more than
//    dead_item_days ago (10, the owner's choice on 7 Nov 2026) are removed,
//    with their ownership history. Never touched: anything that was ever in
//    a trade (the trade history is the evidence in a dispute), storage unit
//    items, anything in a live auction, and the items retired by the economy
//    reset (they can still be handed back). The money records (wallet ledger
//    and the rest) are kept; they carry the item name themselves. (Mint
//    records, quick sale records and dealt-with alerts have their own
//    clear-outs since 14 and 19 Nov 2026, see 6 below.) Works in small batches with pauses, and stays out of the
//    busy evening hours, so players never feel it.
//    Changed 14 Nov 2026 (the owner's rule): items are kept 5 days by default,
//    and mint records are cleared out too once they are mint_record_days (5)
//    old, except those made with staff boosted odds. The clear-outs go
//    faster outside the busy evening, fastest in the quiet night hours.
//
// 6. Old quick sale records and dealt-with alerts (19 Nov 2026, the owner's
//    rule). quick_sales rows over quick_sale_days (7) old are deleted: the
//    host only reads the last week of them (the quick sell rate fading, the
//    day and week totals, the admin list of the latest sales), and never
//    fewer days than quicksell_recovery_days in the auction settings, so the
//    rate fading always sees every sale it counts. integrity_events rows that
//    staff marked as dealt with more than done_alert_days (14) ago are
//    deleted; open ones are never touched. Same hours and pace as the mint
//    records clear-out, a few thousand rows a step, oldest first.
//
// 7. Old open save refusals (5 Dec 2026). The host writes a line in
//    integrity_events when it refuses part of a launcher's inventory save
//    (refused_attr_change, refused_new_item, save_omitted_rows,
//    refused_balance). The change itself was already blocked, so the line is
//    only there for staff to look at. About 11 million had piled up, nearly
//    all from launchers sending the same item again and again. Open lines of
//    those four kinds over open_refusal_days (30) old are deleted in small
//    steps along the event ids, once a day, like the drift canary clean-up.
//    Every other kind (implausible items, mint replays, rate anomalies) is
//    never touched.
//
// 8. Junk is cleared within hours (16 Dec 2026, the owner's rule: "only keep
//    the data we need"). On 16 December 99.8 percent of the 129 million item
//    rows were dead: cases bought and opened straight away, and ordinary skins
//    quick sold or put into trade-ups seconds after Quick open made them. Each
//    case opened left about 2 KB behind (two item rows, four history rows, a
//    mint record and a quick sale record) and the disk filled.
//    - Junk is a dead item that came from a case, the shop or a trade-up
//      (origin mint_purchase, mint_unbox, mint_tradeup, mint_red_tradeup),
//      with no name tag, stickers or souvenir, and that ended as:
//        an opened case (consumed_unbox): cleared after junk_used_up_hours (2);
//        a trade-up input of rarity junk_max_rarity (3, Restricted) or lower
//          (consumed_tradeup, consumed_red_tradeup): after junk_used_up_hours;
//        a quick sold item of that rarity or lower (quick_sell): after
//          junk_sold_hours (12), so Admin Restore still has half a day.
//      Everything else keeps the full dead_item_days, and every safety check
//      of the clear-out still applies (trades, storage units, auctions).
//    - Drops, season rewards, pass rewards, Classified and better skins,
//      knives and gloves are never junk.
//    - The clear-out no longer waits a day between scans: it starts the next
//      one clear_rescan_minutes (30) after the last finished, and with
//      clear_in_busy_hours=1 it also runs in the busy evening, slowly. When
//      most of what it looks at can go (a backlog), it takes bigger steps.
//    - Cheap quick sale records (under quick_sale_merge_under_cents, 500) are
//      merged into one row per sale once quick_sale_merge_hours (2) old:
//      summed value, pay and weight, with item_count saying how many. The
//      quick sell rate fading already adds up each moment's weight, so it is
//      unchanged.
//
// Its own database connection and its own thread: nothing here holds a lock
// any player request waits on. Settings in csgo_project_upkeep.cfg next
// to the host (made with the defaults on first start).
#pragma once

#include "csgo_project/database_manager.hpp"
#include "csgo_project/database_settings.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace cs {

class HostUpkeep {
public:
    using Logger = std::function<void(const std::string&)>;

    struct Settings {
        int deadItemDays = 5;         // 0 turns the clear-out off (10 until 14 Nov 2026)
        int mintRecordDays = 5;       // 14 Nov 2026: mint records older than this are cleared out; 0 keeps all
        int quickSaleDays = 7;        // 19 Nov 2026: quick sale records older than this are cleared out; 0 keeps all
        int doneAlertDays = 14;       // 19 Nov 2026: alerts dealt with longer ago than this are cleared out; 0 keeps all
        int openRefusalDays = 30;     // 5 Dec 2026: open save refusal lines older than this are cleared out; 0 keeps all
        int floatMedalsMinutes = 15;  // gap between two float medal passes; 0 turns them off
        int busyFromHour = 17;        // UK hour the clear-out stops for the evening
        int busyToHour = 24;          // UK hour it may start again (24 = midnight)
        int quietFromHour = 0;        // 14 Nov 2026: UK hours the clear-outs go fastest
        int quietToHour = 9;
        // 16 Dec 2026: junk cleared within hours (see 8 above).
        int junkUsedUpHours = 2;        // opened cases and ordinary trade-up inputs; 0 = only after dead_item_days
        int junkSoldHours = 12;         // ordinary skins quick sold; 0 = only after dead_item_days
        int junkMaxRarity = 3;          // Restricted and below (models.hpp RarityTier) count as ordinary
        int clearRescanMinutes = 30;    // gap between two full clear-out scans (was a day)
        int clearInBusyHours = 1;       // 1 = the item clear-out also runs, slowly, in the busy evening
        int quickSaleMergeHours = 2;    // cheap quick sale records merged per sale after this; 0 = off
        int quickSaleMergeUnderCents = 500;  // "cheap": worth less than this
    };

    // 16 Dec 2026: one dead item as the clear-out sees it.
    struct DeadItemFacts {
        std::string lastReason;  // the reason on its newest history row
        std::string origin;      // item_instances.origin
        int rarity = 0;          // item_definitions.rarity
        bool personalised = false;  // a name tag, stickers or souvenir
    };
    // How many hours after it died this item counts as junk and may go, or 0
    // when it is not junk (it then waits the full dead_item_days).
    static int junk_hours(const Settings& settings, const DeadItemFacts& item);

    // 16 Dec 2026: one quick sale record as the merge sees it, and the plan.
    struct QuickSaleLite {
        unsigned long long saleId = 0;
        unsigned long long steamId = 0;
        long long soldAt = 0;
        std::string batchRef;
        long long valueCents = 0;
        long long paidCents = 0;
        long long weightMilli = 0;
        long long itemCount = 1;
    };
    struct QuickSaleMerge {
        unsigned long long keepSaleId = 0;          // this row becomes the merged one
        std::vector<unsigned long long> dropSaleIds;  // these are folded into it and deleted
        long long itemCount = 0;
        long long valueCents = 0;
        long long paidCents = 0;
        long long weightMilli = 0;
    };
    // Groups the cheap, single rows of one sale (same player, moment and
    // batch) among `rows` (in sale_id order), stopping at the first row sold
    // at or after `cutoff`. `lastOut` is the last sale_id looked at (the next
    // cursor); `caughtUpOut` when a row past the cutoff was reached.
    static std::vector<QuickSaleMerge> plan_quick_sale_merges(const std::vector<QuickSaleLite>& rows, long long cutoff,
                                                              long long underCents, unsigned long long& lastOut,
                                                              bool& caughtUpOut);

    HostUpkeep() = default;
    ~HostUpkeep();
    HostUpkeep(const HostUpkeep&) = delete;
    HostUpkeep& operator=(const HostUpkeep&) = delete;

    void configure(const std::filesystem::path& configDirectory);
    void set_logger(Logger logger);
    // Run every two minutes on the upkeep thread, after the cheater bans were
    // looked at (20 Dec 2026: the friend-code rewards). Set before start().
    void set_two_minute_job(std::function<void()> job);
    void start();
    void stop();

    // Pure helpers (tested in tools/host_upkeep_tests.cpp).
    static Settings parse_settings(const std::string& text);
    static std::string default_settings_text();
    // True when the UK hour at utcNow is inside [fromHour, toHour).
    static bool in_busy_hours(long long utcNow, int fromHour, int toHour);
    // Ids, in order, as "?,?,?" for an IN list.
    static std::string marks(std::size_t count);
    // One step of the drift canary clean-up: deletes unresolved drift_canary
    // rows (steam_id 0) older than `cutoff` with event ids in (cursor,
    // cursor + window], never past `lastId`, and moves the cursor on. True when
    // the step ran; `doneOut` once the cursor reached lastId.
    // 14 Nov 2026: one step of the mint records clear-out. Looks at up to
    // `batch` records after `cursor` and deletes those older than `cutoff`,
    // except ones made with staff boosted odds (admin2x). Moves the cursor
    // to the last old record; `clearedUpToOut` is that record's time.
    // `caughtUpOut` once a record newer than the cutoff, or the newest
    // record, was reached.
    static bool mint_records_step(DatabaseManager& database, unsigned long long& cursor, long long cutoff,
                                  std::size_t batch, long long& removedOut, long long& clearedUpToOut,
                                  bool& caughtUpOut, std::string& errorOut);
    // 19 Nov 2026: one step of the quick sale records clear-out: deletes up
    // to `batch` quick_sales rows sold before `cutoff`, oldest first.
    // `caughtUpOut` when fewer than `batch` were left to delete.
    static bool quick_sales_step(DatabaseManager& database, long long cutoff, std::size_t batch,
                                 long long& removedOut, bool& caughtUpOut, std::string& errorOut);
    // 19 Nov 2026: the same for integrity events staff marked as dealt with
    // before `cutoff`. Open events (resolved_at 0) are never deleted.
    static bool done_alerts_step(DatabaseManager& database, long long cutoff, std::size_t batch,
                                 long long& removedOut, bool& caughtUpOut, std::string& errorOut);
    // 9 Dec 2026: the same for chat messages (chat_messages, report_chat.hpp)
    // typed before `cutoff`. Always on: chat is kept 7 days, never longer.
    // The copies on chat reports (player_report_chat) are not touched.
    static bool old_chat_step(DatabaseManager& database, long long cutoff, std::size_t batch,
                              long long& removedOut, bool& caughtUpOut, std::string& errorOut);
    // The quick sale records kept: quick_sale_days, but never fewer than the
    // quick sell recovery days (the rate fading reads that far back) or 7
    // (the admin page's week totals). 0 when quickSaleDays is 0 (kept).
    static int quick_sale_keep_days(int quickSaleDays, int recoveryDays);
    static bool drift_canary_step(DatabaseManager& database, unsigned long long& cursor, unsigned long long lastId,
                                  long long cutoff, unsigned long long window, long long& removedOut, bool& doneOut,
                                  std::string& errorOut);
    // 5 Dec 2026: one step of the old save refusals clean-up. Deletes open
    // refused_attr_change, refused_new_item, save_omitted_rows and
    // refused_balance lines older than `cutoff` with event ids in (cursor,
    // cursor + window], never past `lastId`, and moves the cursor on.
    static bool open_refusals_step(DatabaseManager& database, unsigned long long& cursor, unsigned long long lastId,
                                   long long cutoff, unsigned long long window, long long& removedOut, bool& doneOut,
                                   std::string& errorOut);
    // The kinds that step deletes, as an SQL list ('a','b',...).
    static const char* open_refusal_kinds_sql();
    // 16 Dec 2026: one step of the item clear-out. Looks at up to `batch`
    // dead items after `cursor` and removes the ones old enough (dead_item_days,
    // or the junk hours) that nothing protects, with their history, counting
    // the history into economy_history_hours first. Moves the cursor on;
    // `scanDone` when the last dead item was passed (the cursor is then 0).
    struct DeadStepResult {
        std::size_t looked = 0;
        std::size_t removed = 0;
        std::size_t junkRemoved = 0;  // of `removed`, cleared early as junk
        bool scanDone = false;
    };
    static bool dead_items_step(DatabaseManager& database, const Settings& settings, bool marketListingsExists,
                                unsigned long long& cursor, std::size_t batch, long long now,
                                DeadStepResult& resultOut, std::string& errorOut);
    // 16 Dec 2026: one step of the cheap quick sale records merge: up to
    // `batch` records after `cursor`, merged as plan_quick_sale_merges says.
    static bool quick_sales_merge_step(DatabaseManager& database, unsigned long long& cursor, long long cutoff,
                                       long long underCents, std::size_t batch, long long& foldedOut,
                                       bool& caughtUpOut, std::string& errorOut);
    // The table economy_history_hours, for ensure_ready and the tests.
    static const char* economy_history_table_sql();

private:
    void loop();
    bool ensure_ready(std::string& errorOut);
    bool float_medals_pass();
    // Adds ix_item_instances_float once, in the quiet hours, on its own
    // thread (8 Nov 2026 evening speed check), and reports when it ends.
    void float_index_step(const Settings& settings);
    // Works through the clear-out until the deadline; true when a full scan finished.
    bool dead_items_slice(std::chrono::steady_clock::time_point deadline);
    // 14 Nov 2026: works through the mint records clear-out until the
    // deadline; true when it has caught up.
    bool mint_records_slice(std::chrono::steady_clock::time_point deadline);
    // 19 Nov 2026: works through the old quick sale records and dealt-with
    // alerts until the deadline; true when both have caught up.
    bool old_records_slice(std::chrono::steady_clock::time_point deadline);
    bool chatTableMade_ = false;          bool drift_canary_slice(std::chrono::steady_clock::time_point deadline);
    // 5 Dec 2026: old open save refusals; true when a full pass finished.
    bool open_refusals_slice(std::chrono::steady_clock::time_point deadline);
    void integrity_index_step();
    // A rest after a step, as the clear-out rests; false when stopping.
    bool rest_after(std::chrono::steady_clock::time_point stepStarted);
    bool pause(std::chrono::milliseconds wait);      long long state_value(const std::string& name, long long fallback);
    void set_state(const std::string& name, long long value);
    void log(const std::string& line);

    mutable std::mutex mutex_;  // guards settings, logger, the feed and the thread handle
    std::condition_variable wake_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    Logger logger_;
    Settings settings_;
    DatabaseSettings databaseSettings_;
    DatabaseManager database_;  // only touched by the upkeep thread
    bool schemaReady_ = false;
    bool marketListingsChecked_ = false;
    bool marketListingsExists_ = false;
    long long lastPassId_ = 0;
    struct FloatIndexBuild {
        std::atomic<int> state{0};  // 0 building, 1 done, 2 failed
        std::mutex mutex;           // guards error and seconds
        std::string error;
        long long seconds = 0;
    };
    std::shared_ptr<FloatIndexBuild> floatIndexBuild_;
    bool floatIndexChecked_ = false;
    bool floatIndexReady_ = false;
    std::function<void()> twoMinuteJob_;
    // 6 Dec 2026: rating given back when a cheater is banned (cheat_refunds.cpp).
    std::chrono::steady_clock::time_point nextCheatRefunds_{};
    long long steamPicturesRestUntil_ = 0;  // upkeep thread only
    std::chrono::steady_clock::time_point nextBuildCheck_{};
    std::chrono::steady_clock::time_point nextMints_{};
    std::chrono::steady_clock::time_point nextOldRecords_{};
    bool integrityIndexReady_ = false;
    // 16 Dec 2026: the clear-out takes bigger steps while most of what it
    // looks at can go, and quick_sales.item_count is checked once.
    bool clearCatchingUp_ = false;
    int quickSaleCountColumn_ = 0;  // 0 not checked yet, 1 there, -1 missing
};

}  // namespace cs
