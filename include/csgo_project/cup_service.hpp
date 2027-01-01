#pragma once
// ---------------------------------------------------------------------------
// CupService: the Weekly Cup's host half (25 Oct 2026).
//
// One HTTP surface, POST /v1/cup/{action} with the same JSON envelope as the
// auction house ({"token","steam","ptoken","p"}), answered by LocalCoordinator
// through the handler host_runtime.cpp installs. The launcher reaches it
// through CupClient.
//
// What happens each week (cup_rules.hpp has the rules themselves):
//
//   signup    any time before check-in closes: a solo player, or a party
//             leader for the whole party (2 to 5), signs up.
//   checkin   17:30 to 17:55 UK time on Tuesday: every player presses
//             Check in. Anyone who has not by 17:55 is out.
//   running   at 17:55 the teams are made (subs wait), the bracket is drawn
//             and from 18:00 each match is handed to a free match server as
//             a cup lobby (MatchmakingService::start_cup_match): the usual
//             ready check, no map ban, the week's map. The plugin plays it
//             (a best of 3 for the final, all three on that map) and its
//             series_result moves the winner on (on_series_result).
//
// One map a week: when the week's cup is made, one map is drawn at random
// from the map pool (never last week's while there are others), and every
// match of that night is played on it. It shows on the Weekly Cup tab all
// week. An admin can change it until the first match starts (set_map).
//   finished  the final and the third place match (the two semi-final
//             losers play for 3rd and 4th) are done; the top three teams'
//             players are paid their share of the prize pool, and each gets
//             cases (by default 6 expensive for 1st, 3 expensive for 2nd, 1
//             expensive and 2 medium for 3rd), rolled from the same case
//             pool as the season rewards and given by TeamRewardGranter.
//             From 24 Nov 2026 each of those players can also get Season
//             Pass Stars (as many as staff set in Admin, no limit), given
//             once each through TeamRewardGranter::credit_stars.
//
// A ready check that is not answered: the players who did not accept are
// swapped for subs who are online and the match is tried again (twice). With
// no subs left, the side with more players missing loses the match.
//
// The whole of one week's cup is kept as one JSON document in cup_events,
// written after every change, so a host restart picks up where it was.
// Settings are one JSON document in cup_settings, changed from Admin.
//
// Lock order: this service's mutex_ is never held while calling into
// matchmaking with a lock the other way round. Matchmaking never calls back
// into here.
// ---------------------------------------------------------------------------

#include "csgo_project/auction_repository.hpp"
#include "csgo_project/elo_service.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/match_due.hpp"
#include "csgo_project/matchmaking_service.hpp"
#include "csgo_project/team_rewards.hpp"
#include "csgo_project/team_service.hpp"

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

namespace cs {

/** The cup's two tables, on top of everything the auction repository already does (identity, wallet, notifications). */
class CupRepository : public AuctionRepository {
public:
    /** The Wednesday 2v2 cup's repository (24 Dec 2026): cup_events_2v2 and settings row 2. Set before use. */
    void set_two_v_two(bool twoVTwo) { twoVTwo_ = twoVTwo; }
    std::string events_table() const { return twoVTwo_ ? "cup_events_2v2" : "cup_events"; }
    int settings_row() const { return twoVTwo_ ? 2 : 1; }
    bool ensure_cup_schema(std::string& errorOut);
    bool load_cup_settings(std::string& jsonOut, bool& foundOut);
    /** Any cup's settings row (1 = 5v5, 2 = 2v2), to compare the two cups' start times. */
    bool load_cup_settings_row(int row, std::string& jsonOut, bool& foundOut);
    bool save_cup_settings(const std::string& json, unsigned long long by, long long now);
    /** The cup that starts at `startsAt`, if one was made. */
    bool get_cup_at(long long startsAt, unsigned long long& cupIdOut, std::string& jsonOut, bool& foundOut);
    bool get_cup(unsigned long long cupId, std::string& jsonOut, bool& foundOut);
    bool insert_cup(long long startsAt, const std::string& status, const std::string& json, long long now,
                    unsigned long long& cupIdOut);
    bool update_cup(unsigned long long cupId, const std::string& status, const std::string& json, long long now);
    /** The newest cups (id, starts at, status), newest first. */
    bool recent_cups(int limit, std::vector<std::tuple<unsigned long long, long long, std::string>>& rowsOut);
    /** The newest cup that has not finished or been cancelled. */
    bool open_cup(unsigned long long& cupIdOut, std::string& jsonOut, bool& foundOut);
    /** A player's competitive rating; `fallback` when they have none. */
    int rating_of(unsigned long long steamId, int fallback);

private:
    bool cupSchemaReady_ = false;
    bool twoVTwo_ = false;
};

class CupService {
public:
    using Logger = std::function<void(const std::string&)>;
    using Broadcaster = std::function<void(const std::string& eventName, const std::string& payloadJson)>;

