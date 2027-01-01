#pragma once

// ---------------------------------------------------------------------------
// CASE WATCH (2 Nov 2026): CS:GO Project's own Overwatch. The rules.
//
// THE OWNER'S RULES (2 Nov 2026).
//  - When a player is reported, trusted players can be given the match to
//    watch and say whether the suspect cheated.
//  - The other players are hidden; only the suspect is shown. The game's own
//    Overwatch playback does this: the suspect is "The Suspect" and every
//    other name is replaced (client.dll, found 2 Nov 2026).
//  - Trusted players only: at least 50 matches, rating C1 or higher (1,600),
//    no bans, Discord linked. A reviewer who keeps getting it wrong stops
//    getting cases.
//  - 7 Dec 2026: every member of staff (anyone on the admin list) gets
//    Case Watch, and moderators can give it to any player by name in the
//    admin launcher (Players, Case Watch). Both skip the matches, rating
//    and Discord rules; bans, the accuracy rule and the daily limit still apply.
//  - Reward: a mid tier case (the season rewards' "medium" band) and XP for a
//    verdict that matches how the case was decided.
//
// HOW A CASE IS DECIDED. A case collects verdicts until at least min_verdicts
// are in. If agree_percent of them say cheating, it is decided as cheating;
// the same for griefing and for "nothing seen". If no side reaches that by
// max_verdicts, it is "split" and goes to staff as split, and nobody's
// accuracy changes for it.
//
// LIMITS THAT STOP FARMING. A reviewer gets at most max_cases_per_day cases,
// and at most case_rewards_per_day of their correct verdicts a day come with
// a case (the rest still get the XP). Rewards are only given once a case is
// decided, so guessing does not pay.
//
// No database or Windows code in here: tools/case_watch_tests.cpp runs it.
// ---------------------------------------------------------------------------

#include <string>
#include <vector>

namespace cs {
namespace watch {

struct Settings {
    bool enabled = true;
    int minMatches = 50;
    int minRating = 1600;           // C1
    bool needDiscord = true;
    int maxCasesPerDay = 8;
    int caseRewardsPerDay = 2;
    int minVerdicts = 4;
    int maxVerdicts = 8;
    int agreePercent = 75;
    int accuracyFloorPercent = 50;  // below this, after accuracyMinCases decided cases, no more cases
    int accuracyMinCases = 10;
    int reportMaxAgeDays = 14;      // reports older than this are not made into cases
    int caseExpiryDays = 21;        // an undecided case older than this is closed as expired
    int assignmentHours = 24;       // a case not answered in this time goes back to the pool
    std::string rewardBand = "medium";
};

/** One reviewer's answer, as the game's verdict screen sends it. */
struct Verdict {
    bool aimbot = false;
    bool wallhack = false;
    bool other = false;     // other external help (speedhack, scripts)
    bool griefing = false;
    bool cheating() const { return aimbot || wallhack || other; }
};

enum class Outcome {
    Open,      // not enough verdicts yet
    Cheating,
    Griefing,
    Clear,
    Split,
};

const char* outcome_name(Outcome outcome);
Outcome outcome_from_name(const std::string& name);

/** How the case stands with these verdicts. */
Outcome decide(const std::vector<Verdict>& verdicts, const Settings& settings);

/** Whether a verdict matches a decided outcome. Split and Open never agree. */
bool agrees(const Verdict& verdict, Outcome outcome);

/** What the host knows about someone who might review. */
struct ReviewerFacts {
    int matchesPlayed = 0;          // competitive + wingman + league maps finished
    int rating = 0;                 // competitive rating
    bool ratingShown = false;       // placements done
    bool banned = false;
    bool discordLinked = false;
    bool staff = false;             // 7 Dec 2026: on the admin list
    bool granted = false;           // 7 Dec 2026: given access by a moderator (watch_access)
    int casesToday = 0;
    int decidedCases = 0;           // cases they answered that have since been decided (not split)
    int agreedCases = 0;            // of those, how many they got right
};

/** "" when they may get a case now, otherwise a plain reason. */
std::string why_not_eligible(const ReviewerFacts& facts, const Settings& settings);

/** Reads csgo_project_watch.cfg ("key=value" lines, # comments). */
Settings parse_settings(const std::string& text);
std::string default_settings_text();

}  // namespace watch
}  // namespace cs
