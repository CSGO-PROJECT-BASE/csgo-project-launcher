#pragma once

// ---------------------------------------------------------------------------
// The mint journal: what the launcher remembers about the mints it forwarded.
//
// WHY THIS EXISTS (M40, 2026-09-24)
//
// The commonest support ticket was "the launcher refused the mint when I tried
// to open a case, and only restarting the game and the launcher fixed it".
// The sequence behind it:
//
//   1. The game asks the launcher to open a case. The launcher asks the host.
//   2. The host is slow (a queue of saves, a slow link), so the answer takes
//      longer than the game is prepared to wait (5 s in the shipped csgo_gc).
//   3. The game re-sends the same request. Meanwhile the FIRST request
//      finishes: the host consumes the case and mints the skin, the launcher
//      takes the case out of its own inventory and adds the skin.
//   4. The re-sent request reaches the launcher, which tries to translate the
//      case -- and the case is no longer there. "One of those items is not in
//      your inventory." The game is told the case could not be opened and
//      nothing was consumed.
//   5. The game still shows the case (it only drops launcher-side removals at
//      its next start), and never got the skin. Every further click on that
//      case is refused the same way. Only a restart of both put them back in
//      step.
//
// The host already answers a repeated request with the ORIGINAL result (the
// request's uid is its idempotency key), but step 4 never reached the host:
// the launcher refused it first. This journal closes that gap on the launcher
// side, where it opened:
//
//   * A request that is ALREADY RUNNING -- the same uid re-sent by the game,
//     or a fresh click on the same case while the first one is still at the
//     host -- waits for it and gets its answer, instead of racing it.
//   * A request the launcher already ANSWERED (same uid) gets that answer
//     again, marked replay=1, without asking the host.
//   * A fresh click on a case the launcher no longer holds, because a mint
//     that finished here consumed it, gets that mint's answer. The game then
//     removes the case and shows the skin the player actually won -- the
//     reveal they missed -- with no restart.
//
// What it never does: mint, consume or invent anything. Every answer it gives
// is one the host gave, for the same inputs, to the same player, in the last
// half hour. A request whose inputs the launcher still HOLDS is always a new
// mint and always goes to the host; only inputs that are gone can be matched
// to an earlier result.
//
// Portable (no Windows headers) so tools/mint_journal_tests.cpp can run it.
// ---------------------------------------------------------------------------

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace cs {

class MintJournal {
public:
    using Clock = std::chrono::steady_clock;

    /// How one request is recognised. Both strings carry the player and the
    /// action, so nothing ever matches across accounts or across actions.
    struct Keys {
        /// Every `uid=` line of the request, in order. The game makes a new
        /// uid for every click and re-sends the same one on a retry.
        std::string uids;
        /// Every item the request names (`crate=`, `input=`, `gift=` with
        /// their `_uid` lines), in order. Empty for a request that names no
        /// items (a store purchase), which is then only matched by uid.
        std::string inputs;
    };

    /// Builds the keys from the request exactly as the game sent it (before
    /// the launcher translates file keys into database ids).
    static Keys keys_for(unsigned long long steamId64, const std::string& action,
                         const std::string& body)
    {
        std::string uids;
        std::string inputs;
        std::size_t start = 0;
        while (start < body.size()) {
            std::size_t end = body.find('\n', start);
            if (end == std::string::npos) {
                end = body.size();
            }
            std::string line = body.substr(start, end - start);
            start = end + 1;
            while (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.rfind("uid=", 0) == 0) {
                uids += line.substr(4);
                uids += ',';
                continue;
            }
            static const char* const kItemKeys[] = {
                "crate=", "input=", "gift=", "crate_uid=", "input_uid=", "gift_uid=",
            };
            for (const char* key : kItemKeys) {
                if (line.rfind(key, 0) == 0) {
                    inputs += line;
                    inputs += ';';
                    break;
                }
            }
        }

        const std::string prefix = std::to_string(steamId64) + '|' + action + '|';
        Keys keys;
        keys.uids = uids.empty() ? std::string() : prefix + uids;
        keys.inputs = inputs.empty() ? std::string() : prefix + inputs;
        return keys;
    }

    enum class Outcome {
        /// Nobody else has this request. Go to the host, then call
        /// complete() or abandon() with `ticket` -- exactly one of them.
        Owner,
        /// Already answered: `lines` is the host's answer, with replay=1.
        Replay,
        /// An earlier copy is still running and did not finish within the
        /// wait. Nothing was sent; the player should try again shortly.
        StillRunning,
    };

    struct Claim {
        Outcome outcome = Outcome::Owner;
        std::uint64_t ticket = 0;
        std::vector<std::string> lines;
    };

    explicit MintJournal(std::chrono::seconds keepFor = std::chrono::minutes(30),
                         std::size_t maxAnswers = 64)
        : keepFor_(keepFor), maxAnswers_(maxAnswers)
    {
    }

    MintJournal(const MintJournal&) = delete;
    MintJournal& operator=(const MintJournal&) = delete;

    /// Called before the request is translated or sent anywhere.
    Claim begin(const Keys& keys, std::chrono::milliseconds maxWait)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        const Clock::time_point deadline = Clock::now() + maxWait;
        for (;;) {
            prune_locked(Clock::now());

            // The same request, already answered: the lost-answer retry.
            if (const Entry* answered = find_locked(keys, /*done=*/true, /*byInputs=*/false)) {
                Claim claim;
                claim.outcome = Outcome::Replay;
                claim.lines = with_replay_mark(answered->lines);
                return claim;
            }

            // The same request (or another click on the same items) is still
            // at the host. Wait for it rather than race it.
            if (find_locked(keys, /*done=*/false, /*byInputs=*/true) == nullptr) {
                break;
            }
            if (changed_.wait_until(lock, deadline) == std::cv_status::timeout &&
                find_locked(keys, /*done=*/false, /*byInputs=*/true) != nullptr) {
                Claim claim;
                claim.outcome = Outcome::StillRunning;
                return claim;
            }
        }

        const std::uint64_t ticket = nextTicket_++;
        Entry& entry = entries_[ticket];
        entry.keys = keys;
        entry.done = false;
        entry.at = Clock::now();

        Claim claim;
        claim.outcome = Outcome::Owner;
        claim.ticket = ticket;
        return claim;
    }

    /// The host said yes and the launcher has adopted the result.
    void complete(std::uint64_t ticket, const std::vector<std::string>& lines)
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = entries_.find(ticket);
            if (it == entries_.end()) {
                return;
            }
            it->second.done = true;
            it->second.lines = lines;
            it->second.at = Clock::now();
        }
        changed_.notify_all();
    }

    /// The request failed before or at the host, so nothing was consumed.
    /// Forgotten, so the next copy of it gets a fresh attempt.
    void abandon(std::uint64_t ticket)
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            entries_.erase(ticket);
        }
        changed_.notify_all();
    }

    /// Called only when the launcher no longer holds the request's inputs. If
    /// a mint that finished here consumed exactly those inputs, its answer is
    /// the one the game never received.
    bool replay_for_inputs(const Keys& keys, std::vector<std::string>& linesOut)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        prune_locked(Clock::now());
        const Entry* answered = find_locked(keys, /*done=*/true, /*byInputs=*/true, /*byUids=*/false);
        if (answered == nullptr) {
            return false;
        }
        linesOut = with_replay_mark(answered->lines);
        return true;
    }

    std::size_t size() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return entries_.size();
    }

