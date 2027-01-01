#pragma once
// ---------------------------------------------------------------------------
// Join in the launcher: the safe line to the Discord bot (29 Dec 2026).
//
// The line from the host TO the Discord bot is open, the one from the Discord
// bot to the host is encrypted. So the host never sends a player's form: the
// question waits here, in memory only, and the Discord bot fetches it about
// every 2 seconds and brings its answers with the next call:
//
//   POST /v1/bot/join-line
//   sent    {"answers":[{"id","steamId","status","body"}]}      (may be empty)
//           with "closed":true signing up is switched off over there: players
//           read "closed for now" and not "we can't check" (30 Dec 2026)
//   answer  {"ok":true,"waiting":[{"id","what","steamId","body"}]}
//
// what is apply, state or answer. An answer counts only for an id that was
// handed out, still waits and names the same Steam account.
// The Discord bot's password is checked before this is reached
// (host_runtime.cpp). Agreed with web-bot, 29 Dec 2026.
//
// 30 Dec 2026 (the owner: nobody is refused because many sign up). A question no
// longer belongs to the launcher request that asked it. It stays here until it
// is answered, one for each Steam account, however many there are. Only
// kMostHolding requests wait for their answer with the connection open; the
// others hear "waiting" at once and their launcher asks again by itself
// (join_waiting_room.hpp says when). Before that every question held one of
// the host's 512 connections and number 41 was told "we can't check".
// ---------------------------------------------------------------------------

#include "csgo_project/json.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace cs {
namespace join_bot_line {

// answered: the Discord bot's answer. waiting: the question is here and has
// its place, ask again. closed: signing up is switched off for now. None of
// them: the Discord bot is away.
struct Reply {
    bool answered = false;
    int status = 0;
    std::string body;
    bool waiting = false;
    bool closed = false;
    std::string what;      // the question it is about: a state request may find a form still on its way
    long long ageMs = 0;   // how long ago the answer came
};

class Line {
public:
    static constexpr int kWaitMs = 8000;      // a launcher's request waits this long with its connection open
    static constexpr int kBotAwayMs = 15000;  // no call for this long: the Discord bot is away
    static constexpr int kBotClosedMs = 45000;  // "closed" stands this long: switched off, it calls every 10 seconds
    static constexpr std::size_t kMostHolding = 40;    // requests that may wait like that at one moment
    static constexpr std::size_t kMostHandedOut = 40;  // questions in one call (the format page)
    static constexpr std::size_t kMostKept = 20000;    // only against a runaway; each one is a proven Steam account
    static constexpr std::size_t kMostAnswers = 50;
    // How long a question or an answer nobody comes back for is kept.
    static constexpr int kKeepFormMs = 30 * 60 * 1000;
    static constexpr int kKeepStateMs = 3 * 60 * 1000;
    static constexpr int kKeepAnswerMs = 5 * 60 * 1000;

    explicit Line(int awayMs = kBotAwayMs) : awayMs_(awayMs) {}

    static Line& instance()
    {
        static Line line;
        return line;
    }

    // id: a random one nobody can guess, used when this is a new question.
    // what: apply, state or answer. A form or an answer already here is not
    // put in twice; one the Discord bot hasn't seen yet gets the newer text
    // and keeps its place. "state" gets the answer to whatever waits.
    Reply ask(const std::string& id, const std::string& steamId, const std::string& what, const std::string& bodyJson,
              int waitMs = kWaitMs)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        forget_old();
        std::shared_ptr<Question> question;
        const auto slot = slots_.find(steamId);
        if (slot != slots_.end()) {
            question = slot->second;
            if (question->reply.answered) {
                if (what == "state" || (question->what == what && question->body == bodyJson)) {
                    return collect(question);
                }
                drop(question);  // the old answer to something else
                question.reset();
            } else if (what != "state" && question->what == "state") {
                drop(question);  // a form counts for more than "how far is it"
                question.reset();
            } else if (question->what == what && !question->handedOut) {
                question->body = bodyJson;
            }
        }
        if (closed()) {
            if (question) {
                question->touched = Clock::now();  // a form that is here already stays for when it opens again
            }
            Reply off;
            off.closed = true;
            return off;
        }
        if (away()) {
            return Reply{};
        }
        if (!question) {
            if (id.empty() || byId_.count(id) != 0 || byId_.size() >= kMostKept) {
                return Reply{};
            }
            question = std::make_shared<Question>();
            question->id = id;
            question->steamId = steamId;
            question->what = what;
            question->body = bodyJson;
            question->turn = ++turns_;
            byId_[id] = question;
            slots_[steamId] = question;
        }
        question->touched = Clock::now();
        // One request for each question, so one player's many can't take all 40.
        if (waitMs > 0 && holding_ < kMostHolding && !question->held) {
            ++holding_;
            question->held = true;
            changed_.wait_for(lock, std::chrono::milliseconds(waitMs), [this, &question]() {
                return question->reply.answered || question->dropped || closed_;
            });
            question->held = false;
            --holding_;
            if (question->reply.answered) {
                return collect(question);
            }
        }
        Reply later;
        if (closed()) {
            later.closed = true;
            return later;
        }
        later.waiting = true;
        later.what = question->what;
        return later;
    }

