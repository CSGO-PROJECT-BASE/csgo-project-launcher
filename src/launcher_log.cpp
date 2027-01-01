// ---------------------------------------------------------------------------
// LauncherLog -- implementation. See launcher_log.hpp for why it exists.
// ---------------------------------------------------------------------------

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <cstdlib>
#include <windows.h>

#include "csgo_project/launcher_log.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <cstdint>
#include <mutex>
#include <sstream>
#include <system_error>
#include <thread>
#include <vector>

namespace cs {
namespace {

// Every session file starts with this, and pruning only ever considers files
// that do. A player who drops an unrelated .log into the folder keeps it; the
// retention rule is about this launcher's own files, not about owning the
// directory.
constexpr char kFileNamePrefix[] = "CSGO Project Launcher log (";
constexpr char kFileNameSuffix[] = ").log";

// The same ceiling the old debug_log had, and for the same reason: a launcher
// stuck in a retry loop can generate log lines faster than any disk wants
// them, and a session file that fills the player's drive is a worse bug than
// whatever it was recording.
constexpr unsigned long long kMaxSessionBytes = 64ULL * 1024ULL * 1024ULL;

std::filesystem::path executable_directory()
{
    wchar_t buffer[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        std::error_code ec;
        std::filesystem::path here = std::filesystem::current_path(ec);
        return ec ? std::filesystem::path(".") : here;
    }
    return std::filesystem::path(buffer).parent_path();
}

struct LocalClock {
    unsigned year = 0;
    unsigned month = 0;
    unsigned day = 0;
    unsigned hour = 0;
    unsigned minute = 0;
    unsigned second = 0;
    unsigned millisecond = 0;
};

LocalClock local_clock()
{
    SYSTEMTIME now{};
    GetLocalTime(&now);
    return LocalClock{now.wYear,   now.wMonth,  now.wDay,        now.wHour,
                      now.wMinute, now.wSecond, now.wMilliseconds};
}

// "2026-08-25 14-03-11". Hyphens rather than colons in the time because this
// goes in a FILE NAME, and a colon is not a character NTFS will accept -- it
// opens an alternate data stream instead, which fails in a way that looks like
// a permissions problem and is not.
std::string file_name_stamp(const LocalClock& clock)
{
    char buffer[32]{};
    std::snprintf(buffer, sizeof(buffer), "%04u-%02u-%02u %02u-%02u-%02u", clock.year,
                  clock.month, clock.day, clock.hour, clock.minute, clock.second);
    return std::string(buffer);
}

// "2026-08-25 14:03:11.482". Inside the file, where colons are fine and
// milliseconds matter: two bridge commands on two threads land in the same
// second constantly, and second-resolution timestamps put them in an order
// that is not the order they happened in.
std::string line_stamp(const LocalClock& clock)
{
    char buffer[40]{};
    std::snprintf(buffer, sizeof(buffer), "%04u-%02u-%02u %02u:%02u:%02u.%03u", clock.year,
                  clock.month, clock.day, clock.hour, clock.minute, clock.second,
                  clock.millisecond);
    return std::string(buffer);
}

// The OS thread id, not std::this_thread::get_id(): the number in the log then
// matches the number the Visual Studio debugger and Process Explorer show, so
// a log line and a stack in the debugger can actually be tied together.
std::string current_thread_tag()
{
    char buffer[16]{};
    std::snprintf(buffer, sizeof(buffer), "%05lu", static_cast<unsigned long>(GetCurrentThreadId()));
    return std::string(buffer);
}

std::string wide_to_utf8_local(const std::wstring& text)
{
    if (text.empty()) {
        return std::string();
    }
    const int required = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                             nullptr, 0, nullptr, nullptr);
    if (required <= 0) {
        return std::string();
    }
    std::string converted(static_cast<std::size_t>(required), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), converted.data(),
                        required, nullptr, nullptr);
    return converted;
}

