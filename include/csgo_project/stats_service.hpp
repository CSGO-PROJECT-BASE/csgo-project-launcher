#pragma once

// The numbers recorder behind the team's dashboard (hosting instance only).
//
// What it keeps, and for how long:
//   stats_minute / stats_minute_country / stats_minute_mode
//       one row a minute: how many accounts are idle, searching, loading or
//       in a match, and how busy the game servers are. Kept 14 days.
//   stats_hourly / stats_hourly_country / stats_hourly_mode
//       the minutes added up by hour. Kept for good.
//   stats_search
//       one row per search that ended: how long it waited and how it ended.
//       Kept 90 days.
//   stats_player_day
//       one row for each account on each UK day it was online at all: the
//       "different players each day" count. Kept 400 days.
//   stats_install
//       installer reports: started, finished, failed (with the step that
//       failed). No address is stored, only a random id the installer made up.
//   players.country
//       the two-letter country the player's Windows is set to. Never an address.
//   stats_minute_activity / stats_hourly_activity
//       what online players were doing each minute (in a match, searching, the
//       game open, the launcher in front, behind other windows, minimised, or
//       away from the keyboard) and which launcher screen was on show.
//       Minutes kept 14 days, hours for good.
//   stats_play_session
//       one row per play session (online until missing for 5 minutes): how
//       long, minutes in each state, and what the player was doing when it
//       ended. Kept 180 days.
//   stats_install_step / stats_install_player
//       how far each install got (launcher opened, sign-in shown, Discord link
//       shown, inside the launcher) and which account signed in on it, by the
//       installer's random id. Kept 400 days.
//
// Where the numbers come from: MatchmakingService hands over each minute's
// counts and every ended search (set_stats_sink); the installer POSTs to
// /v1/stats/install. Installs, first logins and first matches are read from
// what the database already holds.
//
// The team reads it at /v1/stats/dashboard?token=... in a browser, and the
// Discord bot reads /v1/stats/summary?token=... for its 9am post. The token is
// in csgo_project_stats.cfg next to the host, made the first time it runs.

#include "csgo_project/fps_host_rules.hpp"
#include "csgo_project/database_manager.hpp"
#include "csgo_project/database_settings.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/stats_types.hpp"

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <array>
#include <functional>
#include <cstdint>
#include <map>
#include <set>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "csgo_project/coach_access.hpp"

namespace cs {

class StatsService {
public:
    using Logger = std::function<void(const std::string&)>;

    StatsService() = default;
    ~StatsService();
    StatsService(const StatsService&) = delete;
    StatsService& operator=(const StatsService&) = delete;

    void configure(const std::filesystem::path& configDirectory);
    void set_logger(Logger logger);
    void start();
    void stop();

    // Called from the matchmaking timer with ITS lock held: only copies.
    void record(const StatsMinute& minute, const std::vector<StatsSearchEnd>& searches);

    std::pair<std::string, std::string> handle(const std::string& method, const std::string& action,
                                               const std::string& query, const std::string& body,
                                               const std::string& peerAddress);

    // A player's usual role, for matchmaking (2 Nov 2026): see
    // match_analysis::player_role. Kept for an hour per player, so a search
    // costs one small database read at most. "" when not known.
    std::string player_role(const std::string& steamId);
    // 22 Dec 2026, the host's signed-in coach route: the answer for ONE player,
    // whose token the caller has already checked, with the access the caller
    // decided from the host's own staff list and membership answer. The coach
    // and role are read only when the access is open (coach_access.hpp).
    // matchId "" = their newest map; wantRole adds their own role object.
    std::string coach_answer(unsigned long long steamId, coach_access::Access access, const std::string& matchId,
                             bool wantRole, int mode);
    // The one free coach line on the screen after a new player's first 5
    // matches (the owner, 22 Dec 2026: "yes one coach line"). For everyone, but
    // only for one of the player's own first 5 scored matches, and only the
    // coach's "good round" praise: a clutch won or 3 kills in a round won.
    // {"ok":true,"access":"first","line":{"what","round","n"}} or no line.
    std::string first_coach_line(unsigned long long steamId, const std::string& matchId);

