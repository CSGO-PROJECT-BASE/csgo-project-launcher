#pragma once

// ---------------------------------------------------------------------------
// The launcher's half of "Sign in through Steam" (22 Dec 2026): showing the
// host that this Steam account is ours. See account_claim_rules.hpp.
//
//   1. The launcher makes a secret (the verifier), listens on 127.0.0.1 on a
//      port Windows picks, and opens the browser at
//        <host>/v1/signin?challenge=<sha256 of the verifier>&port=<port>
//   2. The host shows a warning first, for somebody who was only sent the link,
//      then the browser goes on to Steam. Steam's own page signs the player
//      in; the launcher never sees a password.
//   3. The host sends the browser back to 127.0.0.1:<port> with a code that
//      works once, and only together with the verifier.
//   4. The next "load" carries both, and the host gives this launcher the
//      account's sign-in.
//
// WHY 127.0.0.1 and not "the launcher asks the host whether it is done": then
// anybody could send a player a link, wait until they had signed in on Steam's
// real page, and be given their account. This way the code only ever comes out
// on the PC whose browser was signed in.
// ---------------------------------------------------------------------------

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace cs {

// The https:// address, with nothing after the host name, that players' browsers
// can sign in at. Empty when the service address is not one.
std::string steam_proof_origin(const std::string& serviceUrl);

class SteamProofJob {
public:
    static SteamProofJob& instance();
    ~SteamProofJob();

    // Starts listening and gives back the address to open. A second start
    // replaces the first. `origin` is the host's https address.
    bool start(unsigned long long steamId, const std::string& origin, std::string& urlOut, std::string& errorOut);
    void cancel();

    struct Status {
        std::string state = "idle";  // idle | waiting | ready | failed
        std::string error;
    };
    Status status();

    // What the next load for this account carries. False when there is none.
    bool proof_for(unsigned long long steamId, std::string& codeOut, std::string& verifierOut);
    // The host has answered it: it worked, or it never will.
    void forget();

    // The first line of a browser's request to this launcher, read. Public so
    // it can be tested. False for anything that is not our own answer.
    static bool read_answer(const std::string& requestLine, const std::string& challenge, std::string& codeOut,
                            std::string& errorOut);

private:
    SteamProofJob() = default;
    void stop();
    void listen_loop(std::uintptr_t listener, const std::string& challenge);

    std::mutex startMutex_;  // one start or stop at a time
    std::mutex mutex_;       // everything below
    Status status_;
    unsigned long long steamId_ = 0;
    std::string verifier_;
    std::string code_;
    std::thread thread_;
    std::atomic<bool> stopping_{false};
};

}  // namespace cs
