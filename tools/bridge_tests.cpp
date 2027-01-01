// Unit tests for cs::BridgeDispatcher.
//
// The dispatcher is deliberately free of Win32 and WebView2 so these can run
// anywhere. That matters: the WebView2 half of the front end cannot be compiled
// or exercised without Windows and the SDK, so everything that CAN be tested
// off-Windows should be.

#include "csgo_project/bridge_dispatcher.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const std::string& label)
{
    ++g_checks;
    if (!condition) {
        std::cout << "FAIL: " << label << "\n";
        ++g_failures;
    }
}

void check_equal(const std::string& actual, const std::string& expected, const std::string& label)
{
    ++g_checks;
    if (actual != expected) {
        std::cout << "FAIL: " << label << "\n  expected: " << expected << "\n  actual:   " << actual << "\n";
        ++g_failures;
    }
}

// Captures everything the dispatcher sends, and lets a test wait for it.
class Capture {
public:
    cs::BridgeDispatcher::Transport transport()
    {
        return [this](const std::string& json) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                messages_.push_back(json);
            }
            condition_.notify_all();
        };
    }

    cs::BridgeDispatcher::Logger logger()
    {
        return [this](const std::string& line) {
            std::lock_guard<std::mutex> lock(mutex_);
            logLines_.push_back(line);
        };
    }

    bool wait_for(std::size_t count, std::chrono::milliseconds timeout = std::chrono::milliseconds(3000))
    {
        std::unique_lock<std::mutex> lock(mutex_);
        return condition_.wait_for(lock, timeout, [&]() { return messages_.size() >= count; });
    }

    std::vector<std::string> messages() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return messages_;
    }

    std::string only() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return messages_.size() == 1 ? messages_.front() : std::string("<expected exactly 1, got ")
            + std::to_string(messages_.size()) + ">";
    }

    std::size_t count() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return messages_.size();
    }

    bool log_contains(const std::string& needle) const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const std::string& line : logLines_) {
            if (line.find(needle) != std::string::npos) {
                return true;
            }
        }
        return false;
    }

private:
    mutable std::mutex mutex_;
    std::condition_variable condition_;
    std::vector<std::string> messages_;
    std::vector<std::string> logLines_;
};

void test_success_and_shape()
{
    Capture capture;
    cs::BridgeDispatcher dispatcher(capture.transport());
    dispatcher.set_logger(capture.logger());

    dispatcher.register_command("math/double", cs::BridgeDispatcher::Thread::Caller,
        [](const cs::json::Value& params, cs::BridgeDispatcher::Responder responder) {
            responder.ok(cs::json::Value(params["value"].as_integer() * 2));
        });

    dispatcher.dispatch(R"({"id":1,"command":"math/double","params":{"value":21}})");
    check_equal(capture.only(), R"({"id":1,"ok":true,"result":42})", "success response shape");
}

void test_params_are_optional_and_typed()
{
    Capture capture;
    cs::BridgeDispatcher dispatcher(capture.transport());

    dispatcher.register_command("echo", cs::BridgeDispatcher::Thread::Caller,
        [](const cs::json::Value& params, cs::BridgeDispatcher::Responder responder) {
            cs::json::Value result = cs::json::Value::object();
            result.set("sawParams", !params.is_null());
            result.set("name", params["name"].as_string_or("<none>"));
            responder.ok(std::move(result));
        });

    dispatcher.dispatch(R"({"id":5,"command":"echo"})");
    check_equal(capture.only(), R"({"id":5,"ok":true,"result":{"sawParams":false,"name":"<none>"}})",
        "absent params reach the handler as null");
}

void test_unknown_command_is_named()
{
    Capture capture;
    cs::BridgeDispatcher dispatcher(capture.transport());

    dispatcher.dispatch(R"({"id":9,"command":"inventory/sell-everything"})");
    const std::string message = capture.only();
    check(message.find("\"ok\":false") != std::string::npos, "unknown command fails");
    check(message.find("inventory/sell-everything") != std::string::npos,
        "unknown command names the command");
    check(message.find("\"id\":9") != std::string::npos, "unknown command keeps the id");
}

