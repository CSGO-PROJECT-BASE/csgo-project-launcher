#pragma once
// ---------------------------------------------------------------------------
// The cups' extras (24 Dec 2026, the owner Q254, Q256, Q258 and the lead's rules
// page "Rules - Wednesday 2v2 cup"): pure rules, no database, so the tests
// can check them on their own.
//
// - Doubling: players who PAY for Supporter or Supporter+ get their money,
//   cases and Stars from a cup times the cup's multiplier (2 to start). Never
//   in the Major. Gifted or won memberships do not count: the website's
//   /host/paid answers only for paid ones. The normal prize goes out at once;
//   the extra is (multiplier - 1) times it, under its own reference, so it
//   sits outside the prize pool and never shrinks anybody else's prize.
//   An answer that is not known yet is never guessed: the extra waits.
// - Memberships: 1st place a week of Supporter+, 2nd a week of Supporter, for
//   every player of the team (days and kind per place, 0 days = none). Not
//   for a player who already pays for the same or a higher level.
//
// Website words: "supporter" = Supporter+, "donator" = Supporter.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <string>

namespace cs {
namespace cup_extras {

/** How high a membership is: none 0, Supporter ("donator") 1, Supporter+ ("supporter") 2, unknown -1. */
inline int level_rank(const std::string& level)
{
    if (level == "none") return 0;
    if (level == "donator") return 1;
    if (level == "supporter") return 2;
    return -1;
}

/** True when this paid level gets the doubled extra. */
inline bool pays(const std::string& level)
{
    return level_rank(level) >= 1;
}

/**
 * The extra for one player: (multiplier - 1) times what they were given.
 * A multiplier of 1 or less is no extra. Never negative, never past
 * `cap` (0 = no cap).
 */
inline long long extra_of(long long given, int multiplier, long long cap = 0)
{
    if (given <= 0 || multiplier <= 1) return 0;
    const long long extra = given * static_cast<long long>(multiplier - 1);
    return cap > 0 ? std::min(extra, cap) : extra;
}

enum class Gift { Wait, Send, Skip };

/**
 * Whether a cup membership prize goes out for one player. `kind` is the
 * prize ("supporter" or "donator"), `days` its length (0 = none), `paid` what
 * the website said the player pays for ("" while not known).
 */
inline Gift gift_for(const std::string& kind, int days, const std::string& paid)
{
    if (days <= 0 || level_rank(kind) < 1) return Gift::Skip;
    const int has = level_rank(paid);
    if (has < 0) return Gift::Wait;  // not known: never guess
    return has >= level_rank(kind) ? Gift::Skip : Gift::Send;
}

/** The gift reference the website keeps once per player: "cup5v5-<id>" or "cup2v2-<id>". */
inline std::string gift_ref(bool twoVTwo, unsigned long long cupId)
{
    return std::string(twoVTwo ? "cup2v2-" : "cup5v5-") + std::to_string(cupId);
}

}  // namespace cup_extras
}  // namespace cs
