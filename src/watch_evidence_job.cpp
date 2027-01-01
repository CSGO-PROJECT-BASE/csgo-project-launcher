// Gets a Case Watch case ready to watch. What other files may use from here is
// listed in watch_evidence_job.hpp.

#include "csgo_project/watch_evidence_job.hpp"

#include "csgo_project/gzip_stream.hpp"
#include "csgo_project/launcher_log.hpp"

#include <chrono>
#include <fstream>
#include <functional>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <winhttp.h>
#endif

namespace cs {

const char* const kDownloadNotReadyYet = "the file is still being made";

namespace {

// The game's old Overwatch evidence file (before 8 Dec 2026).
std::filesystem::path legacy_evidence_path(const std::filesystem::path& gameRoot)
{
    return gameRoot / "csgo" / "myassignedcase.evidence";
}

std::filesystem::path case_folder(const std::filesystem::path& gameRoot)
{
    return gameRoot / "csgo" / "cs_watch";
}

std::filesystem::path case_demo_path(const std::filesystem::path& gameRoot, std::uint64_t caseId)
{
    return case_folder(gameRoot) / ("case_" + std::to_string(caseId) + ".dem");
}

std::string case_play_name(std::uint64_t caseId)
{
    return "cs_watch/case_" + std::to_string(caseId);
}

// True when the case's recording is already unpacked (a launcher restart does
// not download it again). A real recording starts with "HL2DEMO".
bool case_file_ready(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    char head[8] = {};
    in.read(head, sizeof(head));
    return in.gcount() == 8 && std::string(head, 7) == "HL2DEMO";
}

// The download as it came (gzipped from the box, or plain) to the .dem the
// game plays, through a .part file so the game never sees half of it.
bool unpack_case(const std::filesystem::path& download, const std::filesystem::path& target, std::string& errorOut)
{
    unsigned char first[2] = {0, 0};
    {
        std::ifstream probe(download, std::ios::binary);
        probe.read(reinterpret_cast<char*>(first), 2);
    }
    std::filesystem::path part = target;
    part += ".part";
    std::error_code ignored;
    if (!looks_like_gzip(first, 2)) {
        std::filesystem::rename(download, part, ignored);
    } else {
        GzipReader reader;
        if (!reader.open_file(download.string(), errorOut)) {
            return false;
        }
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        if (!out) {
            errorOut = "the game folder could not be written to";
            return false;
        }
        std::vector<unsigned char> buffer(256 * 1024);
        while (!reader.finished()) {
            std::size_t got = 0;
            if (!reader.read(buffer.data(), buffer.size(), got, errorOut)) {
                out.close();
                std::filesystem::remove(part, ignored);
                return false;
            }
            out.write(reinterpret_cast<const char*>(buffer.data()), static_cast<std::streamsize>(got));
        }
        out.close();
        if (!out) {
            std::filesystem::remove(part, ignored);
            errorOut = "the recording could not be saved";
            return false;
        }
        std::filesystem::remove(download, ignored);
    }
    if (!case_file_ready(part)) {
        std::filesystem::remove(part, ignored);
        errorOut = "the downloaded file is not a match recording";
        return false;
    }
    std::error_code error;
    std::filesystem::rename(part, target, error);
    if (error) {
        std::filesystem::remove(part, ignored);
        errorOut = "the recording could not be saved";
        return false;
    }
    return true;
}

#if defined(_WIN32)
std::wstring widen(const std::string& text)
{
    if (text.empty()) {
        return std::wstring();
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}
#endif

}  // namespace

// Downloads a file.
bool download_to_file(const std::string& url, const std::filesystem::path& path,
                      const std::function<void(int)>& progress, std::string& errorOut)
{
#if defined(_WIN32)
    const std::wstring wideUrl = widen(url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    wchar_t hostName[256] = {};
    wchar_t urlPath[2048] = {};
    parts.lpszHostName = hostName;
    parts.dwHostNameLength = 256;
    parts.lpszUrlPath = urlPath;
    parts.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(wideUrl.c_str(), 0, 0, &parts)) {
        errorOut = "the recording's address is not valid";
        return false;
    }
    HINTERNET session = WinHttpOpen(L"CsgoProject/CaseWatch", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session == nullptr) {
        // Windows before 8.1 does not know the automatic proxy setting.
        session = WinHttpOpen(L"CsgoProject/CaseWatch", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (session == nullptr) {
        errorOut = "the download could not start";
        return false;
    }
    WinHttpSetTimeouts(session, 10000, 15000, 30000, 60000);
    HINTERNET connection = WinHttpConnect(session, hostName, parts.nPort, 0);
    HINTERNET request = connection == nullptr
        ? nullptr
        : WinHttpOpenRequest(connection, L"GET", urlPath, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                             parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    const auto close_all = [&]() {
        if (request) WinHttpCloseHandle(request);
        if (connection) WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
    };
    if (request == nullptr || !WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA,
                                                  0, 0, 0) ||
        !WinHttpReceiveResponse(request, nullptr)) {
        errorOut = "the recording could not be reached (error " + std::to_string(GetLastError()) + ")";
        close_all();
        return false;
    }
    DWORD status = 0;
    DWORD size = sizeof(status);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &size, WINHTTP_NO_HEADER_INDEX);
    if (status == 202) {
        errorOut = kDownloadNotReadyYet;
        close_all();
        return false;
    }
    if (status != 200) {
        // 10 Dec 2026: only the box's own "not on the game servers any more"
        // means the recording is gone. A box still running an older service
        // says 404 "Not here." to a link it does not know, and reading that
        // as gone threw away every Case Watch case for two days.
        std::string answer;
        if (status == 404) {
            char text[256] = {};
            DWORD got = 0;
            if (WinHttpReadData(request, text, sizeof(text) - 1, &got)) {
                answer.assign(text, got);
            }
        }
        if (status == 404 && answer.find("Not here") != std::string::npos) {
            errorOut = "the recording service on the game servers needs updating";
        } else {
            errorOut = status == 404 ? "the recording is no longer stored"
                                     : "the recording server said " + std::to_string(status);
        }
        close_all();
        return false;
    }
    unsigned long long total = 0;
    {
        wchar_t lengthText[32] = {};
        DWORD lengthSize = sizeof(lengthText);
        if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, lengthText,
                                &lengthSize, WINHTTP_NO_HEADER_INDEX)) {
            total = std::wcstoull(lengthText, nullptr, 10);
        }
    }
    std::filesystem::path partPath = path;
    partPath += ".part";
    std::ofstream out(partPath, std::ios::binary | std::ios::trunc);
    if (!out) {
        errorOut = "the game folder could not be written to";
        close_all();
        return false;
    }
    std::vector<char> buffer(256 * 1024);
    unsigned long long got = 0;
    int lastPercent = -2;
    for (;;) {
        DWORD read = 0;
        if (!WinHttpReadData(request, buffer.data(), static_cast<DWORD>(buffer.size()), &read)) {
            errorOut = "the download was cut off";
            out.close();
            std::error_code ignored;
            std::filesystem::remove(partPath, ignored);
            close_all();
            return false;
        }
        if (read == 0) {
            break;
        }
        out.write(buffer.data(), read);
        got += read;
        const int percent = total > 0 ? static_cast<int>(got * 100 / total) : -1;
        if (percent != lastPercent && progress) {
            lastPercent = percent;
            progress(percent);
        }
    }
    out.close();
    close_all();
    if (total > 0 && got != total) {
        errorOut = "the download was cut off";
        std::error_code ignored;
        std::filesystem::remove(partPath, ignored);
        return false;
    }
    std::error_code error;
    std::filesystem::rename(partPath, path, error);
    if (error) {
        errorOut = "the download could not be saved";
        return false;
    }
    return true;
#else
    static_cast<void>(url);
    static_cast<void>(path);
    static_cast<void>(progress);
    errorOut = "downloads only work on Windows";
    return false;
#endif
}

WatchEvidenceJob& WatchEvidenceJob::instance()
{
    static WatchEvidenceJob job;
    return job;
}

WatchEvidenceJob::~WatchEvidenceJob()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++generation_;
    }
    if (worker_.joinable()) {
        worker_.detach();  // process exit; a half download is cleaned up next time
    }
}

