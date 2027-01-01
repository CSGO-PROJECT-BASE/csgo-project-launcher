#pragma once

// Party rank limits (25 Oct 2026), modelled on Overwatch 2's group rules.
//
// Overwatch 2 lets Bronze to Diamond players group within five skill
// divisions, Masters within three, and treats every Grandmaster or Champion
// group as "wide". CS:GO Project has too few players for a separate wide
// queue (it would never fill), so a party outside its limit is simply told
// so at FIND MATCH, with who is too far away.
//
// Our ladder has 16 divisions: Star (3000+), then A1 to E3 in 200 point
// bands. The HIGHEST player in the party sets the rule, so the better the top
// player, the narrower the party has to be:
//
//   top player C1 to E3 (0 to 1799)    everyone within 5 divisions
//   top player B1 to B3 (1800 to 2399) everyone within 3 divisions
//   top player A1 to A3 (2400 to 2999) everyone within 2 divisions
//   top player Star (3000+)            a duo at most, partner Star or A1
//
// Only the ordinary 5v5 queue and Wingman use this (Wingman with each
// player's Wingman rating). League teams are exempt: a team is
// five fixed players and has its own points. A player still in placements
// is judged by the rating they have so far.
//
// Header only and free of the service, so tools/party_rank_rules_tests.cpp
// can check it on its own.

#include <algorithm>
#include <string>
#include <vector>

namespace cs {
namespace party_rank {

struct Member {
    std::string name;
    int rating = 0;
    bool known = true;  // false: no rating could be read, so left out of the check
};

struct Rule {
    int maxSpread = 5;     // divisions between the top and the bottom player
    int maxPartySize = 5;  // 5 = no extra size limit from rank
};

// 0 = Star, 1 = A1 ... 15 = E3.
inline int division_index(int rating)
{
    if (rating >= 3000) {
        return 0;
    }
    const int clamped = std::max(0, std::min(rating, 2999));
    return 1 + std::min(14, (2999 - clamped) / 200);
}

inline std::string division_name(int index)
{
    static const char* kNames[] = {"Star", "A1", "A2", "A3", "B1", "B2", "B3", "C1",
                                   "C2",   "C3", "D1", "D2", "D3", "E1", "E2", "E3"};
    return kNames[std::max(0, std::min(index, 15))];
}

// The four groups, set by the party's best player. Each has how many
// divisions the party may stretch below that player, and the biggest party
// it may be. Defaults are the 25 Oct 2026 table.
struct Settings {
    Rule star{1, 2};  // top player Star
    Rule a{2, 5};     // top player A1 to A3
    Rule b{3, 5};     // top player B1 to B3
    Rule rest{5, 5};  // top player C1 to E3
};

constexpr int kMaxSpread = 15;  // Star down to E3

inline Rule clamp_rule(Rule rule)
{
    rule.maxSpread = std::max(0, std::min(rule.maxSpread, kMaxSpread));
    rule.maxPartySize = std::max(1, std::min(rule.maxPartySize, 5));
    return rule;
}

inline Rule rule_for_top(int topIndex, const Settings& settings = Settings{})
{
    if (topIndex == 0) {
        return clamp_rule(settings.star);
    }
    if (topIndex <= 3) {
        return clamp_rule(settings.a);
    }
    if (topIndex <= 6) {
        return clamp_rule(settings.b);
    }
    return clamp_rule(settings.rest);
}

struct Result {
    bool ok = true;
    std::string message;  // the refusal, in plain words, when !ok
};

inline Result check(const std::vector<Member>& members, const Settings& settings = Settings{})
{
    Result result;
    std::vector<const Member*> known;
    for (const Member& member : members) {
        if (member.known) {
            known.push_back(&member);
        }
    }
    if (known.size() < 2) {
        return result;
    }
    int top = 15;
    std::string topName;
    for (const Member* member : known) {
        const int index = division_index(member->rating);
        if (index < top) {
            top = index;
            topName = member->name;
        }
    }
    const Rule rule = rule_for_top(top, settings);
    const std::string topTier = division_name(top);
    if (static_cast<int>(members.size()) > rule.maxPartySize) {
        result.ok = false;
        const std::string who = (topName.empty() ? std::string("Your top player") : topName) + " is " + topTier + ".";
        result.message = rule.maxPartySize == 1
                             ? "A " + topTier + " player can only queue on their own. " + who
                             : "A " + topTier + " player can only queue in a party of up to " +
                                   std::to_string(rule.maxPartySize) + ". " + who;
        return result;
    }
    const int lowest = std::min(15, top + rule.maxSpread);
    std::string tooLow;
    for (const Member* member : known) {
        const int index = division_index(member->rating);
        if (index > lowest) {
            if (!tooLow.empty()) {
                tooLow += ", ";
            }
            tooLow += (member->name.empty() ? std::string("a player") : member->name) + " (" + division_name(index) + ")";
        }
    }
    if (!tooLow.empty()) {
        result.ok = false;
        result.message = "Your party is too far apart in rank. With a " + topTier +
                         " player in it, everyone has to be " + topTier + " down to " + division_name(lowest) +
                         ". Too low: " + tooLow + ".";
    }
    return result;
}

}  // namespace party_rank
}  // namespace cs
