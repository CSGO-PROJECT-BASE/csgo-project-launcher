#pragma once
// ---------------------------------------------------------------------------
// LeagueRecord: who queued together in every normal 5v5 match, and how each
// of those matches ended (20 Dec 2026, step 1 of the new League).
//
// Nothing here scores anything and no player sees it. It is what the league
// points are counted from later, also for matches played before the points
// exist.
//
//   league_lobby_sides   two rows per normal 5v5 lobby, one for each side:
//                        was it one party of five, for which team, the
//                        stand-in, and all five players with their team and
//                        party AT THE MOMENT THE LOBBY FORMED.
//   league_results       one row per finished map of such a lobby: rounds,
//                        winner, given up or not, who left.
//   league_scores        (24 Dec 2026, step 3) one row per map and team
//                        that played as a five: the points, or why the
//                        match did not count. Written once, from the two
//                        tables above, by TeamService (league_points.hpp).
//
// NEVER team_lobbies: EloService calls every lobby in there a league map and
// then nobody's normal rating moves.
//
// HOW A RECORD CANNOT GET LOST QUIETLY
//   * Matchmaking only drops a note here (note_lobby: no database, no file,
//     no waiting), so a match is never held up.
//   * The note stays in memory until the database has it, and is tried again
//     every few seconds. Teams are looked up as they were when the lobby
//     formed (the membership log), so a late save gives the same answer.
//   * When a try fails, the waiting notes also go to a small file beside the
//     host (league_waiting.json), which is read again at the next start.
//   * Failures are logged at once and then every minute until they are over.
//   * A result that can be stored in neither place answers false, and the
//     game server sends it again.
//   * find() has three answers. "Could not read" must be asked again and may
//     never be treated as "no team".
//
// Its own database connection, so it never waits for, or holds up, ratings
// or the team service.
// ---------------------------------------------------------------------------

#include "csgo_project/database_manager.hpp"
#include "csgo_project/database_settings.hpp"

#include <array>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace cs {

struct LeagueSeat {
    unsigned long long steamId = 0;
    std::string party;  // the party id they queued in; empty = alone
};

/** A normal 5v5 lobby the moment it formed. */
struct LeagueLobby {
    std::string lobbyId;
    long long formedAt = 0;
    int mapNumber = 0;  // a normal match is one map, and the plugin numbers from 0
    std::array<std::vector<LeagueSeat>, 2> sides;  // 0 = team1 in the match result
};

/** How one map of such a lobby ended. */
struct LeagueResult {
    std::string lobbyId;
    int mapNumber = 0;
    std::string map;
    int rounds[2] = {0, 0};
    int winnerSide = -1;  // 0, 1, or -1 for a draw
    bool forfeit = false;
    long long playedAt = 0;
    std::vector<unsigned long long> left;  // players who left and did not come back
};

/** What is known about one side of a lobby. */
struct LeagueSide {
    bool oneParty = false;           // all five queued in one party: a "five"
    unsigned long long teamId = 0;   // the team it played for; 0 = none
    int teamMembers = 0;             // 4 or 5 of them, when teamId is set
    unsigned long long standIn = 0;  // the fifth player, when only 4 are members
    std::vector<LeagueSeat> players;
    std::vector<unsigned long long> playerTeams;  // each player's team then, same order; 0 = none
};

struct LeagueLobbyRecord {
    std::string lobbyId;
    int mapNumber = 0;
    long long formedAt = 0;
    bool sameTeam = false;  // one team filled four places on BOTH sides: nothing counts
    std::array<LeagueSide, 2> sides;

    /** True when this side played for a team and the match may count for it. */
    bool counts(int side) const { return !sameTeam && sides[static_cast<std::size_t>(side)].teamId != 0; }
};

/** Works out both sides from who sat where and each player's team at that moment. Pure. */
LeagueLobbyRecord league_lobby_record(const LeagueLobby& lobby,
                                      const std::map<unsigned long long, unsigned long long>& teamOf);

namespace league_points {
struct ScoreRow;
}

/** A lobby of a team with no result yet, and who the team played against (24 Dec 2026). */
struct LeagueOpenLobby {
    unsigned long long teamId = 0;
    long long formedAt = 0;
    std::string lobbyId;
    bool opponentFive = false;
    std::vector<unsigned long long> opponentPlayers;
};