// Starts getting a case ready.
void WatchEvidenceJob::start(std::uint64_t caseId, std::uint32_t reviewerAccountId, const std::string& demoUrl,
                             const std::filesystem::path& gameRoot)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (status_.caseId == caseId && (status_.state == State::Working || status_.state == State::Ready)) {
        return;
    }
    if (caseId == 0 || reviewerAccountId == 0 || demoUrl.empty() || gameRoot.empty()) {
        status_ = Status{};
        status_.caseId = caseId;
        status_.state = State::Failed;
        status_.error = "the case could not be prepared";
        return;
    }
    delete_case_files(gameRoot, caseId);
    if (case_file_ready(case_demo_path(gameRoot, caseId))) {
        status_ = Status{caseId, State::Ready, 100, std::string()};
        status_.file = case_play_name(caseId);
        return;
    }
    ++generation_;
    status_ = Status{caseId, State::Working, 0, std::string()};
    if (worker_.joinable()) {
        worker_.detach();  // an older case's download notices the generation moved and stops writing
    }
    worker_ = std::thread(&WatchEvidenceJob::run, this, caseId, reviewerAccountId, demoUrl, gameRoot, generation_);
}

WatchEvidenceJob::Status WatchEvidenceJob::status() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

std::uint64_t WatchEvidenceJob::take_gone_case()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (status_.state != State::Failed || !status_.gone || status_.goneTold || status_.caseId == 0) {
        return 0;
    }
    status_.goneTold = true;
    return status_.caseId;
}

