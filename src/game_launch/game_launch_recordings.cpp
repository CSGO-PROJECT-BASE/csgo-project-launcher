// ---------------------------------------------------------------------------
// Recording matches: the recordings folder and its size cap, naming one, watching that it started.
//
// Split out of game_launch.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "game_launch_internal.hpp"

namespace cs {

namespace {

const char* const kRecordingsFolder = "cs_recordings";
constexpr std::uintmax_t kRecordingsMaxBytes = 10ull * 1024 * 1024 * 1024;
}  // namespace

// Makes the recordings folder and removes the oldest recordings once the
// folder is over its limit. A recording from the last 24 hours is never
// removed. Nothing here stops the game from starting.
void prepare_match_recordings(const std::filesystem::path& gameRoot)
{
    std::error_code ec;
    const std::filesystem::path folder = gameRoot / "csgo" / kRecordingsFolder;
    std::filesystem::create_directories(folder, ec);
    if (ec) {
        log_warn("core", "match recordings: could not make " + folder.u8string());
        return;
    }
    struct Recording {
        std::filesystem::path path;
        std::uintmax_t bytes = 0;
        std::filesystem::file_time_type written;
    };
    std::vector<Recording> recordings;
    std::uintmax_t total = 0;
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code fileError;
        if (!it->is_regular_file(fileError) || it->path().extension() != ".dem") {
            continue;
        }
        Recording recording;
        recording.path = it->path();
        recording.bytes = it->file_size(fileError);
        if (fileError) {
            continue;
        }
        recording.written = it->last_write_time(fileError);
        if (fileError) {
            continue;
        }
        total += recording.bytes;
        recordings.push_back(std::move(recording));
    }
    if (total <= kRecordingsMaxBytes) {
        return;
    }
    std::sort(recordings.begin(), recordings.end(),
              [](const Recording& a, const Recording& b) { return a.written < b.written; });
    const auto keepAfter = std::filesystem::file_time_type::clock::now() - std::chrono::hours(24);
    int removed = 0;
    for (const Recording& recording : recordings) {
        if (total <= kRecordingsMaxBytes || recording.written > keepAfter) {
            break;
        }
        std::error_code removeError;
        if (std::filesystem::remove(recording.path, removeError) && !removeError) {
            total -= recording.bytes;
            ++removed;
        }
    }
    if (removed > 0) {
        log_info("core", "match recordings: removed the " + std::to_string(removed) +
                             " oldest to keep the folder under 10 GB");
    }
}

// Said in the launcher's log when a game has ended (6 Oct 2026): which
// recordings that game saved, or a warning when it ran for a while with the
// setting on and saved none. The game itself keeps no log, so without this
// line a match with no recording leaves nothing to go on.
void log_match_recordings_after_game(const GameLaunchSettings& settings, long long ranSeconds)
{
    if (!settings.recordMatches || settings.executablePath.empty() || ranSeconds <= 0) {
        return;
    }
    std::error_code ec;
    const std::filesystem::path folder =
        std::filesystem::u8path(settings.executablePath).parent_path() / "csgo" / kRecordingsFolder;
    const auto since = std::filesystem::file_time_type::clock::now() - std::chrono::seconds(ranSeconds + 60);
    int saved = 0;
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code fileError;
        if (!it->is_regular_file(fileError) || it->path().extension() != ".dem") {
            continue;
        }
        const auto written = it->last_write_time(fileError);
        if (fileError || written < since) {
            continue;
        }
        const std::uintmax_t bytes = it->file_size(fileError);
        ++saved;
        log_info("core", "match recordings: this game saved " + it->path().filename().u8string() + " (" +
                             std::to_string(static_cast<long long>(fileError ? 0 : bytes / (1024 * 1024))) + " MB)");
    }
    if (saved == 0 && ranSeconds >= 180) {
        log_warn("core", "match recordings: this game ran for " + std::to_string(ranSeconds / 60) +
                             " minutes with \"Save a recording of every match\" on and saved no recording");
    }
}

// The name the launcher gives a match recording it starts before a join (11 Oct
// 2026, see GameProcess::set_match_recording): "cs_recordings/" then this PC's
// date and time at `unixSeconds` and the map, the same shape the HUD script uses
// ("cs_recordings/2026-10-11_01-55_de_mirage"), so the clip maker finds it the
// same way.
std::string match_recording_name(const std::string& engineMap, long long unixSeconds)
{
    std::string map;
    for (const char c : engineMap) {
        if (c == '/' || c == '\\') {
            map.clear();
            continue;
        }
        const char lower = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        if ((lower >= 'a' && lower <= 'z') || (lower >= '0' && lower <= '9') || lower == '_') {
            map.push_back(lower);
        }
    }
    if (map.empty() || map.size() > 64) {
        return std::string();
    }
    // The practice maps the HUD script never records either.
    static const char* const kPractice[] = {"aim_botz", "config_generator", "vmodel_", "xhair_"};
    for (const char* prefix : kPractice) {
        if (map.rfind(prefix, 0) == 0) {
            return std::string();
        }
    }
    const std::time_t at = static_cast<std::time_t>(unixSeconds);
    std::tm local{};
#ifdef _WIN32
    if (localtime_s(&local, &at) != 0) {
        return std::string();
    }
#else
    if (localtime_r(&at, &local) == nullptr) {
        return std::string();
    }
#endif
    char text[128];
    std::snprintf(text, sizeof(text), "cs_recordings/%04d-%02d-%02d_%02d-%02d_%s", local.tm_year + 1900,
                  local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min, map.c_str());
    return text;
}

