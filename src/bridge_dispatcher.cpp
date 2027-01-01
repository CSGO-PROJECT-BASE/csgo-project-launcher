// The line between the C++ and the pages: takes a command from a page, runs it
// on the right thread and answers. What other files may use from here is
// listed in bridge_dispatcher.hpp.

#include "csgo_project/bridge_dispatcher.hpp"

#include <algorithm>

#include <exception>
#include <utility>

namespace cs {
namespace {

// Wire field names. Kept together so the C++ and the TypeScript in
// ui/src/bridge/types.ts can be compared side by side in review.
constexpr char kFieldId[] = "id";
constexpr char kFieldCommand[] = "command";
constexpr char kFieldParams[] = "params";
constexpr char kFieldOk[] = "ok";
constexpr char kFieldResult[] = "result";
constexpr char kFieldError[] = "error";
constexpr char kFieldEvent[] = "event";
constexpr char kFieldPayload[] = "payload";

// ---------------------------------------------------------------------------
// Logging the traffic.
//
// The bridge is where "what did the player click" is actually knowable. A click
// on Play, on an inventory item, on a friend, on Sign In -- every one of them
// arrives here as a named command with parameters, and until now none of them
// was recorded. A log that says the launcher froze but not what it was asked to
// do just before is a log that ends the investigation rather than starting it.
//
// Three rules, all learned from logs that were unusable for the opposite
// reason:
//
//   NEVER THE WHOLE PAYLOAD. An inventory/list result is megabytes. Logged in
//   full, one session file would outweigh every other diagnostic the launcher
//   produces, and the useful part is the first line.
//
//   NEVER A SECRET. These files get emailed. A password or a service token in
//   one is a credential leak with postage paid, and no diagnosis has ever
//   needed the value -- only whether something was there.
//
//   THROUGH THE EXISTING LOGGER HOOK, not by including launcher_log.hpp. This
//   translation unit is compiled into tools/bridge_tests.cpp with an explicit
//   source list; giving it a new link dependency would break that test target
//   for a feature it does not use. set_logger() already routes to the session
//   log in the launcher, and to nothing in the tests, which is right for both.
// ---------------------------------------------------------------------------

// Keys whose VALUES never appear in a log. Matched case-insensitively as
// substrings, so "password", "newPassword", "apiToken" and "serviceToken" are
// all covered without a list that has to be kept in step with the wire format.
constexpr const char* kSecretKeyFragments[] = {"password", "token", "secret", "apikey", "credential"};

std::string lower_ascii(std::string value)
{
    for (char& character : value) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character - 'A' + 'a');
        }
    }
    return value;
}

bool is_secret_key(const std::string& key)
{
    const std::string lowered = lower_ascii(key);
    for (const char* fragment : kSecretKeyFragments) {
        if (lowered.find(fragment) != std::string::npos) {
            return true;
        }
    }
    return false;
}

// Copies `value`, replacing the value of every secret-looking key -- at any
// depth -- with a description of its shape. Done on the VALUE rather than on
// the serialised text because a regex over JSON is a guess and this is not.
json::Value redact(const json::Value& value)
{
    if (value.is_object()) {
        json::Value copy = json::Value::object();
        for (const auto& member : value.members()) {
            if (is_secret_key(member.first)) {
                const std::size_t length = member.second.is_string()
                    ? member.second.as_string().size()
                    : 0;
                copy.set(member.first, std::string("(redacted, ") +
                                           std::to_string(length) + " characters)");
            } else {
                copy.set(member.first, redact(member.second));
            }
        }
        return copy;
    }
    if (value.is_array()) {
        json::Value copy = json::Value::array();
        for (const json::Value& item : value.items()) {
            copy.push_back(redact(item));
        }
        return copy;
    }
    return value;
}

std::string abbreviate(const std::string& text, std::size_t maxLength)
{
    if (text.size() <= maxLength) {
        return text;
    }
    return text.substr(0, maxLength) + "...(+" + std::to_string(text.size() - maxLength) + " more)";
}

