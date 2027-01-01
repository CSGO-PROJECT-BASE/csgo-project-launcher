#pragma once

// ---------------------------------------------------------------------------
// Accepting the terms (22 Dec 2026).
//
// Every player, new and old, accepts the Terms of Service and the EULA, says
// they have read the privacy page, and says they are at least kMinAge, once,
// on the first start of the new launcher (and new players at sign-up, which
// is the same moment for them). The host keeps who accepted which version and
// when. When a page really changes, its version goes up in the host's
// settings and the screen asks once more. The same if the lowest age changes.
//
// The lowest age lives HERE and nowhere else (the owner, 22 Dec 2026: 13; a
// solicitor may advise a higher one). The host's settings file can raise it
// (legal_min_age) without a new launcher, and raising it asks everyone again.
// No date of birth is ever asked for or kept: only "I am N or older".
// ---------------------------------------------------------------------------

#include <cctype>
#include <string>

namespace cs {
namespace legal {

constexpr int kMinAge = 13;

struct Versions {
    std::string terms = "1";
    std::string eula = "1";
    std::string privacy = "1";
    int minAge = kMinAge;
};

// A version as the host's settings give it: letters, digits, dots and dashes,
// at most 16. A missing setting is the fallback ("1"). A setting with a slip in
// it gives "" (review round 2, 23 Dec 2026): the host then asks nobody and logs
// it, so a typing slip can never ask every player again.
inline std::string clean_version(const std::string& text, const std::string& fallback)
{
    if (text.empty()) {
        return fallback;
    }
    if (text.size() > 16) {
        return std::string();
    }
    for (const char c : text) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '-') {
            return std::string();
        }
    }
    return text;
}

// The lowest age from the host's settings: never lower than kMinAge, never silly.
inline int clean_min_age(int asked)
{
    return asked < kMinAge ? kMinAge : (asked > 21 ? 21 : asked);
}

// Whether this player must see the screen. hasRow false = never accepted.
inline bool needs_accept(bool hasRow, const Versions& accepted, const Versions& current)
{
    return !hasRow || accepted.terms != current.terms || accepted.eula != current.eula ||
           accepted.privacy != current.privacy || accepted.minAge < current.minAge;
}

// Whether what a launcher sends to accept matches what the host asks for now.
// A launcher that read the screen before the versions changed is told to look
// again rather than being recorded as accepting pages it never saw.
inline bool accept_matches(const Versions& sent, const Versions& current)
{
    return sent.terms == current.terms && sent.eula == current.eula && sent.privacy == current.privacy &&
           sent.minAge == current.minAge;
}

// FPS sharing as the host keeps it (review round 2, 23 Dec 2026). While FPS
// collecting is off the switch is hidden, so nobody was asked: that is saved
// as kFpsNotAsked, never as sharing. When collecting starts, those players are
// asked once (fps_ask_needed), and nothing is ever collected from anyone whose
// saved answer is not kFpsOn (may_collect_fps).
constexpr int kFpsOff = 0;
constexpr int kFpsOn = 1;
constexpr int kFpsNotAsked = 2;

// What a saved column holds, read safely: anything strange is "not asked".
inline int clean_fps(int saved)
{
    return saved == kFpsOff || saved == kFpsOn ? saved : kFpsNotAsked;
}

// What to save. collecting = the host collects FPS now (the switch is shown).
// sent = what the launcher sent: kFpsOn, kFpsOff, or kFpsNotAsked when the
// switch was not shown. An earlier real answer is never thrown away.
inline int fps_to_save(bool collecting, int sent, bool hasRow, int saved)
{
    const int before = hasRow ? clean_fps(saved) : kFpsNotAsked;
    if (collecting && (sent == kFpsOn || sent == kFpsOff)) {
        return sent;
    }
    return before;
}

// Collecting has started and this player accepted before being asked.
inline bool fps_ask_needed(bool collecting, bool hasRow, int saved)
{
    return collecting && hasRow && clean_fps(saved) == kFpsNotAsked;
}

inline bool may_collect_fps(bool collecting, bool hasRow, int saved)
{
    return collecting && hasRow && clean_fps(saved) == kFpsOn;
}

// Whether an accept changes nothing already saved: then no new row is written.
inline bool same_as_saved(bool hasRow, const Versions& saved, int savedFps, const Versions& now, int fps)
{
    return hasRow && saved.terms == now.terms && saved.eula == now.eula && saved.privacy == now.privacy &&
           saved.minAge == now.minAge && clean_fps(savedFps) == fps;
}

// The host's whole choice, kept here so it can be tested without a database.
inline bool settings_ok(const Versions& current)
{
    return !current.terms.empty() && !current.eula.empty() && !current.privacy.empty();
}

struct StateAnswer {
    bool needed = false;   // show the screen
    bool changed = false;  // they accepted an older version before
    bool fpsOnly = false;  // only the FPS question is new (collecting started)
};

inline StateAnswer state_for(bool hasRow, const Versions& accepted, int savedFps, const Versions& current,
                             bool collecting)
{
    StateAnswer answer;
    answer.changed = hasRow;
    if (needs_accept(hasRow, accepted, current)) {
        answer.needed = true;
    } else if (fps_ask_needed(collecting, hasRow, savedFps)) {
        answer.needed = true;
        answer.fpsOnly = true;
    }
    return answer;
}

enum class AcceptOutcome {
    Save,      // write the player's row and one lasting log row
    Same,      // nothing changed: write nothing, answer ok
    Changed,   // the pages changed while they read: the launcher fetches them again
    Settings,  // a version setting has a slip in it: refuse, the player carries on
};

struct AcceptPlan {
    AcceptOutcome outcome = AcceptOutcome::Settings;
    int fps = kFpsNotAsked;
};

inline AcceptPlan plan_accept(const Versions& current, const Versions& sent, int sentFps, bool collecting,
                              bool hasRow, const Versions& saved, int savedFps)
{
    AcceptPlan plan;
    if (!settings_ok(current)) {
        return plan;
    }
    if (!accept_matches(sent, current)) {
        plan.outcome = AcceptOutcome::Changed;
        return plan;
    }
    plan.fps = fps_to_save(collecting, sentFps, hasRow, savedFps);
    plan.outcome = same_as_saved(hasRow, saved, savedFps, current, plan.fps) ? AcceptOutcome::Same
                                                                              : AcceptOutcome::Save;
    return plan;
}

}  // namespace legal
}  // namespace cs
