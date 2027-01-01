#pragma once
// ---------------------------------------------------------------------------
// "Sign in through Steam": when the host asks Steam whether an answer is real
// (30 Dec 2026, after the review of the sign-up line).
//
// Every answer a browser brings back is asked at Steam. A script can bring
// made-up ones, so two things come before the question:
//
//   looks_right   does the answer have the form Steam gives it? No network.
//   Pace          how many questions go to Steam, all together: 60 at once from
//                 a standing start and then 20 a second. An address that
//                 brought kMostNo made-up answers in ten minutes goes on in a
//                 slow line of its own, 2 a second, so it can't use up the turns
//                 of the others. Nobody is refused: whoever has no turn gets a
//                 page that comes back by itself, and the sign-in stays good.
//
// Used by host_web_service.cpp, tested by tools/steam_question_pace_tests.cpp.
// ---------------------------------------------------------------------------


#include <algorithm>
#include <cctype>
#include <chrono>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>

namespace cs {
namespace steam_question {

// A quick look at a Steam sign-in answer before Steam itself is asked, so
// rubbish costs nothing.
inline bool looks_right(const std::map<std::string, std::string>& query)
{
    const auto value = [&query](const char* key) -> std::string {
        const auto found = query.find(key);
        return found == query.end() ? std::string() : found->second;
    };
    std::size_t fields = 0;
    std::size_t letters = 0;
    for (const auto& entry : query) {
        if (entry.first.rfind("openid.", 0) == 0) {
            ++fields;
            letters += entry.first.size() + entry.second.size();
        }
    }
    if (fields > 20 || letters > 4096 || value("openid.ns") != "http://specs.openid.net/auth/2.0") {
        return false;
    }
    const std::string handle = value("openid.assoc_handle");
    if (handle.empty() || handle.size() > 255 ||
        !std::all_of(handle.begin(), handle.end(), [](unsigned char c) { return c > 32 && c < 127; })) {
        return false;
    }
    // The signature is base64.
    std::string sig = value("openid.sig");
    for (int i = 0; i < 2 && !sig.empty() && sig.back() == '='; ++i) {
        sig.pop_back();
    }
    if (sig.size() < 4 || sig.size() > 200 || !std::all_of(sig.begin(), sig.end(), [](unsigned char c) {
            return std::isalnum(c) || c == '+' || c == '/';
        })) {
        return false;
    }
    // 2026-12-30T12:00:00Z and some letters. The time itself is Steam's to judge:
    // a clock that is wrong here must never keep a player out.
    const std::string nonce = value("openid.response_nonce");
    const std::string shape = "0000-00-00T00:00:00Z";
    if (nonce.size() < shape.size() || nonce.size() > 255) {
        return false;
    }
    for (std::size_t i = 0; i < shape.size(); ++i) {
        const bool digit = std::isdigit(static_cast<unsigned char>(nonce[i])) != 0;
        if (shape[i] == '0' ? !digit : nonce[i] != shape[i]) {
            return false;
        }
    }
    return true;
}

class Pace {
    struct Line {
        const double eachSecond;
        const double fromStanding;
        const int mostAtOnce;
        double turns;
        long long at = 0;
        int open = 0;
    };

public:
    static constexpr int kMostNo = 20;
    static constexpr long long kNoWindowMs = 10 * 60 * 1000;

    static long long clock_ms()
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    // One question to Steam, from its start until this is gone.
    class Turn {
    public:
        Turn(Pace& pace, const std::string& peer, long long nowMs) : pace_(pace), line_(pace.take(peer, nowMs)) {}
        ~Turn()
        {
            if (line_ != nullptr) {
                std::lock_guard<std::mutex> lock(pace_.mutex_);
                --line_->open;
            }
        }
        Turn(const Turn&) = delete;
        Turn& operator=(const Turn&) = delete;
        bool in() const { return line_ != nullptr; }

    private:
        Pace& pace_;
        Line* const line_;
    };

    // Steam said "no" to an answer from this address.
    void said_no(const std::string& peer, long long nowMs)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (no_.size() > 20000) {
            no_.clear();
        }
        Count& count = no_[peer];
        if (count.number == 0 || nowMs - count.from >= kNoWindowMs) {
            count = Count{nowMs, 0};
        }
        ++count.number;
    }

private:
    struct Count {
        long long from = 0;
        int number = 0;
    };

    Line* take(const std::string& peer, long long nowMs)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = no_.find(peer);
        const bool slow = found != no_.end() && found->second.number >= kMostNo && nowMs - found->second.from < kNoWindowMs;
        Line& line = !slow ? quick_ : slow_;
        if (nowMs > line.at) {
            line.turns = (std::min)(line.fromStanding, line.turns + static_cast<double>(nowMs - line.at) / 1000.0 * line.eachSecond);
            line.at = nowMs;
        }
        if (line.open >= line.mostAtOnce || line.turns < 1.0) {
            return nullptr;
        }
        line.turns -= 1.0;
        ++line.open;
        return &line;
    }

    std::mutex mutex_;
    std::unordered_map<std::string, Count> no_;
    Line quick_{20, 60, 60, 60};
    Line slow_{2, 5, 5, 5};
};

}  // namespace steam_question
}  // namespace cs