void test_malformed_messages_are_dropped_not_answered()
{
    Capture capture;
    cs::BridgeDispatcher dispatcher(capture.transport());
    dispatcher.set_logger(capture.logger());

    dispatcher.dispatch("not json at all");
    dispatcher.dispatch("[1,2,3]");
    dispatcher.dispatch(R"({"command":"no-id"})");
    dispatcher.dispatch(R"({"id":"7","command":"string-id"})");
    check(capture.count() == 0, "messages with no usable id produce no response");
    check(capture.log_contains("unparseable"), "unparseable message is logged");
    check(capture.log_contains("not an object"), "non-object message is logged");
    check(capture.log_contains("no numeric id"), "id-less message is logged");

    // ...but a valid id with a missing command name IS answerable, so it is.
    dispatcher.dispatch(R"({"id":11})");
    check(capture.count() == 1, "id without command gets an answer");
    check(capture.only().find("\"ok\":false") != std::string::npos, "id without command fails");
}

void test_exactly_one_response()
{
    Capture capture;
    cs::BridgeDispatcher dispatcher(capture.transport());

    dispatcher.register_command("chatty", cs::BridgeDispatcher::Thread::Caller,
        [](const cs::json::Value&, cs::BridgeDispatcher::Responder responder) {
            responder.ok(cs::json::Value(1));
            responder.ok(cs::json::Value(2));      // ignored
            responder.fail("too late");            // ignored
        });

    dispatcher.dispatch(R"({"id":2,"command":"chatty"})");
    check(capture.count() == 1, "a handler cannot answer twice");
    check_equal(capture.only(), R"({"id":2,"ok":true,"result":1})", "the first answer wins");
}

void test_forgotten_responder_still_answers()
{
    Capture capture;
    cs::BridgeDispatcher dispatcher(capture.transport());
    dispatcher.set_logger(capture.logger());

    dispatcher.register_command("forgetful", cs::BridgeDispatcher::Thread::Caller,
        [](const cs::json::Value&, cs::BridgeDispatcher::Responder) {
            // Drops the responder without answering -- the bug this guards.
        });

    dispatcher.dispatch(R"({"id":4,"command":"forgetful"})");
    check(capture.count() == 1, "a dropped responder still answers");
    const std::string message = capture.only();
    check(message.find("\"ok\":false") != std::string::npos, "dropped responder answers with failure");
    check(message.find("forgetful") != std::string::npos, "failure names the command");
    check(capture.log_contains("native bug"), "dropped responder is logged as a bug");
}

void test_throwing_handler()
{
    Capture capture;
    cs::BridgeDispatcher dispatcher(capture.transport());

    dispatcher.register_command("boom", cs::BridgeDispatcher::Thread::Caller,
        [](const cs::json::Value&, cs::BridgeDispatcher::Responder) {
            throw std::runtime_error("database is on fire");
        });
    dispatcher.register_command("boom-odd", cs::BridgeDispatcher::Thread::Caller,
        [](const cs::json::Value&, cs::BridgeDispatcher::Responder) {
            throw 17;
        });

    dispatcher.dispatch(R"({"id":6,"command":"boom"})");
    check(capture.only().find("database is on fire") != std::string::npos,
        "a thrown exception becomes a failure carrying its message");

    Capture second;
    cs::BridgeDispatcher other(second.transport());
    other.register_command("boom-odd", cs::BridgeDispatcher::Thread::Caller,
        [](const cs::json::Value&, cs::BridgeDispatcher::Responder) { throw 17; });
    other.dispatch(R"({"id":7,"command":"boom-odd"})");
    check(second.only().find("\"ok\":false") != std::string::npos,
        "a non-std throw still produces a failure");
}