// Control characters in a log line are how one message becomes three, and how a
// message from the network becomes a fake timestamped entry. Newlines are the
// dangerous ones -- anything the page or a server sent can contain them.
std::string sanitize(const std::string& message)
{
    std::string clean;
    clean.reserve(message.size());
    for (const char character : message) {
        const unsigned char raw = static_cast<unsigned char>(character);
        if (character == '\n') {
            clean += "\\n";
        } else if (character == '\r') {
            clean += "\\r";
        } else if (character == '\t') {
            clean += "    ";
        } else if (raw < 0x20) {
            clean += ' ';
        } else {
            clean += character;
        }
    }
    return clean;
}

// The old sink, kept for the window before open() and for any build that never
// calls it. Byte-for-byte what debug_log used to do on its own.
void write_fallback_line(const std::string& line)
{
    try {
        static std::mutex fallbackMutex;
        std::lock_guard<std::mutex> lock(fallbackMutex);
        std::ofstream out(executable_directory() / "csgo_project_debug.log", std::ios::app);
        if (out) {
            out << "[" << line_stamp(local_clock()) << "] " << line << "\n";
        }
    } catch (...) {
    }
}

}  // namespace

const char* to_string(LogLevel level)
{
    switch (level) {
    case LogLevel::Trace:
        return "TRACE";
    case LogLevel::Debug:
        return "DEBUG";
    case LogLevel::Info:
        return "INFO ";
    case LogLevel::Warn:
        return "WARN ";
    case LogLevel::Error:
        return "ERROR";
    }
    return "INFO ";
}

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------

struct LauncherLog::Impl {
    // One mutex for the stream and the counters together. They are written on
    // every line from every thread in the process and there is no ordering
    // between them worth having: a line count that does not match the lines is
    // a diagnostic that lies.
    std::mutex mutex;
    std::ofstream stream;
    std::filesystem::path filePath;
    bool opened = false;
    bool capped = false;
    // H5: what a roll-over needs to name the next part. `baseName` is this
    // session's stamp, fixed at open(); `part` is 1 for the original file.
    std::string baseName;
    unsigned part = 1;
    unsigned long long lineCount = 0;
    unsigned long long bytesWritten = 0;
    unsigned long long droppedLines = 0;
    std::chrono::steady_clock::time_point startedAt = std::chrono::steady_clock::now();
    std::atomic<LogLevel> minimumLevel{LogLevel::Trace};
};

LauncherLog::Impl& LauncherLog::impl() const
{
    // Function-local static rather than a member: LauncherLog is a singleton
    // reached from static initialisers in other translation units, and a member
    // would make that a static-initialisation-order question. This way the
    // first caller constructs it, whoever they are.
    static Impl state;
    return state;
}

LauncherLog& LauncherLog::instance()
{
    static LauncherLog log;
    return log;
}

LauncherLog::~LauncherLog()
{
    // Nothing here deliberately. close() is called by LauncherLogSession on the
    // way out of WinMain, which happens while the process is still healthy. A
    // singleton's destructor runs during static teardown, after other objects
    // this might want to describe are already gone, and writing a file there is
    // how a clean exit turns into a crash on exit.
}

std::filesystem::path LauncherLog::directory()
{
    return executable_directory() / "logs";
}

bool LauncherLog::is_open() const
{
    Impl& state = impl();
    std::lock_guard<std::mutex> lock(state.mutex);
    return state.opened;
}