void GameProcess::set_match_recording(bool recordMatches, const std::string& engineMap)
{
    std::lock_guard<std::recursive_mutex> lock(stateMutex_);
    joinRecord_ = recordMatches;
    joinRecordMap_ = engineMap;
}

// The console text for a join: "stop", "record ..." (when set) and "connect".
// `recordingName` is set to the recording it starts, if any.
std::string GameProcess::join_console_text(const std::string& serverAddress, std::string& recordingName)
{
    const std::string& address = serverAddress;
    std::lock_guard<std::recursive_mutex> lock(stateMutex_);
    recordingName.clear();
    std::string text;
    if (joinRecord_) {
        recordingName = match_recording_name(joinRecordMap_, static_cast<long long>(std::time(nullptr)));
        if (!recordingName.empty()) {
            // "stop" first: a recording left running from an earlier match in
            // this same open game would otherwise carry on into this one as
            // "<old name>_2.dem", under the old match's map.
            text = "stop\nrecord \"" + recordingName + "\"\n";
        }
    }
    return text + "connect " + address + "\n";
}

// The same for a game started with the server on its start-up line: "+record
// cs_recordings/... " to go before "+connect", or empty.
std::string GameProcess::join_record_args()
{
    std::lock_guard<std::recursive_mutex> lock(stateMutex_);
    if (!joinRecord_) {
        return std::string();
    }
    const std::string name = match_recording_name(joinRecordMap_, static_cast<long long>(std::time(nullptr)));
    if (name.empty()) {
        return std::string();
    }
    log_info("core", "match recordings: " + name.substr(name.find('/') + 1) +
                         ".dem is asked for on the start-up line, so it begins the moment the game joins");
    return "+record " + name + " ";
}

namespace {

// ---------------------------------------------------------------------------
// The match recording that never became a file (8 Oct 2026). See
// GameProcess::watch_match_recording in the header for the why.
// ---------------------------------------------------------------------------

// How long a game is left alone before its recording is looked for, how often
// it is looked for, and how long after a "stop" before another may be sent.
constexpr long long kRecordWatchFirstLookSeconds = 100;
constexpr long long kRecordWatchEverySeconds = 20;
constexpr long long kRecordWatchStopGapSeconds = 75;

// The newest recording in `folder` written to since `since`, or empty.
std::filesystem::path recording_made_since(const std::filesystem::path& folder,
                                           std::filesystem::file_time_type since)
{
    std::filesystem::path newest;
    std::filesystem::file_time_type newestWritten{};
    std::error_code ec;
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code fileError;
        if (!it->is_regular_file(fileError) || it->path().extension() != ".dem") {
            continue;
        }
        const auto written = it->last_write_time(fileError);
        if (fileError || written < since) {
            continue;
        }
        if (newest.empty() || written > newestWritten) {
            newest = it->path();
            newestWritten = written;
        }
    }
    return newest;
}

// Copies what the game's console said about recording into the launcher log.
// The game wrote its console to csgo\condumpNNN.txt when it was sent
// "condump"; the newest such file made since `since` is read and removed.
// True once a file was found (or it is too late to expect one).
bool log_console_lines_about_recording(const std::filesystem::path& csgoFolder,
                                       std::filesystem::file_time_type since)
{
    std::filesystem::path dump;
    std::filesystem::file_time_type dumpWritten{};
    std::error_code ec;
    for (std::filesystem::directory_iterator it(csgoFolder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code fileError;
        // u8string: string() throws on Windows for a file name with letters the
        // PC's code page does not have, and this runs on the window thread.
        const std::string name = it->path().filename().u8string();
        if (name.size() < 12 || name.compare(0, 7, "condump") != 0 || it->path().extension() != ".txt") {
            continue;
        }
        const auto written = it->last_write_time(fileError);
        if (fileError || written < since) {
            continue;
        }
        if (dump.empty() || written > dumpWritten) {
            dump = it->path();
            dumpWritten = written;
        }
    }
    if (dump.empty()) {
        return false;
    }
    std::string text;
    {
        std::ifstream in(dump, std::ios::binary);
        std::ostringstream all;
        all << in.rdbuf();
        text = all.str();
    }
    std::filesystem::remove(dump, ec);

    int alreadyRecording = 0;
    std::vector<std::string> kept;
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t lineEnd = text.find('\n', at);
        if (lineEnd == std::string::npos) {
            lineEnd = text.size();
        }
        std::string line = text.substr(at, lineEnd - at);
        at = lineEnd + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
            line.pop_back();
        }
        std::string lower = line;
        for (char& c : lower) {
            c = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        }
        if (lower.find("already recording") != std::string::npos) {
            ++alreadyRecording;
            continue;
        }
        if (lower.find("demo") == std::string::npos && lower.find("record") == std::string::npos
            && lower.find("couldn't open") == std::string::npos && lower.find("full game update") == std::string::npos
            && lower.find("cs_recordings") == std::string::npos) {
            continue;
        }
        if (line.size() > 300) {
            line.resize(300);
        }
        kept.push_back(line);
    }
    log_info("core", "match recordings: the game's console said \"Already recording\" " +
                         std::to_string(alreadyRecording) + " time(s), and had " + std::to_string(kept.size()) +
                         " other line(s) about recording");
    const std::size_t from = kept.size() > 25 ? kept.size() - 25 : 0;
    for (std::size_t i = from; i < kept.size(); ++i) {
        log_info("core", "match recordings: game console: " + kept[i]);
    }
    return true;
}

}  // namespace