void test_background_thread()
{
    Capture capture;
    cs::BridgeDispatcher dispatcher(capture.transport());

    const std::thread::id callerThread = std::this_thread::get_id();
    std::atomic<bool> ranOnAnotherThread{false};

    dispatcher.register_command("slow", cs::BridgeDispatcher::Thread::Background,
        [&](const cs::json::Value&, cs::BridgeDispatcher::Responder responder) {
            ranOnAnotherThread.store(std::this_thread::get_id() != callerThread);
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            responder.ok(cs::json::Value("done"));
        });

    dispatcher.dispatch(R"({"id":8,"command":"slow"})");
    // dispatch() must have returned immediately -- that is the whole point.
    check(capture.count() == 0, "a background command does not answer inline");
    check(capture.wait_for(1), "background command eventually answers");
    check(ranOnAnotherThread.load(), "background command ran off the calling thread");
    check_equal(capture.only(), R"({"id":8,"ok":true,"result":"done"})", "background response shape");
}

void test_background_commands_run_concurrently()
{
    Capture capture;
    cs::BridgeDispatcher dispatcher(capture.transport(), 3);

    std::mutex mutex;
    std::condition_variable condition;
    int arrived = 0;

    // Each handler waits until all three have arrived. With a pool of 3 this
    // completes; with a serialised queue it would deadlock and time out --
    // which is exactly the property being asserted.
    dispatcher.register_command("gate", cs::BridgeDispatcher::Thread::Background,
        [&](const cs::json::Value&, cs::BridgeDispatcher::Responder responder) {
            std::unique_lock<std::mutex> lock(mutex);
            ++arrived;
            condition.notify_all();
            const bool allArrived = condition.wait_for(lock, std::chrono::milliseconds(2000),
                [&]() { return arrived >= 3; });
            lock.unlock();
            responder.ok(cs::json::Value(allArrived));
        });

    dispatcher.dispatch(R"({"id":21,"command":"gate"})");
    dispatcher.dispatch(R"({"id":22,"command":"gate"})");
    dispatcher.dispatch(R"({"id":23,"command":"gate"})");

    check(capture.wait_for(3), "three concurrent background commands all answer");
    for (const std::string& message : capture.messages()) {
        check(message.find("\"result\":true") != std::string::npos,
            "each concurrent command saw the others running");
    }
}

void test_answer_from_a_later_thread()
{
    Capture capture;
    cs::BridgeDispatcher dispatcher(capture.transport());

    std::thread late;
    dispatcher.register_command("deferred", cs::BridgeDispatcher::Thread::Caller,
        [&](const cs::json::Value&, cs::BridgeDispatcher::Responder responder) {
            // The handler returns immediately and answers later from a thread
            // it owns -- the pattern the real inventory commands will use.
            late = std::thread([responder]() {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                responder.ok(cs::json::Value("late but present"));
            });
        });

    dispatcher.dispatch(R"({"id":31,"command":"deferred"})");
    check(capture.wait_for(1), "a responder held past the handler still answers");
    check(capture.only().find("late but present") != std::string::npos, "deferred answer arrives");
    if (late.joinable()) {
        late.join();
    }
}

void test_events()
{
    Capture capture;
    cs::BridgeDispatcher dispatcher(capture.transport());
    // Events are held until the page reports ready; this test is about their
    // shape, so get past that first.
    dispatcher.mark_page_ready();

    dispatcher.emit("inv.update");
    cs::json::Value payload = cs::json::Value::object();
    payload.set("steamId", "76561198000000000");
    dispatcher.emit("player.banned", std::move(payload));

    const std::vector<std::string> messages = capture.messages();
    check(messages.size() == 2, "two events emitted");
    check_equal(messages[0], R"({"event":"inv.update","payload":null})", "event with no payload");
    check_equal(messages[1], R"({"event":"player.banned","payload":{"steamId":"76561198000000000"}})",
        "event with a payload");
    // Events carry no id, which is how the page tells them from responses.
    check(messages[0].find("\"id\"") == std::string::npos, "events carry no id");
}

