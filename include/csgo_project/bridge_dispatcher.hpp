#pragma once

// ---------------------------------------------------------------------------
// BridgeDispatcher -- the typed command/event channel between React and C++.
//
// Stage 3 answered five hardcoded messages inside a chain of string
// comparisons. That is the shape the GDI client's activate_button() already
// grew into (~1,600 lines of if/else), and repeating it behind the bridge would
// have reproduced the same problem in a new place. This is a registry instead.
//
// Three properties the design exists to guarantee:
//
//   1. EXACTLY ONE RESPONSE PER REQUEST. A handler answers through a Responder,
//      not by returning, so it may answer later from another thread. If a
//      handler drops its Responder without answering, the Responder itself
//      sends a failure -- a forgotten path surfaces as a visible error rather
//      than a promise that never settles and a UI stuck on a spinner.
//
//   2. NOTHING BLOCKS THE UI THREAD BY ACCIDENT. Every command declares which
//      thread it runs on. Anything that touches the database, the network or
//      the filesystem declares Thread::Background and is run on the pool.
//
//   3. NO INVENTED DATA. An unregistered command fails by name. There is no
//      default handler, no fallback value, and no silent success.
//
// Deliberately free of Win32 and WebView2 so it can be unit-tested on any
// platform -- see tools/bridge_tests.cpp. The front end supplies a Transport;
// WebViewHost's implementation marshals to the UI thread, because
// PostWebMessageAsJson must be called there and handlers answer from wherever
// they happen to be running.
// ---------------------------------------------------------------------------

#include "csgo_project/json.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <unordered_map>
#include <vector>

namespace cs {

/**
 * What one command costs, accumulated.
 *
 * Stage 9 of the migration is "measure", and the bridge is the one place where
 * a slow launcher and a slow page are told apart. `queue` is the half that
 * makes the numbers actionable: a command whose total is high but whose queue
 * time is near zero is genuinely slow, while one that spent its time queued was
 * waiting for a worker and points at the pool size or at a different command
 * hogging it.
 *
 * Microseconds, because several commands are expected to be well under a
 * millisecond and a table of zeroes measures nothing.
 */
struct CommandMetric {
    long long calls = 0;
    long long failures = 0;
    long long totalMicros = 0;
    long long maxMicros = 0;
    long long queueMicros = 0;
    long long maxQueueMicros = 0;
};

/**
 * Per-command timings, shared by the dispatcher and every outstanding
 * Responder.
 *
 * A shared_ptr rather than a member the Responder points at: a handler may hold
 * its Responder past the dispatcher's own destruction (a worker still running
 * during shutdown), and recording into a destroyed object would be a crash on
 * the way out of a launcher that was otherwise fine.
 */
class BridgeMetrics {
public:
    void record(const std::string& command, bool ok, long long micros, long long queueMicros);
    std::vector<std::pair<std::string, CommandMetric>> snapshot() const;

private:
    mutable std::mutex mutex_;
    std::unordered_map<std::string, CommandMetric> byCommand_;
};

class BridgeDispatcher {
public:
    // Delivers one JSON message to the page. May be called from ANY thread;
    // getting it to the thread the channel requires is the front end's job.
    using Transport = std::function<void(const std::string& json)>;
    using Logger = std::function<void(const std::string& line)>;

    // Which thread a handler runs on.
    enum class Thread {
        // Runs inline on whichever thread called dispatch() -- the UI thread in
        // the launcher. Only for work that cannot block: reading a value that
        // is already in memory, or poking a window.
        Caller,
        // Runs on the dispatcher's worker pool. Required for anything that can
        // block: database, network, disk, or a lock another thread may hold.
        Background,
    };

    // Answers a request. Copyable and thread-safe; the answer is sent by
    // whichever copy calls ok()/fail() first, and any later call is ignored.
    class Responder {
    public:
        void ok(json::Value result = json::Value()) const;
        void fail(const std::string& message) const;

        // True once answered. Handlers that fan out to several paths can use
        // this to avoid preparing a result nobody will read.
        bool answered() const;

    private:
        friend class BridgeDispatcher;

        struct State {
            State(long long requestId, Transport transport, Logger logger, std::string command,
                  std::shared_ptr<BridgeMetrics> metrics);
            ~State();

            std::atomic<bool> answered{false};
            long long id = 0;
            Transport transport;
            Logger logger;
            std::string command;