    struct Settings {
        bool enabled = true;
        int weekday = 1;            // 0 = Monday ... 6 = Sunday, UK time. Tuesday:
                                    // the quietest night (numbers, 25 Oct 2026)
        int hour = 18;
        int minute = 0;
        int checkinOpensMinutes = 30;   // before the start
        int checkinClosesMinutes = 5;   // before the start; the teams are made then
        int maxTeams = 8;
        // 4 Nov 2026: every cup reward is ten times what it was (prize money
        // and cases). Was 625000 (5,000 pounds), 6/3/1 expensive, 0/0/2 medium.
        long long prizeCents = 6250000;  // 50,000 pounds at the launcher's pound rate (0.80)
        int split[3] = {50, 30, 20};    // percent of the pool for 1st, 2nd and 3rd
        int readySeconds = 60;
        // Cases for EVERY player of the top three teams (25 Oct 2026), from
        // the season-reward case pool's expensive and medium bands.
        int casesExpensive[3] = {60, 30, 10};
        int casesMedium[3] = {0, 0, 20};
        // 24 Nov 2026: Season Pass Stars for EVERY player of the top three
        // teams, set by staff in Admin. No limit (a ledger row holds about two
        // billion). 0 = none.
        long long stars[3] = {0, 0, 0};
        // 24 Dec 2026, the 2v2 cup and new for both: the fewest teams for the
        // cup to go ahead, and how many of its matches may be on a server at
        // once (0 = no limit). A cup never takes a server a match is on: it
        // waits for a free one.
        int minTeams = 2;
        int maxServers = 0;
        // Extras (24 Dec 2026, cup_extras.hpp). Doubling for paying Supporters:
        // a multiplier for money, cases and Stars (1 = none). Memberships won:
        // days and kind per place ("supporter" = Supporter+, "donator" =
        // Supporter; 0 days = none). Each has its own switch. In the 5v5 cup
        // both start OFF (they change what players already have; the owner
        // says when), and in the 2v2 cup off too (25 Dec 2026, lead).
        bool doubleOn = false;
        int doubleMoney = 2;
        int doubleCases = 2;
        int doubleStars = 2;
        bool membersOn = false;
        int memberDays[3] = {7, 7, 0};
        std::string memberKind[3] = {"supporter", "donator", ""};
        /** The Wednesday 2v2 cup's starting settings (rules page, 24 Dec 2026). Switched off. */
        static Settings two_v_two()
        {
            Settings s;
            s.enabled = false;
            s.weekday = 2;  // Wednesday
            s.maxTeams = 16;
            s.minTeams = 4;
            s.maxServers = 4;
            s.prizeCents = 1250000;  // 10,000 pounds at the launcher's pound rate (0.80): 5,000 / 3,000 / 2,000 a team
            s.casesExpensive[0] = 30; s.casesExpensive[1] = 15; s.casesExpensive[2] = 5;
            s.casesMedium[0] = 0; s.casesMedium[1] = 0; s.casesMedium[2] = 10;
            s.stars[0] = 500; s.stars[1] = 250; s.stars[2] = 150;
            // 25 Dec 2026 (lead): both extras start OFF in this cup too. the owner
            // wants nothing of the doubling shown or paid before the solicitor has looked.
            s.doubleOn = false;
            s.membersOn = false;
            return s;
        }
    };

