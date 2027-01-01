#pragma once

// ---------------------------------------------------------------------------
// Honour duels (2 Nov 2026).
//
// One player challenges another to a one against one on a small aim map. The
// other accepts, the host gets a duel server ready, both players join it from
// the launcher, and the result goes on both players' profiles. It counts for
// nothing else: no rating, no rank, no missions. It is for honour.
//
// How it runs (second version, 2 Nov 2026):
//   * The duel server runs the Honour Duels plugin (honour_duels.sp, in the
//     "honour duel plugin" folder) on a multi-arena aim map: up to five duels at once
//     (ten players), each in its own small arena with its own score. When one
//     player dies both are put back at their ends with a 5 second countdown.
//   * The host gives each accepted duel to a server with room, over RCON:
//     "hd_pair <duel> <steam A> <steam B> <first to> <main weapon> <pistol>".
//   * The duel server sends its log to the host over UDP (logaddress_add,
//     with sv_logsecret so nobody else can pretend to be it). The plugin
//     writes "HonourDuel ..." lines into it: the arenas, a pairing, the first
//     round, each score, a player leaving, and the end (duel_log.hpp). The
//     plugin kicks anyone who joins without a duel.
//
// Settings: csgo_project_duels.cfg next to the host. Without it (or with
// no duel_server= line) duels are switched off and the launcher says so.
//
// Routes: POST /v1/duel/{action}, with the identity envelope every launcher
// call carries (token, steam, ptoken, p).
//   state      the caller's challenges, their duel and their record
//   challenge  p: target, map, weapon, stopSearch
//   accept     p: duelId, stopSearch
//              22 Dec 2026: refused with "ask": "you" or "party" while they are
//              searching for a match and stopSearch is not true (duel_gate.hpp)
//   decline    p: duelId
//   cancel     p: duelId (before the duel has started)
//   record     p: steamId: anyone's record and last duels, for a profile
// ---------------------------------------------------------------------------

