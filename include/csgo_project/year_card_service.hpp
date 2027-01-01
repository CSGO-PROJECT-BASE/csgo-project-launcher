#pragma once

// "Your 2026" on the host (23 Dec 2026, game-designer "Design 3b - Build list,
// Your 2026", part 3). The card rules are in year_card.hpp; this is the job
// that makes the cards and the answer the launcher asks for.
//
// - Started by staff, never by itself: csgo_project_yearcard.cfg holds
//   job=run or job=stop (the .bat in VPS COMMANDS HERE flips it). It is read
//   again every 30 seconds, so no restart is needed, and a stopped job carries
//   on where it was: every step leaves its mark in the database.
// - Gentle: one map or one player at a time, a second apart, a longer rest
//   every 50, and never from 16:00 to midnight UK. Its own thread and its own
//   database connection, so matchmaking never waits for it.
// - Steps: fill in missing play-style rows (store_style), make one card per
//   player, make every card again and compare (check 6), then add the
//   matches up against the year's rows (check 5). A failed check stops the job.
// - The job never deletes a card because matches are missing. A player with no
//   match left (a deleted account) gets checked = 3: kept, not shown, not
//   counted. More than a few of those stop the job: the match table is not whole.
// - A card is never changed once made. The .bat can carry on after a stop
//   (again=carryon) or start again (again=fresh, empties year_card).
// - Every year (29 Dec 2026): when cards are made and shown is in
//   year_card_season.hpp. Outside that month nothing is made or shown.
// - Which match is on which card, each on one only: year_card_matches.hpp.
// - Trial cards for staff from 26 December, thrown away on the 30th:
//   year_card_trial.hpp.
// - show=off|staff|everybody, off by default. The answer is for the signed-in
//   player only, and a ban at the moment of asking shows nothing. A ban is
//   never built into a card, so a lifted one takes nothing away.

#include "csgo_project/database_manager.hpp"
#include "csgo_project/database_settings.hpp"
#include "csgo_project/year_card_matches.hpp"
#include "csgo_project/year_card_season.hpp"

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace cs {

class YearCardService {
public:
    enum class Show { Off, Staff, Everybody };
    using Logger = std::function<void(const std::string&)>;

    YearCardService() = default;
    ~YearCardService();
    YearCardService(const YearCardService&) = delete;
    YearCardService& operator=(const YearCardService&) = delete;

    // Reads csgo_project_yearcard.cfg (made with show=off and job=stop when missing).
    void configure(const std::filesystem::path& configDirectory);
    void configure_for_tests(Show show, bool run, const DatabaseSettings& database);
    void set_logger(Logger logger);
    void start();
    void stop();

    // The card for the signed-in player:
    //   {"ok":true,"show":false}                          nothing to show (off, not made, held, banned)
    //   {"ok":true,"show":true,"card":{...},"first":"2026-09-04","last":"2026-12-30","ours":{...}}
    // Year recap (24 Dec 2026): card "ours" (held) shows only "What we did with
    // 2026"; "none" is the welcome for a player with no match up to 30 December.
    // card is year_card::make_card's answer; "none" means no matches in 2026.
    // event: opened, saved, copied, text or report, counted once a player and day.
    // Staff also get "staff":{counts by state and why, events, the job's step}.
    // Every year (29 Dec 2026): the answer carries "year". knowsYears is false
    // for an older launcher, which has 2026 written in it: it is shown nothing
    // for any later year. "trial":true: the staff's trial card (26 to 29
    // December); a player never gets one, whatever the switches say.
    std::string answer(unsigned long long steamId, bool staff, const std::string& event, bool knowsYears);
    // The same at a given moment, for tests.
    std::string answer_at(unsigned long long steamId, bool staff, const std::string& event, bool knowsYears, long long now);

    // One step of the job, for tests and the worker: true when it did something.
    bool work_once(long long now);

private:
    bool ensure_ready_locked(std::string& errorOut);
    // The switch file (configMutex_): show, job and a one-off "again" line.
    void reread_config(long long now);
    void apply_again_locked(long long now);
    bool fill_one_locked(long long now);
    bool make_one_locked(long long now);
    bool verify_one_locked(long long now);
    bool count_locked(long long now);
    // Builds the card for one player from the database: false on a database fault.
    // A ban is never built into it: that is checked when the player asks.
    bool build_locked(unsigned long long steamId, std::string& figuresOut, std::string& cardOut,
                      std::string& whyOut, std::string& kindOut, long long& rowsAllOut);
    void set_job_locked(const std::string& step, const std::string& note, long long now);
    void log_fault_locked(const std::string& what, long long now);
    void loop();
    void log(const std::string& line) const;

    // The switches are read without waiting for the job (review r2): Home
    // never waits on a step of the job.
    std::mutex configMutex_;
    std::filesystem::path configFile_;
    long long configReadAt_ = 0;
    std::string again_;         // "carryon-..." or "fresh-..." not yet done
    // Year recap (24 Dec 2026): ops' lines for "What we did with 2026", as typed.
    std::string updates_, playersOctober_, playersDecember_;
    // Every year (29 Dec 2026), as typed: the year players may see (yes_for)
    // and the year the three lines above are for (numbers_for). No line: 2026.
    std::string yesFor_ = "2026", numbersFor_ = "2026";
    std::string againDone_;     // the last one done, so it is never done twice
    std::atomic<int> show_{0};  // Show as a number
    std::atomic<bool> run_{false};

    mutable std::mutex mutex_;  // the job: its database line and everything below
    DatabaseSettings databaseSettings_;
    DatabaseManager database_;
    bool schemaReady_ = false;
    year_card_season::Season season_;  // the card year, or its trial, the job works on
    year_card_matches::List list_;      // which matches these cards count
    bool trialsThrownAway_ = false;     // old trial cards, looked for once a season and host start
    std::pair<unsigned long long, std::string> fillAfter_;  // the fill step's place on the list: player, match
    unsigned long long makeAfter_ = 0;                       // the make step's: player
    long long lastLoggedFault_ = 0;
    long long loggedWaitingAfter_ = 0;  // the cards the "waits" line was last written for
    int stepsSinceRest_ = 0;
    // A batch of the work still to do, read once instead of every step.
    std::vector<std::pair<std::string, unsigned long long>> fillQueue_;
    std::vector<unsigned long long> makeQueue_;

    std::mutex answerMutex_;    // the card answer: its own database line
    DatabaseSettings answerSettings_;
    DatabaseManager answerDatabase_;
    bool answerSchemaReady_ = false;

    mutable std::mutex providerMutex_;
    Logger logger_;

    std::atomic<bool> running_{false};
    std::mutex wakeMutex_;
    std::condition_variable wake_;
    std::thread thread_;
};

}  // namespace cs
