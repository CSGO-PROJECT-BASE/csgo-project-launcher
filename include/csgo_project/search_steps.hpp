#pragma once

// Pressing Find match (28 Dec 2026).
//
// A search used to download the whole update list from Cloudflare before it
// said a word to our host. In Russia that list stops after about 16 KB, which
// held the search for 24 seconds, and the page gives up sooner. The player
// read "timed out" and was put in the queue afterwards all the same.
//
// Now the update list has a few seconds, then the search goes on and the list
// finishes behind it. And when the host does not answer a search, it is asked
// what is true before anybody is told that it failed.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace cs::search_steps {

// How long a search waits for the update list. An ordinary line needs one or two seconds.
inline constexpr int kUpdatePatienceMs = 4000;
// How long one answer about updates counts.
inline constexpr std::chrono::seconds kUpdateAnswerCounts{120};

enum class UpdateAnswer { Unknown, Current, OutOfDate };

// Whether an update came out while the launcher was open. An Unknown answer
// keeps the last one, so a poor line never locks anybody out. When the answer
// comes too late and says "out of date", stop_outdated below ends the search
// that was let through. (The host has no lowest version set, by plan.)
class UpdateLook {
public:
    // `ask` may outlive the caller, so it must own everything it uses.
    bool out_of_date(std::function<UpdateAnswer()> ask, int patienceMs = kUpdatePatienceMs)
    {
        const std::shared_ptr<State> state = state_;
        std::unique_lock<std::mutex> lock(state->mutex);
        const auto now = std::chrono::steady_clock::now();
        if (!state->running) {
            if (state->asked && now - state->askedAt < kUpdateAnswerCounts) {
                return state->outOfDate;
            }
            state->asked = true;
            state->askedAt = now;
            state->running = true;
            try {
                std::thread([state, ask = std::move(ask)]() {
                    UpdateAnswer answer = UpdateAnswer::Unknown;
                    try {
                        answer = ask();
                    } catch (...) {
                    }
                    std::lock_guard<std::mutex> done(state->mutex);
                    if (answer != UpdateAnswer::Unknown) {
                        state->outOfDate = answer == UpdateAnswer::OutOfDate;
                    }
                    state->running = false;
                    state->finished.notify_all();
                }).detach();
            } catch (...) {
                state->running = false;  // no thread to be had
                return state->outOfDate;
            }
        }
        if (!state->finished.wait_for(lock, std::chrono::milliseconds(patienceMs), [&] { return !state->running; })) {
            state->letThrough = true;
        }
        return state->outOfDate;
    }

    // A search went on without the answer, and the answer was "out of date".
    bool came_late_and_out_of_date() const
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        return state_->letThrough && state_->outOfDate;
    }
    // The host does not know the request to stop: not asked again.
    bool stop_refused() const { return stopRefused_; }
    void note_stop_refused() { stopRefused_ = true; }
    // A search was stopped for it; the page says why.
    bool stopped() const { return stopped_; }
    void note_stopped() { stopped_ = true; }

private:
    struct State {
        std::mutex mutex;
        std::condition_variable finished;
        bool asked = false;
        bool running = false;
        bool outOfDate = false;
        bool letThrough = false;
        std::chrono::steady_clock::time_point askedAt{};
    };
    std::shared_ptr<State> state_ = std::make_shared<State>();
    std::atomic<bool> stopRefused_{false};
    std::atomic<bool> stopped_{false};
};

// The one the launcher uses: asked by a search, looked at by the watcher.
inline UpdateLook& update_look()
{
    static UpdateLook look;
    return look;
}

// Takes the player out of the queue and nothing else. Unlike "cancel" it never
// touches a ready check or a match, where leaving can cost a ban.
inline constexpr const char* kStopSearch = "stop_search";

inline bool in_queue_or_starting(const std::string& phase)
{
    return phase == "searching" || phase == "ready_check" || phase == "veto" || phase == "changing_map";
}

// Said when the host answered neither the search nor the question after it.
// The page puts it in the player's language (ui/src/connectionWords.ts).
inline constexpr const char* kSearchUnsure =
    "Our server did not answer, so we can't tell whether your search started. Wait a few seconds: if it did, this "
    "page shows it by itself. If it does not, press Find match again.";

// Sends an intent. Only a search that got NO answer is looked into further: a
// refusal from the host is an answer and comes back as it is.
//
// It is sent once more when the host says the player is not in the queue, but
// never against the player: not when they pressed anything since (Cancel and
// Decline above all), not when they were already seen in the queue or in a
// ready check, and not for another account. An old match that is still on the
// page ("complete", "failed") is no sign that the search arrived.
// A party button stops the second try as well, but it is no answer to the
// search, so the player is told instead of Find match just coming back.
// Session is MatchmakingSession, or a stand-in in the tests.
template <typename Session>
bool send(Session& session, const std::string& action, const std::string& extra, std::string& error)
{
    const auto pressed = session.moves();
    bool noAnswer = false;
    if (session.post(action, extra, error, &noAnswer)) {
        return true;
    }
    if (action != "search" || !noAnswer) {
        return false;
    }
    std::string stateError;
    if (session.refresh(stateError)) {
        const auto now = session.moves();
        if (in_queue_or_starting(session.matchmaking().phase)) {
            return true;  // it did arrive
        }
        if (now.party != pressed.party && now.acted == pressed.acted && now.seen == pressed.seen &&
            now.identity == pressed.identity) {
            error = kSearchUnsure;
            return false;
        }
        if (!(now == pressed)) {
            return true;  // the player has moved on: the page shows what is true
        }
        noAnswer = false;
        const bool sent = session.post(action, extra, error, &noAnswer);
        if (!sent && !noAnswer) {
            return false;
        }
        const auto after = session.moves();
        if (after.acted != pressed.acted || after.party != pressed.party) {
            // Cancelled, or the party changed, in the very moment it went out again: taken back.
            session.post(kStopSearch, std::string(), stateError);
            if (after.acted == pressed.acted && !in_queue_or_starting(session.matchmaking().phase)) {
                error = kSearchUnsure;
                return false;
            }
            return true;
        }
        if (sent) {
            return true;
        }
    }
    error = kSearchUnsure;
    return false;
}

// The update list came too late for the search that asked, and says this
// launcher is out of date: the search is stopped. Asked by the watcher after
// each look at the queue. True when it was stopped just now.
// Only somebody who is still only searching, and who pressed it themselves. A
// match found in the same moment is safe: kStopSearch leaves it alone, and a
// host that does not know the word does nothing.
template <typename Session>
bool stop_outdated(Session& session, UpdateLook& look)
{
    if (!look.came_late_and_out_of_date() || look.stop_refused() || session.matchmaking().phase != "searching") {
        return false;
    }
    const auto party = session.party();
    if (party.in_party() && party.leaderId != session.identity()) {
        return false;
    }
    std::string error;
    bool noAnswer = false;
    if (!session.post(kStopSearch, std::string(), error, &noAnswer)) {
        if (!noAnswer) {
            look.note_stop_refused();
        }
        return false;
    }
    if (in_queue_or_starting(session.matchmaking().phase)) {
        return false;  // a match was found first
    }
    look.note_stopped();
    return true;
}

}  // namespace cs::search_steps