void test_events_are_held_until_the_page_is_ready()
{
    Capture capture;
    cs::BridgeDispatcher dispatcher(capture.transport());
    dispatcher.set_logger(capture.logger());

    // This is the startup race the buffer exists for: the launcher signs in,
    // creates a session and receives coordinator.hello while the page is still
    // loading. Delivered eagerly, all three would be lost.
    check(!dispatcher.page_ready(), "a fresh dispatcher is not ready");
    dispatcher.emit("session.created");
    dispatcher.emit("coordinator.hello");
    dispatcher.emit("client.status-changed");
    check(capture.count() == 0, "nothing is delivered before the page is ready");
    check(dispatcher.pending_event_count() == 3, "three events are held");

    dispatcher.mark_page_ready();
    check(dispatcher.page_ready(), "dispatcher reports ready");
    check(capture.count() == 3, "the backlog is delivered");
    check(dispatcher.pending_event_count() == 0, "the backlog is emptied");

    const std::vector<std::string> messages = capture.messages();
    // Order matters: session.created before coordinator.hello is the sequence
    // that actually happened.
    check(messages[0].find("session.created") != std::string::npos, "backlog keeps its order (1)");
    check(messages[1].find("coordinator.hello") != std::string::npos, "backlog keeps its order (2)");
    check(messages[2].find("client.status-changed") != std::string::npos, "backlog keeps its order (3)");
    // The dispatcher's wording is "the page reported ready; 3 event(s) were
    // held during startup" (it changed; this check had not).
    check(capture.log_contains("3 event(s) were held"), "the flush is logged");

    // After ready, events go straight out.
    dispatcher.emit("mm.state");
    check(capture.count() == 4, "later events are delivered immediately");
    check(dispatcher.pending_event_count() == 0, "and are not queued");

    // A page reload calls it again; that must be harmless.
    dispatcher.mark_page_ready();
    check(capture.count() == 4, "marking ready twice delivers nothing extra");
}

void test_backlog_is_bounded()
{
    Capture capture;
    cs::BridgeDispatcher dispatcher(capture.transport());
    dispatcher.set_logger(capture.logger());

    // A page that never reports ready must not let the queue grow forever.
    for (int index = 0; index < 200; ++index) {
        dispatcher.emit("mm.state");
    }
    check(dispatcher.pending_event_count() == 64, "the backlog is capped at 64");
    check(capture.log_contains("backlog full"), "dropping is logged, not silent");

    dispatcher.mark_page_ready();
    check(capture.count() == 64, "only the capped backlog is delivered");
}

void test_registry_queries()
{
    Capture capture;
    cs::BridgeDispatcher dispatcher(capture.transport());
    dispatcher.set_logger(capture.logger());

    auto noop = [](const cs::json::Value&, cs::BridgeDispatcher::Responder responder) {
        responder.ok();
    };
    dispatcher.register_command("a", cs::BridgeDispatcher::Thread::Caller, noop);
    dispatcher.register_command("b", cs::BridgeDispatcher::Thread::Caller, noop);
    check(dispatcher.has_command("a") && dispatcher.has_command("b"), "registered commands are found");
    check(!dispatcher.has_command("c"), "unregistered command is not found");
    check(dispatcher.command_names().size() == 2, "command_names lists them");

    dispatcher.register_command("a", cs::BridgeDispatcher::Thread::Caller, noop);
    check(capture.log_contains("registered twice"), "duplicate registration is logged");
    check(dispatcher.command_names().size() == 2, "duplicate registration does not grow the table");

    // ok() with no argument produces a null result, not a missing field.
    dispatcher.dispatch(R"({"id":41,"command":"a"})");
    check_equal(capture.only(), R"({"id":41,"ok":true,"result":null})", "ok() defaults to a null result");
}