    // Hours added to UTC for UK time at this instant (0 or 3600).
    static long long uk_offset_seconds(long long utcSeconds);

    // The community's busiest four hours of the day in UK time, worked out
    // once an hour from the last 28 days of hourly totals and handed to the
    // sink (matchmaking passes it on to every launcher for the news panel).
    // (-1, -1) means not known yet: fewer than seven days recorded, or too
    // quiet for any window to mean anything.
    using BusyWindowSink = std::function<void(int fromHour, int toHour)>;
    void set_busy_window_sink(BusyWindowSink sink);

    // The league teams searching right now, as (team id, team name). Asked
    // for by the bot feed so the bot can tell players a team is looking for
    // a match. Matchmaking provides it (host_runtime.cpp).
    using TeamSearchProvider = std::function<std::vector<std::pair<std::string, std::string>>()>;
    void set_team_search_provider(TeamSearchProvider provider);
    // 4 Nov 2026: the best end of match drops in a time range (a JSON array),
    // for the bot feed's "yesterday". Asked outside this service's lock.
    using TopDropsProvider = std::function<json::Value(long long from, long long to)>;
    void set_top_drops_provider(TopDropsProvider provider);

    // The sum used above, on its own so it can be tested without a database.
    // hourly: (hour_at in UTC seconds, average players online that hour).
    static std::pair<int, int> busy_window_from_hourly(const std::vector<std::pair<long long, double>>& hourly);

private:
    void worker_loop();
    bool ensure_ready_locked(std::string& errorOut);
    void flush_locked();
    // Old maps' coach counts, a few maps a batch, the lock let go while counting.
    static constexpr int kCoachCountBatches = 3;
    static constexpr std::size_t kCoachCountMaps = 4;
    void count_coach_maps(std::unique_lock<std::mutex>& lock);
    void roll_up_locked(long long now);
    void prune_locked(long long now);
    void log(const std::string& line) const;

    std::string handle_install(const std::string& body, const std::string& peerAddress);
    std::string handle_launcher_report(const std::string& action, const std::string& body,
                                       const std::string& peerAddress);
    std::string build_summary_locked(long long now);
    std::string build_last_played_locked(const std::string& idList);
    std::string build_staff_list_locked();
    std::string build_public();
    std::string publicCache_;
    long long publicCachedAt_ = 0;