// Looks after the match recording of the running game (8 Oct 2026). WHY.
void GameProcess::watch_match_recording(const GameLaunchSettings& settings)
{
    DWORD gameId = 0;
    long long ranSeconds = 0;
    long long now = 0;
    bool readDump = false;
    long long dumpAge = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(stateMutex_);
        if (processHandle_ == nullptr || backgroundGame_ || recordWatchSeen_ || startedSteadySeconds_ <= 0) {
            return;
        }
        now = std::chrono::duration_cast<std::chrono::seconds>(
                  std::chrono::steady_clock::now().time_since_epoch())
                  .count();
        // From the join when the launcher started the recording with it
        // (11 Oct 2026), otherwise from the start of the game.
        ranSeconds = now - (recordWatchFrom_ > startedSteadySeconds_ ? recordWatchFrom_ : startedSteadySeconds_);
        if (recordWatchDumpAskedAt_ > 0 && now - recordWatchDumpAskedAt_ >= 2) {
            readDump = true;
            dumpAge = now - recordWatchDumpAskedAt_;
        } else {
            if (ranSeconds < kRecordWatchFirstLookSeconds || now - recordWatchCheckedAt_ < kRecordWatchEverySeconds) {
                return;
            }
            recordWatchCheckedAt_ = now;
        }
        gameId = processId_;
    }
    if (!settings.recordMatches || settings.executablePath.empty() || clips::busy()) {
        return;
    }
    const std::filesystem::path csgoFolder = std::filesystem::u8path(settings.executablePath).parent_path() / "csgo";
    const auto fileNow = std::filesystem::file_time_type::clock::now();

    // The console the game was asked to write down a moment ago.
    if (readDump) {
        const bool found = log_console_lines_about_recording(csgoFolder, fileNow - std::chrono::seconds(dumpAge + 5));
        if (found || dumpAge >= 15) {
            if (!found) {
                log_info("core", "match recordings: the game did not write its console down, so its own "
                                 "reason is not known");
            }
            std::lock_guard<std::recursive_mutex> lock(stateMutex_);
            recordWatchDumpAskedAt_ = 0;
        }
        return;
    }

    const std::filesystem::path recording =
        recording_made_since(csgoFolder / kRecordingsFolder, fileNow - std::chrono::seconds(ranSeconds + 5));
    if (!recording.empty()) {
        int stops = 0;
        {
            std::lock_guard<std::recursive_mutex> lock(stateMutex_);
            recordWatchSeen_ = true;
            stops = recordWatchStops_;
        }
        log_info("core", "match recordings: this game is recording to " + recording.filename().u8string() +
                             (stops > 0 ? " (after " + std::to_string(stops) + " recording(s) that never became a "
                                                                                 "file were stopped)"
                                        : ""));
        return;
    }

    // No file. A recording that never became one is stopped, so the next ask
    // starts a fresh one.
    int stops = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(stateMutex_);
        if (recordWatchStoppedAt_ > 0 && now - recordWatchStoppedAt_ < kRecordWatchStopGapSeconds) {
            return;
        }
        stops = recordWatchStops_;
    }
    const bool firstTime = stops == 0;
    if (firstTime && send_console_text(gameId, "condump\n", 300) != ConsoleSend::Accepted) {
        return;   // no window yet, or busy loading: looked at again in 20 seconds
    }
    if (send_console_text(gameId, "stop\n", 300) != ConsoleSend::Accepted) {
        return;
    }
    {
        std::lock_guard<std::recursive_mutex> lock(stateMutex_);
        recordWatchStoppedAt_ = now;
        ++recordWatchStops_;
        if (firstTime) {
            recordWatchDumpAskedAt_ = now;
        }
    }
    if (stops < 3 || stops % 10 == 0) {
        log_warn("core", "match recordings: this game has been open for " + std::to_string(ranSeconds) +
                             " seconds and has made no recording file, so it was sent \"stop\"; the next ask "
                             "between rounds starts a new recording");
    }
}

}  // namespace cs
