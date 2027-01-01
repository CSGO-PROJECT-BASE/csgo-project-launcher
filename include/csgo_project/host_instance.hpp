#pragma once

// ---------------------------------------------------------------------------
// One community host on a machine, whichever Windows login it runs in
// (20 Dec 2026).
//
// The old check only worked inside one login. A second host opened in another
// one got no players, as the port was taken, but still connected to the
// database and ran its timers on it: auctions, the Weekly Cup, team rewards,
// clear-outs. Cup prize cases could then be handed out twice.
//
// A named lock that Windows itself keeps, for the whole machine. It is OWNED,
// not just there: Windows hands it on the moment its owner ends, also after a
// crash, so it can never stay stuck. Only hosts use it. The player and admin
// launchers keep their own check, one for each login.
// ---------------------------------------------------------------------------

#include <atomic>
#include <chrono>
#include <functional>
#include <string>
#include <thread>

namespace cs {

class HostInstance {
public:
    enum class Result {
        Acquired,       // this process is the host
        Raised,         // a host runs in this login and its window was brought up
        RunsInThisLogin,
        RunsElsewhere,  // in another Windows login
        Unavailable     // Windows would not make the lock at all; see why()
    };

    HostInstance();
    // For the tests, which must never touch the real names.
    HostInstance(std::wstring machineName, std::wstring loginName);
    ~HostInstance();
    HostInstance(const HostInstance&) = delete;
    HostInstance& operator=(const HostInstance&) = delete;

    // Call before anything else of the host starts, on a thread that lives as
    // long as the host does. A host that is still closing is waited for, up to
    // `wait`. `raiseWindow` brings up the window of a host in this login and
    // says whether there was one; leave it empty when there is nobody to show.
    // `onWaiting` is called once, when the wait lasts long enough to mention.
    Result acquire(std::chrono::milliseconds wait, const std::function<bool()>& raiseWindow = {},
                   const std::function<void()>& onWaiting = {});

    const std::string& why() const { return why_; }

private:
    void release();

    std::wstring machineName_;
    std::wstring loginName_;
    void* machine_ = nullptr;
    bool owned_ = false;
    void* login_ = nullptr;
    std::string why_;
};

// Brings up the window of another copy of this very program. True only when the
// window is still there and still answers a moment later: a host that is closing
// has its window for a short while too, and must not be taken for a running one.
// A window that hangs is passed over, never waited on.
bool raise_window_that_stays(const wchar_t* className);

// Says on screen that this host is waiting for another one. Shows nothing until
// show(), never holds up the caller, and goes away with this object.
class HostWaitNotice {
public:
    HostWaitNotice() = default;
    ~HostWaitNotice();
    HostWaitNotice(const HostWaitNotice&) = delete;
    HostWaitNotice& operator=(const HostWaitNotice&) = delete;
    void show();

private:
    std::thread thread_;
    std::atomic<unsigned long> threadId_{0};
    std::atomic<bool> closed_{false};
};
std::string host_waiting_message();

// Where the other host runs, for the message: "the Windows login Administrator",
// or "another Windows login" when that can not be told.
std::string other_host_login();

// The whole sentence for a host that was refused.
std::string host_refused_message(HostInstance::Result result);

}  // namespace cs
