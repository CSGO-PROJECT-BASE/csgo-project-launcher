#pragma once

// "Your 2026 in CS:GO Project" (22 Dec 2026, game-designer "Design 3b -
// Build list, Your 2026"). One card per player, made by the host ahead of
// time (year_card_service), shown in the launcher.
//
// make_card is the whole rule set, with no database: the host's job reads the
// rows and calls it, and tools/year_card_tests.cpp calls it with the ten
// made-up players and their right answers. A card that does not add up is
// "held": it shows nothing to the player, never something wrong.
//
// The card holds no name and no other player's ID: the launcher adds the
// player's own name at the moment they look.

#include "csgo_project/json.hpp"

#include <map>
#include <string>
#include <vector>

namespace cs::year_card {

// These are 2026's own dates. Every year's dates, 2026 included, come from
// year_card_season.hpp; only that file and the 2026 checks use these.
constexpr int kYear = 2026;
constexpr long long kYearStart = 1767225600;  // 1 Jan 2026 00:00 UK (winter time, so UTC)
constexpr long long kYearEnd = 1798761600;    // 1 Jan 2027 00:00 UK: the Stats page's "2026" is under this
// Year recap (24 Dec 2026, game-designer "Year recap for 31 December", part 2
// and 5): the cards count matches under this, 31 Dec 2026 00:00 UK, so they
// can be made in the early hours of the 31st and shown at noon. A match counts
// by when it ended. Matches on the 31st stay in the match list and on the
// Stats page; they are only missing from the recap.
constexpr long long kCardEnd = 1798675200;
constexpr int kFullMatches = 10;              // 10 or more: the full card
constexpr int kSmallMatches = 3;              // 3 to 9: the small card; 1 or 2: "I was here"
constexpr int kGunMinKills = 10;              // a favourite gun needs at least this many kills
// Year recap facts (design part 2): the least each needs before it is shown.
constexpr int kFactBusiestDay = 3;            // matches on one UK day
constexpr int kFactWinsInRow = 3;
constexpr int kFactMvps = 5;
constexpr int kFactRoundsMatches = 10;        // rounds played: only with 10 matches or more
constexpr int kFactHeadshots = 10;
constexpr int kFactsShown = 3;                // the first three that have enough

// One elo_history row of the year.
struct Match {
    std::string id;
    long long kills = 0, deaths = 0, headshots = 0, damage = 0;
    long long roundsWon = 0, roundsLost = 0;
    long long mvps = 0;  // year recap (24 Dec 2026)
    bool disconnected = false;
    long long timestamp = 0;
    std::string map;
    std::string mode;  // competitive, wingman, league, cup
};

// The same match as the recordings saw it (match_analysis_player), for check 2.
struct Read {
    long long kills = 0, deaths = 0;
    std::string map;
};

struct Input {
    long long from = kYearStart, to = kCardEnd;  // the card's matches: from <= ended < to (year_card_season.hpp)
    bool banned = false;           // tests only: the job never sets it (review r2). A ban is
                                   // checked when the player asks, never built into the card.
    std::vector<Match> matches;    // every row of the year, any order
    std::map<std::string, Read> read;                          // by match id; missing = not read
    std::map<std::string, std::map<std::string, double>> style; // by match id, version 2 or higher only
};

// The dates under the picture, "5v5 matches, {first} to {last}": the same for
// everyone. Our match records begin on 4 September 2026 (ops count 1, 23 Dec 2026).
constexpr const char* kFirstDate = "2026-09-04";
constexpr const char* kLastDate = "2026-12-30";  // the last UK day under kCardEnd

// The card: {"card":"full|small|here|none|held", ...} in the same shape as
// "Ten made-up players - right answers.json". Year recap (24 Dec 2026): small
// and full cards also carry "daysPlayed" (2 days or more) and "facts", up to
// three of busiestDay, winsInRow, mvps, rounds and headshots, in that order.
json::Value make_card(const Input& input);

// Check 2: the two records of one match agree. The only place the rule lives.
bool records_agree(const Match& match, const Read& read);

// The UK date of a moment, "2026-12-28".
std::string uk_date(long long unixSeconds);

// M4A1 -> M4A1-S (the recordings' name for it); every other name as it is.
std::string gun_name(const std::string& recorded);

}  // namespace cs::year_card
