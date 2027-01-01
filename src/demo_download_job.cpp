// Downloads a recording from the game servers. What other files may use from
// here is listed in demo_download_job.hpp.

#include "csgo_project/demo_download_job.hpp"

#include "csgo_project/launcher_log.hpp"
#include "csgo_project/watch_evidence_job.hpp"  // download_to_file

#include <cctype>

namespace cs {

DemoDownloadJob& DemoDownloadJob::instance()
{
    static DemoDownloadJob job;
    return job;
}

DemoDownloadJob::~DemoDownloadJob()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++generation_;
    }
    if (worker_.joinable()) {
        worker_.detach();  // process exit; download_to_file leaves only a .part file behind
    }
}

bool DemoDownloadJob::busy_with_other(const std::string& key) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return status_.state == State::Working && status_.key != key;
}

void DemoDownloadJob::start(const std::string& key, const std::string& url, const std::filesystem::path& savePath,
                            const std::string& file)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (status_.key == key && status_.state == State::Working) {
        return;
    }
    ++generation_;
    status_ = Status{};
    status_.key = key;
    status_.state = State::Working;
    status_.file = file;
    if (worker_.joinable()) {
        worker_.detach();  // an older download notices the generation moved and stops reporting
    }
    worker_ = std::thread(&DemoDownloadJob::run, this, url, savePath, generation_);
}

// The recording is already on this PC: nothing to download.
void DemoDownloadJob::already_here(const std::string& key, const std::string& file)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (status_.state == State::Working) {
        return;  // never cut another download's status off
    }
    status_ = Status{};
    status_.key = key;
    status_.state = State::Ready;
    status_.percent = 100;
    status_.file = file;
}

DemoDownloadJob::Status DemoDownloadJob::status() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

// Downloads a recording and unpacks it.
void DemoDownloadJob::run(std::string url, std::filesystem::path savePath, unsigned generation)
{
    const auto set = [this, generation](State state, int percent, const std::string& error) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation_ != generation) {
            return;
        }
        status_.state = state;
        status_.percent = percent;
        status_.error = error;
    };
    std::string error;
    const bool done = download_to_file(
        url, savePath,
        [&](int percent) { set(State::Working, percent, std::string()); },
        error);
    if (!done) {
        // The service's own words for the usual cases (gone, still recording,
        // link ran out) arrive as the HTTP status; say them plainly.
        if (error.find("409") != std::string::npos) {
            error = "that match is still being recorded; try again once it is over";
        } else if (error.find("410") != std::string::npos) {
            error = "the download link ran out; press Download again";
        } else if (error.find("403") != std::string::npos) {
            error = "the game server box refused the link (the password on the host and the box do not match; "
                    "run Install-Demo-Downloads.bat and the VPS step again)";
        } else if (error == "the recording is no longer stored") {
            error = "that recording is not on the game servers any more";
        }
        log_warn("admin", "Recording download failed: " + error);
        set(State::Failed, 0, error);
        return;
    }
    log_info("admin", "Recording downloaded from the game servers to " + savePath.u8string());
    set(State::Ready, 100, std::string());
}

// The name a downloaded recording gets on this PC.
std::string server_demo_local_name(const std::string& file)
{
    std::string leaf = file;
    const std::size_t slash = leaf.find_last_of("/\\");
    if (slash != std::string::npos) {
        leaf = leaf.substr(slash + 1);
    }
    if (leaf.empty() || leaf.size() > 200 || leaf.find("..") != std::string::npos ||
        !std::isalnum(static_cast<unsigned char>(leaf[0]))) {
        return std::string();
    }
    for (const char c : leaf) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (!std::isalnum(u) && c != '.' && c != '-' && c != '_') {
            return std::string();
        }
    }
    const bool hasDem = leaf.size() > 4 && (leaf.compare(leaf.size() - 4, 4, ".dem") == 0 ||
                                            leaf.compare(leaf.size() - 4, 4, ".DEM") == 0);
    return hasDem ? leaf : leaf + ".dem";
}

const char* demo_download_state_name(DemoDownloadJob::State state)
{
    switch (state) {
        case DemoDownloadJob::State::Working: return "working";
        case DemoDownloadJob::State::Ready: return "ready";
        case DemoDownloadJob::State::Failed: return "failed";
        default: return "none";
    }
}

}  // namespace cs