private:
    struct Entry {
        Keys keys;
        bool done = false;
        std::vector<std::string> lines;
        Clock::time_point at{};
    };

    // Newest match wins (tickets only grow, so iterate backwards).
    const Entry* find_locked(const Keys& keys, bool done, bool byInputs, bool byUids = true) const
    {
        for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) {
            const Entry& entry = it->second;
            if (entry.done != done) {
                continue;
            }
            if (byUids && !keys.uids.empty() && entry.keys.uids == keys.uids) {
                return &entry;
            }
            if (byInputs && !keys.inputs.empty() && entry.keys.inputs == keys.inputs) {
                return &entry;
            }
        }
        return nullptr;
    }

    void prune_locked(Clock::time_point now)
    {
        std::size_t answers = 0;
        for (auto it = entries_.begin(); it != entries_.end();) {
            // A running entry is never pruned: its owner always completes or
            // abandons it (the forwarder guards that with a scope guard).
            if (it->second.done && now - it->second.at > keepFor_) {
                it = entries_.erase(it);
                continue;
            }
            if (it->second.done) {
                ++answers;
            }
            ++it;
        }
        // Oldest answers first, when there are too many to keep.
        for (auto it = entries_.begin(); answers > maxAnswers_ && it != entries_.end();) {
            if (it->second.done) {
                it = entries_.erase(it);
                --answers;
            } else {
                ++it;
            }
        }
    }

    static std::vector<std::string> with_replay_mark(const std::vector<std::string>& lines)
    {
        std::vector<std::string> out;
        out.reserve(lines.size() + 1);
        bool marked = false;
        for (const std::string& line : lines) {
            if (line.rfind("replay=", 0) == 0) {
                out.push_back("replay=1");
                marked = true;
            } else {
                out.push_back(line);
            }
        }
        if (!marked) {
            out.push_back("replay=1");
        }
        return out;
    }

    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::map<std::uint64_t, Entry> entries_;
    std::uint64_t nextTicket_ = 1;
    std::chrono::seconds keepFor_;
    std::size_t maxAnswers_;
};

}  // namespace cs
