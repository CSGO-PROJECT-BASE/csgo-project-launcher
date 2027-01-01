#pragma once

// Free space on the host VPS's drives (23 December 2026), for the Discord
// bot's private low disk warning to the owner (cogs/disk_warning.py).
//
// Read when the host starts and again when asked and the last reading is
// over 55 minutes old (the bot asks hourly, so each ask gets a fresh one;
// review 23 Dec: a day was too slow, C filled twice in December). Kept in memory only: no
// file and no database row, so the answer still comes when the disk is
// completely full. Look only: nothing is ever deleted.
//
// GET /v1/bot/disk answers
//   {"ok":true,"readAt":<unix seconds>,"drives":[{"drive":"C","freeBytes":N,"totalBytes":N}, ...]}
// Only fixed drives C to F that answer are listed; removable, network and
// missing drives are left out without a word.

#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace cs {
namespace disk_space {

struct Drive {
    char letter = 'C';
    unsigned long long freeBytes = 0;
    unsigned long long totalBytes = 0;
};

constexpr long long kReadEverySeconds = 55 * 60;

// One drive, or false when it is not a fixed drive that answers.
inline bool read_drive(char letter, Drive& out)
{
#ifdef _WIN32
    const wchar_t root[4] = {static_cast<wchar_t>(letter), L':', L'\\', 0};
    if (GetDriveTypeW(root) != DRIVE_FIXED) {
        return false;
    }
    ULARGE_INTEGER freeToCaller{}, total{}, totalFree{};
    if (!GetDiskFreeSpaceExW(root, &freeToCaller, &total, &totalFree) || total.QuadPart == 0) {
        return false;
    }
    out.letter = letter;
    out.freeBytes = freeToCaller.QuadPart;
    out.totalBytes = total.QuadPart;
    return true;
#else
    (void)letter;
    (void)out;
    return false;
#endif
}

// The answer, built from a list (kept apart from the reading so it can be tested).
inline std::string answer_json(const std::vector<Drive>& drives, long long readAt)
{
    std::string out = "{\"ok\":true,\"readAt\":" + std::to_string(readAt) + ",\"drives\":[";
    bool first = true;
    for (const Drive& drive : drives) {
        char line[128];
        std::snprintf(line, sizeof line, "%s{\"drive\":\"%c\",\"freeBytes\":%llu,\"totalBytes\":%llu}",
                      first ? "" : ",", drive.letter, drive.freeBytes, drive.totalBytes);
        out += line;
        first = false;
    }
    return out + "]}";
}

class Watch {
public:
    using Reader = bool (*)(char, Drive&);

    explicit Watch(Reader reader = &read_drive) : reader_(reader) {}

    // Reads now. Called once when the host starts.
    void refresh(long long now)
    {
        std::vector<Drive> drives;
        for (char letter = 'C'; letter <= 'F'; ++letter) {
            Drive drive;
            if (reader_(letter, drive)) {
                drives.push_back(drive);
            }
        }
        std::lock_guard<std::mutex> lock(mutex_);
        drives_ = std::move(drives);
        readAt_ = now;
    }

    // The answer for GET /v1/bot/disk. Reads again first when the last
    // reading is 55 minutes old (or there has been none).
    std::string answer(long long now)
    {
        bool stale = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stale = readAt_ == 0 || now - readAt_ >= kReadEverySeconds || now < readAt_;
        }
        if (stale) {
            refresh(now);
        }
        std::lock_guard<std::mutex> lock(mutex_);
        return answer_json(drives_, readAt_);
    }

private:
    Reader reader_;
    std::mutex mutex_;
    std::vector<Drive> drives_;
    long long readAt_ = 0;
};

// The host's one watch.
inline Watch& host_watch()
{
    static Watch watch;
    return watch;
}

}  // namespace disk_space
}  // namespace cs
