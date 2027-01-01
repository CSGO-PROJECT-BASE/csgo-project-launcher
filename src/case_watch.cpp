// Case Watch: who may review, and how a case is decided. What other files may
// use from here is listed in case_watch.hpp.

#include "csgo_project/case_watch.hpp"

#include <algorithm>
#include <cstdlib>
#include <sstream>

namespace cs {
namespace watch {

const char* outcome_name(Outcome outcome)
{
    switch (outcome) {
        case Outcome::Cheating: return "cheating";
        case Outcome::Griefing: return "griefing";
        case Outcome::Clear: return "clear";
        case Outcome::Split: return "split";
        case Outcome::Open: break;
    }
    return "open";
}

Outcome outcome_from_name(const std::string& name)
{
    if (name == "cheating") return Outcome::Cheating;
    if (name == "griefing") return Outcome::Griefing;
    if (name == "clear") return Outcome::Clear;
    if (name == "split") return Outcome::Split;
    return Outcome::Open;
}

// Counts the votes and decides a case.
Outcome decide(const std::vector<Verdict>& verdicts, const Settings& settings)
{
    const int n = static_cast<int>(verdicts.size());
    const int minVerdicts = std::max(settings.minVerdicts, 1);
    if (n < minVerdicts) {
        return Outcome::Open;
    }
    int cheating = 0;
    int griefing = 0;
    for (const Verdict& v : verdicts) {
        if (v.cheating()) {
            ++cheating;
        } else if (v.griefing) {
            ++griefing;
        }
    }
    const int clear = n - cheating - griefing;
    const int agree = std::clamp(settings.agreePercent, 51, 100);
    if (cheating * 100 >= agree * n) return Outcome::Cheating;
    if (griefing * 100 >= agree * n) return Outcome::Griefing;
    if (clear * 100 >= agree * n) return Outcome::Clear;
    if (n >= std::max(settings.maxVerdicts, minVerdicts)) {
        return Outcome::Split;
    }
    return Outcome::Open;
}

bool agrees(const Verdict& verdict, Outcome outcome)
{
    switch (outcome) {
        case Outcome::Cheating: return verdict.cheating();
        case Outcome::Griefing: return !verdict.cheating() && verdict.griefing;
        case Outcome::Clear: return !verdict.cheating() && !verdict.griefing;
        case Outcome::Split:
        case Outcome::Open: break;
    }
    return false;
}

// "" when they may get a case now, otherwise a plain reason.
std::string why_not_eligible(const ReviewerFacts& facts, const Settings& settings)
{
    if (!settings.enabled) {
        return "Case Watch is switched off.";
    }
    if (facts.banned) {
        return "Banned players cannot review cases.";
    }
    // 7 Dec 2026: staff, and players a moderator gave access to, skip the
    // matches, rating and Discord rules.
    const bool letIn = facts.staff || facts.granted;
    if (!letIn && facts.matchesPlayed < settings.minMatches) {
        return "Play " + std::to_string(settings.minMatches - facts.matchesPlayed) +
               " more matches to review cases.";
    }
    if (!letIn && (!facts.ratingShown || facts.rating < settings.minRating)) {
        return "Reach a rating of " + std::to_string(settings.minRating) + " to review cases.";
    }
    if (!letIn && settings.needDiscord && !facts.discordLinked) {
        return "Link your Discord in the launcher to review cases.";
    }
    if (facts.decidedCases >= settings.accuracyMinCases &&
        facts.agreedCases * 100 < settings.accuracyFloorPercent * facts.decidedCases) {
        return "Too many of your verdicts did not match how cases were decided.";
    }
    if (facts.casesToday >= settings.maxCasesPerDay) {
        return "That is all the cases for today. Come back tomorrow.";
    }
    return std::string();
}

// Reads the settings file.
Settings parse_settings(const std::string& text)
{
    Settings settings;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::size_t hash = line.find('#');
        if (hash != std::string::npos) line.erase(hash);
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        auto trim = [](std::string s) {
            const auto first = s.find_first_not_of(" \t");
            const auto last = s.find_last_not_of(" \t");
            return first == std::string::npos ? std::string() : s.substr(first, last - first + 1);
        };
        const std::string key = trim(line.substr(0, eq));
        const std::string value = trim(line.substr(eq + 1));
        if (value.empty()) continue;
        const int number = static_cast<int>(std::clamp(std::strtoll(value.c_str(), nullptr, 10), 0LL, 1000000LL));
        if (key == "enabled") settings.enabled = number != 0;
        else if (key == "min_matches") settings.minMatches = number;
        else if (key == "min_rating") settings.minRating = number;
        else if (key == "need_discord") settings.needDiscord = number != 0;
        else if (key == "max_cases_per_day") settings.maxCasesPerDay = number;
        else if (key == "case_rewards_per_day") settings.caseRewardsPerDay = number;
        else if (key == "min_verdicts") settings.minVerdicts = std::max(number, 1);
        else if (key == "max_verdicts") settings.maxVerdicts = std::max(number, 1);
        else if (key == "agree_percent") settings.agreePercent = std::clamp(number, 51, 100);
        else if (key == "accuracy_floor_percent") settings.accuracyFloorPercent = std::min(number, 100);
        else if (key == "accuracy_min_cases") settings.accuracyMinCases = number;
        else if (key == "report_max_age_days") settings.reportMaxAgeDays = std::max(number, 1);
        else if (key == "case_expiry_days") settings.caseExpiryDays = std::max(number, 1);
        else if (key == "assignment_hours") settings.assignmentHours = std::max(number, 1);
        else if (key == "reward_band" && (value == "cheap" || value == "medium" || value == "expensive")) {
            settings.rewardBand = value;
        }
    }
    return settings;
}

// The settings file with its normal values and a note above each.
std::string default_settings_text()
{
    return "# Case Watch settings (read when the host starts).\r\n"
           "enabled=1\r\n"
           "# Who may review: matches finished, competitive rating, Discord linked (1) or not needed (0).\r\n"
           "min_matches=50\r\n"
           "min_rating=1600\r\n"
           "need_discord=1\r\n"
           "# Cases a reviewer can get in one UK day, and how many correct verdicts a day come with a case.\r\n"
           "max_cases_per_day=8\r\n"
           "case_rewards_per_day=2\r\n"
           "# Which case band the reward comes from: cheap, medium or expensive (the season rewards' price bands).\r\n"
           "reward_band=medium\r\n"
           "# A case is decided when at least min_verdicts are in and agree_percent of them agree.\r\n"
           "# If nothing reaches that by max_verdicts it goes to staff as split.\r\n"
           "min_verdicts=4\r\n"
           "max_verdicts=8\r\n"
           "agree_percent=75\r\n"
           "# Reviewers below this percent right, after this many decided cases, stop getting cases.\r\n"
           "accuracy_floor_percent=50\r\n"
           "accuracy_min_cases=10\r\n"
           "# Reports older than this are not made into cases; undecided cases close after case_expiry_days.\r\n"
           "report_max_age_days=14\r\n"
           "case_expiry_days=21\r\n"
           "# A case given out but not answered goes back to the pool after this many hours.\r\n"
           "assignment_hours=24\r\n";
}

}  // namespace watch
}  // namespace cs