#include "csgo_project/duel_gate.hpp"
#include "csgo_project/duel_log.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/team_repository.hpp"
#include "csgo_project/team_service.hpp"

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace cs {

class DuelRepository : public TeamRepository {
public:
    bool ensure_duel_schema(std::string& errorOut);

    struct DuelRow {
        unsigned long long duelId = 0;
        unsigned long long playerA = 0;
        unsigned long long playerB = 0;
        unsigned long long winner = 0;  // 0 = a draw
        int roundsA = 0;
        int roundsB = 0;
        int killsA = 0;
        int killsB = 0;
        int headshotsA = 0;
        int headshotsB = 0;
        std::string map;
        std::string weapon;
        int firstTo = 0;
        std::string endedHow;  // played | forfeit | time
        long long startedAt = 0;
        long long endedAt = 0;
    };
    bool insert_duel(DuelRow& row);
    /** The player's newest duels, newest first. */
    bool recent_duels(unsigned long long steamId, int limit, std::vector<DuelRow>& rowsOut);
    /** Won, lost and drawn, over every duel the player has played. */
    bool duel_record(unsigned long long steamId, int& wonOut, int& lostOut, int& drawnOut);
    /** The same, but only duels between these two players (from `steamId`'s side). */
    bool head_to_head(unsigned long long steamId, unsigned long long otherId, int& wonOut, int& lostOut,
                      int& drawnOut);

private:
    bool duelSchemaReady_ = false;
};

class DuelService {
public:
    using Logger = std::function<void(const std::string&)>;
    using Broadcaster = std::function<void(const std::string& eventName, const std::string& payloadJson)>;
    // Runs one RCON command (MatchmakingService::rcon). Swappable for tests.
    using RconRunner = std::function<bool(const std::string& address, const std::string& password,
                                          const std::string& command, std::string& errorOut)>;

    struct Weapon {
        std::string id;         // what the launcher sends: "ak47"
        std::string primary;    // mp_*_default_primary, "" for none
        std::string secondary;  // mp_*_default_secondary
    };

    struct Settings {
        std::vector<std::string> servers;      // the address players join, "ip:port"
        std::vector<std::string> rconTargets;  // where RCON goes ("" = the same as the server)
        std::string rconPassword;
        std::string logAddress;   // what the servers send their log to: "host ip:port"
        int logPort = 0;          // the UDP port the host listens on
        int firstTo = 10;
        int perServer = 5;          // duels on one duel server at once (5 = 10 players)
        int matchDueMinutes = 60;   // no duel with a cup or league match this close; 0 = no such rule
        std::vector<std::string> maps;  // no longer used (the duel map has several arenas)
        std::vector<Weapon> weapons;
    };

    // One duel, from the challenge to the result. Public so the tests can
    // look at it; the service keeps them in memory (a finished duel is also
    // written to the database).
    struct Duel {
        std::string id;
        unsigned long long a = 0;  // the one who challenged
        unsigned long long b = 0;  // the one challenged
        std::string nameA;
        std::string nameB;
        std::string map;
        std::string weapon;
        int firstTo = 10;
        // challenge | queued | setup | warmup | live | done | cancelled | declined | expired
        std::string status = "challenge";
        std::string reason;  // why it was cancelled, in plain words
        long long createdAt = 0;
        long long acceptedAt = 0;
        long long setupAt = 0;
        int setupTries = 0;
        long long mapStartedAt = 0;
        long long warmupEndSentAt = 0;
        long long liveAt = 0;
        long long endedAt = 0;
        long long decidedAt = 0;    // when somebody had won enough rounds
        int missing = 0;            // full status answers in a row without this duel
        int server = -1;
        std::map<unsigned long long, int> userId;
        std::map<unsigned long long, std::string> team;
        std::set<unsigned long long> present;
        std::map<unsigned long long, long long> leftAt;
        std::map<std::string, int> teamScore;  // "CT" / "TERRORIST" -> rounds
        int killsA = 0;
        int killsB = 0;
        int headshotsA = 0;
        int headshotsB = 0;
        int roundsA = 0;
        int roundsB = 0;
        unsigned long long winner = 0;
        std::string endedHow;
        bool endedByHost = false;   // the host gave up waiting for the plugin's result
    };

    DuelService() = default;
    ~DuelService();
    DuelService(const DuelService&) = delete;
    DuelService& operator=(const DuelService&) = delete;

    void configure(const std::filesystem::path& configDirectory);
    /** For the tests: settings straight in, no files, no database. */
    void configure_for_tests(const Settings& settings);
    void set_logger(Logger logger);
    void set_broadcaster(Broadcaster broadcaster);
    void set_rcon_runner(RconRunner runner);
    /** Matchmaking's side of duel_gate.hpp. Without it duels and searching ignore each other. */
    void set_gate(duel_gate::Gate gate);
    /** What duel server `serverIndex` said to hd_status, or that it did not answer. */
    void on_status_reply(int serverIndex, bool answered, const std::string& reply, long long now);

    void start();
    void stop();

    TeamHttpReply handle(const std::string& action, const std::string& body);

    /** One log line from duel server `serverIndex` (the UDP listener, or the tests). */
    void on_log_line(int serverIndex, const std::string& line, long long now);
    /** Timers: expiry, setup, warmup, forfeits. The thread calls it every second. */
    void tick(long long now);

    // --- for the tests ---------------------------------------------------
    std::string test_challenge(unsigned long long from, unsigned long long to, const std::string& map,
                               const std::string& weapon, long long now, std::string& errorOut, bool agreed = true,
                               std::string* askOut = nullptr);
    bool test_accept(unsigned long long by, const std::string& duelId, long long now, std::string& errorOut,
                     bool agreed = true, std::string* askOut = nullptr);
    bool test_find(const std::string& duelId, Duel& out) const;
    /** Every RCON command sent so far, as "server index: command". */
    std::vector<std::string> test_rcon_log() const;

    /** Parses csgo_project_duels.cfg text. Public for the tests. */
    static Settings parse_settings(const std::string& text);

private:
    struct Server {
        std::string connect;
        std::string rcon;
        std::string host;    // the address its log packets come from
        std::string secret;  // sv_logsecret
        std::vector<std::string> duelIds;  // the duels in its arenas right now
        int capacity = 5;      // how many fit: the plugin says how many arenas the map has
        long long preparedAt = 0;
        bool cleared = false;  // "hd_cancel all" sent since the host started
        int silent = 0;        // status checks in a row it did not answer
    };
    struct Job {
        int server = -1;
        std::string command;
    };
    struct Caller {
        unsigned long long steamId = 0;
        bool banned = false;
        json::Value params;
        long long now = 0;
    };

    bool authorise(const json::Value& root, Caller& callerOut, TeamHttpReply& replyOut);
    TeamHttpReply act_state(const Caller& caller);
    TeamHttpReply act_challenge(const Caller& caller);
    TeamHttpReply act_accept(const Caller& caller);
    TeamHttpReply act_decline(const Caller& caller);
    TeamHttpReply act_cancel(const Caller& caller);
    TeamHttpReply act_record(const Caller& caller);

    std::string challenge_locked(unsigned long long from, unsigned long long to, std::string map,
                                 const std::string& weapon, long long now, bool agreed, std::string& errorOut,
                                 std::string& askOut);
    bool accept_locked(unsigned long long by, const std::string& duelId, long long now, bool agreed,
                       std::string& errorOut, std::string& askOut);
    bool hold_locked(const std::vector<duel_gate::Player>& players, unsigned long long asker, bool agreed,
                     std::string& errorOut, std::string& askOut);
    void sync_gate_locked();
    std::string match_due_locked(unsigned long long steamId, long long now) const;
    void check_servers(long long now);
    Duel* find_locked(const std::string& duelId);
    Duel* active_for_locked(unsigned long long steamId);
    bool busy_locked(unsigned long long steamId) const;
    std::string name_of_locked(unsigned long long steamId);
    const Weapon* weapon_locked(const std::string& id) const;
    void assign_servers_locked(long long now);
    void begin_setup_locked(Duel& duel, long long now);
    void release_server_locked(Duel& duel);
    Duel* duel_on_server_locked(int serverIndex, unsigned long long steamId);
    void finish_locked(Duel& duel, const std::string& how, long long now);
    void cancel_locked(Duel& duel, const std::string& reason, long long now);
    void notify_locked(unsigned long long steamId, const std::string& kind, const std::string& title,
                       const std::string& detail, long long now);
    json::Value duel_json_locked(const Duel& duel, unsigned long long viewer) const;
    void prune_locked(long long now);
    void run_jobs(std::vector<Job> jobs);
    void announce();
    void loop();
    void listen_loop();
    void log(const std::string& line) const;

    mutable std::mutex mutex_;
    Settings settings_;
    std::vector<Server> servers_;
    std::vector<Duel> duels_;
    std::vector<Job> pendingJobs_;
    std::map<unsigned long long, std::vector<long long>> challengeTimes_;  // rate limit
    unsigned long long duelCounter_ = 0;
    bool testMode_ = false;
    bool announceOwed_ = false;
    std::string apiToken_;
    DuelRepository repository_;
    Logger logger_;
    Broadcaster broadcaster_;
    RconRunner rcon_;
    duel_gate::Gate gate_;
    long long serversCheckedAt_ = 0;
    std::vector<std::string> rconLog_;  // tests only

    std::thread thread_;
    std::thread listener_;
    std::mutex wakeMutex_;
    std::condition_variable wake_;
    std::atomic<bool> running_{false};
};

}  // namespace cs