std::filesystem::path LauncherLog::path() const
{
    Impl& state = impl();
    std::lock_guard<std::mutex> lock(state.mutex);
    return state.filePath;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void LauncherLog::set_minimum_level(LogLevel level)
{
    impl().minimumLevel.store(level);
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
LogLevel LauncherLog::minimum_level() const
{
    return impl().minimumLevel.load();
}

namespace {

/**
 * Deletes session files until at most `keep` remain.
 *
 * Sorted by the timestamp in the NAME, not by last_write_time. The name is
 * stamped once, when the run started, and never changes; the mtime is stamped
 * on every line, so the file that "was modified longest ago" is the one whose
 * run ended first, which is not the same as the run that started first. A
 * launcher left open overnight while three short runs came and went would have
 * the oldest mtime and be deleted first -- deleting the long session, which is
 * exactly the one somebody kept the launcher open to capture.
 *
 * The names sort correctly as plain strings because the stamp is
 * YYYY-MM-DD HH-MM-SS: fixed width, most significant field first. That is the
 * whole reason for that format.
 */
void prune_old_logs(const std::filesystem::path& directory, std::size_t keep)
{
    std::error_code ec;
    if (!std::filesystem::exists(directory, ec) || ec) {
        return;
    }

    std::vector<std::filesystem::path> sessions;
    for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (!it->is_regular_file(ec) || ec) {
            ec.clear();
            continue;
        }
        const std::string name = wide_to_utf8_local(it->path().filename().wstring());
        if (name.rfind(kFileNamePrefix, 0) != 0) {
            continue;
        }
        if (name.size() < sizeof(kFileNameSuffix) - 1 ||
            name.compare(name.size() - (sizeof(kFileNameSuffix) - 1), sizeof(kFileNameSuffix) - 1,
                         kFileNameSuffix) != 0) {
            continue;
        }
        sessions.push_back(it->path());
    }

    if (sessions.size() <= keep) {
        return;
    }

    std::sort(sessions.begin(), sessions.end(),
              [](const std::filesystem::path& left, const std::filesystem::path& right) {
                  return left.filename().wstring() < right.filename().wstring();
              });

    const std::size_t excess = sessions.size() - keep;
    for (std::size_t index = 0; index < excess; ++index) {
        std::error_code removeEc;
        std::filesystem::remove(sessions[index], removeEc);
        // A file that will not delete is almost always one another program has
        // open -- the player reading the previous run in Notepad, most likely.
        // Not worth a word to them: the next open tries again, and one extra
        // file on disk is not a failure anybody needs to act on.
    }
}

}  // namespace

// Opens the log file of this run and removes the oldest ones.
bool LauncherLog::open()
{
    Impl& state = impl();
    std::lock_guard<std::mutex> lock(state.mutex);
    if (state.opened) {
        return true;
    }

    try {
        const std::filesystem::path directory = LauncherLog::directory();
        std::error_code ec;
        std::filesystem::create_directories(directory, ec);
        if (ec && !std::filesystem::exists(directory)) {
            return false;
        }

        // BEFORE creating this run's file, and keeping one fewer than the cap:
        // the file about to be created is the tenth. Doing it in this order is
        // what makes kMaxLogFiles a real ceiling rather than a number the
        // directory sits one above.
        prune_old_logs(directory, kMaxLogFiles > 0 ? kMaxLogFiles - 1 : 0);

        const LocalClock clock = local_clock();
        state.baseName = file_name_stamp(clock);
        std::filesystem::path candidate =
            directory / (std::string(kFileNamePrefix) + state.baseName + kFileNameSuffix);

        // Two launchers started in the same second would otherwise share a
        // name and interleave into one file, which is the single thing this
        // whole design exists to prevent. Rare, but "rare" and "the log is
        // wrong when it happens" is not a trade worth taking for four lines.
        for (int attempt = 2; attempt <= 20 && std::filesystem::exists(candidate, ec); ++attempt) {
            candidate = directory / (std::string(kFileNamePrefix) + file_name_stamp(clock) + " #" +
                                     std::to_string(attempt) + kFileNameSuffix);
        }

        state.stream.open(candidate, std::ios::out | std::ios::trunc);
        if (!state.stream) {
            return false;
        }

        state.filePath = candidate;
        state.opened = true;
        state.part = 1;
        state.startedAt = std::chrono::steady_clock::now();

#if defined(CS_BUILD_STAMP)
        const std::string buildStamp = CS_BUILD_STAMP;
#else
        const std::string buildStamp = "unversioned";
#endif
#if defined(CS_VERSION)
        const std::string version = CS_VERSION;
#else
        const std::string version = "0.0.0";
#endif

        state.stream << "===============================================================\n";
        state.stream << " CS:GO Project Launcher\n";
        state.stream << " Session opened : " << line_stamp(clock) << "\n";
        state.stream << " Version        : " << version << " (build " << buildStamp << ")\n";
        state.stream << " Log file       : " << wide_to_utf8_local(candidate.wstring()) << "\n";
        state.stream << " Retention      : newest " << kMaxLogFiles
                     << " session logs are kept; older ones are deleted\n";
        state.stream << "===============================================================\n";
        state.stream.flush();
    } catch (...) {
        return false;
    }

    // Only now: everything above can fail, and a sink pointing at a stream that
    // never opened would silently swallow the messages the old sink would have
    // written.
    debug_log_sink().store(+[](const std::string& message) {
        // Category "core" -- these are the pre-existing debug_log() call sites,
        // which span every subsystem and cannot be attributed more precisely
        // without editing all of them. New code passes a real category.
        LauncherLog::instance().write(LogLevel::Debug, "core", message);
    });

    return true;
}

// H5: a 24/7 host outlives its log file.
//
// The cap used to mean "stop writing": the session stayed open, the counters
// kept counting, and the FILE went silent forever. On a desktop launcher that
// is a reasonable trade -- 64MB is a lot of one session. On a community host
// that runs for weeks it is precisely backwards, because the part of the log
// anybody ever wants is the tail: the hour before the incident. A host that
// hit the cap on its second day had thrown away every line since.
//
// Rolling over keeps the newest lines and lets prune_old_logs bound the total,
// so the disk stays safe AND the tail survives.
bool LauncherLog::roll_over_locked()
{
    Impl& state = impl();
    try {
        const std::filesystem::path directory = LauncherLog::directory();
        const unsigned nextPart = state.part + 1;
        std::filesystem::path candidate =
            // "~2" rather than " part 2": prune_old_logs sorts by NAME, and a
            // tilde sorts after the ')' that ends the base name, so a
            // session's parts stay in order behind their own first file.
            directory / (std::string(kFileNamePrefix) + state.baseName + "~" +
                         std::to_string(nextPart) + kFileNameSuffix);

        std::error_code ec;
        for (unsigned attempt = 2; attempt <= 20 && std::filesystem::exists(candidate, ec); ++attempt) {
            candidate = directory / (std::string(kFileNamePrefix) + state.baseName + "~" +
                                     std::to_string(nextPart) + " #" + std::to_string(attempt) +
                                     kFileNameSuffix);
        }

        state.stream << "=== " << (kMaxSessionBytes / (1024ULL * 1024ULL))
                     << " MB reached; continued in " << wide_to_utf8_local(candidate.filename().wstring())
                     << " ===\n";
        state.stream.flush();
        state.stream.close();

        std::ofstream next(candidate, std::ios::out | std::ios::trunc);
        if (!next) {
            return false;
        }
        state.stream = std::move(next);
        state.filePath = candidate;
        state.part = nextPart;
        state.bytesWritten = 0;
        state.stream << "===============================================================\n";
        state.stream << " CS:GO Project Launcher - session continued (part " << nextPart << ")\n";
        state.stream << " Rolled over at : " << line_stamp(local_clock()) << "\n";
        state.stream << "===============================================================\n";
        state.stream.flush();

        // The retention ceiling counts parts too, so a host that rolls over
        // every few days cannot slowly fill the drive.
        prune_old_logs(directory, kMaxLogFiles);
        return true;
    } catch (...) {
        return false;
    }
}

// Writes one line to the log.
void LauncherLog::write(LogLevel level, const char* category, const std::string& rawMessage)
{
    Impl& state = impl();
    if (level < state.minimumLevel.load()) {
        return;
    }

    try {
        const LocalClock clock = local_clock();
        const std::string thread = current_thread_tag();
        const std::string clean = sanitize(rawMessage);

        std::lock_guard<std::mutex> lock(state.mutex);
        if (!state.opened || !state.stream) {
            // Before open(), or after a failed one. Still a real message, and
            // dropping it would make the launcher's earliest problems the ones
            // it records least.
            write_fallback_line(clean);
            return;
        }
        if (state.capped) {
            ++state.droppedLines;
            return;
        }

        std::ostringstream line;
        line << "[" << line_stamp(clock) << "] [" << to_string(level) << "] [" << thread << "] ["
             << (category != nullptr ? category : "core") << "] " << clean;
        const std::string rendered = line.str();

        state.stream << rendered << "\n";
        // Flushed per line, on purpose. A buffered log loses its last few
        // seconds in a crash, and the last few seconds are the only part of a
        // crash log anybody reads. This costs a write syscall per line, which
        // for a desktop launcher is not a cost.
        state.stream.flush();

        ++state.lineCount;
        state.bytesWritten += rendered.size() + 1;
        if (state.bytesWritten >= kMaxSessionBytes && !roll_over_locked()) {
            // Only if the next file could not be created at all: then, and
            // only then, the old behaviour of counting silently.
            state.capped = true;
            state.stream << "=== size cap of " << (kMaxSessionBytes / (1024ULL * 1024ULL))
                         << " MB reached and the next part could not be created; further lines "
                            "are counted, not written ===\n";
            state.stream.flush();
        }
    } catch (...) {
        // A logger that throws into whatever was being logged about is worse
        // than one that misses a line.
    }
}

void LauncherLog::close(const std::string& reason)
{
    // Detached first. A worker still running during teardown may log while this
    // is writing the footer, and pointing it back at the fallback file is
    // better than either racing the stream or losing the message.
    debug_log_sink().store(nullptr);

    Impl& state = impl();
    std::lock_guard<std::mutex> lock(state.mutex);
    if (!state.opened) {
        return;
    }

    try {
        const auto elapsed = std::chrono::steady_clock::now() - state.startedAt;
        const long long seconds =
            std::chrono::duration_cast<std::chrono::seconds>(elapsed).count();

        state.stream << "===============================================================\n";
        state.stream << " Session closed : " << line_stamp(local_clock()) << "\n";
        state.stream << " Reason         : " << sanitize(reason) << "\n";
        state.stream << " Ran for        : " << (seconds / 3600) << "h "
                     << ((seconds % 3600) / 60) << "m " << (seconds % 60) << "s\n";
        state.stream << " Lines written  : " << state.lineCount;
        if (state.droppedLines > 0) {
            state.stream << " (+" << state.droppedLines << " dropped after the size cap)";
        }
        state.stream << "\n";
        state.stream << "===============================================================\n";
        state.stream.flush();
        state.stream.close();
    } catch (...) {
    }

    state.opened = false;
}

// ---------------------------------------------------------------------------
// Free functions
// ---------------------------------------------------------------------------

void log_trace(const char* category, const std::string& message)
{
    LauncherLog::instance().write(LogLevel::Trace, category, message);
}

void log_debug(const char* category, const std::string& message)
{
    LauncherLog::instance().write(LogLevel::Debug, category, message);
}

void log_info(const char* category, const std::string& message)
{
    LauncherLog::instance().write(LogLevel::Info, category, message);
}

void log_warn(const char* category, const std::string& message)
{
    LauncherLog::instance().write(LogLevel::Warn, category, message);
}

void log_error(const char* category, const std::string& message)
{
    LauncherLog::instance().write(LogLevel::Error, category, message);
}

void log_section(const char* title)
{
    LauncherLog::instance().write(LogLevel::Info, "log",
                                  std::string("---- ") + (title != nullptr ? title : "") + " ----");
}

std::string log_abbreviate(const std::string& value, std::size_t maxLength)
{
    if (value.size() <= maxLength) {
        return value;
    }
    return value.substr(0, maxLength) + "... (+" + std::to_string(value.size() - maxLength) +
           " more characters)";
}

// ---------------------------------------------------------------------------
// LauncherLogSession
// ---------------------------------------------------------------------------

LauncherLogSession::LauncherLogSession()
{
    LauncherLog::instance().open();
}

void LauncherLogSession::set_exit_reason(std::string reason)
{
    exitReason_ = std::move(reason);
}

LauncherLogSession::~LauncherLogSession()
{
    LauncherLog::instance().close(exitReason_);
}

void end_program_now(const std::string& reason)
{
    LauncherLog::instance().close(reason);
    // Not ExitProcess: that stops the other threads wherever they are and then
    // still runs code that can wait for ever on a lock one of them held.
    TerminateProcess(GetCurrentProcess(), 0);
    std::abort();  // never reached
}

}  // namespace cs