void WatchEvidenceJob::finish(const std::filesystem::path& gameRoot)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++generation_;
        status_ = Status{};
    }
    if (!gameRoot.empty()) {
        delete_case_files(gameRoot, 0);
        log_info("watch", "Case Watch: the verdict is in, so the case's recording was deleted from this PC.");
    }
}

// Deletes every case file except `keepCaseId`'s (0 deletes them all).
void WatchEvidenceJob::delete_case_files(const std::filesystem::path& gameRoot, std::uint64_t keepCaseId)
{
    std::error_code ignored;
    std::filesystem::remove(legacy_evidence_path(gameRoot), ignored);
    const std::filesystem::path folder = case_folder(gameRoot);
    if (!std::filesystem::is_directory(folder, ignored)) {
        return;
    }
    const std::string keep = keepCaseId ? "case_" + std::to_string(keepCaseId) + "." : std::string();
    std::vector<std::filesystem::path> doomed;
    for (const auto& entry : std::filesystem::directory_iterator(folder, ignored)) {
        const std::string name = entry.path().filename().string();
        if (name.rfind("case_", 0) == 0 && (keep.empty() || name.rfind(keep, 0) != 0)) {
            doomed.push_back(entry.path());
        }
    }
    for (const auto& path : doomed) {
        std::filesystem::remove(path, ignored);
    }
}

// Downloads the case's recording, unpacks it and puts it where the game can play
// it.
void WatchEvidenceJob::run(std::uint64_t caseId, std::uint32_t reviewerAccountId, std::string demoUrl,
                           std::filesystem::path gameRoot, unsigned generation)
{
    const auto still_wanted = [this, generation]() {
        std::lock_guard<std::mutex> lock(mutex_);
        return generation_ == generation;
    };
    const auto set = [this, generation](State state, int percent, const std::string& error) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation_ != generation) {
            return;
        }
        status_.state = state;
        status_.percent = percent;
        status_.error = error;
    };

    std::error_code ignored;
    const std::filesystem::path folder = case_folder(gameRoot);
    std::filesystem::create_directories(folder, ignored);
    // The box's anonymous copy comes gzipped; unpack_case looks at the first
    // bytes, not the name, so a plain .dem works the same way.
    const std::filesystem::path download = folder / ("case_" + std::to_string(caseId) + ".download");

    std::string error;
    bool downloaded = false;
    // The box answers 202 while it makes the anonymous copy (up to a minute or
    // two the first time anyone opens the case); ask again every 5 seconds
    // for up to 15 minutes. The download itself is 0-90%, unpacking the rest.
    const auto giveUpAt = std::chrono::steady_clock::now() + std::chrono::minutes(15);
    for (;;) {
        downloaded = download_to_file(
            demoUrl, download,
            [&](int percent) {
                if (percent >= 0) {
                    set(State::Working, percent * 90 / 100, std::string());
                }
            },
            error);
        if (downloaded || error != kDownloadNotReadyYet || !still_wanted()) {
            break;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (generation_ == generation) {
                status_.preparing = true;
            }
        }
        if (std::chrono::steady_clock::now() > giveUpAt) {
            error = "the game servers took too long to make the anonymous copy";
            break;
        }
        for (int i = 0; i < 50 && still_wanted(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation_ == generation) {
            status_.preparing = false;
        }
    }
    if (!downloaded || !still_wanted()) {
        std::filesystem::remove(download, ignored);
        if (!downloaded) {
            log_warn("watch", "Case Watch case " + std::to_string(caseId) + ": " + error);
            set(State::Failed, 0, error);
            // download_to_file's words for a 404: the box no longer has it.
            if (error == "the recording is no longer stored") {
                std::lock_guard<std::mutex> lock(mutex_);
                if (generation_ == generation) {
                    status_.gone = true;
                }
            }
        }
        return;
    }
    set(State::Working, 92, std::string());
    static_cast<void>(reviewerAccountId);
    const bool unpacked = unpack_case(download, case_demo_path(gameRoot, caseId), error);
    std::filesystem::remove(download, ignored);
    if (!unpacked) {
        log_warn("watch", "Case Watch case " + std::to_string(caseId) + " file could not be made: " + error);
        set(State::Failed, 0, error);
        return;
    }
    if (!still_wanted()) {
        std::filesystem::remove(case_demo_path(gameRoot, caseId), ignored);
        return;
    }
    log_info("watch", "Case Watch case " + std::to_string(caseId) + " is ready to watch.");
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation_ == generation) {
            status_.file = case_play_name(caseId);
        }
    }
    set(State::Ready, 100, std::string());
}

}  // namespace cs