    CupService() = default;
    /**
     * twoVTwo (24 Dec 2026): the Wednesday 2v2 cup. Teams of two, Wingman on
     * the Wingman maps, its own table and settings row, its own live event
     * ("cup2.update") and route (/v1/cup2). Set once, before configure().
     */
    explicit CupService(bool twoVTwo) : twoVTwo_(twoVTwo), cupTitle_(twoVTwo ? "Wednesday 2v2 Cup" : "Weekly Cup")
    {
        repository_.set_two_v_two(twoVTwo);
    }
    bool two_v_two() const { return twoVTwo_; }
    ~CupService();
    CupService(const CupService&) = delete;
    CupService& operator=(const CupService&) = delete;

    void configure(const std::filesystem::path& configDirectory);
    void set_logger(Logger logger);
    void set_broadcaster(Broadcaster broadcaster);
    /** Where cup matches are started. Cleared (nullptr) before matchmaking goes away. */
    void set_matchmaking(MatchmakingService* matchmaking);
    /** How the prize cases are rolled and given (the League's own). Cleared (nullptr) at shutdown. */
    void set_reward_granter(std::shared_ptr<TeamRewardGranter> granter);
    /** The other cup's busy check (24 Dec 2026): sign-ups are refused for its players while it runs. nullptr clears it. */
    using OtherCupBusy = std::function<bool(const std::string& steamId, std::string& reasonOut)>;
    /**
     * How the cup reaches the website for its extras (24 Dec 2026, web-bot's
     * plan version 5). Both are called WITHOUT this service's lock held.
     *  paid: GET /host/paid. True with a level for every player asked about
     *        ("supporter", "donator" or "none"); false = not known, ask later.
     *  gift: POST /host/gift. 1 given (or already given), 0 try again later,
     *        2 try again tomorrow (the daily limit), -1 refused for good.
     *        `noteOut` gets "until <date>" or the website's error word.
     * Not set (no host_api_token): no extras are paid and the admin page says so.
     */
    struct ExtrasLink {
        std::function<bool(long long at, const std::vector<std::string>& steamIds,
                           std::map<std::string, std::string>& levelsOut)>
            paid;
        std::function<int(const std::string& ref, const std::string& steamId, const std::string& role, int days,
                          std::string& noteOut)>
            gift;
        // Whether the website can be asked at all (address and host key filled in). Reads a file, no network.
        std::function<bool()> ready;
    };
    void set_extras_link(ExtrasLink link)
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        extrasLink_ = std::move(link);
    }
    void set_other_cup_busy(OtherCupBusy busy)
    {
        std::lock_guard<std::mutex> lock(providerMutex_);
        otherCupBusy_ = std::move(busy);
    }

    void start();
    void stop();

    TeamHttpReply handle(const std::string& action, const std::string& body);

    /** The plugin's series_result for a cup lobby, from the Elo ingest. */
    /** False when it could not be saved (it is then sent again; a repeat changes nothing). */
    bool on_series_result(const EloSeriesResult& result);

    /**
     * True (with the sentence) while this player is on a team that is still
     * in tonight's cup, or a sub for it: matchmaking searches are refused for
     * them, so nobody is in a ranked game when their cup match is called.
     */
    bool player_is_busy(const std::string& steamId, std::string& reasonOut);
    /** Why this player's cup is too close for an honour duel, or "" (match_due.hpp). Reads no database. */
    std::string match_due(const std::string& steamId, long long now, long long withinSeconds);

