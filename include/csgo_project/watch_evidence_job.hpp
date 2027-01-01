#pragma once

// ---------------------------------------------------------------------------
// Case Watch: getting a case ready to watch (2 Nov 2026, reworked 8 Dec).
//
// When the host gives this player a case, this job downloads the case's
// anonymous recording from the game server box (a signed link from the host;
// the box makes the copy the first time and answers 202 until it is ready,
// so this asks again every few seconds) and unpacks it to
// csgo\cs_watch\case_<id>.dem. The game plays it with playdemo from the
// Watch tab's Case Watch page (GC/tools/pbin_watch.py). The GC asks how
// it is going every few seconds and shows the game the case's state.
//
// The file is deleted the moment the reviewer sends a verdict (finish), and
// any other case's file is deleted when a new case starts. Until 8 Dec the
// game's own Overwatch evidence file (csgo\myassignedcase.evidence) was used;
// it is deleted too wherever it is still found.
//
// One case at a time. Starting a different case drops the old one; asking
// for the case that is already ready does nothing.
// ---------------------------------------------------------------------------

#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace cs {

class WatchEvidenceJob {
public:
    enum class State { None, Working, Ready, Failed };

    struct Status {
        std::uint64_t caseId = 0;
        State state = State::None;
        int percent = 0;
        std::string error;
        bool gone = false;      // failed because the recording is not on the servers any more
        bool goneTold = false;  // the host has been told (take_gone_case)
        bool preparing = false; // the box is still making the anonymous copy
        std::string file;       // once ready: "cs_watch/case_<id>", for playdemo
    };

    static WatchEvidenceJob& instance();

    /** Starts (or keeps) getting `caseId` ready. `gameRoot` holds the csgo folder. */
    void start(std::uint64_t caseId, std::uint32_t reviewerAccountId, const std::string& demoUrl,
               const std::filesystem::path& gameRoot);

    Status status() const;

    /**
     * 7 Dec 2026: the case whose recording turned out to be gone, once. The
     * caller tells the host, which hands the case back so another can come.
     * 0 when there is nothing to tell.
     */
    std::uint64_t take_gone_case();

    /** The verdict is in: remove the case file and forget the case. */
    void finish(const std::filesystem::path& gameRoot);

    /** Deletes every case file except `keepCaseId`'s (0 deletes them all). */
    static void delete_case_files(const std::filesystem::path& gameRoot, std::uint64_t keepCaseId);

    ~WatchEvidenceJob();

private:
    WatchEvidenceJob() = default;
    void run(std::uint64_t caseId, std::uint32_t reviewerAccountId, std::string demoUrl,
             std::filesystem::path gameRoot, unsigned generation);

    mutable std::mutex mutex_;
    Status status_;
    unsigned generation_ = 0;
    std::thread worker_;
};

/**
 * Streams a URL to a file, reporting progress as 0-100 (or -1 when the size is
 * not known). Writes to `path` + ".part" and renames when complete. Windows
 * only (WinHTTP); elsewhere it always fails. An answer of 202 (the box is
 * still making the file) fails with errorOut set to kDownloadNotReadyYet.
 */
extern const char* const kDownloadNotReadyYet;
bool download_to_file(const std::string& url, const std::filesystem::path& path,
                      const std::function<void(int)>& progress, std::string& errorOut);

}  // namespace cs