            // Measurement. `createdAt` is stamped when the request arrives, not
            // when a worker picks it up, because what the page experiences is
            // the whole round trip.
            std::shared_ptr<BridgeMetrics> metrics;
            std::chrono::steady_clock::time_point createdAt =
                std::chrono::steady_clock::now();
            std::atomic<long long> queueMicros{0};

            void send(bool success, json::Value result, const std::string& error);
        };

        explicit Responder(std::shared_ptr<State> state) : state_(std::move(state)) {}

        std::shared_ptr<State> state_;
    };

    using Handler = std::function<void(const json::Value& params, Responder responder)>;

    // workerCount is the pool size for Thread::Background commands. Enough
    // that a burst of slow network commands (trade/list against a distant
    // backend is the worst offender) cannot park EVERY worker at once and
    // starve cheap state reads like mm/state into the page's 15s timeout --
    // three did exactly that during case-opening sessions -- while still not
    // spawning threads per click.
    explicit BridgeDispatcher(Transport transport, std::size_t workerCount = 6);
    ~BridgeDispatcher();

    BridgeDispatcher(const BridgeDispatcher&) = delete;
    BridgeDispatcher& operator=(const BridgeDispatcher&) = delete;

    void set_logger(Logger logger);

    // Registering the same name twice replaces the handler and logs it: a
    // duplicate registration is a mistake, not a feature.
    void register_command(std::string name, Thread thread, Handler handler);

    bool has_command(const std::string& name) const;
    std::vector<std::string> command_names() const;

    // Entry point for one raw message from the page.
    void dispatch(const std::string& messageJson);

    // Native -> page push. Payloads are nudges plus a delta, never a full state
    // dump; see docs/MIGRATION.md section 4.
    //
    // Events emitted before the page reports itself ready are HELD, then
    // flushed in order. Without that, anything happening during startup is
    // delivered to a page that has not finished subscribing and is silently
    // lost -- and startup is exactly when the interesting things happen. The
    // page is loading while the launcher signs in, creates a session and
    // receives coordinator.hello; whether it catches them was a race.
    void emit(const std::string& event, json::Value payload = json::Value());

    // Called synchronously, with the event name, at the START of every emit()
    // -- before page-readiness gating, so it fires even for events held in the
    // startup backlog. This is how command handlers' result caches hear that
    // the state behind a cached reply has changed and drop it BEFORE the page
    // reacts to the event with a re-read. Observers run on the emitting thread
    // and must be cheap and lock-local: never call emit(), dispatch(), or
    // anything that can block on a handler.
    using EmitObserver = std::function<void(const std::string& event)>;
    void add_emit_observer(EmitObserver observer);

    // Called when the page has registered its handlers. Flushes the backlog.
    // Idempotent: a reload calls it again, and re-flushing an empty queue is
    // harmless.
    void mark_page_ready();
    bool page_ready() const;

    // Held events, for tests and diagnostics.
    std::size_t pending_event_count() const;

    // Per-command timings, for the Diagnostics page.
    std::vector<std::pair<std::string, CommandMetric>> metrics() const;

    // Stops the pool and refuses further work. Called by the destructor; also
    // callable early so a front end can shut the channel down before its window
    // dies, since Transport usually captures that window.
    void shutdown();

private:
    struct Command {
        Thread thread = Thread::Caller;
        Handler handler;
    };

    void run_handler(const Command& command, const json::Value& params, Responder responder);
    void enqueue(std::function<void()> work);
    void worker_loop();
    void log(const std::string& line) const;

    Transport transport_;
    Logger logger_;
    std::shared_ptr<BridgeMetrics> metrics_ = std::make_shared<BridgeMetrics>();

    mutable std::mutex commandsMutex_;
    std::unordered_map<std::string, Command> commands_;

    // The backlog. Bounded: a page that never becomes ready must not let the
    // launcher grow a queue forever. Oldest are dropped first, with a log,
    // because the newest state is the state that matters.
    static constexpr std::size_t kMaxPendingEvents = 64;
    mutable std::mutex pendingMutex_;
    std::vector<std::string> pendingEvents_;
    bool pageReady_ = false;

    std::mutex queueMutex_;
    std::condition_variable queueCondition_;
    std::deque<std::function<void()>> queue_;
    std::vector<std::thread> workers_;
    bool stopping_ = false;

    mutable std::mutex emitObserversMutex_;
    std::vector<EmitObserver> emitObservers_;
};

}  // namespace cs