    // ---- the state of one week's cup (public so the tests can build one) ----
    struct Player {
        std::string id;
        std::string name;
        int rating = 1000;
    };
    struct Entry {
        std::string entryId;
        long long signedUpAt = 0;
        std::string leaderId;
        std::vector<Player> players;
        std::set<std::string> checkedIn;
    };
    struct Team {
        int teamNo = 0;      // 1 = seed 1
        std::string name;
        std::vector<Player> players;
        int average = 0;
        int place = 0;       // 1, 2, 3 once decided; 0 otherwise
        bool out = false;
        // 29 Nov 2026: players an admin swapped out for a sub who still get
        // a prize if the team places ("swap_player" with keepPrize). They no
        // longer play: only `players` are put in matches.
        std::vector<Player> kept;
    };
    struct Match {
        int matchNo = 0;
        int round = 1;          // 1 = first round ... rounds = the final
        int slot = 0;           // position within the round
        bool third = false;     // the third place match
        int teamA = 0;          // team numbers; 0 = not known yet
        int teamB = 0;
        bool bye = false;       // only one team: it goes through
        std::vector<std::string> maps;
        std::string status = "waiting";  // waiting | starting | live | done | stuck
        std::string lobbyId;
        int attempts = 0;       // every lobby made for it (keeps lobby names unique; never goes back)
        int missedChecks = 0;   // real missed ready checks (count against a team); reset by Start again
        int startFailures = 0;  // starts that failed for other reasons, e.g. no server; reset by Start again
        int winner = 0;         // team number
        int scoreA = 0;
        int scoreB = 0;
        long long startedAt = 0;
        long long finishedAt = 0;
        std::string note;
    };
    struct Cup {
        unsigned long long cupId = 0;
        long long startsAt = 0;
        std::string status = "signup";   // signup | checkin | running | finished | cancelled
        std::vector<Entry> entries;
        std::vector<Team> teams;
        std::vector<Player> subs;
        std::vector<Match> matches;
        std::string weekMap;               // the one map every match this week is played on
        int rounds = 0;
        long long prizeCents = 0;
        int split[3] = {50, 30, 20};
        bool paid = false;
        // The prize cases (25 Oct 2026): the counts this cup was made with,
        // each player's roll (kept BEFORE it is given, so a retry gives the
        // same cases, never a second set) and who has had theirs.
        int casesExpensive[3] = {60, 30, 10};
        int casesMedium[3] = {0, 0, 20};
        std::map<std::string, std::vector<std::string>> caseRolls;  // "place:steam" -> case names
        std::set<std::string> casesGiven;                            // "place:steam"
        bool casesDone = false;
        int caseAttempts = 0;
        // The prize Stars (24 Nov 2026): the counts this cup was made with and
        // who has had theirs ("place:steam"). Each player's Stars carry their
        // own ledger key, so a retry never gives them twice.
        long long stars[3] = {0, 0, 0};
        std::set<std::string> starsGiven;
        bool starsDone = false;
        int starAttempts = 0;
        // Extras (24 Dec 2026): what this cup was made with when check-in
        // closed (multipliers 1 = none, member days 0 = none), what the
        // website said each placed player pays for ("supporter", "donator"
        // or "none"; missing = not known yet), and what has been done.
        int bonus[3] = {1, 1, 1};  // money, cases, Stars
        int memberDays[3] = {0, 0, 0};
        std::string memberKind[3];
        long long paidAt = 0;      // the moment asked about: check-in close
        std::map<std::string, std::string> paidLevel;
        long long paidNextAt = 0;
        std::set<std::string> extraGiven;              // "m:<place>:<id>", "c:...", "s:..."
        std::map<std::string, std::string> gifts;      // "<place>:<id>" -> sent | skipped | refused
        long long giftNextAt = 0;
        bool extrasDone = false;
        int extraFails = 0;  // rounds with a failed give of extras; after 100 they stop (review 25 Dec 2026)
        std::string note;
        int entryCounter = 0;
        std::vector<std::string> notified;  // "checkin", "teams" ... said once
    };

private:
    struct Caller {
        unsigned long long steamId = 0;
        TeamAdminFlags admin;
        bool banned = false;
        long long now = 0;
        json::Value params;
    };