// Parameters, as they should appear in a log: redacted, then trimmed.
std::string describe(const json::Value& value, std::size_t maxLength)
{
    if (value.is_null()) {
        return "{}";
    }
    return abbreviate(redact(value).serialize(), maxLength);
}

// True when a key anywhere inside `value` would be redacted. No copies made.
bool has_secret_key(const json::Value& value)
{
    if (value.is_object()) {
        for (const auto& member : value.members()) {
            if (is_secret_key(member.first) || has_secret_key(member.second)) {
                return true;
            }
        }
        return false;
    }
    if (value.is_array()) {
        for (const json::Value& item : value.items()) {
            if (has_secret_key(item)) {
                return true;
            }
        }
    }
    return false;
}

}  // namespace

// ---------------------------------------------------------------------------
// Responder
// ---------------------------------------------------------------------------

BridgeDispatcher::Responder::State::State(
    long long requestId, Transport transportFn, Logger loggerFn, std::string commandName,
    std::shared_ptr<BridgeMetrics> metricsSink)
    : id(requestId)
    , transport(std::move(transportFn))
    , logger(std::move(loggerFn))
    , command(std::move(commandName))
    , metrics(std::move(metricsSink))
{
}

void BridgeMetrics::record(const std::string& command, bool ok, long long micros,
                           long long queueMicros)
{
    std::lock_guard<std::mutex> lock(mutex_);
    CommandMetric& metric = byCommand_[command];
    ++metric.calls;
    if (!ok) {
        ++metric.failures;
    }
    metric.totalMicros += micros;
    metric.maxMicros = std::max(metric.maxMicros, micros);
    metric.queueMicros += queueMicros;
    metric.maxQueueMicros = std::max(metric.maxQueueMicros, queueMicros);
}

std::vector<std::pair<std::string, CommandMetric>> BridgeMetrics::snapshot() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::pair<std::string, CommandMetric>> rows(byCommand_.begin(), byCommand_.end());
    // Slowest total first: a diagnostics table is read top-down and the
    // interesting row should not be somewhere in the middle of an alphabet.
    std::sort(rows.begin(), rows.end(), [](const auto& left, const auto& right) {
        return left.second.totalMicros > right.second.totalMicros;
    });
    return rows;
}

BridgeDispatcher::Responder::State::~State()
{
    // The last copy of a Responder is going away unanswered. That is a bug in
    // the handler, and the worst possible outcome is silence: the page's
    // promise would hang until its timeout with no clue why. Answer, and say so
    // in the log.
    if (answered.load()) {
        return;
    }
    const std::string message =
        "Command '" + command + "' finished without producing a result.";
    if (logger) {
        logger("bridge: " + message + " (this is a native bug)");
    }
    send(false, json::Value(), message);
}