/** A saved result that a team on it has no score row for yet (24 Dec 2026). */
struct LeagueUnscored {
    LeagueResult result;
    long long formedAt = 0;
};

enum class LeagueRead {
    Saved,         // recordOut is filled in
    NeverSaved,    // the host has no record of this lobby (it formed before this was live)
    CouldNotRead,  // ask again later; never "no team"
};

class LeagueRecord {
public:
    using Logger = std::function<void(const std::string&)>;

    LeagueRecord() = default;
    ~LeagueRecord();
    LeagueRecord(const LeagueRecord&) = delete;
    LeagueRecord& operator=(const LeagueRecord&) = delete;

    void configure(DatabaseSettings settings, const std::filesystem::path& waitingFile);
    void set_logger(Logger logger);
    void start();
    void stop();

    /** Only remembers it and wakes the saver. Safe with any lock held. */
    void note_lobby(LeagueLobby lobby);
    /** Saves it now. False only when neither the database nor the file took it. */
    bool note_result(LeagueResult result);
    /**
     * 24 Dec 2026: the lobby ended without being played ("cancelled",
     * "no_server"). Only remembers it, like note_lobby; safe with any lock
     * held. Not kept in the waiting file: if it is lost, the lobby simply
     * holds its teams' later matches until it is 4 hours old.
     */
    void note_lobby_end(const std::string& lobbyId, const std::string& outcome);
    /** Tries everything that is waiting. True when nothing is left. */
    bool save_waiting();

    LeagueRead find(const std::string& lobbyId, int mapNumber, LeagueLobbyRecord& recordOut);

    std::size_t waiting() const;

    // ---- League points (24 Dec 2026). Every one answers false when the
    // database could not be read or written: the caller tries again later
    // and never takes a failed read for "nothing there".
    /** Saved results of lobbies formed at or after `from` that a team side has no score row for, oldest lobby first. */
    bool unscored(long long from, int limit, std::vector<LeagueUnscored>& out);
    /** Team sides of lobbies formed at or after `since` with no result that did not end unplayed. */
    bool unfinished(long long since, std::vector<LeagueOpenLobby>& out);
    /** Saved results of lobbies formed in [from, to) that a team side has no score row for yet. */
    bool unscored_count(long long from, long long to, int& countOut);
    /** Score rows of one team season, for one team or (0) all, oldest lobby first. */
    bool scores(unsigned long long seasonId, unsigned long long teamId, std::vector<league_points::ScoreRow>& out);
    /** Stores the rows in one statement. A row already stored stays exactly as it was. */
    bool store_scores(const std::vector<league_points::ScoreRow>& rows);

private:
    struct Entry {
        std::string key;
        bool isResult = false;
        bool isEnd = false;       // 24 Dec 2026: a lobby that ended unplayed
        std::string outcome;      // isEnd only
        LeagueLobby lobby;
        LeagueResult result;
    };
    bool add_entry(Entry entry);
    bool ensure_ready(std::string& errorOut);                             // dbMutex_ held
    bool save_lobby(const LeagueLobby& lobby, std::string& errorOut);     // dbMutex_ held
    bool save_result(const LeagueResult& result, std::string& errorOut);  // dbMutex_ held
    bool save_end(const Entry& entry, std::string& errorOut);             // dbMutex_ held
    bool write_file(const std::vector<Entry>& entries);                   // dbMutex_ held
    void read_file();
    void run();
    void log(const std::string& line) const;

    // waiting_, running_ and logger_: held only for moments, never over the
    // database or a file, because matchmaking waits for it.
    mutable std::mutex mutex_;
    std::vector<Entry> waiting_;
    bool running_ = false;
    Logger logger_;
    std::condition_variable wake_;
    std::thread thread_;

    // Everything below. Taken before mutex_, never after it.
    std::mutex dbMutex_;
    DatabaseSettings settings_;
    DatabaseManager database_;
    bool schemaReady_ = false;
    std::filesystem::path waitingFile_;
    bool fileWritten_ = false;
    long long lastFailureLogAt_ = 0;
};

}  // namespace cs