    bool authorise(const json::Value& root, bool needAdmin, Caller& callerOut, TeamHttpReply& replyOut);
    TeamHttpReply ok(json::Value result) const;
    TeamHttpReply fail(int status, const std::string& message) const;

    TeamHttpReply act_state(const Caller& caller);
    TeamHttpReply act_signup(const Caller& caller);
    TeamHttpReply act_leave(const Caller& caller);
    TeamHttpReply act_checkin(const Caller& caller);
    TeamHttpReply act_admin_settings(const Caller& caller);
    TeamHttpReply act_admin_action(const Caller& caller);

    // All of these expect mutex_ held.
    bool load_settings_locked(Settings& out);
    bool current_cup_locked(long long now, Cup& cupOut, std::string& errorOut);
    bool save_cup_locked(const Cup& cup);
    /** Saves an older cup's extras: leaves the busy list alone and tells no launcher (28 Dec 2026). */
    bool save_extras_locked(const Cup& cup);
    void tick_locked(long long now);
    void make_teams_locked(Cup& cup, long long now);
    void advance_locked(Cup& cup, Match& match, int winnerTeam, int scoreA, int scoreB, const std::string& note,
                        long long now);
    void start_matches_locked(Cup& cup, long long now);
    void watch_matches_locked(Cup& cup, long long now);
    void finish_locked(Cup& cup, long long now);
    /** Gives the prize cases still owed. True when everyone has theirs. */
    bool grant_cases_locked(Cup& cup, long long now);
    /** Gives the prize Stars still owed (24 Nov 2026). True when everyone has theirs. */
    bool grant_stars_locked(Cup& cup, long long now);
    void notify_players_locked(const std::vector<std::string>& ids, const std::string& title, const std::string& detail,
                               long long now);
    json::Value cup_json_locked(const Cup& cup, const std::string& viewerId, long long now) const;
    std::vector<std::string> map_pool_locked();
    /** A map from the pool at random, not the one the newest other cup used while there are others. */
    std::string pick_week_map_locked(unsigned long long skipCupId);
    void broadcast_locked();
    void log(const std::string& line) const;

    void tick_loop();

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    CupRepository repository_;
    std::string apiToken_;
    Logger logger_;
    Broadcaster broadcaster_;
    std::mutex providerMutex_;
    MatchmakingService* matchmaking_ = nullptr;  // guarded by providerMutex_
    std::shared_ptr<TeamRewardGranter> granter_;  // guarded by providerMutex_
    bool broadcastOwed_ = false;
    // Players in the running cup, for player_is_busy without a database read.
    std::set<std::string> busyPlayers_;
    match_due::Cup due_;
    void note_players_locked(const Cup& cup);
    bool in_honour_duel(const std::string& steamId);
    long long busyUntil_ = 0;
    OtherCupBusy otherCupBusy_;  // guarded by providerMutex_
    ExtrasLink extrasLink_;      // guarded by providerMutex_
    long long extrasNextAt_ = 0; // run_extras looks at most every 30 seconds (mutex_)
    /** The extras of finished cups (24 Dec 2026). Takes mutex_ held in `lock`; lets go of it for the website. */
    void run_extras(std::unique_lock<std::mutex>& lock, long long now);
    /** Gives the doubled extras still owed to players whose paid level is known. True when nothing is left. */
    bool grant_extras_locked(Cup& cup, long long now);
    const bool twoVTwo_ = false;
    const std::string cupTitle_ = "Weekly Cup";  // what players read: "Weekly Cup" or "Wednesday 2v2 Cup"
};

// JSON both ways, kept free so the tests can round-trip a cup.
json::Value cup_to_json(const CupService::Cup& cup);
CupService::Cup cup_from_json(const json::Value& value);

}  // namespace cs