void BridgeDispatcher::Responder::State::send(bool success, json::Value result, const std::string& error)
{
    // exchange, not a plain check: two threads may race to answer and exactly
    // one of them must win.
    if (answered.exchange(true)) {
        return;
    }
    // Recorded before the transport call, and recorded even when there is no
    // transport: what is being measured is how long the LAUNCHER took, and a
    // command answered after the window closed still took that long.
    const auto elapsed = std::chrono::steady_clock::now() - createdAt;
    const long long micros =
        std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
    if (metrics) {
        metrics->record(command, success, micros, queueMicros.load());
    }

    // SPEED: a reply used to be copied whole and written out whole a second
    // time just to log its first 300 characters -- for an inventory that is
    // megabytes of work per reply. When nothing in the result needs redacting
    // (nearly always), the text about to be sent already contains exactly what
    // the log line shows, so it is written once and the log reads from it.
    std::string wire;
    std::size_t resultStart = 0;
    bool resultInWire = false;
    const bool resultIsNull = result.is_null();
    if (transport) {
        if (success && logger && !resultIsNull && !has_secret_key(result)) {
            // The same bytes message.serialize() gives for this shape below.
            wire = "{\"" + json::escape(kFieldId) + "\":" + json::Value(id).serialize() +
                   ",\"" + json::escape(kFieldOk) + "\":true,\"" + json::escape(kFieldResult) + "\":";
            resultStart = wire.size();
            wire += result.serialize();
            wire += '}';
            resultInWire = true;
        }
    }

    // The other half of the click trace. The request line says what was asked;
    // this says whether it worked and how long the player waited -- which is
    // the number every "the launcher is slow" report is actually about, and the
    // one nobody could previously answer without a debugger.
    if (logger) {
        std::string line = "bridge <- #" + std::to_string(id) + " " + command + " " +
                           (success ? "ok" : "FAILED") + " in " +
                           std::to_string(micros / 1000) + "." +
                           std::to_string((micros % 1000) / 100) + "ms";
        const long long queued = queueMicros.load();
        if (queued > 1000) {
            // Only when it is worth saying. A command that spent its time
            // queued behind a slow one is not itself slow, and that distinction
            // is invisible without this number.
            line += " (queued " + std::to_string(queued / 1000) + "ms)";
        }
        if (success) {
            if (resultInWire) {
                // Same text describe(result, 300) builds, cut from the reply.
                constexpr std::size_t kShown = 300;
                const std::size_t resultSize = wire.size() - resultStart - 1;
                line += " result=";
                if (resultSize <= kShown) {
                    line.append(wire, resultStart, resultSize);
                } else {
                    line.append(wire, resultStart, kShown);
                    line += "...(+" + std::to_string(resultSize - kShown) + " more)";
                }
            } else {
                line += " result=" + describe(result, 300);
            }
        } else {
            line += " error=" + error;
        }
        logger(line);
    }
    if (!transport) {
        return;
    }
    if (resultInWire) {
        transport(wire);
        return;
    }
    json::Value message = json::Value::object();
    message.set(kFieldId, id);
    message.set(kFieldOk, success);
    if (success) {
        message.set(kFieldResult, std::move(result));
    } else {
        message.set(kFieldError, error);
    }
    transport(message.serialize());
}

void BridgeDispatcher::Responder::ok(json::Value result) const
{
    if (state_) {
        state_->send(true, std::move(result), std::string());
    }
}

void BridgeDispatcher::Responder::fail(const std::string& message) const
{
    if (state_) {
        state_->send(false, json::Value(), message);
    }
}

bool BridgeDispatcher::Responder::answered() const
{
    return state_ ? state_->answered.load() : true;
}

// ---------------------------------------------------------------------------
// BridgeDispatcher
// ---------------------------------------------------------------------------

BridgeDispatcher::BridgeDispatcher(Transport transport, std::size_t workerCount)
    : transport_(std::move(transport))
{
    if (workerCount == 0) {
        workerCount = 1;
    }
    workers_.reserve(workerCount);
    for (std::size_t index = 0; index < workerCount; ++index) {
        workers_.emplace_back([this]() { worker_loop(); });
    }
}

BridgeDispatcher::~BridgeDispatcher()
{
    shutdown();
}

// Stops taking commands and drops what was still waiting.
void BridgeDispatcher::shutdown()
{
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (stopping_) {
            return;
        }
        stopping_ = true;
    }
    queueCondition_.notify_all();
    for (std::thread& worker : workers_) {
        if (worker.joinable()) {
            worker.join();
        }
    }
    workers_.clear();

    // Queued work is dropped rather than run during teardown: its Responders
    // would call a Transport whose window is already gone. Each dropped
    // Responder answers with a failure as it destructs, which is harmless once
    // the transport is a no-op and correct if it is not.
    std::deque<std::function<void()>> abandoned;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        abandoned.swap(queue_);
    }
    if (!abandoned.empty()) {
        log("bridge: dropped " + std::to_string(abandoned.size())
            + " queued command(s) during shutdown");
    }
}

void BridgeDispatcher::set_logger(Logger logger)
{
    logger_ = std::move(logger);
}

void BridgeDispatcher::log(const std::string& line) const
{
    if (logger_) {
        logger_(line);
    }
}

