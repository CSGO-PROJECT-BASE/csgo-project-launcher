#pragma once

// ---------------------------------------------------------------------------
// May this account skip the Discord step? (23 Dec 2026, review round 3.)
// Used by discord/status (discord_commands.cpp); pure, so
// tools/discord_skip_rules_tests.cpp can press it many times.
//
//   - Only a clear yes from the host ever opens the way past ("Later").
//   - A clear no stays for the whole run, whatever later asks bring, except
//     a clear yes (the bot may add the website mark later).
//   - A failed ask ("asked too often", no answer, not connected) changes
//     nothing. Before any clear answer the page is told "pending" and asks
//     again, so an honest website player gets in as soon as the host answers.
//   - The host is asked at most once a minute for one account, however often
//     the page asks.
// ---------------------------------------------------------------------------

namespace cs {
namespace discord_skip {

enum class Answer { None, No, Yes };
enum class Outcome { Yes, No, Failed };

struct Memory {
    unsigned long long steamId = 0;
    Answer answer = Answer::None;
    long long askedAt = 0;  // seconds; 0 = never asked
};

constexpr long long kAskEverySeconds = 60;

// A different account starts again from nothing.
inline void for_account(Memory& memory, unsigned long long steamId)
{
    if (memory.steamId != steamId) {
        memory = Memory();
        memory.steamId = steamId;
    }
}

inline bool should_ask(const Memory& memory, long long now)
{
    if (memory.answer == Answer::Yes) {
        return false;  // kept for the run
    }
    return memory.askedAt == 0 || now - memory.askedAt >= kAskEverySeconds || now < memory.askedAt;
}

inline void note(Memory& memory, Outcome outcome, long long now)
{
    memory.askedAt = now;
    if (outcome == Outcome::Yes) {
        memory.answer = Answer::Yes;
    } else if (outcome == Outcome::No) {
        memory.answer = Answer::No;
    }
    // Failed: what the host said last still stands.
}

inline bool may_skip(const Memory& memory)
{
    return memory.answer == Answer::Yes;
}

// No clear answer yet: the page keeps the Discord screen (no Later) and asks again.
inline bool pending(const Memory& memory)
{
    return memory.answer == Answer::None;
}

}  // namespace discord_skip
}  // namespace cs
