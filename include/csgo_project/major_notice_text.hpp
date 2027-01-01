#pragma once
// ---------------------------------------------------------------------------
// The Major's notification texts (24 Dec 2026, old League review round 2).
//
// A notification's text is cut at 240 bytes when it is saved
// (team_repository.cpp, add_notification). So the part a team must not miss
// comes first: who plays, the closing time and the forfeit warning. The
// button comes after, in its long form ("Major match", with the old
// launcher's "League" in brackets) when it fits, the short form
// when not. Anything less important (why a match fell through) comes last
// and is the first thing left out.
//
// Host texts are English only: the host sends no translated notices.
// Pure text, no host state, so tools/major_notice_tests.cpp can test it.
// ---------------------------------------------------------------------------

#include <cstddef>
#include <string>

namespace cs {
namespace major_notice {

/** Where add_notification cuts a notification's text. */
constexpr std::size_t kNoticeMax = 240;

inline const std::string& press_long()
{
    static const std::string text = " Press Major match on the Play page (League in an older launcher).";
    return text;
}

inline const std::string& press_short()
{
    static const std::string text = " Press Major match on the Play page.";
    return text;
}

/**
 * core, then the button, then tail, in the longest form that fits in limit.
 * The button is kept before the tail; the core is never shortened (the
 * repository's cut is the last resort, and core is built to fit).
 */
inline std::string compose(const std::string& core, const std::string& tail = std::string(),
                           std::size_t limit = kNoticeMax)
{
    const std::string candidates[] = {
        core + press_long() + tail,
        core + press_short() + tail,
        core + press_long(),
        core + press_short(),
    };
    for (const std::string& text : candidates) {
        if (text.size() <= limit) return text;
    }
    return core;
}

/** The match has been given a time. */
inline std::string scheduled_detail(const std::string& nameA, const std::string& nameB, int bestOf,
                                    long long readyUpMinutes, long long forfeitMinutes)
{
    return compose(nameA + " vs " + nameB + ", best of " + std::to_string(bestOf) +
                   ". Be on with five players from " + std::to_string(readyUpMinutes) +
                   " minutes before; a team that has not queued " + std::to_string(forfeitMinutes) +
                   " minutes after the time loses the match.");
}

/** The match is open now. `names` is "A vs B". */
inline std::string open_detail(const std::string& names, const std::string& closesText)
{
    return compose(names + ". A team that has not queued by " + closesText +
                   " loses the match. Make a party of five from your team now.");
}

/** It showed Playing now with no game, so the host opened it again. */
inline std::string open_again_detail(const std::string& names, const std::string& closesText)
{
    return compose(names + ": the match showed Playing now but no game was being played. "
                           "Make your party of five again before " +
                   closesText + ".");
}

/** The same, as the note on the Major page. */
inline std::string open_again_note(const std::string& closesText)
{
    return compose("This match showed Playing now with no game behind it, so the host opened it again. "
                   "Make your party of five before " +
                   closesText + ".");
}

/** The lobby fell through before the match started. */
inline std::string fell_through_detail(const std::string& reason, const std::string& closesText)
{
    return compose("Make your party of five again before " + closesText + ".", " It fell through: " + reason + ".");
}

/** The same, as the note on the Major page. */
inline std::string fell_through_note(const std::string& reason)
{
    return compose("The match did not start. Queue again.", " It fell through: " + reason + ".");
}

}  // namespace major_notice
}  // namespace cs