// Registering the same name twice replaces the handler and logs it: a duplicate
// registration is a mistake, not a feature.
void BridgeDispatcher::register_command(std::string name, Thread thread, Handler handler)
{
    std::lock_guard<std::mutex> lock(commandsMutex_);
    const bool replaced = commands_.find(name) != commands_.end();
    if (replaced) {
        log("bridge: command '" + name + "' registered twice; the later handler wins");
    }
    Command command;
    command.thread = thread;
    command.handler = std::move(handler);
    commands_[std::move(name)] = std::move(command);
}

bool BridgeDispatcher::has_command(const std::string& name) const
{
    std::lock_guard<std::mutex> lock(commandsMutex_);
    return commands_.find(name) != commands_.end();
}

std::vector<std::string> BridgeDispatcher::command_names() const
{
    std::lock_guard<std::mutex> lock(commandsMutex_);
    std::vector<std::string> names;
    names.reserve(commands_.size());
    for (const auto& entry : commands_) {
        names.push_back(entry.first);
    }
    return names;
}

// Entry point for one raw message from the page.
void BridgeDispatcher::dispatch(const std::string& messageJson)
{
    std::string parseError;
    const json::Value message = json::parse(messageJson, parseError);
    if (!parseError.empty()) {
        // No id means nothing to answer. Log it: a malformed frame is either a
        // bug in the page or something that is not the page talking to us.
        log("bridge: dropped an unparseable message (" + parseError + ")");
        return;
    }
    if (!message.is_object()) {
        log("bridge: dropped a message that was not an object");
        return;
    }
    if (!message[kFieldId].is_number()) {
        log("bridge: dropped a message with no numeric id");
        return;
    }
    const long long id = message[kFieldId].as_integer();
    if (!message[kFieldCommand].is_string()) {
        Responder responder(std::make_shared<Responder::State>(
            id, transport_, logger_, "<missing>", metrics_));
        responder.fail("Message had no command name.");
        return;
    }
    const std::string name = message[kFieldCommand].as_string();

    Command command;
    {
        std::lock_guard<std::mutex> lock(commandsMutex_);
        const auto found = commands_.find(name);
        if (found == commands_.end()) {
            Responder responder(std::make_shared<Responder::State>(
                id, transport_, logger_, name, metrics_));
            // Named, not generic: "not implemented" with the command in it is
            // the difference between a five-second fix and an afternoon.
            log("bridge -> #" + std::to_string(id) + " " + name +
                " REJECTED: no such command in this build");
            responder.fail("Command '" + name + "' is not implemented by this launcher.");
            return;
        }
        command = found->second;
    }

    // Every command the page sends, before it runs. Before, so that a handler
    // that hangs or crashes still leaves the request in the file: the last
    // "bridge ->" line with no matching "bridge <-" names the thing that
    // stopped the launcher, and that pairing is the single most useful property
    // this log has.
    log("bridge -> #" + std::to_string(id) + " " + name + " " +
        (command.thread == Thread::Caller ? "[ui]" : "[worker]") + " params=" +
        describe(message[kFieldParams], 400));

    Responder responder(std::make_shared<Responder::State>(id, transport_, logger_, name, metrics_));

    if (command.thread == Thread::Caller) {
        run_handler(command, message[kFieldParams], responder);
        return;
    }

    // Copy the params: the parsed message dies with this stack frame.
    json::Value params = message[kFieldParams];
    enqueue([this, command, params = std::move(params), responder]() mutable {
        // How long this waited for a worker, as distinct from how long it then
        // took. Without the split, a command that is merely queued behind a
        // slow one looks slow itself.
        if (responder.state_) {
            const auto waited = std::chrono::steady_clock::now() - responder.state_->createdAt;
            responder.state_->queueMicros.store(
                std::chrono::duration_cast<std::chrono::microseconds>(waited).count());
        }
        run_handler(command, params, responder);
    });
}

void BridgeDispatcher::run_handler(const Command& command, const json::Value& params, Responder responder)
{
    // A handler that throws must not take the UI thread or a worker with it,
    // and the page must still get an answer.
    try {
        command.handler(params, responder);
    } catch (const std::exception& exception) {
        responder.fail(std::string("The launcher failed to run that command: ") + exception.what());
    } catch (...) {
        responder.fail("The launcher failed to run that command.");
    }
}

