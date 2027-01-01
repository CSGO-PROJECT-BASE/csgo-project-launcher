#pragma once

// ---------------------------------------------------------------------------
// LauncherLog -- one .log file per open/close sequence of the launcher.
//
// The launcher already had logging: debug_log() in client_state.hpp, appending
// forever to a single csgo_project_debug.log next to the executable. That
// file answered "what went wrong" badly. It interleaved every run the player
// had ever done, so the first job of reading it was working out where the
// session you cared about started; it rotated only when it passed 10 MB, which
// is a size reached after weeks, not after a bug; and nothing in it recorded
// what the launcher looked like when it started, so a report that said "it
// froze after I clicked Play" arrived with no way to tell a signed-out client
// from a signed-in one on a dead backend.
//
// This is the replacement, and its shape follows from those three failures:
//
//   ONE FILE PER RUN. Opened by the first line of WinMain, closed on the way
//   out. "Send me the log from when it broke" is then a single file, and it
//   begins at the moment the player double-clicked and ends at the moment the
//   window went away. Both ends are recorded, so a file with no closing line
//   means the process died -- which is itself the most useful thing a log can
//   tell you.
//
//   TEN FILES, OLDEST DELETED. A per-run file that is never pruned is a disk
//   leak wearing a different hat. Ten is enough to cover "it happened a couple
//   of runs ago" and small enough that nobody has to think about it. Pruning
//   happens at open, before the new file is created, so the count is a real
//   cap rather than one the directory drifts past.
//
//   IT SAYS WHAT WAS HAPPENING. Level, category and thread on every line, so
//   the UI thread's story and a worker's can be told apart when they interleave
//   -- which, in a launcher with a bridge pool, three poll threads and a
//   WebView2 message loop, they always do.
//
// Nothing here throws. A logger that can take the process down with it is worse
// than no logger, and every failure path degrades to "this line was not
// written" rather than to an exception on a thread that was doing something
// else.
//
// The old debug_log() is not deleted or ported call-by-call: there are several
// hundred call sites and rewriting them all would be a large diff that changed
// no behaviour. It installs itself as debug_log's sink instead (see
// client_state.hpp), so every existing message lands in the session file
// automatically, and new code calls the richer API below.
// ---------------------------------------------------------------------------

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <string>

namespace cs {

/**
 * How much attention a line deserves.
 *
 * Trace is deliberately separate from Debug: the per-command bridge chatter is
 * the highest-volume thing in the file by an order of magnitude, and being able
 * to say "everything except the chatter" without recompiling is the difference
 * between a log a player can send and a log a player can't.
 */
enum class LogLevel {
    Trace = 0,
    Debug = 1,
    Info = 2,
    Warn = 3,
    Error = 4
};

const char* to_string(LogLevel level);

/**
 * The session log.
 *
 * A singleton because the thing it represents is a singleton: there is one
 * process, and it has one open/close sequence. Passing a logger down through
 * AppHost, WebViewHost, the bridge, three poll threads and every service would
 * be the more fashionable design and would touch fifty files to record the same
 * facts in the same file.
 */
class LauncherLog {
public:
    // How many session files survive in logs/. The eleventh open deletes the
    // oldest before writing anything, so the directory never holds more than
    // this many. A long-running host that rolls over mid-session counts each
    // part as one file, which is what keeps a 24/7 process from filling the
    // disk one part at a time.
    static constexpr std::size_t kMaxLogFiles = 10;

    static LauncherLog& instance();

    /**
     * Starts a session: prunes old files, creates logs/, opens today's file,
     * writes the header, and takes over debug_log().
     *
     * Safe to call twice; the second call does nothing and returns true. False
     * means the file could not be created (a read-only install directory, a
     * full disk), in which case every later write is a no-op and the launcher
     * carries on -- an unwritable log is a degraded launcher, not a broken one.
     */
    bool open();

    /**
     * Ends the session: writes the footer with the run's duration and the line
     * count, flushes, and closes.
     *
     * `reason` is why the launcher is stopping ("window closed", "fatal
     * exception", ...). It goes in the footer because the difference between a
     * clean exit and a crash is the first question asked of any log, and it
     * should not require reading upwards to answer.
     */
    void close(const std::string& reason);

    void write(LogLevel level, const char* category, const std::string& message);

    // Lines below this are dropped. Defaults to Trace, so a shipped build
    // records everything; the ceiling below is what stops that being a problem.
    void set_minimum_level(LogLevel level);
    LogLevel minimum_level() const;

