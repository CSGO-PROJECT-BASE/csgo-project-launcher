#pragma once

// ---------------------------------------------------------------------------
// Downloading a match recording straight off the game servers (15 Nov 2026).
//
// A recording already in the csgo folder under the same name is not
// downloaded again.
// ---------------------------------------------------------------------------

#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

namespace cs {

class DemoDownloadJob {
public:
    enum class State { None, Working, Ready, Failed };

    struct Status {
        std::string key;    // "<server>|<file>", as the page asked for it
        State state = State::None;
        int percent = 0;    // 0-100, or -1 while the size is not known
        std::string file;   // the name in the csgo folder (for demos/watch and demos/show)
        std::string error;
    };

    static DemoDownloadJob& instance();

    /** True while a different recording is downloading. */
    bool busy_with_other(const std::string& key) const;

    /** Starts downloading `url` to `savePath`, unless this key is already going or done. */
    void start(const std::string& key, const std::string& url, const std::filesystem::path& savePath,
               const std::string& file);

    /** The recording is already on this PC: nothing to download. */
    void already_here(const std::string& key, const std::string& file);

    Status status() const;

    ~DemoDownloadJob();

private:
    DemoDownloadJob() = default;
    void run(std::string url, std::filesystem::path savePath, unsigned generation);

    mutable std::mutex mutex_;
    Status status_;
    unsigned generation_ = 0;
    std::thread worker_;
};

std::string server_demo_local_name(const std::string& file);

const char* demo_download_state_name(DemoDownloadJob::State state);

}  // namespace cs