void test_shutdown_answers_queued_work()
{
    Capture capture;
    {
        cs::BridgeDispatcher dispatcher(capture.transport(), 1);
        std::mutex mutex;
        std::condition_variable condition;
        bool release = false;
        bool started = false;

        dispatcher.register_command("block", cs::BridgeDispatcher::Thread::Background,
            [&](const cs::json::Value&, cs::BridgeDispatcher::Responder responder) {
                std::unique_lock<std::mutex> lock(mutex);
                started = true;
                condition.notify_all();
                condition.wait_for(lock, std::chrono::milliseconds(1000), [&]() { return release; });
                lock.unlock();
                responder.ok(cs::json::Value("first"));
            });

        dispatcher.dispatch(R"({"id":51,"command":"block"})");
        {
            std::unique_lock<std::mutex> lock(mutex);
            condition.wait_for(lock, std::chrono::milliseconds(1000), [&]() { return started; });
        }
        // This one is stuck behind the blocked worker and will never run.
        dispatcher.dispatch(R"({"id":52,"command":"block"})");

        {
            std::lock_guard<std::mutex> lock(mutex);
            release = true;
        }
        condition.notify_all();
        // Destructor runs shutdown(): the queued command is dropped, and its
        // responder answers with a failure rather than vanishing.
    }
    check(capture.wait_for(2), "both requests are accounted for after shutdown");
    const std::vector<std::string> messages = capture.messages();
    bool sawFirst = false;
    bool sawDroppedFailure = false;
    for (const std::string& message : messages) {
        if (message.find("\"id\":51") != std::string::npos && message.find("first") != std::string::npos) {
            sawFirst = true;
        }
        if (message.find("\"id\":52") != std::string::npos && message.find("\"ok\":false") != std::string::npos) {
            sawDroppedFailure = true;
        }
    }
    check(sawFirst, "the running command completed");
    check(sawDroppedFailure, "the queued command answered with a failure instead of hanging");
}

// --- Stage 9: per-command measurement ---------------------------------------

void test_metrics_record_calls_and_failures()
{
    Capture capture;
    cs::BridgeDispatcher dispatcher(capture.transport());

    dispatcher.register_command("fast", cs::BridgeDispatcher::Thread::Caller,
        [](const cs::json::Value&, cs::BridgeDispatcher::Responder responder) { responder.ok(); });
    dispatcher.register_command("broken", cs::BridgeDispatcher::Thread::Caller,
        [](const cs::json::Value&, cs::BridgeDispatcher::Responder responder) { responder.fail("no"); });

    dispatcher.dispatch(R"({"id":1,"command":"fast"})");
    dispatcher.dispatch(R"({"id":2,"command":"fast"})");
    dispatcher.dispatch(R"({"id":3,"command":"broken"})");

    cs::CommandMetric fast{};
    cs::CommandMetric broken{};
    for (const auto& entry : dispatcher.metrics()) {
        if (entry.first == "fast") fast = entry.second;
        if (entry.first == "broken") broken = entry.second;
    }
    check(fast.calls == 2, "two calls to a command are counted as two");
    check(fast.failures == 0, "a command that succeeded records no failures");
    check(broken.calls == 1, "a failing command is still counted as a call");
    check(broken.failures == 1, "...and its failure is recorded");
    check(fast.maxMicros >= 0, "a duration was recorded");
}