    std::string handle_step(const std::string& body, const std::string& peerAddress);
    // 27 Sep 2026 evening: how the game ended or why it would not start
    // (public, from launchers), the PC basics (public), and why players who
    // stopped say they stopped (from the bot, with the token).
    std::string handle_game_event(const std::string& body, const std::string& peerAddress);
    std::string handle_pc(const std::string& body, const std::string& peerAddress);
    // FPS sharing (23 Dec 2026, stats_service/stats_service_fps.cpp).
    std::string handle_fps(const std::string& body, const std::string& peerAddress);
    bool ensure_fps_tables_locked();
    void prune_fps_locked(long long now);
    bool fps_secret_locked(long long week);
    std::string fps_key_locked(const std::string& text);
    bool fpsTablesReady_ = false;
    // In memory only, never written anywhere (stats_service_fps.cpp).
    std::vector<std::uint8_t> fpsSecret_;
    long long fpsSecretWeek_ = 0;
    long long fpsSecretNo_ = 0;
    std::map<std::string, std::pair<long long, int>> fpsDaily_;
    // What our other tables say about each install, and who played which
    // match lately, for the "at least 5 PCs" rule (refreshed in memory).
    struct FpsFacts {
        std::map<std::string, fps_host::PcFacts> installs;          // install id -> facts
        std::map<unsigned long long, std::vector<std::string>> bySteam;  // steam id -> installs
        long long at = 0;
    };
    struct FpsHistory {
        struct Played {
            std::string matchId;
            unsigned long long steamId = 0;
            std::string mapFamily;
            std::string kind;  // 5v5 or wingman
            long long at = 0;
        };
        std::vector<Played> played;
        // Installs that ran the game in the same time (stats_game_event and
        // stats_play_session): only these count as ones that could have sent.
        std::set<std::string> active;
        long long from = 0;
        long long to = 0;
        long long at = 0;
    };
    FpsFacts fpsFacts_;
    FpsHistory fpsHistory_;
    std::map<std::string, std::set<std::string>> fpsGcSeen_;  // this week: gc -> scrambled installs
    bool fps_facts_locked(long long now);
    bool fps_history_locked(long long from, long long to, FpsHistory& out);
    std::vector<fps_host::PcFacts> fps_candidates_locked(const FpsHistory& history, const std::string& kind,
                                                         const std::string& mapFamily);
    long long fps_history_matches(const FpsHistory& history, const std::string& kind, const std::string& mapFamily);
    void settle_fps_weeks_locked(long long now);
    std::string handle_exit_reason_locked(const std::string& body);
    // A few reports per hour per sender is normal; hundreds is not.
    bool rate_ok_locked(const std::string& key, int perHour);
    // 4 Oct 2026: the Discord bot's feed. The slow parts (yesterday, the
    // week grid, countries) are worked out at most every 10 minutes.
    std::string build_bot_feed_locked(long long now,
                                      const std::vector<std::pair<std::string, std::string>>& teamsSearchingNow,
                                      const json::Value& topDropsYesterday);
    std::string botFeedSlowCache_;
    long long botFeedSlowCachedAt_ = 0;
    json::Value botFeedUnboxes_ = json::Value::array();
    long long botFeedUnboxesDay_ = 0;  // the day they are of, 0 = ask again
    TeamSearchProvider teamSearchProvider_;
    TopDropsProvider topDropsProvider_;  // guarded by bufferMutex_

    // Play sessions still going, by Steam id. A session ends when its player
    // has been missing from the online list for more than 5 minutes.
    struct OpenSession {
        long long startedAt = 0;
        long long lastMinute = 0;
        bool cutShort = false;             // already online when the host started
        std::array<int, 9> minutes{};      // per state, in kActivityStates order
        std::string lastState;
        std::string lastScreen;
        std::string installId;
        std::vector<int> pings;            // best ping each minute it was known
        int worstLoss = -1;
        std::string country;
    };
    std::unordered_map<std::string, OpenSession> openSessions_;
    long long firstMinuteSeen_ = 0;
    // install id + ":" + Steam id pairs already written to stats_install_player.
    std::unordered_set<std::string> linkedInstalls_;
    void track_sessions_locked(const StatsMinute& minute);
    // Writes and forgets every session last seen before `before`.
    void close_sessions_locked(long long before, bool cutShort);

    mutable std::mutex mutex_;          // database, settings, worker state
    std::mutex bufferMutex_;            // only the two buffers below
    std::vector<StatsMinute> pendingMinutes_;
    std::vector<StatsSearchEnd> pendingSearches_;
    StatsMinute latest_;                // the newest minute, for "right now"

    DatabaseSettings settings_;
    DatabaseManager database_;
    bool schemaReady_ = false;
    std::string token_;
    long long lastRolledHour_ = 0;
    long long lastPrunedDay_ = 0;
    long long lastBusyWindowHour_ = 0;
    // Accounts already written to stats_player_day for seenDay_ (a UK day
    // number), so each one costs one database write a day, not one a minute.
    long long seenDay_ = -1;
    std::unordered_set<std::string> seenToday_;
    BusyWindowSink busyWindowSink_;
    void update_busy_window_locked(long long now);
    std::unordered_map<std::string, std::pair<long long, std::string>> roleCache_;  // id -> when, role (mutex_)
    std::unordered_map<std::string, std::pair<long long, int>> installRate_;  // peer -> window start, count

    Logger logger_;
    std::atomic<bool> running_{false};
    std::condition_variable wake_;
    std::thread worker_;
};

}  // namespace cs
