#pragma once

// The host's morning check for the Discord bot (24 December 2026):
// GET /v1/bot/health, behind the same password as /v1/bot/disk, feature
// "health_look". The bot asks once a minute and gives up after 20 seconds.
//
// Answer (always 200 once the password is right):
//   {"ok":true,
//    "database":{"ok":true|false|null},
//    "backup":{"looked":true|false,"newestAt":N|null,"sizeBytes":N|null,"previousSizeBytes":N|null}}
//
// database.ok
//   true   a tiny question (SELECT 1) was answered within 5 seconds
//   false  it failed, or took longer than 5 seconds
//   null   it could not be asked at all (no database set up on this host)
//   An answer up to 30 seconds old is given at once. Otherwise the route
//   starts the question, or joins the one already running, and waits up to
//   5 seconds in all. The question runs on this check's own thread and its
//   own connection, never one that matches or drops use, and only one runs
//   at a time: a question still hanging from before is answered false at
//   once and no second one is started.
//
// backup
//   Only finished copies count: files named csgo_project_*.sql.zst.age.
//   Only their names, sizes and times are read; nothing is opened, moved or
//   deleted. looked false: the folder is not set, missing or cannot be read.
//   looked true and newestAt null: no finished copy. previousSizeBytes is the
//   copy before the newest one, or null. No folder name or error text is
//   ever put in the answer. Read again at most every 30 seconds.
//   The folder is set in csgo_project_health.cfg beside the host, a
//   small file with no secrets in it, as one line:  backup_folder=D:\backups
//   Missing file or line: looked false. Read when the host services start.

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace cs {
namespace host_health {

constexpr long long kAnswerLimitMs = 5000;   // the question must be answered within this
constexpr long long kFreshForMs = 30000;     // an answer is given again for this long
constexpr long long kBackupFreshForMs = 30000;
constexpr const char* kSettingsFile = "csgo_project_health.cfg";

// The backup_folder line of csgo_project_health.cfg; empty when missing.
// Lines starting with # are notes. Spaces and quotes around the value go.
inline std::string backup_folder_from(const std::string& text)
{
    std::string found;
    std::size_t at = 0;
    while (at <= text.size()) {
        std::size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        const auto trim = [](std::string value) {
            const char* space = " \t\r\"\xEF\xBB\xBF";
            const std::size_t first = value.find_first_not_of(space);
            if (first == std::string::npos) return std::string();
            return value.substr(first, value.find_last_not_of(space) - first + 1);
        };
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        const std::size_t equals = line.find('=');
        if (equals == std::string::npos || trim(line.substr(0, equals)) != "backup_folder") continue;
        found = trim(line.substr(equals + 1)).substr(0, 400);
    }
    return found;
}

// The folder from the settings file's text. Never throws: a line that is not
// clean UTF-8 (a special letter saved the old Windows way) means no folder,
// so the host still starts and the answer says "could not look".
inline std::filesystem::path folder_from_settings(const std::string& text)
{
    try {
        const std::string value = backup_folder_from(text);
        return value.empty() ? std::filesystem::path() : std::filesystem::u8path(value);
    } catch (...) {
        return std::filesystem::path();
    }
}

// ---------------------------------------------------------------------------
// The backup folder
// ---------------------------------------------------------------------------

struct BackupLook {
    bool looked = false;
    bool found = false;  // at least one finished copy
    long long newestAt = 0;
    unsigned long long sizeBytes = 0;
    bool hasPrevious = false;
    unsigned long long previousSizeBytes = 0;
};

inline bool is_finished_copy(const std::string& name)
{
    const std::string head = "csgo_project_";
    const std::string tail = ".sql.zst.age";
    return name.size() > head.size() + tail.size() && name.compare(0, head.size(), head) == 0 &&
           name.compare(name.size() - tail.size(), tail.size(), tail) == 0;
}

// A file's last write time in unix seconds, without opening it.
inline long long unix_seconds(std::filesystem::file_time_type when)
{
    using namespace std::chrono;
    const auto system = time_point_cast<system_clock::duration>(when - std::filesystem::file_time_type::clock::now() +
                                                                 system_clock::now());
    return static_cast<long long>(duration_cast<seconds>(system.time_since_epoch()).count());
}

// Lists the folder. Never opens a file. See look_backups for the safe one.
inline BackupLook look_backups_unguarded(const std::filesystem::path& folder)
{
    BackupLook look;
    if (folder.empty()) {
        return look;
    }
    std::error_code error;
    if (!std::filesystem::is_directory(folder, error) || error) {
        return look;
    }
    std::filesystem::directory_iterator it(folder, error);
    if (error) {
        return look;
    }
    std::vector<std::pair<long long, unsigned long long>> copies;  // (written at, size)
    for (; it != std::filesystem::directory_iterator(); it.increment(error)) {
        if (error) {
            return BackupLook{};  // stopped half way: cannot be read
        }
        const std::filesystem::directory_entry& entry = *it;
        std::error_code one;
        if (!entry.is_regular_file(one) || one || !is_finished_copy(entry.path().filename().string())) {
            continue;
        }
        const unsigned long long size = entry.file_size(one);
        if (one) {
            continue;
        }
        const std::filesystem::file_time_type written = entry.last_write_time(one);
        if (one) {
            continue;
        }
        copies.emplace_back(unix_seconds(written), size);
    }
    if (error) {
        return BackupLook{};  // the last step of the listing failed
    }
    look.looked = true;
    std::sort(copies.begin(), copies.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    if (!copies.empty()) {
        look.found = true;
        look.newestAt = copies[0].first;
        look.sizeBytes = copies[0].second;
    }
    if (copies.size() > 1) {
        look.hasPrevious = true;
        look.previousSizeBytes = copies[1].second;
    }
    return look;
}

// Never throws: a name Windows cannot turn into text, or anything else that
// goes wrong while listing, means "could not look".
inline BackupLook look_backups(const std::filesystem::path& folder)
{
    try {
        return look_backups_unguarded(folder);
    } catch (...) {
        return BackupLook{};
    }
}

// ---------------------------------------------------------------------------
// The answer
// ---------------------------------------------------------------------------

// database: -1 null, 0 false, 1 true.
inline std::string answer_json(int database, const BackupLook& backup)
{
    std::string out = "{\"ok\":true,\"database\":{\"ok\":";
    out += database < 0 ? "null" : database == 0 ? "false" : "true";
    out += "},\"backup\":{\"looked\":";
    out += backup.looked ? "true" : "false";
    const bool found = backup.looked && backup.found;
    out += ",\"newestAt\":" + (found ? std::to_string(backup.newestAt) : std::string("null"));
    out += ",\"sizeBytes\":" + (found ? std::to_string(backup.sizeBytes) : std::string("null"));
    out += ",\"previousSizeBytes\":" +
           (found && backup.hasPrevious ? std::to_string(backup.previousSizeBytes) : std::string("null"));
    return out + "}}";
}

// ---------------------------------------------------------------------------
// The database question
// ---------------------------------------------------------------------------

class DatabaseCheck {
public:
    // Asks the tiny question; true when it was answered. Runs only on this
    // check's own thread. Empty = no database on this host (always null).
    using Probe = std::function<bool()>;
    // Milliseconds, any start. Real time unless a test gives its own.
    using Clock = std::function<long long()>;

    explicit DatabaseCheck(Probe probe, Clock clock = steady_ms, long long limitMs = kAnswerLimitMs)
        : probe_(std::move(probe)), clock_(std::move(clock)), limitMs_(limitMs)
    {
    }

    ~DatabaseCheck() { stop(); }

    DatabaseCheck(const DatabaseCheck&) = delete;
    DatabaseCheck& operator=(const DatabaseCheck&) = delete;

    // -1 null, 0 false, 1 true. Waits at most the limit (5 seconds).
    int answer()
    {
        if (!probe_) {
            return -1;
        }
        std::unique_lock<std::mutex> lock(mutex_);
        if (stopping_) {
            return -1;
        }
        const long long now = clock_();
        if (result_ >= 0 && now - resultAt_ <= kFreshForMs && now >= resultAt_) {
            return result_;
        }
        long long waitMs = limitMs_;
        if (running_) {
            // Joined: only what is left of its 5 seconds. Hanging: false at once.
            waitMs = limitMs_ - (now - startedAt_);
            if (waitMs <= 0) {
                return 0;
            }
        } else if (!start_locked(now)) {
            return -1;
        }
        const unsigned long long before = finished_;
        const bool done = done_.wait_for(lock, std::chrono::milliseconds(waitMs),
                                         [&] { return finished_ != before || stopping_; });
        if (!done || stopping_) {
            return 0;  // not answered within 5 seconds
        }
        return result_;
    }

    // How many questions have been asked (for the tests).
    unsigned long long asked() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return asked_;
    }

    // Ends the thread. Waits for a question still running: the probe's own
    // connection gives up on its own. With a hanging database that can take
    // about 18 to 20 seconds in the worst case (a SELECT 4, a fresh connect 2
    // plus its handshake, the statement limit 4, a second SELECT 4).
    void stop()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_all();
        done_.notify_all();
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    static long long steady_ms()
    {
        using namespace std::chrono;
        return static_cast<long long>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
    }

private:
    // False when the thread could not be made: nothing is marked running,
    // and the answer is null (not checked) rather than "down" for ever.
    bool start_locked(long long now)
    {
        if (!thread_.joinable()) {
            try {
                thread_ = std::thread([this] { run(); });
            } catch (...) {
                return false;
            }
        }
        running_ = true;
        startedAt_ = now;
        ++asked_;
        wanted_ = true;
        wake_.notify_all();
        return true;
    }

    void run()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        while (true) {
            wake_.wait(lock, [this] { return wanted_ || stopping_; });
            if (stopping_) {
                return;
            }
            wanted_ = false;
            const long long started = startedAt_;
            lock.unlock();
            bool answered = false;
            // A bare thread: nothing may be thrown out of it.
            try {
                answered = probe_();
            } catch (...) {
                answered = false;
            }
            const long long ended = clock_();
            lock.lock();
            result_ = answered && ended - started <= limitMs_ ? 1 : 0;
            resultAt_ = ended;
            running_ = false;
            ++finished_;
            done_.notify_all();
        }
    }

    Probe probe_;
    Clock clock_;
    long long limitMs_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable done_;
    std::thread thread_;
    bool stopping_ = false;
    bool wanted_ = false;
    bool running_ = false;
    long long startedAt_ = 0;
    int result_ = -1;
    long long resultAt_ = 0;
    unsigned long long finished_ = 0;
    unsigned long long asked_ = 0;
};

// ---------------------------------------------------------------------------
// The whole check
// ---------------------------------------------------------------------------

class Watch {
public:
    Watch(DatabaseCheck::Probe probe, std::filesystem::path backupFolder,
          DatabaseCheck::Clock clock = DatabaseCheck::steady_ms, long long limitMs = kAnswerLimitMs)
        : database_(std::move(probe), clock, limitMs), backupFolder_(std::move(backupFolder)), clock_(std::move(clock))
    {
    }

    std::string answer()
    {
        const int database = database_.answer();
        BackupLook backup;
        {
            std::lock_guard<std::mutex> lock(backupMutex_);
            const long long now = clock_();
            if (backupAt_ == 0 || now - backupAt_ > kBackupFreshForMs || now < backupAt_) {
                backup_ = look_backups(backupFolder_);
                backupAt_ = now == 0 ? 1 : now;
            }
            backup = backup_;
        }
        return answer_json(database, backup);
    }

    DatabaseCheck& database() { return database_; }

private:
    DatabaseCheck database_;
    std::filesystem::path backupFolder_;
    DatabaseCheck::Clock clock_;
    std::mutex backupMutex_;
    BackupLook backup_;
    long long backupAt_ = 0;
};

}  // namespace host_health
}  // namespace cs