void test_metrics_separate_queue_time_from_work_time()
{
    Capture capture;
    cs::BridgeDispatcher dispatcher(capture.transport(), /*workerCount=*/1);

    // One worker, one slow command, then a fast one behind it. The fast one
    // must show its wait as QUEUE time and not as its own cost -- that split is
    // the only reason the table is worth reading.
    std::atomic<bool> release{false};
    dispatcher.register_command("slow", cs::BridgeDispatcher::Thread::Background,
        [&release](const cs::json::Value&, cs::BridgeDispatcher::Responder responder) {
            while (!release.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            responder.ok();
        });
    dispatcher.register_command("behind", cs::BridgeDispatcher::Thread::Background,
        [](const cs::json::Value&, cs::BridgeDispatcher::Responder responder) { responder.ok(); });

    dispatcher.dispatch(R"({"id":1,"command":"slow"})");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    dispatcher.dispatch(R"({"id":2,"command":"behind"})");
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    release.store(true);
    check(capture.wait_for(2), "both background commands answered");

    cs::CommandMetric behind{};
    for (const auto& entry : dispatcher.metrics()) {
        if (entry.first == "behind") behind = entry.second;
    }
    check(behind.calls == 1, "the queued command ran");
    check(behind.maxQueueMicros > 10000,
          "its wait for a worker is recorded as queue time (" +
              std::to_string(behind.maxQueueMicros) + "us)");
    // Its own work is trivial, so the queue time must account for nearly all of
    // the total. If the two were conflated this command would look slow.
    check(behind.maxQueueMicros <= behind.maxMicros,
          "queue time is part of the total, not on top of it");
}

void test_caller_thread_commands_have_no_queue_time()
{
    Capture capture;
    cs::BridgeDispatcher dispatcher(capture.transport());
    dispatcher.register_command("inline", cs::BridgeDispatcher::Thread::Caller,
        [](const cs::json::Value&, cs::BridgeDispatcher::Responder responder) { responder.ok(); });
    dispatcher.dispatch(R"({"id":1,"command":"inline"})");

    cs::CommandMetric inlineMetric{};
    for (const auto& entry : dispatcher.metrics()) {
        if (entry.first == "inline") inlineMetric = entry.second;
    }
    check(inlineMetric.maxQueueMicros == 0,
          "a Thread::Caller command never waited for a worker, and reports zero");
}

void test_metrics_are_sorted_by_total_cost()
{
    Capture capture;
    cs::BridgeDispatcher dispatcher(capture.transport());
    dispatcher.register_command("cheap", cs::BridgeDispatcher::Thread::Caller,
        [](const cs::json::Value&, cs::BridgeDispatcher::Responder responder) { responder.ok(); });
    dispatcher.register_command("dear", cs::BridgeDispatcher::Thread::Caller,
        [](const cs::json::Value&, cs::BridgeDispatcher::Responder responder) {
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            responder.ok();
        });
    dispatcher.dispatch(R"({"id":1,"command":"cheap"})");
    dispatcher.dispatch(R"({"id":2,"command":"dear"})");

    const auto rows = dispatcher.metrics();
    check(!rows.empty() && rows.front().first == "dear",
          "the most expensive command is first, so the table reads top-down");
}

}  // namespace

int main()
{
    test_success_and_shape();
    test_params_are_optional_and_typed();
    test_unknown_command_is_named();
    test_malformed_messages_are_dropped_not_answered();
    test_exactly_one_response();
    test_forgotten_responder_still_answers();
    test_throwing_handler();
    test_background_thread();
    test_background_commands_run_concurrently();
    test_answer_from_a_later_thread();
    test_events();
    test_events_are_held_until_the_page_is_ready();
    test_backlog_is_bounded();
    test_registry_queries();
    test_shutdown_answers_queued_work();
    test_metrics_record_calls_and_failures();
    test_metrics_separate_queue_time_from_work_time();
    test_caller_thread_commands_have_no_queue_time();
    test_metrics_are_sorted_by_total_cost();

    std::cout << (g_failures == 0 ? "ALL BRIDGE TESTS PASSED" : "BRIDGE TESTS FAILED")
              << " (" << (g_checks - g_failures) << "/" << g_checks << " checks)\n";
    return g_failures == 0 ? 0 : 1;
}
