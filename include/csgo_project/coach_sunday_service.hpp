#pragma once

// The Sunday coaching session on the host (22 Dec 2026, design 6.6 and 6.7).
//
// - Its own thread and its own database connection: matchmaking and the
//   stats service never wait for it.
// - From Sunday 17:05 UK it makes one session at a time, 3 seconds apart,
//   for players with week notes. Sessions show from 18:00 UK.
// - Survives a restart: one coach_session row per player and week, held by a
//   unique key. A row left at "making" is made again; a host that was down
//   catches up until Tuesday 18:00 UK.
// - Supporter or above only, decided here with the same rule as the coach
//   (coach_access::decide). Old sessions stay readable after a membership ends.
// - Switchable: csgo_project_sunday.cfg, enabled=0 by default, so the
//   coach can go out without it.

#include "csgo_project/coach_access.hpp"
#include "csgo_project/database_manager.hpp"
#include "csgo_project/database_settings.hpp"
#include "csgo_project/match_coach.hpp"

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>

namespace cs {

class CoachSundayService {
public:
    using AccessCheck = std::function<coach_access::Access(unsigned long long)>;
    using Logger = std::function<void(const std::string&)>;

    CoachSundayService() = default;
    ~CoachSundayService();
    CoachSundayService(const CoachSundayService&) = delete;
    CoachSundayService& operator=(const CoachSundayService&) = delete;

    // Reads csgo_project_sunday.cfg (made with enabled=0 when missing) and the database file.
    void configure(const std::filesystem::path& configDirectory);
    void configure_for_tests(bool enabled, const DatabaseSettings& database);
    // The first week's hold, for tests: sessions are made but not shown, and the
    // batch is written into `folder` for a person to read first.
    void set_hold_for_tests(bool hold, const std::filesystem::path& folder);
    void set_access_check(AccessCheck check);
    void set_logger(Logger logger);
    void start();
    void stop();
    bool enabled() const;
    bool showing() const;

    // The Coaching page for the signed-in player (the host's own records decide access):
    // {"ok":true,"enabled":true,"access":"open|locked|unknown","sessions":[{"week":..,"state":..,"body":{..},
    //  "opened":bool}],"unread":bool,"lastWeek":..,"readyAt":..}
    // peek: only {"ok":true,"enabled":..,"unread":..} for the dot on Stats.
    // opened: marks the sessions as read.
    std::string answer(unsigned long long steamId, coach_access::Access access, bool peek, bool opened);

    // "Was this useful?": the player's own answer for one of their sessions.
    bool set_useful(unsigned long long steamId, long long weekStart, bool useful);

    // One pass of the worker, for tests: makes at most one session. Returns true when it made or settled one.
    bool work_once(long long now);

private:
    bool ensure_ready_locked(std::string& errorOut);
    static bool ready(DatabaseManager& database, bool& schemaReady, const DatabaseSettings& settings,
                      std::string& errorOut);
    // Makes (or settles) the session of one player for the week, membership
    // already known. Returns false on a fault. The parameters are named like
    // the members on purpose: the same code runs on the tab's link
    // (database_, under mutex_) and the worker's (workerDb_, under workerMutex_).
    bool make(DatabaseManager& database_, match_coach::HabitSpread& spread_, long long& spreadAt_,
              unsigned long long steamId, long long weekStart, long long now, coach_access::Access access);
    void loop();
    void log(const std::string& line) const;
    // Reads csgo_project_sunday.cfg again (every minute from the worker),
    // so switching on, the hold and the release need no restart.
    void read_settings(bool first);
    // While held: the week's sessions as JSON lines, no Steam IDs, for the
    // first read (tools/read_sunday_batch.js turns them into words).
    void write_held_batch(long long week);

    mutable std::mutex mutex_;  // the database and everything below
    bool enabled_ = false;
    bool hold_ = true;                       // csgo_project_sunday.cfg "hold": on unless it says hold=0
    std::filesystem::path configDirectory_;  // where the settings and the held batch are
    long long settingsReadAt_ = 0;
    long long heldWeek_ = 0;                 // the held batch last written: its week and how many
    long long heldCount_ = -1;
    std::filesystem::path heldFolderForTests_;
    DatabaseSettings databaseSettings_;
    DatabaseManager database_;
    bool schemaReady_ = false;
    // The group bars for habits (second read), worked out at most every 10 minutes.
    match_coach::HabitSpread spread_;
    long long spreadAt_ = 0;

    // The worker's own database link (review, 23 Dec 2026), so the Coaching
    // tab never waits while sessions are being made.
    std::mutex workerMutex_;
    DatabaseManager workerDb_;
    bool workerSchemaReady_ = false;
    long long workerWeek_ = 0;
    std::map<unsigned long long, long long> retryAt_;  // waiting at the back of the line until
    std::map<unsigned long long, int> tries_;          // failed tries this week
    long long lastLoggedFault_ = 0;
    match_coach::HabitSpread workerSpread_;
    long long workerSpreadAt_ = 0;

    std::mutex makingMutex_;
    std::set<unsigned long long> makingNow_;  // never made twice at once

    mutable std::mutex providerMutex_;
    AccessCheck accessCheck_;
    Logger logger_;

    std::atomic<bool> running_{false};
    std::mutex wakeMutex_;
    std::condition_variable wake_;
    std::thread thread_;
};

}  // namespace cs