    // This form or answer is here already (a double press, or the launcher
    // asking for its result).
    bool has(const std::string& steamId, const std::string& what)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        forget_old();
        const auto slot = slots_.find(steamId);
        return slot != slots_.end() && slot->second->what == what;
    }

    std::size_t kept()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return byId_.size();
    }

    // One call from the Discord bot: takes its answers, hands out what waits.
    std::pair<int, std::string> call(const std::string& body)
    {
        std::string parseError;
        const json::Value v = json::parse(body, parseError);
        if (!parseError.empty() || !v.is_object() || !v["answers"].is_array() ||
            v["answers"].items().size() > kMostAnswers) {
            return {400, "{\"ok\":false,\"error\":\"field\",\"field\":\"answers\"}"};
        }
        std::lock_guard<std::mutex> lock(mutex_);
        seen_ = true;
        lastCall_ = Clock::now();
        closed_ = v["closed"].as_bool(false);
        for (const json::Value& one : v["answers"].items()) {
            take(one);
        }
        forget_old();
        // First those it hasn't seen, in the order they came. Then again the
        // ones it hasn't answered, longest ago first: one it lost can't hold
        // up the others, and with 40 or fewer every one goes on every call.
        std::vector<Question*> open;
        if (closed_) {
            // In their old order when it opens again, also those handed out already.
            for (const auto& entry : byId_) {
                entry.second->handedTurn = 0;
            }
            changed_.notify_all();
            return {200, "{\"ok\":true,\"waiting\":[]}"};
        }
        for (const auto& entry : byId_) {
            if (!entry.second->reply.answered) {
                open.push_back(entry.second.get());
            }
        }
        const std::size_t count = (std::min)(open.size(), kMostHandedOut);
        std::partial_sort(open.begin(), open.begin() + static_cast<std::ptrdiff_t>(count), open.end(),
                          [](const Question* a, const Question* b) {
                              return a->handedTurn != b->handedTurn ? a->handedTurn < b->handedTurn : a->turn < b->turn;
                          });
        json::Value waiting = json::Value::array();
        for (std::size_t i = 0; i < count; ++i) {
            Question& question = *open[i];
            std::string ignored;
            json::Value out = json::Value::object();
            out.set("id", question.id);
            out.set("what", question.what);
            out.set("steamId", question.steamId);
            out.set("body", json::parse(question.body, ignored));
            waiting.push_back(std::move(out));
            question.handedOut = true;
            question.handedTurn = ++turns_;
        }
        json::Value answer = json::Value::object();
        answer.set("ok", true);
        answer.set("waiting", std::move(waiting));
        return {200, answer.serialize()};
    }

private:
    using Clock = std::chrono::steady_clock;
    struct Question {
        std::string id;
        std::string steamId;
        std::string what;
        std::string body;
        bool handedOut = false;
        bool dropped = false;
        bool held = false;                  // a request waits for it with its connection open
        unsigned long long turn = 0;        // when it came
        unsigned long long handedTurn = 0;  // when it was last handed out, 0 = never
        Clock::time_point touched{};        // last asked for
        Clock::time_point answeredAt{};
        Reply reply;
    };

    // Everything below requires mutex_.
    bool away() const
    {
        return !seen_ || Clock::now() - lastCall_ > std::chrono::milliseconds(awayMs_);
    }

    bool closed() const
    {
        return closed_ && Clock::now() - lastCall_ <= std::chrono::milliseconds(kBotClosedMs);
    }

    void drop(const std::shared_ptr<Question>& question)
    {
        question->dropped = true;
        byId_.erase(question->id);
        const auto slot = slots_.find(question->steamId);
        if (slot != slots_.end() && slot->second == question) {
            slots_.erase(slot);
        }
        changed_.notify_all();
    }

    Reply collect(const std::shared_ptr<Question> question)
    {
        Reply reply = question->reply;
        reply.what = question->what;
        reply.ageMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - question->answeredAt).count();
        drop(question);
        return reply;
    }

    // Looks through everything at most once a second.
    void forget_old()
    {
        const auto now = Clock::now();
        if (now - tidied_ < std::chrono::seconds(1)) {
            return;
        }
        tidied_ = now;
        std::vector<std::shared_ptr<Question>> old;
        for (const auto& entry : byId_) {
            const Question& question = *entry.second;
            const bool over = question.reply.answered
                                  ? now - question.answeredAt > std::chrono::milliseconds(kKeepAnswerMs)
                                  : now - question.touched > std::chrono::milliseconds(
                                                                 question.what == "state" ? kKeepStateMs : kKeepFormMs);
            if (over) {
                old.push_back(entry.second);
            }
        }
        for (const auto& question : old) {
            drop(question);
        }
    }

    // Anything that doesn't fit is passed over.
    void take(const json::Value& one)
    {
        if (!one.is_object() || !one["body"].is_object()) {
            return;
        }
        const long long status = one["status"].as_integer(0);
        const auto found = byId_.find(one["id"].as_string());
        if (status < 200 || status > 599 || found == byId_.end()) {
            return;
        }
        Question& question = *found->second;
        if (!question.handedOut || question.reply.answered || one["steamId"].as_string() != question.steamId) {
            return;
        }
        question.reply.answered = true;
        question.reply.status = static_cast<int>(status);
        question.reply.body = one["body"].serialize();
        question.answeredAt = Clock::now();
        changed_.notify_all();
    }

    std::mutex mutex_;
    std::condition_variable changed_;
    std::map<std::string, std::shared_ptr<Question>> byId_;
    std::map<std::string, std::shared_ptr<Question>> slots_;  // Steam account: its one question
    std::size_t holding_ = 0;
    unsigned long long turns_ = 0;
    const int awayMs_;
    bool seen_ = false;
    bool closed_ = false;
    Clock::time_point lastCall_{};
    Clock::time_point tidied_{};
};

// POST /v1/bot/join-line. on: the host's join_in_launcher.
inline std::pair<int, std::string> handle(const std::string& method, const std::string& body, bool on)
{
    if (method != "POST") {
        return {405, "{\"ok\":false,\"error\":\"POST only\"}"};
    }
    if (!on) {
        return {503, "{\"ok\":false,\"error\":\"switched_off\"}"};
    }
    return Line::instance().call(body);
}

}  // namespace join_bot_line
}  // namespace cs
