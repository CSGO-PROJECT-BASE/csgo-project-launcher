#pragma once

// ---------------------------------------------------------------------------
// Honour duels and the search for a match know about each other here
// (22 Dec 2026). the owner: "they shouldnt be able to search whilst in one".
//
// Before this a player could search, duel, and be given a match in the middle.
// Going to the match lost them the duel after 90 seconds, on their record.
//
// THE LIST OF WHO IS IN A DUEL LIVES IN MATCHMAKING, under its lock, so a
// search and a duel in the same second cannot both win. The duel service
//   - asks to hold a player before a challenge is sent or accepted, and
//   - says who is really in a duel every second. Whoever it no longer names is
//     let go. So nobody has to remember to let go of anybody, whatever way a
//     duel ended. If it stops saying anything at all (kTrustSeconds), nobody is
//     held any more: a fault there must never keep players from playing.
//
// THE WEEKLY CUP AND THE LEAGUE TOO (the owner: "they still cant queue for these
// during that time"). In a duel nobody searches, checks in or readies up for
// them. So that it never comes to that, nobody can send or accept a duel with
// such a match due soon (matchDue, match_due.hpp). If one is called all the same
// because the times moved, nobody is punished for it: the duel goes on, the
// team is told who is in one and roughly how long it has left, and the ready
// check waits its normal time.
// ---------------------------------------------------------------------------

#include <functional>
#include <string>
#include <vector>

namespace cs {
namespace duel_gate {

struct Player {
    std::string id;      // Steam64, as text
    std::string name;
    std::string duelId;
    bool live = false;   // the duel has started, so it can't be called off
    int minutesLeft = 0;  // roughly; 0 = cannot tell yet
    bool open = false;    // only a challenge they sent, not answered yet: a match that is called wins
};

enum class Answer {
    Held,
    Searching,       // they are searching, and did not say it may stop
    PartySearching,  // the same, and it stops for a whole party
    InMatch,         // a ready check, a map vote or a match
};

constexpr long long kTrustSeconds = 120;

struct Gate {
    // Holds every player, or nobody. `asker` is the one who pressed; `agreed`
    // that they were asked and said the search may stop. inMatchOut is the
    // player who is in a match.
    std::function<Answer(const std::vector<Player>& players, const std::string& asker, bool agreed,
                         std::string& inMatchOut)>
        hold;
    // Everybody who is in a duel now, and nobody else.
    std::function<void(const std::vector<Player>& players)> sync;
    std::function<bool(const std::string& playerId)> inMatch;
    // Why this player has a cup or league match too soon for a duel, or "".
    std::function<std::string(const std::string& playerId, long long now, long long withinSeconds)> matchDue;
};

}  // namespace duel_gate
}  // namespace cs