void BridgeDispatcher::enqueue(std::function<void()> work)
{
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (stopping_) {
            // Dropping `work` here destroys its Responder, which answers with a
            // failure. Better than queueing onto a pool that will never run it.
            return;
        }
        queue_.push_back(std::move(work));
    }
    queueCondition_.notify_one();
}

void BridgeDispatcher::worker_loop()
{
    for (;;) {
        std::function<void()> work;
        {
            std::unique_lock<std::mutex> lock(queueMutex_);
            queueCondition_.wait(lock, [this]() { return stopping_ || !queue_.empty(); });
            if (stopping_) {
                return;
            }
            work = std::move(queue_.front());
            queue_.pop_front();
        }
        work();
    }
}

void BridgeDispatcher::add_emit_observer(EmitObserver observer)
{
    if (!observer) {
        return;
    }
    std::lock_guard<std::mutex> lock(emitObserversMutex_);
    emitObservers_.push_back(std::move(observer));
}

void BridgeDispatcher::emit(const std::string& event, json::Value payload)
{
    // Observers first, and regardless of transport or page readiness: they are
    // how the command handlers' result caches learn that the state a cached
    // reply describes has moved. A cache that only heard about events the PAGE
    // received would happily serve a pre-change reply to the very re-read that
    // event triggered. Observers only flip flags/clear maps -- they must never
    // call back into emit() or dispatch().
    {
        std::vector<EmitObserver> observers;
        {
            std::lock_guard<std::mutex> lock(emitObserversMutex_);
            observers = emitObservers_;
        }
        for (const EmitObserver& observer : observers) {
            observer(event);
        }
    }

    if (!transport_) {
        return;
    }
    // Copied before the move below, not read after it. Logging from a
    // moved-from value is the kind of bug that shows up as an empty payload in
    // the log and sends somebody looking for a bridge fault that is not there.
    const json::Value payload_for_log = payload;
    json::Value message = json::Value::object();
    message.set(kFieldEvent, event);
    message.set(kFieldPayload, std::move(payload));
    const std::string serialized = message.serialize();

    // Native -> page. The other direction of the conversation: a match found, a
    // friend coming online, an inventory update arriving from the community
    // host. Without these the log shows the launcher answering questions and
    // never shows it volunteering anything, which is half the communication
    // missing.
    log("bridge => " + event + " payload=" + describe(payload_for_log, 300));

    {
        std::lock_guard<std::mutex> lock(pendingMutex_);
        if (!pageReady_) {
            if (pendingEvents_.size() >= kMaxPendingEvents) {
                // Drop the oldest. A page that never reports ready is a bug,
                // and an unbounded queue would turn it into a leak.
                pendingEvents_.erase(pendingEvents_.begin());
                log("bridge: event backlog full; dropped the oldest");
            }
            pendingEvents_.push_back(serialized);
            return;
        }
    }
    transport_(serialized);
}

// Called when the page has registered its handlers. Flushes the backlog.
// Idempotent: a reload calls it again, and re-flushing an empty queue is
// harmless.
void BridgeDispatcher::mark_page_ready()
{
    std::vector<std::string> backlog;
    {
        std::lock_guard<std::mutex> lock(pendingMutex_);
        if (!pageReady_) {
            pageReady_ = true;
        }
        backlog.swap(pendingEvents_);
    }
    log("bridge: the page reported ready; " + std::to_string(backlog.size()) +
        " event(s) were held during startup");
    // Outside the lock: transport_ may be slow, and an event handler must never
    // be able to deadlock against emit().
    for (const std::string& message : backlog) {
        transport_(message);
    }
}

bool BridgeDispatcher::page_ready() const
{
    std::lock_guard<std::mutex> lock(pendingMutex_);
    return pageReady_;
}

std::size_t BridgeDispatcher::pending_event_count() const
{
    std::lock_guard<std::mutex> lock(pendingMutex_);
    return pendingEvents_.size();
}

std::vector<std::pair<std::string, CommandMetric>> BridgeDispatcher::metrics() const
{
    return metrics_->snapshot();
}

}  // namespace cs
