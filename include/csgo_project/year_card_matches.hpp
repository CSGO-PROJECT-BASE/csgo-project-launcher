#pragma once

// Which match is on which year card (29 Dec 2026, the owner, Q352: a match too
// late for one year's card counts on the next one).
//
// The host writes it down, one row a player and match in year_card_match, and
// the table's own key lets a match be on one real card only. Dates alone would
// not do: a result can reach the host after the cards were made (the host was
// off that evening), with a match that ended before the cut-off.
//
//   - Before anything else a card year's list is made: every match up to the
//     cut-off that is on no real card yet. Then the list is closed, and all of
//     the job's steps read only it. What arrives later waits for next year.
//   - 2026's cards were made by an older version without a list. It is written the first
//     time this host sees them, from the file saved on 31 December right after
//     they were made (kSavedList2026, beside the host). Without that file: as
//     many of a player's matches as their card says (rows_all), the earliest
//     first. That is a guess for a player who has more matches than that.
//   - A closed list counts, also when that year's cards were never finished:
//     its matches are then on no finished card. A year with no closed list and
//     no finished cards: the next year starts at the cut-off, and does not
//     take that whole year in.
//   - Nothing here deletes a card, and matches that are missing never take one
//     away: an empty match table is a fault, not a year without players.
//   - A trial (year_card_trial.hpp) has a list of its own beside the real one,
//     and it never counts as "already on a card".

#include "csgo_project/year_card_season.hpp"

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace cs {
class DatabaseManager;
}

namespace cs::year_card_matches {

extern const char* const kMatchTable;

// Written on the host VPS on 31 December 2026 by "Save which matches are on the
// 2026 cards (look only) - run on the host VPS.bat".
constexpr const char* kSavedList2026 = "csgo_project_year_2026_matches.txt";

// " JOIN year_card_match l ON ..." for a statement with elo_history as e:
// only the matches on this season's list.
std::string on_the_list(const year_card_season::Season& season);

class List {
public:
    enum class Step { Ready, Worked, Fault };

    // One small step (2,000 rows looked at, or 20 players), or Ready once the
    // list is closed. Each goes on where the last one ended, so none takes
    // longer as the table grows; after a restart it starts over, which does no
    // harm. After a Fault, why() says what, and the same step is tried again.
    // jobDone: this season's cards are finished already.
    Step step(DatabaseManager& database, const year_card_season::Season& season, bool jobDone, long long now);

    // Asks the database again whether the list is closed.
    void forget();
    // The folder kSavedList2026 is looked for in.
    void set_folder(const std::filesystem::path& folder) { folder_ = folder; }
    const std::string& why() const { return why_; }

private:
    Step collect(DatabaseManager& database, const year_card_season::Season& season, long long from, long long now);
    Step from_finished_cards(DatabaseManager& database, const year_card_season::Season& season, long long now);

    // The saved list, when it is there, whole, and says what the cards say.
    bool read_saved_list(DatabaseManager& database, const year_card_season::Season& season);

    std::filesystem::path folder_;
    std::string why_;
    long long readyKey_ = 0;              // the season whose list is known to be closed
    std::string afterMatch_;              // collect: the last row looked at
    unsigned long long afterMatchPlayer_ = 0;
    unsigned long long afterPlayer_ = 0;  // from_finished_cards: the last player done
    int guessed_ = 0;                     // players with more matches than their card says
    bool savedLooked_ = false;
    std::vector<std::pair<std::string, unsigned long long>> saved_;  // still to write, from the back
    bool fromSaved_ = false;
};

// again=fresh: the season's list goes too, and is made again.
bool take_away(DatabaseManager& database, const year_card_season::Season& season);

// Players on the season's list with none of its matches left. One or two are
// deleted accounts; many mean the match table itself is not whole.
bool players_without_matches(DatabaseManager& database, const year_card_season::Season& season, long long& countOut);
constexpr long long kFewPlayers = 3;

// Takes a trial's list away in small pieces: every trial's but `keepKey`'s.
bool take_trial_lists_away(DatabaseManager& database, long long keepKey);

}  // namespace cs::year_card_matches