    bool is_open() const;

    // Absolute path of this session's file; empty before open() succeeds.
    // Surfaced so the launcher can tell a player where to find it.
    std::filesystem::path path() const;

    // The directory the files live in -- <exe dir>/logs -- whether or not it
    // exists yet.
    static std::filesystem::path directory();

private:
    LauncherLog() = default;
    ~LauncherLog();

    LauncherLog(const LauncherLog&) = delete;
    LauncherLog& operator=(const LauncherLog&) = delete;

    struct Impl;
    Impl& impl() const;

    // H5: opens the next part file when the current one hits the size cap.
    // Caller holds the Impl mutex. Returns false when a new file could not be
    // created, in which case the session goes silent as it used to -- a full
    // disk is not something a logger can log its way out of.
    bool roll_over_locked();
};

// ---------------------------------------------------------------------------
// The call sites' API.
//
// Free functions rather than LauncherLog::instance().write(...) at every site:
// the category is the argument that matters and it should not be third behind
// two pieces of ceremony.
//
// `category` is a short stable tag -- "startup", "bridge", "ui", "net",
// "backend". Grepping one subsystem out of an interleaved file is the single
// most common thing anybody does with a log, and it only works if the tags are
// short and used consistently.
// ---------------------------------------------------------------------------

void log_trace(const char* category, const std::string& message);
void log_debug(const char* category, const std::string& message);
void log_info(const char* category, const std::string& message);
void log_warn(const char* category, const std::string& message);
void log_error(const char* category, const std::string& message);

/**
 * A blank line and a heading, for the few boundaries worth seeing from across
 * the room: the state dump, sign-in, shutdown. Used sparingly -- a file where
 * everything is a section has no sections.
 */
void log_section(const char* title);

/**
 * Trims a value to `maxLength` and says how much it dropped.
 *
 * Bridge payloads include whole inventories. Logging one unabridged is how a
 * per-session file becomes a 200 MB per-session file, and the first 400
 * characters answer the question the line was written to answer.
 */
std::string log_abbreviate(const std::string& value, std::size_t maxLength = 400);

// ---------------------------------------------------------------------------
// The seam onto the old logger.
//
// debug_log() lives in client_state.hpp and is called from several hundred
// places across the inventory, matchmaking, coordinator and GC-sync code.
// Rewriting all of them would be a very large diff that changed no behaviour,
// and would guarantee that the next person to add a debug_log() call put their
// message somewhere this file could not see.
//
// So debug_log() forwards here instead. The indirection is a plain function
// pointer in an atomic, deliberately:
//
//   * A function pointer, not std::function, so the accessor can be inline in
//     this header and client_state.hpp acquires NO link dependency on
//     launcher_log.cpp. Several test targets in CMakeLists.txt compile against
//     client_state.hpp with an explicit source list; making the header need a
//     new object file would break every one of them, for a feature none of
//     them use.
//
//   * Atomic, because the sink is installed on the main thread while worker
//     threads may already be logging. It is only ever written twice -- once at
//     open(), once at close() -- but a torn read of a pointer that is about to
//     be called is not a bug worth leaving available.
//
//   * Null by default, which is what makes the fallback honest: with no sink
//     installed, debug_log() behaves exactly as it did before this file
//     existed. A unit test binary, or the launcher between process start and
//     the first line of WinMain, still logs.
// ---------------------------------------------------------------------------

using DebugLogSink = void (*)(const std::string& message);

inline std::atomic<DebugLogSink>& debug_log_sink()
{
    static std::atomic<DebugLogSink> sink{nullptr};
    return sink;
}

/**
 * Opens the session log for as long as the launcher runs.
 *
 * WinMain has six return statements. A guard object closes the log on all of
 * them -- and on the way out of an exception -- without any of them having to
 * remember to.
 */
class LauncherLogSession {
public:
    LauncherLogSession();
    ~LauncherLogSession();

    LauncherLogSession(const LauncherLogSession&) = delete;
    LauncherLogSession& operator=(const LauncherLogSession&) = delete;

    // Sets what the footer will report. Last caller before destruction wins, so
    // an error path can overwrite the default "normal exit" on its way past.
    void set_exit_reason(std::string reason);

private:
    std::string exitReason_ = "normal exit";
};

// Writes the log's last line and ends the program at once: no destructors, no
// waiting for threads. For when unwinding could touch something still in use.
[[noreturn]] void end_program_now(const std::string& reason);

}  // namespace cs
