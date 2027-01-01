// Makes highlight clips on the player's PC, hidden: picks the moment, films
// it, puts it together. What other files may use from here is listed in
// clip_maker.hpp.

#include "csgo_project/clip_maker.hpp"
#include "csgo_project/clip_end_before_film.hpp"
#include "csgo_project/montage_hold_after_film.hpp"

#include "csgo_project/game_launch.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/launcher_log.hpp"
#include "csgo_project/montage_reload_wait.hpp"
#include "csgo_project/recording_reader_words.hpp"
#include "csgo_project/settings_put_back.hpp"

#ifdef _WIN32
#include <windows.h>
#include <objbase.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <winioctl.h>
#else
// For run_hidden off Windows, which only the tests use.
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace cs {
namespace clips {

namespace {

constexpr int kFramesPerSecond = 60;
// The longest the game is given to open, find the highlight and film it.
constexpr int kFilmingSeconds = 900;
// The picture the clip is filmed and saved at.
constexpr int kWidth = 1920;
constexpr int kHeight = 1080;
// Where the filming window is put: far off the bottom right of any screen.
// Positive on purpose: the game ignores a start-up value that begins with a
// minus sign.
constexpr int kOffScreen = 30000;
// How good each filmed picture is, 1 to 100. The game's own default is 50,
// which is what made the first clips look fuzzy and blocky.
constexpr int kPictureQuality = 95;

// The parts of the finished video, in seconds.
constexpr double kIntroSeconds = 2.4;   // the title card, up to the cut into the highlight
constexpr double kWipeSeconds = 0.8;    // the blue panel crossing the picture over that cut
// The blue panel (assets\clip\intro_wipe.png, drawn by tools\make_clip_assets.py):
// how wide it is, and how far left of the picture its left edge sits at the
// moment it covers everything. The cut happens at exactly that moment.
constexpr int kWipeWidth = 3640;
constexpr int kWipeCoverAt = 1005;
// How far into assets\clip\intro_whoosh.wav its loudest moment is. That
// moment is lined up with the cut.
constexpr double kWhooshPeak = 0.62;
// The title card is this many pictures stacked in one tall PNG (clipCard.ts).
constexpr int kCardLayers = 3;
constexpr double kOutroHold = 2.4;      // the CS:GO Project card at the end
constexpr double kSweepLead = 0.35;     // the sweep starts this long before the highlight ends
constexpr double kSweepSeconds = 0.6;   // how long the sweep takes to cross

// A highlight is filmed in pieces when its kills are far apart (6 Oct 2026).
// The longest all the pieces together may run, and how long the launcher
// waits for the game to jump from one piece to the next.
constexpr int kLongestClipSeconds = 90;
constexpr int kJumpWaitSeconds = 90;

// Skins are painted by the game on a background thread, one item at a time,
// and only start once the game has landed after a jump through the recording.
// Filming straight after the jump showed plain weapons for the first part of
// a clip (Overpass 4k: the USP-S was plain for the first 0.6 seconds), and
// longer in busy matches (10 Oct 2026). So the game now lands well before the
// highlight and plays that stretch slowly, which gives the painting real time
// to finish, then plays the last second at normal speed so the sound has
// settled before filming starts. All in recording ticks (128 a second).
constexpr long long kLandBeforeTicks = 448;    // land 3.5 seconds before the piece
constexpr long long kNormalSpeedTicks = 128;   // the last second before filming at normal speed
// How slowly that stretch is played. 0.2 turns the 2.5 seconds into about
// 12 seconds of waiting. After a jump between two pieces most skins are
// already painted, so that stretch is only slowed to half speed.
constexpr const char* kFirstSlowSpeed = "0.2";
constexpr const char* kLaterSlowSpeed = "0.5";
// Montage footage with layers pauses the recording after each landing until
// the launcher sees this line in the game's console and lets it carry on a
// few real seconds later, so the skins are painted (12 Dec 2026, see
// "HOLD WHILE THE SKINS ARE PAINTED" in clip_maker_montage.inc).
constexpr const char* kMontageHoldMark = "CS_MONTAGE_HOLD";
// How long each hold lasts. The first in a freshly started game is the
// longest: nothing is painted yet.
constexpr int kMontageHoldFirstSeconds = 8;
constexpr int kMontageHoldSeconds = 3;
// Recordings of one match: a second recording that starts within this long
// of the first one ending is the same match carried on (the player rejoined,
// or the recording was started again).
constexpr long long kSameMatchGapSeconds = 5 * 60;
// A game that put its recording aside at start-up is asked again this often,
// at most this many times (see playback_news in the header). 10 Oct 2026.
constexpr int kAskAgainSeconds = 5;
constexpr int kMostAsks = 30;
// How long the game is left to play a put-aside recording by itself before it
// is asked (11 Oct 2026: our build does play it, once its menu has loaded).
constexpr int kOwnStartSeconds = 60;
// A game whose console can be read but which has not started the recording
// this long after it was started is given up on, with the reason, instead of
// being waited on for the full fifteen minutes.
constexpr int kNeverPlayedSeconds = 360;
// How long a filming game that is already open is given to say it is playing
// the recording again for the next layer before it is started fresh (29 Nov
// 2026). Once its console says it is playing, it has the usual time to film.
constexpr int kReusedPlaySeconds = 90;
}  // namespace

// For the tests on Linux, which have no game window to send to (29 Nov 2026).
std::string (*g_filmConsoleForTests)(unsigned long processId, const std::string& text) = nullptr;

namespace {
constexpr std::size_t kMostParts = 4;

const char* const kFilmCfgName = "csgo_project_clip";
const char* const kSettingsFolder = "_settings";
const char* const kMutedMarker = "sound_was_muted.txt";
// The cleaned copy of a recording that holds commands the filming game must
// not run (see clean_recording), inside the settings folder. The script that
// films it sits beside it under the same name.
const char* const kCleanedName = "filming";

std::mutex g_mutex;
Status g_status;
std::atomic<bool> g_busy{false};
// Set by stop_filming() when the launcher is closing (11 Oct 2026): the
// filming game is closed and nothing more is started. Set back at each start.
std::atomic<bool> g_stopFilming{false};

// The running clip's Request::onDone (19 Nov 2026), under g_mutex. Taken and
// run once when the status first becomes "done"; dropped when it fails.
std::function<void()> g_onDone;

// THE MONTAGE MAKER (28 Nov 2026): while montage footage is being filmed, the
// filming code's progress goes to the montage's own status and the clip's
// status is left exactly as it was. Both under g_mutex.
std::atomic<bool> g_montageRunning{false};
// 29 Nov 2026: a film list is going (montage_queue_start). Between its
// recordings nothing is filming, but a highlight clip must still wait.
std::atomic<bool> g_montageQueueRunning{false};
MontageStatus g_montageStatus;

// Sets what the page shows about the clip being made.
void set_status(const std::string& state, const std::string& message, const std::string& file = std::string(),
                int percent = 0)
{
    if (g_montageRunning.load()) {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_montageStatus.state = state;
        g_montageStatus.message = message;
        g_montageStatus.percent = percent;
        return;
    }
    std::function<void()> done;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_status.state = state;
        g_status.message = message;
        g_status.file = file;
        g_status.percent = percent;
        if (state == "done") {
            done.swap(g_onDone);
        } else if (state == "failed") {
            g_onDone = nullptr;
        }
    }
    if (done) {
        try {
            done();
        } catch (...) {
        }
    }
}

// A file name the way path::string() gives it, or empty when it cannot (10 Nov
// 2026 sweep). On Windows string() throws for a name with letters the PC's own
// code page does not have -- a clip renamed with an emoji, say -- and one such
// file used to make every clip lookup in the folder fail. Callers that only
// ever compare names they made themselves skip such a file instead.
std::string narrow_name_or_empty(const std::filesystem::path& name)
{
    try {
        return name.string();
    } catch (...) {
        return std::string();
    }
}

std::string map_name(const std::string& map)
{
    std::string name;
    for (const char c : map) {
        if (c == '/' || c == '\\') {
            name.clear();
        } else if (std::isalnum(static_cast<unsigned char>(c)) || c == '_') {
            name.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
    }
    return name;
}

// "2026-10-04_21-05_de_mirage" -> when it was started (this PC's clock) and
// the map. False for a file that is not one of ours.
bool parse_recording_name(const std::string& stem, long long& startedAt, std::string& map)
{
    int year = 0, month = 0, day = 0, hour = 0, minute = 0;
    int used = 0;
    if (std::sscanf(stem.c_str(), "%4d-%2d-%2d_%2d-%2d_%n", &year, &month, &day, &hour, &minute, &used) != 5 ||
        used <= 0 || static_cast<std::size_t>(used) >= stem.size()) {
        return false;
    }
    std::tm when{};
    when.tm_year = year - 1900;
    when.tm_mon = month - 1;
    when.tm_mday = day;
    when.tm_hour = hour;
    when.tm_min = minute;
    when.tm_isdst = -1;
    const std::time_t at = std::mktime(&when);
    if (at == static_cast<std::time_t>(-1)) {
        return false;
    }
    startedAt = static_cast<long long>(at);
    map = stem.substr(static_cast<std::size_t>(used));
    return true;
}

std::string seconds_text(double seconds)
{
    char text[32];
    std::snprintf(text, sizeof(text), "%.3f", seconds);
    return text;
}

std::string trimmed(const std::string& text)
{
    std::size_t from = 0;
    std::size_t to = text.size();
    while (from < to && std::isspace(static_cast<unsigned char>(text[from]))) {
        ++from;
    }
    while (to > from && std::isspace(static_cast<unsigned char>(text[to - 1]))) {
        --to;
    }
    return text.substr(from, to - from);
}

std::string read_file(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

bool write_file(const std::filesystem::path& path, const std::string& bytes)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    return static_cast<bool>(out);
}

// ---- clip names (7 Oct 2026) ------------------------------------------
//
// cs_clips\_settings\clip_names.txt: one line per clip, "file name <tab>
// recording it was filmed from <tab> round".
const char* const kNamesFile = "clip_names.txt";
std::mutex g_namesMutex;
// The video being made right now (its file is there but not finished), so
// the Clips page leaves it out until it is done. Guarded by g_namesMutex.
std::string g_makingFile;

struct NamedClip {
    std::string file;
    std::string recording;
    long long round = 0;
};

// Reads the names players gave their clips.
std::vector<NamedClip> read_names(const std::filesystem::path& clipsFolder)
{
    std::vector<NamedClip> names;
    std::istringstream lines(read_file(clipsFolder / kSettingsFolder / kNamesFile));
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const std::size_t first = line.find('\t');
        const std::size_t second = first == std::string::npos ? first : line.find('\t', first + 1);
        if (first == std::string::npos || second == std::string::npos || first == 0) {
            continue;
        }
        NamedClip clip;
        clip.file = line.substr(0, first);
        clip.recording = line.substr(first + 1, second - first - 1);
        clip.round = std::strtoll(line.c_str() + second + 1, nullptr, 10);
        names.push_back(std::move(clip));
    }
    return names;
}

bool write_names(const std::filesystem::path& clipsFolder, const std::vector<NamedClip>& names)
{
    std::error_code ec;
    std::filesystem::create_directories(clipsFolder / kSettingsFolder, ec);
    std::string text;
    for (const NamedClip& clip : names) {
        text += clip.file + "\t" + clip.recording + "\t" + std::to_string(clip.round) + "\n";
    }
    return write_file(clipsFolder / kSettingsFolder / kNamesFile, text);
}

// A file name nobody is using yet: "<title>.mp4", then "<title> (2).mp4"...
// Call with g_namesMutex held.
std::string free_name(const std::filesystem::path& clipsFolder, const std::vector<NamedClip>& names,
                      const std::string& title)
{
    for (int number = 1; number < 1000; ++number) {
        const std::string file = number == 1 ? title + ".mp4" : title + " (" + std::to_string(number) + ").mp4";
        std::error_code ec;
        bool taken = std::filesystem::exists(clipsFolder / file, ec);
        for (const NamedClip& clip : names) {
            taken = taken || clip.file == file;
        }
        if (!taken) {
            return file;
        }
    }
    return title + " " + std::to_string(static_cast<long long>(std::time(nullptr))) + ".mp4";
}

// The name a clip of this recording and round is saved under: the one it
// already has when it has been made before (making it again replaces it),
// otherwise a new one from its title. The name is written to the list
// straight away so nothing else takes it while the video is being made.
std::string name_for_clip(const std::filesystem::path& clipsFolder, const std::string& title,
                          const std::string& recording, long long round)
{
    std::lock_guard<std::mutex> lock(g_namesMutex);
    std::vector<NamedClip> names = read_names(clipsFolder);
    for (const NamedClip& clip : names) {
        if (clip.recording == recording && clip.round == round) {
            g_makingFile = clip.file;
            return clip.file;
        }
    }
    // Names whose video is gone (deleted by hand, or one that could not be
    // made) are let go, so their names can be used again.
    std::error_code ec;
    names.erase(std::remove_if(names.begin(), names.end(),
                               [&clipsFolder, &ec](const NamedClip& clip) {
                                   return !std::filesystem::exists(clipsFolder / clip.file, ec);
                               }),
                names.end());
    NamedClip clip;
    clip.file = free_name(clipsFolder, names, title);
    clip.recording = recording;
    clip.round = round;
    names.push_back(clip);
    write_names(clipsFolder, names);
    g_makingFile = clip.file;
    return clip.file;
}

// A file's last change as unix seconds, or 0.
long long written_at(const std::filesystem::path& file)
{
    std::error_code ec;
    const auto written = std::filesystem::last_write_time(file, ec);
    if (ec) {
        return 0;
    }
    const auto ago = std::chrono::duration_cast<std::chrono::seconds>(
        std::filesystem::file_time_type::clock::now() - written);
    return static_cast<long long>(std::time(nullptr)) - static_cast<long long>(ago.count());
}

}  // namespace

bool filmed_picture(const std::filesystem::path& path)
{
    const std::filesystem::path ending = path.extension();
    return ending == ".jpg" || ending == ".tga";
}

double tga_picture_bytes(int width, int height)
{
    return static_cast<double>(width) * static_cast<double>(height) * 3.0 + 1024.0;
}

namespace {

#ifdef _WIN32
// Whether the drive a folder is on is solid state: no penalty for jumping
// about on it, as a spinning disk has. Asked of Windows; false whenever it
// cannot say, so a drive it is unsure of keeps the JPEG pictures it always had.
bool drive_is_solid_state(const std::filesystem::path& folder)
{
    wchar_t mount[MAX_PATH] = {};
    wchar_t volume[MAX_PATH] = {};
    if (!GetVolumePathNameW(folder.wstring().c_str(), mount, MAX_PATH) ||
        !GetVolumeNameForVolumeMountPointW(mount, volume, MAX_PATH)) {
        return false;
    }
    // "\\?\Volume{...}\" without its last backslash names the volume itself.
    std::wstring device = volume;
    if (!device.empty() && device.back() == L'\\') {
        device.pop_back();
    }
    // No read or write access is asked for, so no administrator rights are needed.
    const HANDLE handle = CreateFileW(device.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0,
                                      nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return false;
    }
    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceSeekPenaltyProperty;
    query.QueryType = PropertyStandardQuery;
    DEVICE_SEEK_PENALTY_DESCRIPTOR answer{};
    DWORD got = 0;
    const BOOL asked = DeviceIoControl(handle, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), &answer,
                                       sizeof(answer), &got, nullptr);
    CloseHandle(handle);
    return asked && got >= sizeof(answer) && !answer.IncursSeekPenalty;
}
#else
bool drive_is_solid_state(const std::filesystem::path&)
{
    return false;
}
#endif

}  // namespace

std::string film_picture_ending(const std::filesystem::path& folder, double tgaBytes, std::string& why)
{
    // For the tests, which have no drive to ask about: "jpg" or "tga".
    if (const char* forced = std::getenv("CS_FILM_PICTURES")) {
        const std::string asked = forced;
        if (asked == "jpg" || asked == "tga") {
            why = "chosen by CS_FILM_PICTURES";
            return asked;
        }
    }
    std::error_code ec;
    const std::filesystem::space_info disk = std::filesystem::space(folder, ec);
    const double spare = ec || disk.available == static_cast<std::uintmax_t>(-1) ? 0.0
                                                                                  : static_cast<double>(disk.available);
    if (!drive_is_solid_state(folder)) {
        why = "the game's drive is not a solid-state drive, or Windows could not say";
        return "jpg";
    }
    // Room for them all and five gigabytes over, so the PC is never left short.
    const double margin = 5.0 * 1024.0 * 1024.0 * 1024.0;
    if (spare < tgaBytes + margin) {
        why = "about " + std::to_string(static_cast<int>((tgaBytes + margin) / (1024.0 * 1024.0 * 1024.0) + 1.0)) +
              " GB would be needed for them and " +
              std::to_string(static_cast<int>(spare / (1024.0 * 1024.0 * 1024.0))) + " GB is free";
        return "jpg";
    }
    why = "the game's drive is solid state with room for them";
    return "tga";
}

namespace {

int count_frames(const std::filesystem::path& folder)
{
    int frames = 0;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        if (filmed_picture(it->path())) {
            ++frames;
        }
    }
    return frames;
}

// Whether a piece's first picture is there, of either kind.
bool first_picture_there(const std::filesystem::path& folder, const std::string& prefix)
{
    std::error_code ec;
    return std::filesystem::exists(folder / (prefix + "0000.jpg"), ec) ||
           std::filesystem::exists(folder / (prefix + "0000.tga"), ec);
}

// The words that tell the game's movie command which kind of picture to save.
std::string film_picture_words(const std::string& ending, int jpegQuality)
{
    return ending == "tga" ? std::string("tga wav") : "jpg wav jpeg_quality " + std::to_string(jpegQuality);
}

#ifdef _WIN32
std::wstring wide(const std::string& text)
{
    if (text.empty()) {
        return std::wstring();
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

// WHETHER STEAM IS OPEN AND SIGNED IN (11 Oct 2026). The filming game cannot
// start without it: it stops on a "Steam must be running" box, which is kept
// off the screen with the rest of the filming game, so the player saw a box
// flash up and the clip fail with no reason given. Steam writes the number of
// its process and the signed-in account under ActiveProcess; both stay behind
// when Steam is shut down by force, so the process is also looked for.
bool steam_open_and_signed_in()
{
    DWORD pid = 0;
    DWORD user = 0;
    DWORD size = sizeof(pid);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam\\ActiveProcess", L"pid", RRF_RT_REG_DWORD, nullptr,
                     &pid, &size) != ERROR_SUCCESS ||
        pid == 0) {
        return false;
    }
    size = sizeof(user);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam\\ActiveProcess", L"ActiveUser", RRF_RT_REG_DWORD,
                     nullptr, &user, &size) != ERROR_SUCCESS ||
        user == 0) {
        return false;
    }
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process == nullptr) {
        return GetLastError() == ERROR_ACCESS_DENIED;  // there, but not ours to look at
    }
    DWORD code = 0;
    const bool alive = GetExitCodeProcess(process, &code) != 0 && code == STILL_ACTIVE;
    CloseHandle(process);
    return alive;
}

// Where Steam is installed, from the registry. Empty when it is not there.
std::wstring steam_folder_from_registry()
{
    DWORD size = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, nullptr,
                     &size) != ERROR_SUCCESS ||
        size == 0) {
        return std::wstring();
    }
    std::wstring value(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr,
                     value.data(), &size) != ERROR_SUCCESS) {
        return std::wstring();
    }
    while (!value.empty() && value.back() == L'\0') {
        value.pop_back();
    }
    return value;
}

// --- Keeping the filming game out of sight -------------------------------

struct WindowSearch {
    DWORD processId = 0;
    std::vector<HWND> found;
};

BOOL CALLBACK collect_game_windows(HWND window, LPARAM parameter)
{
    WindowSearch* search = reinterpret_cast<WindowSearch*>(parameter);
    DWORD owner = 0;
    GetWindowThreadProcessId(window, &owner);
    if (owner == search->processId && IsWindowVisible(window)) {
        search->found.push_back(window);
    }
    return TRUE;
}

// Moves every window of the filming game off the screen, takes its button
// off the taskbar, and hands the keyboard back if the game took it. Called
// several times a second for as long as the game is open, because the game
// makes its window a while after it starts and may move it again.
void keep_out_of_sight(DWORD processId, HWND giveBackTo, ITaskbarList* taskbar, std::set<HWND>& offTaskbar)
{
    if (processId == 0) {
        return;
    }
    WindowSearch search;
    search.processId = processId;
    EnumWindows(collect_game_windows, reinterpret_cast<LPARAM>(&search));
    for (const HWND window : search.found) {
        RECT place{};
        if (GetWindowRect(window, &place) && (place.left < kOffScreen - 100 || place.top < kOffScreen - 100)) {
            SetWindowPos(window, HWND_BOTTOM, kOffScreen, kOffScreen, 0, 0,
                         SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
        if (taskbar != nullptr && offTaskbar.insert(window).second) {
            taskbar->DeleteTab(window);
        }
    }
    const HWND front = GetForegroundWindow();
    if (front != nullptr) {
        DWORD owner = 0;
        GetWindowThreadProcessId(front, &owner);
        if (owner == processId && giveBackTo != nullptr && IsWindow(giveBackTo)) {
            SetForegroundWindow(giveBackTo);
        }
    }
}

// AN ERROR BOX FROM THE FILMING GAME (11 Oct 2026). When the game stops on
// an error it shows a box and waits for someone to press OK. The filming
// game's windows are kept off the screen, that box included, so nobody can
// press it: on 11 Oct 2026 one sat out of sight for nine minutes, and the
// player only saw another one flash up for a moment. So the boxes are looked
// for and read. Returns the box's title and words, or empty when there is none.
BOOL CALLBACK collect_box_words(HWND child, LPARAM parameter)
{
    wchar_t className[32]{};
    if (GetClassNameW(child, className, 32) > 0 && std::wstring(className) == L"Static") {
        wchar_t words[1024]{};
        if (GetWindowTextW(child, words, 1024) > 0) {
            std::wstring* out = reinterpret_cast<std::wstring*>(parameter);
            if (!out->empty()) {
                out->push_back(L' ');
            }
            out->append(words);
        }
    }
    return TRUE;
}

// Finds an error box of the game, so a hidden game never sits waiting for a
// click nobody can see.
std::string game_error_box(DWORD processId)
{
    if (processId == 0) {
        return std::string();
    }
    WindowSearch search;
    search.processId = processId;
    EnumWindows(collect_game_windows, reinterpret_cast<LPARAM>(&search));
    for (const HWND window : search.found) {
        wchar_t className[32]{};
        if (GetClassNameW(window, className, 32) == 0 || std::wstring(className) != L"#32770") {
            continue;  // only the plain Windows boxes, never the game's own window
        }
        wchar_t title[256]{};
        GetWindowTextW(window, title, 256);
        std::wstring words;
        EnumChildWindows(window, collect_box_words, reinterpret_cast<LPARAM>(&words));
        std::wstring all = title;
        if (!words.empty()) {
            all += (all.empty() ? L"" : L": ") + words;
        }
        if (all.empty()) {
            all = L"a box with no words in it";
        }
        for (wchar_t& c : all) {
            if (c == L'\r' || c == L'\n' || c == L'\t') {
                c = L' ';
            }
        }
        const int size = WideCharToMultiByte(CP_UTF8, 0, all.data(), static_cast<int>(all.size()), nullptr, 0,
                                             nullptr, nullptr);
        std::string out(static_cast<std::size_t>(size > 0 ? size : 0), '\0');
        if (size > 0) {
            WideCharToMultiByte(CP_UTF8, 0, all.data(), static_cast<int>(all.size()), &out[0], size, nullptr, nullptr);
        }
        return out.size() > 400 ? out.substr(0, 400) : out;
    }
    return std::string();
}

// Silences (or un-silences) one program in the Windows volume mixer, on
// every sound output. Returns whether the program's sound was found.
//
// WHY WINDOWS AND NOT THE GAME'S OWN VOLUME: the game's volume setting also
// turns down the sound it saves with the pictures, and the clip needs that
// sound. The Windows mixer only decides what reaches the speakers.
bool set_program_muted(DWORD processId, bool muted)
{
    if (processId == 0) {
        return false;
    }
    bool found = false;
    IMMDeviceEnumerator* enumerator = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                reinterpret_cast<void**>(&enumerator))) ||
        enumerator == nullptr) {
        return false;
    }
    IMMDeviceCollection* devices = nullptr;
    if (SUCCEEDED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices)) && devices != nullptr) {
        UINT deviceCount = 0;
        devices->GetCount(&deviceCount);
        for (UINT d = 0; d < deviceCount; ++d) {
            IMMDevice* device = nullptr;
            if (FAILED(devices->Item(d, &device)) || device == nullptr) {
                continue;
            }
            IAudioSessionManager2* manager = nullptr;
            if (SUCCEEDED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                           reinterpret_cast<void**>(&manager))) &&
                manager != nullptr) {
                IAudioSessionEnumerator* sessions = nullptr;
                if (SUCCEEDED(manager->GetSessionEnumerator(&sessions)) && sessions != nullptr) {
                    int sessionCount = 0;
                    sessions->GetCount(&sessionCount);
                    for (int s = 0; s < sessionCount; ++s) {
                        IAudioSessionControl* control = nullptr;
                        if (FAILED(sessions->GetSession(s, &control)) || control == nullptr) {
                            continue;
                        }
                        IAudioSessionControl2* control2 = nullptr;
                        if (SUCCEEDED(control->QueryInterface(__uuidof(IAudioSessionControl2),
                                                              reinterpret_cast<void**>(&control2))) &&
                            control2 != nullptr) {
                            DWORD owner = 0;
                            if (SUCCEEDED(control2->GetProcessId(&owner)) && owner == processId) {
                                ISimpleAudioVolume* volume = nullptr;
                                if (SUCCEEDED(control->QueryInterface(__uuidof(ISimpleAudioVolume),
                                                                      reinterpret_cast<void**>(&volume))) &&
                                    volume != nullptr) {
                                    if (SUCCEEDED(volume->SetMute(muted ? TRUE : FALSE, nullptr))) {
                                        found = true;
                                    }
                                    volume->Release();
                                }
                            }
                            control2->Release();
                        }
                        control->Release();
                    }
                    sessions->Release();
                }
                manager->Release();
            }
            device->Release();
        }
        devices->Release();
    }
    enumerator->Release();
    return found;
}
#endif  // _WIN32

// Runs a program with no window and waits for it. Returns its exit code, or
// -1 when it could not be started or did not finish in time. `gentle` runs
// it at a low priority so the PC stays quick for whatever else is going on.
int run_hidden(const std::filesystem::path& program, const std::vector<std::string>& arguments,
               const std::filesystem::path& workingDirectory, int timeoutSeconds, bool gentle = false)
{
#ifdef _WIN32
    std::wstring commandLine = L"\"" + program.wstring() + L"\"";
    for (const std::string& argument : arguments) {
        commandLine += L" \"" + wide(argument) + L"\"";
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    std::vector<wchar_t> buffer(commandLine.begin(), commandLine.end());
    buffer.push_back(L'\0');
    const std::wstring directory = workingDirectory.wstring();
    DWORD flags = CREATE_NO_WINDOW;
    if (gentle) {
        flags |= BELOW_NORMAL_PRIORITY_CLASS;
    }
    if (!CreateProcessW(program.wstring().c_str(), buffer.data(), nullptr, nullptr, FALSE, flags, nullptr,
                        directory.empty() ? nullptr : directory.c_str(), &startup, &process)) {
        return -1;
    }
    int result = -1;
    if (WaitForSingleObject(process.hProcess, static_cast<DWORD>(timeoutSeconds) * 1000) == WAIT_OBJECT_0) {
        DWORD code = 0;
        if (GetExitCodeProcess(process.hProcess, &code)) {
            result = static_cast<int>(code);
        }
    } else {
        TerminateProcess(process.hProcess, 1);
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return result;
#else
    // Off Windows (28 Nov 2026): only the tests are ever built this way
    // (tools/run_montage_e2e_test.sh). The same contract as above: run it,
    // wait for it, hand back its exit code, or -1.
    (void)gentle;
    std::vector<std::string> words;
    words.push_back(program.string());
    words.insert(words.end(), arguments.begin(), arguments.end());
    std::vector<char*> argv;
    for (std::string& word : words) {
        argv.push_back(&word[0]);
    }
    argv.push_back(nullptr);
    const std::string directory = workingDirectory.string();
    const pid_t child = fork();
    if (child < 0) {
        return -1;
    }
    if (child == 0) {
        if (!directory.empty() && chdir(directory.c_str()) != 0) {
            _exit(127);
        }
        execv(argv[0], argv.data());
        _exit(127);
    }
    for (int waited = 0; waited < timeoutSeconds * 20; ++waited) {
        int status = 0;
        const pid_t done = waitpid(child, &status, WNOHANG);
        if (done == child) {
            return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        }
        if (done < 0) {
            return -1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    kill(child, SIGKILL);
    waitpid(child, nullptr, 0);
    return -1;
#endif
}

// The folder the player's own game keeps config.cfg and video.txt in: the
// Steam profile folder for this account and this game, or the game's own
// csgo\cfg when there is no such folder. Empty when neither has them.
std::filesystem::path players_cfg_folder(const std::filesystem::path& gameRoot, unsigned long long steamId)
{
    std::error_code ec;
    std::vector<std::filesystem::path> steamFolders;
#ifdef _WIN32
    const std::wstring registered = steam_folder_from_registry();
    if (!registered.empty()) {
        steamFolders.emplace_back(registered);
    }
    steamFolders.emplace_back(L"C:\\Program Files (x86)\\Steam");
#endif
    std::vector<std::string> gameNumbers;
    const std::string own = trimmed(read_file(gameRoot / "steam_appid.txt"));
    if (!own.empty() && std::all_of(own.begin(), own.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        gameNumbers.push_back(own);
    }
    gameNumbers.push_back("730");
    const std::string account = std::to_string(steamId & 0xFFFFFFFFULL);
    for (const std::filesystem::path& steam : steamFolders) {
        for (const std::string& number : gameNumbers) {
            const std::filesystem::path folder = steam / "userdata" / account / number / "local" / "cfg";
            if (std::filesystem::exists(folder / "config.cfg", ec) || std::filesystem::exists(folder / "video.txt", ec)) {
                return folder;
            }
        }
    }
    const std::filesystem::path inGame = gameRoot / "csgo" / "cfg";
    if (std::filesystem::exists(inGame / "config.cfg", ec) || std::filesystem::exists(inGame / "video.txt", ec)) {
        return inGame;
    }
    return std::filesystem::path();
}

// One of the player's kills in the clip's round, as the reader hands it over
// (22 Oct 2026): the recording tick, so it can be placed in the filmed
// pieces, and what the kill was.
struct ClipKill {
    long long tick = 0;
    std::string victim;
    std::string weapon;
    std::string place;
    bool headshot = false;
    bool wallbang = false;
    bool smoke = false;
    bool noscope = false;
    bool blind = false;
    bool air = false;
    bool afterPlant = false;
    bool underdog = false;
    long long hp = 0;
};

// The montage maker's worker (clip_maker_montage.inc): makes each stretch's
// video while the next stretch is being filmed.
struct MontageWork;

// Everything the filming thread needs, handed over in one piece.
struct Job {
    std::filesystem::path launcherDir;
    std::filesystem::path gameRoot;
    std::filesystem::path clipFolder;
    std::filesystem::path vdmPath;
    // The cleaned copy that is filmed in place of the recording, when one
    // was needed. Empty when the recording itself is filmed.
    std::filesystem::path cleanedRecording;
    std::filesystem::path cfgPath;
    std::filesystem::path markerPath;
    std::string clipName;
    // What the finished video is called ("Mirage 4k"), and the recording and
    // round it is of, for the list of names.
    std::string title;
    std::string recordingStem;
    long long round = 0;
    // The filming game's own process number. Everything below is done to
    // THAT game only: if the player starts a match meanwhile, the launcher
    // closes the filming game and opens a new one, and that new one must
    // never be hidden or silenced.
    unsigned long processId = 0;
    int expectedFrames = 0;
    bool introCard = false;
    // For the notes file written beside the finished video (22 Oct 2026,
    // see write_clip_notes): the pieces in the recording's own ticks, how
    // many pictures each piece came to once filmed, the player's name and
    // every kill they made in the round, and what the highlight was.
    std::vector<Piece> pieces;
    std::vector<int> pieceFrames;
    double tickRate = 64.0;
    // Seconds the last picture is held (clip_end_before_film.hpp).
    double endHold = 0.0;
    std::string player;
    unsigned long long steamId = 0;
    std::string mapName;
    std::vector<ClipKill> kills;
    Found found;
    // The names each piece of the highlight is filmed under, in order
    // ("frame" alone when there is one piece; "p1_", "p2_"... when there are
    // several). See piece_prefix().
    std::vector<std::string> prefixes;
    // Starts the filming game once more, the same way as the first time.
    // Returns its process number, or 0 when it could not be started.
    std::function<unsigned long()> startAgain;
    // The game's own console log (it is started with -condebug) and how long
    // that file was before this start, so only this game's lines are read.
    std::filesystem::path consoleLog;
    std::uintmax_t consoleFrom = 0;
    bool consoleWasThere = false;
    // What the game was told to play ("cs_recordings/<name>"), kept so it can
    // be told again when it put the start-up one aside (10 Oct 2026).
    std::string playName;
    // The player's real settings files as they were before the game started.
    std::vector<std::pair<std::filesystem::path, std::string>> remembered;
    // THE MONTAGE MAKER (28 Nov 2026). Everything from here down is only used
    // when `montage` is set; a highlight clip leaves it all as it is.
    bool montage = false;
    // Pictures a second this job is filmed at, and the longest the game is
    // given to open, reach the footage and film it.
    int framesPerSecond = kFramesPerSecond;
    int filmingSeconds = kFilmingSeconds;
    MontageOptions options;
    // Where the finished videos go (csgo\cs_montage), the kills in each
    // stretch (for its name), and the worker that makes the videos.
    std::filesystem::path outFolder;
    std::vector<std::vector<MontageKill>> pieceKills;
    // Every gunshot and reload of the player in the recording (17 Dec 2026),
    // for the frag movie's sound sync.
    std::vector<MontageSound> sounds;
    std::shared_ptr<MontageWork> work;
    // LAYERS (later on 28 Nov 2026). The footage is filmed once for itself
    // and once more for each extra layer, each time by a fresh start of the
    // filming game with that layer's script and settings. `pass` is the one
    // being filmed now; the texts and file name endings are one per pass.
    std::size_t pass = 0;
    std::vector<std::string> passVdm;
    std::vector<std::string> passCfg;
    std::vector<std::string> passSuffix;
    // ONE GAME FOR ALL THE LAYERS (29 Nov 2026). `keepGameOpen` asks for the
    // filming game to be left open (and silent) once this pass is filmed,
    // because another pass follows; `gameKeptOpen` says it was. `reusedGame`
    // says this pass was started by telling that open game to play the
    // recording again: if it does not, the game is closed and started fresh.
    bool keepGameOpen = false;
    bool gameKeptOpen = false;
    bool reusedGame = false;
    // Added to every file's name (the view: " orbit", " third person"...).
    std::string titleExtra;
    // The cleaned copy of the recording is kept between passes.
    bool keepRecording = false;
    // Videos made and stretches kept as pictures in the passes before this
    // one, and why the run stopped early, if it did.
    int madeBefore = 0;
    int keptBefore = 0;
    std::string passFailure;
    // CAMERA PATHS (evening of 28 Nov 2026). Each stretch's camera path
    // (empty when it is filmed through somebody's eyes), the ticks it is
    // filmed from and to, and the picture's size: for the tilt and zoom done
    // to the pictures, and for the camera scripts saved beside the videos.
    std::vector<std::vector<MontageCameraPoint>> cameraPaths;
    std::vector<std::pair<long long, long long>> filmTicks;
    int pictureWidth = 1920;
    int pictureHeight = 1080;
    // MATTES (the green screen and gun layers). What each pass is: 0 a pass
    // whose videos are footage (the footage itself, depth, no players); 3, 4
    // and 5 the plain passes (MontageScript::layer), kept only as working
    // videos. `keepFootage`: the footage pass keeps a working copy too.
    // `finished`: how many finished videos each stretch comes to.
    std::vector<int> passKind;
    bool keepFootage = false;
    int finished = 1;
    // FULL MONTAGE (2 Dec 2026, MontageOptions::output 2). The footage pass's
    // videos in the order they happen, and the name of the one video they are
    // joined into (empty when there is none).
    std::vector<std::filesystem::path> footageVideos;
    std::string joinedName;
    // THE FRAG MOVIE (12 Dec 2026, MontageOptions::output 3). Each stretch's
    // finished footage, depth layer and green screen layer, by stretch, for
    // the edit (clip_maker_movie.inc).
    std::map<std::size_t, std::filesystem::path> footageByIndex;
    std::map<std::size_t, std::filesystem::path> depthByIndex;
    std::map<std::size_t, std::filesystem::path> greenByIndex;
    std::map<std::size_t, std::filesystem::path> xrayByIndex;
    // When the run was asked for, for the line in the log that says where
    // its time went.
    std::chrono::steady_clock::time_point startedAt = std::chrono::steady_clock::now();
    // The kind of picture the game saves while filming: "jpg" or "tga" (see
    // film_picture_ending).
    std::string pictureEnding = "jpg";
#ifdef _WIN32
    HWND giveBackTo = nullptr;
#endif
};

// The montage maker's part in the filming (all in clip_maker_montage.inc).
// How many pictures have been filmed so far, counting those already made
// into videos and deleted; one look at whether a stretch is ready to be made
// into its video; the end of a montage run; and the tidy-up after an
// unexpected error.
int montage_pictures(const Job& job);
void montage_pump(Job& job);
void montage_pass_done(Job& job, const std::string& failure);
void montage_abandon(Job& job);

void put_settings_back(const Job& job)
{
    for (const auto& file : job.remembered) {
        if (read_file(file.first) != file.second) {
            if (write_file(file.first, file.second)) {
                log_warn("core", "clip: filming changed " + file.first.u8string() + "; it was put back as it was");
            } else {
                log_warn("core", "clip: filming changed " + file.first.u8string() + " and it could not be put back");
            }
        }
    }
}

// The pictures and sound of an earlier try, cleared before trying again.
// The title card (intro.png) stays.
void clear_pictures(const std::filesystem::path& folder)
{
    std::error_code ec;
    std::vector<std::filesystem::path> gone;
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string extension = it->path().extension().string();
        if (extension == ".jpg" || extension == ".tga" || extension == ".wav") {
            gone.push_back(it->path());
        }
    }
    for (const std::filesystem::path& file : gone) {
        std::filesystem::remove(file, ec);
    }
}

std::uintmax_t size_or_zero(const std::filesystem::path& file)
{
    std::error_code ec;
    const std::uintmax_t bytes = std::filesystem::file_size(file, ec);
    return ec ? 0 : bytes;
}

// What the game has written to its console log since `from`, which is moved
// on to the end of what was read. Empty when there is nothing new.
std::string console_since(const std::filesystem::path& log, std::uintmax_t& from)
{
    if (log.empty()) {
        return std::string();
    }
    const std::uintmax_t size = size_or_zero(log);
    if (size < from) {
        from = 0;  // the file was started again
    }
    if (size == from) {
        return std::string();
    }
    std::ifstream in(log, std::ios::binary);
    if (!in) {
        return std::string();
    }
    in.seekg(static_cast<std::streamoff>(from));
    const std::uintmax_t most = 1024 * 1024;
    std::string text(static_cast<std::size_t>(std::min(size - from, most)), '\0');
    in.read(&text[0], static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<std::size_t>(std::max<std::streamsize>(0, in.gcount())));
    from += text.size();
    return text;
}

#ifdef _WIN32
struct FilmWindowSearch {
    DWORD processId = 0;
    HWND found = nullptr;
};

BOOL CALLBACK find_film_window(HWND window, LPARAM parameter)
{
    FilmWindowSearch* search = reinterpret_cast<FilmWindowSearch*>(parameter);
    DWORD owner = 0;
    GetWindowThreadProcessId(window, &owner);
    if (owner != search->processId) {
        return TRUE;
    }
    char className[32]{};
    if (GetClassNameA(window, className, static_cast<int>(sizeof(className))) > 0 &&
        std::string(className) == "Valve001") {
        search->found = window;
        return FALSE;
    }
    return TRUE;
}
#endif

// Hands one line of console text to the filming game through its window, the
// same way the launcher tells an open game to join a match (game_launch.cpp).
// "sent", "no window yet", "refused" or "no answer".
std::string send_to_film_console(unsigned long processId, const std::string& text)
{
#ifdef _WIN32
    FilmWindowSearch search;
    search.processId = static_cast<DWORD>(processId);
    EnumWindows(find_film_window, reinterpret_cast<LPARAM>(&search));
    if (search.found == nullptr) {
        return "no window yet";
    }
    std::string buffer = text;
    COPYDATASTRUCT data{};
    data.dwData = 0;
    data.cbData = static_cast<DWORD>(buffer.size() + 1);
    data.lpData = &buffer[0];
    DWORD_PTR answer = 0;
    if (SendMessageTimeoutA(search.found, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data), SMTO_NORMAL, 1500,
                            &answer) == 0) {
        return "no answer";
    }
    return answer != 0 ? "sent" : "refused";
#else
    return g_filmConsoleForTests != nullptr ? g_filmConsoleForTests(processId, text) : std::string("no window yet");
#endif
}

// What the filming game wrote to its console, put in the launcher's log.
// The game closes without a word when it gives up, so this is the only
// account of why (6 Oct 2026).
void note_console(const Job& job)
{
    std::error_code ec;
    if (job.consoleLog.empty() || !std::filesystem::exists(job.consoleLog, ec)) {
        log_warn("core", "clip: the game left no console log to say why");
        return;
    }
    std::ifstream in(job.consoleLog, std::ios::binary);
    const std::uintmax_t size = size_or_zero(job.consoleLog);
    std::uintmax_t from = job.consoleFrom <= size ? job.consoleFrom : 0;
    const std::uintmax_t most = 64 * 1024;
    if (size - from > most) {
        from = size - most;
    }
    in.seekg(static_cast<std::streamoff>(from));
    std::ostringstream text;
    text << in.rdbuf();
    const std::string all = text.str();
    write_file(job.markerPath.parent_path() / "last_failed_filming_console.txt", all);
    std::vector<std::string> lines;
    std::istringstream split(all);
    std::string line;
    while (std::getline(split, line)) {
        line = trimmed(line);
        if (!line.empty()) {
            lines.push_back(line.size() > 300 ? line.substr(0, 300) : line);
        }
    }
    if (lines.empty()) {
        log_warn("core", "clip: the game wrote nothing to its console before it closed");
        return;
    }
    const std::size_t first = lines.size() > 30 ? lines.size() - 30 : 0;
    log_warn("core", "clip: the last " + std::to_string(lines.size() - first) + " lines the game wrote before it closed:");
    for (std::size_t i = first; i < lines.size(); ++i) {
        log_warn("core", "clip:   " + lines[i]);
    }
}

// How much of a piece's sound came before its first picture (see the header),
// written to the log either way so a clip that still sounds wrong can be
// traced. `number` is the piece, counted from 1.
double note_sound_lead(const std::filesystem::path& sound, int frames, std::size_t number)
{
    const double soundSeconds = wav_seconds(sound);
    const double pictureSeconds = static_cast<double>(frames) / kFramesPerSecond;
    const double lead = sound_lead_seconds(soundSeconds, frames, kFramesPerSecond);
    log_info("core", "clip: piece " + std::to_string(number) + " has " + seconds_text(pictureSeconds) +
                         " seconds of pictures and " + seconds_text(soundSeconds) + " seconds of sound" +
                         (lead > 0.0 ? "; the extra " + seconds_text(lead) +
                                           " is taken off the start of the sound so the two line up"
                                     : std::string()));
    return lead;
}

// A highlight filmed in one piece: when its sound runs longer than its
// pictures, the extra is taken off the start, the same as for pieces.
void line_up_single_sound(const Job& job, const std::filesystem::path& encoder, int frames)
{
    std::error_code ec;
    const std::filesystem::path sound = job.clipFolder / "frame.wav";
    if (!std::filesystem::exists(sound, ec) || !std::filesystem::exists(encoder, ec)) {
        return;
    }
    const double lead = note_sound_lead(sound, frames, 1);
    if (lead <= 0.0) {
        return;
    }
    const std::vector<std::pair<std::string, int>> one = {{"frame.wav", frames}};
    const int code = run_hidden(encoder, join_sound_arguments(one, {lead}, kFramesPerSecond, "frame_lined_up.wav"),
                                job.clipFolder, 300, true);
    const std::filesystem::path linedUp = job.clipFolder / "frame_lined_up.wav";
    if (code != 0 || !std::filesystem::exists(linedUp, ec)) {
        log_warn("core", "clip: the sound could not be lined up (ffmpeg ended with " + std::to_string(code) +
                             "); it is used as the game saved it");
        std::filesystem::remove(linedUp, ec);
        return;
    }
    std::filesystem::remove(sound, ec);
    std::filesystem::rename(linedUp, sound, ec);
}

// Several pieces filmed one after another become one run of pictures
// (frame0000.jpg, frame0001.jpg...) and one sound file (frame.wav), which is
// what the video is made from. Returns how many pictures there are.
int join_pieces(const Job& job, const std::filesystem::path& encoder, std::vector<int>& pieceFrames)
{
    std::error_code ec;
    int next = 0;
    pieceFrames.clear();
    bool anySound = false;
    std::vector<std::pair<std::string, int>> sounds;
    std::vector<double> leads;
    for (const std::string& prefix : job.prefixes) {
        std::vector<std::pair<long long, std::filesystem::path>> pictures;
        for (std::filesystem::directory_iterator it(job.clipFolder, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = it->path().filename().string();
            if (!filmed_picture(it->path()) || name.compare(0, prefix.size(), prefix) != 0) {
                continue;
            }
            const std::string number = name.substr(prefix.size(), name.size() - prefix.size() - 4);
            if (number.empty() || number.size() > 9 ||
                !std::all_of(number.begin(), number.end(), [](char c) { return c >= '0' && c <= '9'; })) {
                continue;
            }
            pictures.emplace_back(std::atoll(number.c_str()), it->path());
        }
        std::sort(pictures.begin(), pictures.end());
        int count = 0;
        for (const auto& picture : pictures) {
            char name[32];
            // The same kind of picture as filmed (".jpg" or ".tga").
            std::snprintf(name, sizeof(name), "frame%04d%s", next, picture.second.extension().string().c_str());
            std::filesystem::rename(picture.second, job.clipFolder / name, ec);
            if (ec) {
                log_warn("core", "clip: a picture could not be put in order: " + picture.second.filename().u8string());
                return next;
            }
            ++next;
            ++count;
        }
        pieceFrames.push_back(count);
        if (count > 0) {
            const bool sound = std::filesystem::exists(job.clipFolder / (prefix + ".wav"), ec);
            anySound = anySound || sound;
            sounds.emplace_back(sound ? prefix + ".wav" : std::string(), count);
            leads.push_back(sound ? note_sound_lead(job.clipFolder / (prefix + ".wav"), count, sounds.size()) : 0.0);
        }
    }
    if (anySound && std::filesystem::exists(encoder, ec)) {
        const int code = run_hidden(encoder, join_sound_arguments(sounds, leads, kFramesPerSecond, "frame.wav"),
                                    job.clipFolder, 300, true);
        if (code != 0) {
            log_warn("core", "clip: the sound of the pieces could not be joined (ffmpeg ended with " +
                                 std::to_string(code) + "), so the clip has none");
            std::filesystem::remove(job.clipFolder / "frame.wav", ec);
        }
    }
    return next;
}

// THE NOTES FILE (22 Oct 2026). Beside every finished clip ("Mirage 4k.mp4")
// goes "Mirage 4k.json": the player's name, the map, and every kill in the
// clip with the second of the video it happens at and what it was (weapon,
// headshot, through smoke...). The Content App reads it, so it knows the
// exact kill times and weapons instead of working them out from the kill
// feed in the picture. Anything else that reads clips can use it too.
//
// A kill's second in the video: the title card (2.4 s) when the clip has
// one, then the pieces before the kill's piece at the length they were
// filmed, then the kill's distance into its own piece at the recording's
// tick rate. Within a tenth of a second or so of the kill feed row.
void write_clip_notes(const Job& job, const std::filesystem::path& video, bool introUsed, int frames)
{
    if (job.pieces.empty() || job.tickRate <= 0.0) {
        return;
    }
    const double lead = introUsed ? kIntroSeconds : 0.0;
    std::vector<double> pieceSeconds;
    double filmed = 0.0;
    for (std::size_t i = 0; i < job.pieces.size(); ++i) {
        double seconds = static_cast<double>(job.pieces[i].toTick - job.pieces[i].fromTick) / job.tickRate;
        if (i < job.pieceFrames.size() && job.pieceFrames[i] > 0) {
            seconds = static_cast<double>(job.pieceFrames[i]) / kFramesPerSecond;
        } else if (job.pieces.size() == 1 && frames > 0) {
            seconds = static_cast<double>(frames) / kFramesPerSecond;
        }
        pieceSeconds.push_back(seconds);
        filmed += seconds;
    }
    const auto round2 = [](double value) { return std::round(value * 100.0) / 100.0; };
    json::Value notes = json::Value::object();
    notes.set("madeBy", "CS:GO Project launcher");
    notes.set("version", 1);
    notes.set("player", job.player);
    notes.set("steamId", job.steamId ? std::to_string(job.steamId) : std::string());
    notes.set("map", job.mapName);
    notes.set("round", job.round);
    notes.set("kind", job.found.kind);
    notes.set("title", job.title);
    notes.set("headline", job.found.title);
    json::Value tags = json::Value::array();
    for (const std::string& tag : job.found.tags) {
        tags.push_back(tag);
    }
    notes.set("tags", tags);
    notes.set("intro", round2(lead));
    notes.set("highlightStart", round2(lead));
    notes.set("highlightEnd", round2(lead + filmed));
    json::Value pieces = json::Value::array();
    double at = lead;
    for (std::size_t i = 0; i < job.pieces.size(); ++i) {
        json::Value piece = json::Value::object();
        piece.set("from", round2(at));
        piece.set("to", round2(at + pieceSeconds[i]));
        piece.set("fromTick", job.pieces[i].fromTick);
        piece.set("toTick", job.pieces[i].toTick);
        pieces.push_back(piece);
        at += pieceSeconds[i];
    }
    notes.set("pieces", pieces);
    json::Value kills = json::Value::array();
    json::Value events = json::Value::array();
    for (const ClipKill& kill : job.kills) {
        double second = -1.0;
        double before = lead;
        for (std::size_t i = 0; i < job.pieces.size(); ++i) {
            const Piece& piece = job.pieces[i];
            if (kill.tick >= piece.fromTick && kill.tick <= piece.toTick) {
                const double into = static_cast<double>(kill.tick - piece.fromTick) / job.tickRate;
                second = before + std::min(into, pieceSeconds[i]);
                break;
            }
            before += pieceSeconds[i];
        }
        if (second < 0.0) {
            continue;  // a kill outside the filmed pieces is not in the video
        }
        kills.push_back(round2(second));
        json::Value event = json::Value::object();
        event.set("t", round2(second));
        event.set("tick", kill.tick);
        event.set("weapon", kill.weapon);
        event.set("victim", kill.victim);
        if (!kill.place.empty()) {
            event.set("place", kill.place);
        }
        event.set("headshot", kill.headshot);
        if (kill.wallbang) event.set("wallbang", true);
        if (kill.smoke) event.set("smoke", true);
        if (kill.noscope) event.set("noscope", true);
        if (kill.blind) event.set("blind", true);
        if (kill.air) event.set("air", true);
        if (kill.afterPlant) event.set("afterPlant", true);
        if (kill.underdog) event.set("underdog", true);
        if (kill.hp > 0) event.set("hp", kill.hp);
        events.push_back(event);
    }
    notes.set("kills", kills);
    notes.set("events", events);
    std::filesystem::path notesPath = video;
    notesPath.replace_extension(".json");
    if (write_file(notesPath, notes.serialize())) {
        log_info("core", "clip: notes written beside the video, " + std::to_string(kills.size()) + " kill(s)");
    } else {
        log_warn("core", "clip: the notes file beside the video could not be written");
    }
}

// After the game has been started: keep it out of sight while it films,
// close it, then make the video. `job` is the safety net's (see
// film_and_finish_safely below), so it can see which game copy is filming.
void film_and_finish(GameProcess& game, GameLaunchSettings settings, Job& job)
{
    std::error_code ec;
    // 28 Nov 2026: a highlight clip is filmed at 60 pictures a second, as it
    // always was; montage footage at whatever was asked for. The pictures are
    // counted through here, because a montage's earlier stretches are made
    // into videos, and their pictures deleted, while the later ones are filmed.
    const int fps = job.framesPerSecond;
    const auto pictures = [&job] { return job.montage ? montage_pictures(job) : count_frames(job.clipFolder); };
#ifdef _WIN32
    const bool comReady = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    ITaskbarList* taskbar = nullptr;
    if (comReady) {
        if (FAILED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_ITaskbarList,
                                    reinterpret_cast<void**>(&taskbar))) ||
            taskbar == nullptr || FAILED(taskbar->HrInit())) {
            if (taskbar != nullptr) {
                taskbar->Release();
            }
            taskbar = nullptr;
        }
    }
    std::set<HWND> offTaskbar;
#endif

    const auto filming_game_open = [&game, &job] {
        return game.running() && static_cast<unsigned long>(game.process_id()) == job.processId;
    };

    const auto last_piece_started = [&job] {
        std::error_code exists;
        (void)exists;
        return job.prefixes.size() <= 1 || first_picture_there(job.clipFolder, job.prefixes.back());
    };
    const int pieces = static_cast<int>(std::max<std::size_t>(1, job.prefixes.size()));

    // How long each part takes, for the one line in the log that says where
    // a clip's time went (7 Oct 2026).
    const auto clockStart = std::chrono::steady_clock::now();
    auto clockFirstPicture = clockStart;
    bool sawFirstPicture = false;
    const auto seconds_between = [](std::chrono::steady_clock::time_point from, std::chrono::steady_clock::time_point to) {
        return std::chrono::duration<double>(to - from).count();
    };
    bool filmed = false;
    bool stillOpen = false;
    job.gameKeptOpen = false;
    bool startedElsewhere = false;
    bool neverPlayed = false;  // the game was open but never started the recording
    std::string gameError;     // what the game said when it stopped on an error (11 Oct 2026)
    int frames = 0;
    // Two tries. A game that closes itself before filming anything is given
    // one more go, because it costs the player nothing and the launcher's log
    // then holds what the game said both times (6 Oct 2026).
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (attempt > 0) {
            // Never a second try while the launcher is closing (11 Oct 2026:
            // one started as the launcher closed, and the launcher crashed).
            if (g_stopFilming.load()) {
                break;
            }
            clear_pictures(job.clipFolder);
            job.consoleFrom = size_or_zero(job.consoleLog);
            std::this_thread::sleep_for(std::chrono::seconds(2));
            if (game.running()) {
                startedElsewhere = true;  // the player has started the game themselves
                break;
            }
            const unsigned long again = job.startAgain ? job.startAgain() : 0;
            if (again == 0) {
                log_warn("core", "clip: the game could not be started for a second try");
                break;
            }
            job.processId = again;
            // A fresh game this time, whatever the first try was.
            job.reusedGame = false;
            neverPlayed = false;
            gameError.clear();
            stillOpen = false;
            log_info("core", "clip: trying the filming once more");
            set_status("filming", "Trying the filming once more...");
#ifdef _WIN32
            offTaskbar.clear();
#endif
        }

        // Four looks a second. Each one keeps the window away and the sound
        // off; once a second the pictures are counted.
        bool muted = false;
        int quietLooks = 0;  // looks in a row with no new picture
        frames = 0;
        // Until the first picture, the game's console is read to see that it
        // really started the recording (see playback_news in the header).
        std::uintmax_t consoleAt = job.consoleFrom;
        std::string consoleTail;
        bool consoleSeen = false;
        bool playing = false;
        bool putAside = false;
        bool runsItself = false;
        int asks = 0;
        // Holds while the skins are painted (kMontageHoldMark): how many the
        // game has asked for, how many were let go, and since when.
        int holdsAsked = 0;
        int holdsLetGo = 0;
        int holdTries = 0;
        auto holdSince = std::chrono::steady_clock::now();
        auto putAsideAt = std::chrono::steady_clock::now();
        const auto attemptStart = std::chrono::steady_clock::now();
        auto lastAsk = attemptStart;
        for (int look = 0; look < job.filmingSeconds * 4 && filming_game_open() && !g_stopFilming.load(); ++look) {
#ifdef _WIN32
            const DWORD processId = static_cast<DWORD>(job.processId);
            keep_out_of_sight(processId, job.giveBackTo, taskbar, offTaskbar);
            if (comReady && (!muted || look % 8 == 0)) {
                if (set_program_muted(processId, true) && !muted) {
                    muted = true;
                    // So a game closed before its sound is turned back on (a
                    // crash, a power cut) is put right at the next normal start.
                    write_file(job.markerPath, "The filming game was silenced in Windows. This file is removed when "
                                               "its sound is turned back on.\n");
                }
            }
#endif
            if (look % 4 == 3) {
                const int now = pictures();
                quietLooks = now > frames ? 0 : quietLooks + 4;
                frames = now;
                if (job.montage) {
                    montage_pump(job);
                }
                if (frames > 0 && !sawFirstPicture) {
                    sawFirstPicture = true;
                    clockFirstPicture = std::chrono::steady_clock::now();
                }
                // The console is read the whole time (11 Oct 2026; before, only
                // until the recording started playing). The last few hundred
                // letters of the read before are kept, so a line split between
                // two reads is still seen.
                const std::string fresh = console_since(job.consoleLog, consoleAt);
                consoleSeen = consoleSeen || !fresh.empty();
                const std::size_t tailBefore = consoleTail.size();
                const std::string recent = consoleTail + fresh;
                // THE HOLDS (12 Dec 2026): each hold line the game printed
                // since the last read (only lines that start with the mark,
                // so a command echo is never counted).
                {
                    const std::string mark = kMontageHoldMark;
                    for (std::size_t at = recent.find(mark); at != std::string::npos; at = recent.find(mark, at + 1)) {
                        const bool lineStart = at == 0 || recent[at - 1] == '\n';
                        if (lineStart && at + mark.size() > tailBefore) {
                            if (holdsAsked == holdsLetGo) {
                                holdSince = std::chrono::steady_clock::now();
                                holdTries = 0;
                            }
                            ++holdsAsked;
                        }
                    }
                    if (holdsAsked > holdsLetGo) {
                        const int wait = holdsLetGo == 0 && !job.reusedGame ? kMontageHoldFirstSeconds
                                                                             : kMontageHoldSeconds;
                        if (std::chrono::steady_clock::now() - holdSince >= std::chrono::seconds(wait)) {
                            const std::string answer = send_to_film_console(job.processId, "demo_resume\n");
                            ++holdTries;
                            if (answer == "sent" || holdTries >= 3) {
                                if (answer != "sent") {
                                    log_warn("core", "montage: the game could not be told to carry on after "
                                                     "painting the skins (" + answer + ")");
                                }
                                ++holdsLetGo;
                                holdSince = std::chrono::steady_clock::now();
                                holdTries = 0;
                            }
                        }
                    }
                }
                consoleTail = recent.size() > 512 ? recent.substr(recent.size() - 512) : recent;
                // A game that has stopped on an error is closed at once, not
                // waited on for fifteen minutes behind a box nobody can see.
                gameError = fatal_console_line(recent);
#ifdef _WIN32
                if (gameError.empty()) {
                    gameError = game_error_box(static_cast<DWORD>(job.processId));
                }
#endif
                if (!gameError.empty()) {
                    log_warn("core", "clip: the filming game stopped on an error: " + gameError);
                    break;
                }
                if (frames == 0 && !playing) {
                    const PlaybackNews news = playback_news(recent);
                    const auto clockNow = std::chrono::steady_clock::now();
                    if (news.playing) {
                        playing = true;
                        log_info("core", "clip: the game is playing the recording" +
                                             (asks > 0 ? " (after being asked " + std::to_string(asks + 1) + " times)"
                                                       : std::string()));
                    } else {
                        if (news.putAside && !putAside) {
                            putAside = true;
                            putAsideAt = clockNow;
                            log_info("core", "clip: the game put the recording aside at start-up (\"Deferring playdemo "
                                             "command!\"); it normally plays it once its menu has loaded");
                        }
                        if (news.runsItself && !runsItself) {
                            runsItself = true;
                            log_info("core", "clip: the game is starting the recording it put aside");
                        }
                        if (putAside && !runsItself && asks < kMostAsks && plain_play_name(job.playName) &&
                            clockNow - putAsideAt >= std::chrono::seconds(kOwnStartSeconds) &&
                            clockNow - lastAsk >= std::chrono::seconds(kAskAgainSeconds)) {
                            const std::string answer =
                                send_to_film_console(job.processId, "playdemo " + job.playName + "\n");
                            ++asks;
                            lastAsk = clockNow;
                            if (asks <= 3 || asks % 10 == 0) {
                                log_info("core", "clip: asked the game to play the recording again (" +
                                                     std::to_string(asks) + "): " + answer);
                            }
                        }
                        if (consoleSeen && clockNow - attemptStart >= std::chrono::seconds(kNeverPlayedSeconds)) {
                            neverPlayed = true;
                            break;
                        }
                        // A game that is already open and was only told to
                        // play the recording again does it within seconds;
                        // after a minute and a half it is started fresh.
                        if (job.reusedGame && clockNow - attemptStart >= std::chrono::seconds(kReusedPlaySeconds)) {
                            neverPlayed = true;
                            break;
                        }
                    }
                }
                if (frames == 0) {
                    set_status("filming", "Getting the recording ready in the background...", std::string(), 0);
                } else {
                    const int percent = job.expectedFrames > 0
                                            ? std::min(99, static_cast<int>(100LL * frames / job.expectedFrames))
                                            : 50;
                    set_status("filming",
                               job.montage ? "Filming your footage in the background..."
                                           : "Filming your highlight in the background...",
                               std::string(), percent);
                }
                // Done when the pictures have stopped coming and the last
                // piece has been reached: after two seconds if all the
                // expected ones are there, after eight if not.
                const bool lastStarted = frames > 0 && last_piece_started();
                if (lastStarted && ((frames + 2 * pieces >= job.expectedFrames && quietLooks >= 8) ||
                                    (frames >= fps && quietLooks >= 32))) {
                    filmed = true;
                    break;
                }
                // Between two pieces the game jumps ahead in the recording
                // and no pictures come for a moment. If the next piece never
                // starts, the clip is made from what was filmed.
                // (Montage footage jumps from round to round, which takes a slow PC
                // far longer than a jump inside one round, so it gets five minutes.)
                if (!lastStarted && frames >= fps && quietLooks >= (job.montage ? 300 : kJumpWaitSeconds) * 4) {
                    log_warn("core", "clip: the game never reached the next piece of the highlight; the clip is "
                                     "made from the pieces that were filmed");
                    filmed = true;
                    break;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }

        // The game is closed by the launcher, never by the script: its sound
        // has to be turned back on first, or Windows would remember it as
        // silenced and the player's next real game would start with no sound.
        stillOpen = filming_game_open();
        // Another layer follows and this one is filmed: the game is left open
        // and silent, to be told to play the recording again (29 Nov 2026).
        job.gameKeptOpen = job.montage && job.keepGameOpen && filmed && stillOpen && gameError.empty() &&
                           !g_stopFilming.load();
        if (job.gameKeptOpen) {
            frames = pictures();
            break;
        }
#ifdef _WIN32
        if (stillOpen && muted) {
            if (set_program_muted(static_cast<DWORD>(job.processId), false)) {
                std::filesystem::remove(job.markerPath, ec);
            }
        }
#endif
        if (stillOpen && filming_game_open()) {
            game.close_running(settings, 8000);
        }
        frames = pictures();
        if (filmed || frames >= fps) {
            break;
        }
        // Nothing was filmed. Whatever the game said goes in the log.
        log_warn("core", std::string("clip: no frames in ") + job.clipFolder.u8string() +
                             (neverPlayed ? " (the game never started playing the recording)"
                              : stillOpen ? " (the game was still open after fifteen minutes)"
                                          : " (the game closed itself before filming)"));
        note_console(job);
        // The same recording stops the game the same way every time, and a
        // closing launcher starts nothing new.
        if (!gameError.empty() || g_stopFilming.load()) {
            break;
        }
        if (stillOpen && !job.reusedGame) {
            break;  // it had its fifteen minutes; a second try would only take as long again
        }
        if (job.reusedGame) {
            log_warn("core", "montage: the open game did not play the recording again; starting it fresh");
        }
        if (game.running()) {
            startedElsewhere = true;
            break;
        }
    }
#ifdef _WIN32
    if (taskbar != nullptr) {
        taskbar->Release();
    }
    if (comReady) {
        CoUninitialize();
    }
#endif

    // The script must not stay beside the recording: the next time the
    // player watches it, the game would jump and film again.
    std::filesystem::remove(job.vdmPath, ec);
    std::filesystem::remove(job.cfgPath, ec);
    if (!job.cleanedRecording.empty() && !job.keepRecording) {
        std::filesystem::remove(job.cleanedRecording, ec);
    }
    // The console log is only kept when the player had one already. A game
    // left open for the next layer is still writing it, and still has the
    // filming settings in use: both are dealt with when it closes.
    if (!job.gameKeptOpen) {
        if (!job.consoleWasThere && !job.consoleLog.empty()) {
            std::filesystem::remove(job.consoleLog, ec);
        }
        put_settings_back(job);
    }

    if (job.montage) {
        // Montage footage: whatever was filmed is made into its videos, even
        // when the filming stopped early. What stopped it, if anything did,
        // goes with the result.
        std::string failure;
        if (g_stopFilming.load() && !filmed) {
            failure = "The filming was stopped because the launcher was closed.";
        } else if (!gameError.empty()) {
            failure = gameError.find("GetDynamicBaseline") != std::string::npos
                          ? "The game saved this recording without some of the details it needs to play it back."
                          : "The game stopped with an error while filming. It said: " + gameError;
        } else if (!filmed && neverPlayed) {
            failure = "The game opened but would not start playing the recording.";
        } else if (!filmed && stillOpen) {
            failure = "The footage was not all filmed in the time allowed.";
        } else if (!filmed) {
            failure = startedElsewhere ? "The filming was stopped because the game was started."
                                       : "The game closed itself before all the footage was filmed.";
        }
        // Where this pass's time went (the evening of 28 Nov 2026), as a
        // highlight clip has always said: what to speed up next comes from
        // these lines on players' PCs.
        {
            const auto clockEnd = std::chrono::steady_clock::now();
            const double filming = sawFirstPicture ? seconds_between(clockFirstPicture, clockEnd) : 0.0;
            log_info("core", "montage: where the time went in pass " + std::to_string(job.pass + 1) +
                                 " - the game starting and reaching the footage " +
                                 seconds_text(seconds_between(clockStart, sawFirstPicture ? clockFirstPicture : clockEnd)) +
                                 " s, filming " + seconds_text(filming) + " s (" + std::to_string(frames) + " pictures, " +
                                 seconds_text(filming > 0.0 ? frames / filming : 0.0) + " a second)");
        }
        // (Not the end of the run when there are layers still to film:
        // montage_run, below, starts the next one or finishes up.)
        montage_pass_done(job, failure);
        return;
    }

    frames = pictures();
    if (g_stopFilming.load() && !filmed) {
        log_info("core", "clip: the filming was stopped because the launcher is closing");
        set_status("failed", "The filming was stopped because the launcher was closed. Nothing was saved.");
        std::filesystem::remove_all(job.clipFolder, ec);
        g_busy = false;
        return;
    }
    if (!gameError.empty() && frames < fps) {
        set_status("failed",
                   gameError.find("GetDynamicBaseline") != std::string::npos
                       ? "The game saved this match's recording on your PC without some of the details it needs to "
                         "play it back, so it cannot be made into a clip. Matches you join from the launcher from "
                         "now on are recorded in a way that avoids this."
                       : "The game stopped with an error before the highlight was filmed, so the clip was given up "
                         "on. Nothing was saved. It said: " + gameError);
        std::filesystem::remove_all(job.clipFolder, ec);
        g_busy = false;
        return;
    }
    if (!filmed && neverPlayed && frames < fps) {
        set_status("failed", "The game opened but would not start playing the recording, so the clip was given up on. "
                             "Nothing was saved. The launcher's log says what the game reported.");
        std::filesystem::remove_all(job.clipFolder, ec);
        g_busy = false;
        return;
    }
    if (!filmed && stillOpen && frames < fps) {
        set_status("failed", "The highlight was not filmed in fifteen minutes, so the clip was given up on. Nothing was saved.");
        std::filesystem::remove_all(job.clipFolder, ec);
        g_busy = false;
        return;
    }
    if (frames < fps) {
        set_status("failed", startedElsewhere
                                 ? "The filming was stopped because the game was started. Nothing was saved; make the "
                                   "clip again when the game is closed."
                                 : "The game closed itself before the highlight was filmed, and a second try did the "
                                   "same. Nothing was saved. The launcher's log says what the game reported.");
        std::filesystem::remove_all(job.clipFolder, ec);
        g_busy = false;
        return;
    }

    const auto clockFilmed = std::chrono::steady_clock::now();
    const std::filesystem::path encoder = job.launcherDir / "assets" / "tools" / "ffmpeg.exe";
    if (job.prefixes.size() > 1) {
        frames = join_pieces(job, encoder, job.pieceFrames);
        log_info("core", "clip: " + std::to_string(job.prefixes.size()) + " pieces joined into " + std::to_string(frames) +
                             " pictures");
        if (frames < fps) {
            set_status("failed", "The highlight was filmed but its pieces could not be put together. Nothing was saved.");
            std::filesystem::remove_all(job.clipFolder, ec);
            g_busy = false;
            return;
        }
    } else {
        line_up_single_sound(job, encoder, frames);
    }
    if (!std::filesystem::exists(encoder, ec)) {
        set_status("done",
                   "The highlight was filmed as " + std::to_string(frames) +
                       " pictures with its sound, but this launcher has no video encoder to join them into one file.",
                   job.clipFolder.u8string(), 100);
        g_busy = false;
        return;
    }
    set_status("encoding", "Making the video...", std::string(), 0);
    const auto clockVideo = std::chrono::steady_clock::now();
    // Named for what it shows ("Mirage 4k.mp4"); see the names list above.
    const std::filesystem::path oldStyleVideo = job.clipFolder.parent_path() / (job.clipName + ".mp4");
    const std::filesystem::path video =
        job.title.empty() ? oldStyleVideo
                          : job.clipFolder.parent_path() /
                                name_for_clip(job.clipFolder.parent_path(), job.title, job.recordingStem, job.round);
    const bool sound = std::filesystem::exists(job.clipFolder / "frame.wav", ec);
    {
        std::error_code sizeError;
        const auto soundBytes = sound ? std::filesystem::file_size(job.clipFolder / "frame.wav", sizeError) : 0;
        log_info("core", sound ? "clip: the game saved " + std::to_string(static_cast<long long>(soundBytes)) +
                                     " bytes of sound with the pictures"
                               : "clip: the game saved NO sound with the pictures, so the clip has none");
    }
    const std::filesystem::path curtain = job.launcherDir / "assets" / "clip" / "outro_curtain.png";
    const std::filesystem::path logo = job.launcherDir / "assets" / "clip" / "outro_logo.png";
    const bool outro = std::filesystem::exists(curtain, ec) && std::filesystem::exists(logo, ec);
    const std::filesystem::path wipe = job.launcherDir / "assets" / "clip" / "intro_wipe.png";
    const std::filesystem::path whoosh = job.launcherDir / "assets" / "clip" / "intro_whoosh.wav";
    const bool intro = job.introCard && std::filesystem::exists(job.clipFolder / "intro.png", ec) &&
                       std::filesystem::exists(wipe, ec);
    const bool wipeSound = intro && std::filesystem::exists(whoosh, ec);

    bool cardsUsed = true;
    int code = run_hidden(encoder,
                          encoder_arguments(frames, fps, sound, intro ? "intro.png" : "",
                                            intro ? wipe.u8string() : "", wipeSound ? whoosh.u8string() : "",
                                            outro ? curtain.u8string() : "", outro ? logo.u8string() : "",
                                            video.u8string(), job.pictureEnding, job.endHold),
                          job.clipFolder, 1800, true);
    if ((code != 0 || !std::filesystem::exists(video, ec)) && (intro || outro)) {
        // The title card or the end card went wrong. The highlight itself
        // matters more than either, so it is made again without them.
        log_warn("core", "clip: ffmpeg ended with " + std::to_string(code) + " with the cards; trying without them");
        std::filesystem::remove(video, ec);
        cardsUsed = false;
        code = run_hidden(encoder,
                          encoder_arguments(frames, fps, sound, "", "", "", "", "", video.u8string(), job.pictureEnding,
                                            job.endHold),
                          job.clipFolder, 1800, true);
    }
    if (code != 0 || !std::filesystem::exists(video, ec)) {
        set_status("failed", "The highlight was filmed but the video could not be made. The pictures are kept.",
                   job.clipFolder.u8string());
        log_warn("core", "clip: ffmpeg ended with " + std::to_string(code));
        g_busy = false;
        return;
    }
    // The pictures are several hundred megabytes; the video replaces them.
    std::filesystem::remove_all(job.clipFolder, ec);
    // A clip of this same highlight made before the new names is replaced too.
    if (video != oldStyleVideo) {
        std::filesystem::remove(oldStyleVideo, ec);
    }
    set_status("done", "Your clip is ready.", video.u8string(), 100);
    log_info("core", "clip: made " + video.u8string());
    write_clip_notes(job, video, intro && code == 0 && cardsUsed, frames);
    {
        const auto clockDone = std::chrono::steady_clock::now();
        const double filming = seconds_between(clockFirstPicture, clockFilmed);
        log_info("core", "clip: where the time went - the game starting and reaching the highlight " +
                             seconds_text(seconds_between(clockStart, clockFirstPicture)) + " s, filming " +
                             seconds_text(filming) + " s (" + std::to_string(frames) + " pictures, " +
                             seconds_text(filming > 0.0 ? frames / filming : 0.0) + " a second), putting the pieces and " +
                             "sound in order " + seconds_text(seconds_between(clockFilmed, clockVideo)) +
                             " s, making the video " + seconds_text(seconds_between(clockVideo, clockDone)) +
                             " s, in all " + seconds_text(seconds_between(clockStart, clockDone)) + " s");
    }
    g_busy = false;
}

// A whole montage run: the footage, then each extra layer (in
// clip_maker_montage.inc).
void montage_run(GameProcess& game, GameLaunchSettings settings, Job& job);

// The filming thread's safety net (10 Nov 2026). An error escaping a thread
// closes the whole launcher with no message, and film_and_finish had nothing
// to stop one. Now an unexpected error while filming is written to the log,
// the hidden copy of the game is closed if it is still open (its sound turned
// back on first, the same order as a normal finish), the filming files are
// tidied away and the player's settings put back as a normal finish does, the
// clip is marked as failed and "busy" is cleared so the next clip can be made.
// When nothing goes wrong this does nothing at all.
void film_and_finish_safely(GameProcess& game, GameLaunchSettings settings, Job job)
{
    std::string what;
    try {
        if (job.montage) {
            // 28 Nov 2026: montage footage may be filmed several times over,
            // once per layer (clip_maker_montage.inc).
            montage_run(game, settings, job);
            return;
        }
        film_and_finish(game, settings, job);
        return;
    } catch (const std::exception& exception) {
        what = exception.what();
    } catch (...) {
        what = "an unknown error";
    }
    try {
        log_warn("core", "clip: the filming stopped on an unexpected error: " + what);
    } catch (...) {
    }
    // The hidden game copy: only the one this clip started (the player's own
    // game, started meanwhile, is never touched).
    try {
        if (job.processId != 0 && game.running() &&
            static_cast<unsigned long>(game.process_id()) == job.processId) {
#ifdef _WIN32
            const bool comReady = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
            if (comReady) {
                if (set_program_muted(static_cast<DWORD>(job.processId), false)) {
                    std::error_code ec;
                    std::filesystem::remove(job.markerPath, ec);
                }
                CoUninitialize();
            }
#endif
            game.close_running(settings, 8000);
        }
    } catch (...) {
    }
    // The same tidy-up as a normal finish. Each step is safe to repeat.
    try {
        std::error_code ec;
        std::filesystem::remove(job.vdmPath, ec);
        std::filesystem::remove(job.cfgPath, ec);
        if (!job.cleanedRecording.empty()) {
            std::filesystem::remove(job.cleanedRecording, ec);
        }
        if (!job.consoleWasThere && !job.consoleLog.empty()) {
            std::filesystem::remove(job.consoleLog, ec);
        }
        put_settings_back(job);
    } catch (...) {
    }
    if (job.montage) {
        // 28 Nov 2026: a montage run has its own status and its own worker.
        try {
            montage_abandon(job);
        } catch (...) {
        }
    } else try {
        bool alreadyDone = false;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            alreadyDone = g_status.state == "done";  // the video was made; only the notes after it failed
        }
        if (!alreadyDone) {
            set_status("failed", "Something went wrong while the clip was being made, so it was given up on. "
                                 "The launcher's log says what happened.");
        }
    } catch (...) {
    }
    g_busy = false;
}

}  // namespace

// The Steam profile settings folder for this account and this game
// (userdata\<account>\<steam_appid.txt number, then 730>\local\cfg), found
// the same way as players_cfg_folder, but only the profile folder and only
// when it is there: the game's own csgo\cfg is never returned. 24 Dec 2026.
std::filesystem::path steam_profile_cfg_folder(const std::filesystem::path& gameRoot, unsigned long long steamId)
{
#ifdef _WIN32
    if ((steamId & 0xFFFFFFFFULL) == 0) {
        return std::filesystem::path();
    }
    std::error_code ec;
    std::vector<std::filesystem::path> steamFolders;
    const std::wstring registered = steam_folder_from_registry();
    if (!registered.empty()) {
        steamFolders.emplace_back(registered);
    }
    steamFolders.emplace_back(L"C:\\Program Files (x86)\\Steam");
    std::vector<std::string> gameNumbers;
    const std::string own = trimmed(read_file(gameRoot / "steam_appid.txt"));
    if (!own.empty() && std::all_of(own.begin(), own.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        gameNumbers.push_back(own);
    }
    gameNumbers.push_back("730");
    const std::string account = std::to_string(steamId & 0xFFFFFFFFULL);
    for (const std::filesystem::path& steam : steamFolders) {
        for (const std::string& number : gameNumbers) {
            const std::filesystem::path folder = steam / "userdata" / account / number / "local" / "cfg";
            if (std::filesystem::is_directory(folder, ec)) {
                return folder;
            }
        }
    }
#else
    (void)gameRoot;
    (void)steamId;
#endif
    return std::filesystem::path();
}

// The Steam account signed in to Steam on this PC right now, from
// HKCU\Software\Valve\Steam\ActiveProcess\ActiveUser: the account the game
// itself reads its profile folder for. 0 when Steam is not running.
unsigned long long active_steam_account()
{
#ifdef _WIN32
    DWORD value = 0;
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam\\ActiveProcess", L"ActiveUser", RRF_RT_REG_DWORD,
                     nullptr, &value, &size) == ERROR_SUCCESS) {
        return value;
    }
#endif
    return 0;
}

// The recordings of the match that ended at `endedAt` (unix seconds) on `map`,
// newest first.
std::vector<std::filesystem::path> find_recordings(const std::filesystem::path& gameRoot, const std::string& map,
                                                   long long endedAt)
{
    struct Candidate {
        std::filesystem::path path;
        long long startedAt = 0;
        long long writtenAt = 0;
    };
    const std::string wanted = map_name(map);
    std::vector<Candidate> candidates;
    std::error_code ec;
    const std::filesystem::path folder = gameRoot / "csgo" / "cs_recordings";
    const auto fileNow = std::filesystem::file_time_type::clock::now();
    const long long unixNow = static_cast<long long>(std::time(nullptr));
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != ".dem") {
            continue;
        }
        Candidate candidate;
        std::string recordedMap;
        // "_2", "_3": the game carried the recording on into a new file
        // when the player joined again (11 Oct 2026).
        if (!parse_recording_name(it->path().stem().string(), candidate.startedAt, recordedMap) ||
            recording_base_map(recordedMap) != wanted) {
            continue;
        }
        // Started before the match ended (a few minutes' grace for clocks
        // that disagree) and no more than three hours before.
        if (candidate.startedAt > endedAt + 300 || candidate.startedAt < endedAt - 3 * 3600) {
            continue;
        }
        std::error_code fileError;
        const auto written = it->last_write_time(fileError);
        candidate.writtenAt =
            fileError ? candidate.startedAt
                      : unixNow - static_cast<long long>(
                                      std::chrono::duration_cast<std::chrono::seconds>(fileNow - written).count());
        candidate.path = it->path();
        candidates.push_back(std::move(candidate));
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        return a.startedAt != b.startedAt ? a.startedAt > b.startedAt : a.writtenAt > b.writtenAt;
    });
    // The newest is the match. An older one belongs to it too when it stopped
    // only a few minutes before the next one started: the player rejoined,
    // or the game started the recording again part way through.
    std::vector<std::filesystem::path> parts;
    for (const Candidate& candidate : candidates) {
        if (parts.empty()) {
            parts.push_back(candidate.path);
        } else {
            const Candidate& later = *(&candidate - 1);
            if (parts.size() >= kMostParts || candidate.writtenAt < later.startedAt - kSameMatchGapSeconds) {
                break;
            }
            parts.push_back(candidate.path);
        }
    }
    return parts;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::filesystem::path find_recording(const std::filesystem::path& gameRoot, const std::string& map, long long endedAt)
{
    const std::vector<std::filesystem::path> parts = find_recordings(gameRoot, map, endedAt);
    return parts.empty() ? std::filesystem::path() : parts.front();
}

// WHY SOME RECORDINGS CLOSED THE FILMING GAME (7 Oct 2026): a recording keeps
// the commands the player's own game ran during the match, and the game runs
// them again when the recording is played.
bool risky_saved_command(const std::string& command)
{
    static const char* const kRisky[] = {
        "quit", "exit", "disconnect", "connect", "retry", "reconnect", "map", "changelevel", "killserver",
        "playdemo", "timedemo", "stopdemo", "record", "stop", "startmovie", "endmovie", "exec",
        "snd_restart", "host_writeconfig", "host_framerate", "host_timescale"};
    // One saved line can hold several commands with ";" between them. Any
    // risky one among them and the whole line goes.
    std::size_t at = 0;
    while (at <= command.size()) {
        std::size_t end = command.find(';', at);
        if (end == std::string::npos) {
            end = command.size();
        }
        std::size_t from = at;
        while (from < end && (std::isspace(static_cast<unsigned char>(command[from])) || command[from] == '"')) {
            ++from;
        }
        std::string word;
        while (from < end && !std::isspace(static_cast<unsigned char>(command[from])) && command[from] != '"') {
            word.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(command[from]))));
            ++from;
        }
        // Everything the picture settings menu runs starts "mat_"; the
        // "demo_" commands steer the playback itself.
        if (word.compare(0, 4, "mat_") == 0 || word.compare(0, 5, "demo_") == 0) {
            return true;
        }
        for (const char* risky : kRisky) {
            if (word == risky) {
                return true;
            }
        }
        at = end + 1;
    }
    return false;
}

namespace {

// Whether a recording's saved list of the game's tables has lost its details.
// The list is a count of tables (one byte), then for each table its name, a
// count of entries, and for each entry its name and, when one bit says so, a
// length and that many bytes of detail. A sound list always has details in
// the table named "instancebaseline". When that table has entries and none
// of them has any detail, the whole list was saved empty (8 Oct 2026).
bool tables_saved_without_details(const std::string& block)
{
    const std::size_t bits = block.size() * 8;
    std::size_t at = 0;
    bool ok = true;
    const auto read = [&](int count) -> unsigned {
        unsigned value = 0;
        for (int i = 0; i < count; ++i) {
            if (at >= bits) {
                ok = false;
                return 0;
            }
            value |= static_cast<unsigned>((static_cast<unsigned char>(block[at >> 3]) >> (at & 7)) & 1U) << i;
            ++at;
        }
        return value;
    };
    const auto read_name = [&]() {
        std::string name;
        for (;;) {
            const unsigned letter = read(8);
            if (!ok || letter == 0) {
                return name;
            }
            if (name.size() < 4096) {
                name.push_back(static_cast<char>(letter));
            }
        }
    };
    const unsigned tables = read(8);
    for (unsigned table = 0; ok && table < tables; ++table) {
        const std::string name = read_name();
        unsigned entries = read(16);
        unsigned withDetail = 0;
        for (unsigned i = 0; ok && i < entries; ++i) {
            read_name();
            if (read(1) != 0) {
                ++withDetail;
                const unsigned length = read(16);
                at += static_cast<std::size_t>(length) * 8;
            }
        }
        if (!ok || at > bits) {
            return false;
        }
        if (name == "instancebaseline") {
            return entries > 0 && withDetail == 0;
        }
        // The entries the player's own game added, which are skipped.
        if (read(1) != 0) {
            entries = read(16);
            for (unsigned i = 0; ok && i < entries; ++i) {
                read_name();
                if (read(1) != 0) {
                    const unsigned length = read(16);
                    at += static_cast<std::size_t>(length) * 8;
                }
            }
        }
    }
    return false;
}

// --- Reading the starting values out of a recording (11 Oct 2026) ----------

struct BitReader {
    const unsigned char* data;
    std::size_t bits;
    std::size_t at = 0;
    bool ok = true;
    explicit BitReader(const std::string& block)
        : data(reinterpret_cast<const unsigned char*>(block.data())), bits(block.size() * 8)
    {
    }
    unsigned read(int count)
    {
        unsigned value = 0;
        for (int i = 0; i < count; ++i) {
            if (at >= bits) {
                ok = false;
                return 0;
            }
            value |= static_cast<unsigned>((data[at >> 3] >> (at & 7)) & 1U) << i;
            ++at;
        }
        return value;
    }
    std::string name()
    {
        std::string out;
        for (;;) {
            const unsigned letter = read(8);
            if (!ok || letter == 0) {
                return out;
            }
            if (out.size() < 4096) {
                out.push_back(static_cast<char>(letter));
            }
        }
    }
    void skip(std::size_t count)
    {
        at += count;
        if (at > bits) {
            ok = false;
        }
    }
};

bool read_varint(const std::string& text, std::size_t& at, unsigned long long& value)
{
    value = 0;
    for (int shift = 0; shift < 64 && at < text.size(); shift += 7) {
        const unsigned char c = static_cast<unsigned char>(text[at++]);
        value |= static_cast<unsigned long long>(c & 0x7F) << shift;
        if ((c & 0x80) == 0) {
            return true;
        }
    }
    return false;
}

// The few fields of one network message that are wanted: whole numbers and
// blocks of bytes, by field number.
struct MessageFields {
    std::map<int, unsigned long long> numbers;
    std::map<int, std::string> blocks;
};

// Reads the fields of one message in a recording.
bool read_message_fields(const std::string& body, MessageFields& out)
{
    std::size_t at = 0;
    while (at < body.size()) {
        unsigned long long key = 0;
        if (!read_varint(body, at, key)) {
            return false;
        }
        const int field = static_cast<int>(key >> 3);
        switch (key & 7) {
        case 0: {
            unsigned long long value = 0;
            if (!read_varint(body, at, value)) {
                return false;
            }
            out.numbers[field] = value;
            break;
        }
        case 2: {
            unsigned long long length = 0;
            if (!read_varint(body, at, length) || length > body.size() - at) {
                return false;
            }
            out.blocks[field] = body.substr(at, static_cast<std::size_t>(length));
            at += static_cast<std::size_t>(length);
            break;
        }
        case 5:
            at += 4;
            break;
        case 1:
            at += 8;
            break;
        default:
            return false;
        }
    }
    return at == body.size();
}

// One kind of table the server made, and what is known of its entries: the
// name of each, and whether its details have been seen.
struct KnownTable {
    std::string name;
    unsigned maxEntries = 0;
    bool fixedSize = false;
    unsigned fixedBits = 0;
    std::map<unsigned, std::pair<std::string, bool>> entries;
};

// Applies a block of new or changed entries, the way the game sends them.
bool apply_table_entries(const std::string& data, unsigned count, KnownTable& table)
{
    BitReader b(data);
    unsigned entryBits = 1;
    while (entryBits < 31 && (1U << entryBits) < table.maxEntries) {
        ++entryBits;
    }
    if (b.read(1) != 0) {
        return false;  // a packing this code does not read
    }
    std::vector<std::string> history;
    long long index = -1;
    for (unsigned i = 0; i < count; ++i) {
        if (b.read(1) != 0) {
            ++index;
        } else {
            index = b.read(static_cast<int>(entryBits));
        }
        bool named = false;
        std::string name;
        if (b.read(1) != 0) {
            named = true;
            if (b.read(1) != 0) {
                const unsigned from = b.read(5);
                const unsigned length = b.read(5);
                if (from >= history.size()) {
                    return false;
                }
                name = history[from].substr(0, length) + b.name();
            } else {
                name = b.name();
            }
        }
        bool detail = false;
        if (b.read(1) != 0) {
            if (table.fixedSize) {
                b.skip(table.fixedBits);
                detail = true;
            } else {
                const unsigned bytes = b.read(14);
                b.skip(static_cast<std::size_t>(bytes) * 8);
                detail = bytes > 0;
            }
        }
        if (!b.ok || index < 0) {
            return false;
        }
        std::pair<std::string, bool>& entry = table.entries[static_cast<unsigned>(index)];
        if (named) {
            entry.first = name;
            history.push_back(name);
            if (history.size() > 32) {
                history.erase(history.begin());
            }
        }
        entry.second = entry.second || detail;
    }
    return true;
}

// The names in the saved list's table of starting values, and whether any
// entry in the whole list has details.
bool saved_baseline_names(const std::string& block, std::vector<std::string>& names, bool& anyDetail)
{
    BitReader b(block);
    anyDetail = false;
    const unsigned tables = b.read(8);
    for (unsigned table = 0; b.ok && table < tables; ++table) {
        const std::string tableName = b.name();
        const unsigned entries = b.read(16);
        for (unsigned i = 0; b.ok && i < entries; ++i) {
            const std::string entry = b.name();
            if (tableName == "instancebaseline") {
                names.push_back(entry);
            }
            if (b.read(1) != 0) {
                anyDetail = true;
                b.skip(static_cast<std::size_t>(b.read(16)) * 8);
            }
        }
        if (b.read(1) != 0) {
            const unsigned own = b.read(16);
            for (unsigned i = 0; b.ok && i < own; ++i) {
                b.name();
                if (b.read(1) != 0) {
                    b.skip(static_cast<std::size_t>(b.read(16)) * 8);
                }
            }
        }
    }
    return b.ok;
}

}  // namespace

// RECORDINGS THE GAME SAVED INCOMPLETE (11 Oct 2026).
int missing_baselines(const std::filesystem::path& recording, std::vector<std::string>* missing,
                      bool* savedListBlank)
{
    if (missing != nullptr) {
        missing->clear();
    }
    if (savedListBlank != nullptr) {
        *savedListBlank = false;
    }
    constexpr std::streamoff kHeaderBytes = 1072;
    constexpr std::streamoff kViewBytes = 152 + 8;
    static constexpr std::int32_t kLongest = 64 * 1024 * 1024;
    enum : unsigned char { kSignon = 1, kPacket, kSyncTick, kConsoleCommand, kUserCommand, kDataTables, kStop,
                           kCustomData, kStringTables };
    enum : unsigned long long { kCreateTable = 12, kUpdateTable = 13 };

    std::ifstream in(recording, std::ios::binary);
    char magic[8] = {};
    if (!in.read(magic, sizeof(magic)) || std::string(magic, 7) != "HL2DEMO") {
        return -1;
    }
    in.seekg(kHeaderBytes);
    std::vector<KnownTable> tables;  // in the order the server made them: that order is their number
    for (int frame = 0; frame < 200000; ++frame) {
        char head[6];
        if (!in.read(head, sizeof(head))) {
            return 0;  // no saved list at all: nothing to say
        }
        const unsigned char kind = static_cast<unsigned char>(head[0]);
        if (kind == kStop) {
            return 0;
        }
        if (kind == kSyncTick) {
            continue;
        }
        if (kind == kSignon || kind == kPacket) {
            in.seekg(kViewBytes, std::ios::cur);
        } else if (kind == kUserCommand || kind == kCustomData) {
            in.seekg(4, std::ios::cur);
        } else if (kind != kConsoleCommand && kind != kDataTables && kind != kStringTables) {
            return -1;
        }
        unsigned char raw[4];
        if (!in.read(reinterpret_cast<char*>(raw), 4)) {
            return -1;
        }
        const std::int32_t length = static_cast<std::int32_t>(
            static_cast<std::uint32_t>(raw[0]) | (static_cast<std::uint32_t>(raw[1]) << 8) |
            (static_cast<std::uint32_t>(raw[2]) << 16) | (static_cast<std::uint32_t>(raw[3]) << 24));
        if (length < 0 || length > kLongest) {
            return -1;
        }
        if (kind != kSignon && kind != kPacket && kind != kStringTables) {
            in.seekg(length, std::ios::cur);
            continue;
        }
        std::string block(static_cast<std::size_t>(length), '\0');
        if (length > 0 && !in.read(&block[0], length)) {
            return -1;
        }
        if (kind == kStringTables) {
            std::vector<std::string> names;
            bool anyDetail = false;
            if (!saved_baseline_names(block, names, anyDetail)) {
                return -1;
            }
            if (savedListBlank != nullptr) {
                *savedListBlank = !anyDetail;
            }
            if (anyDetail) {
                return 0;  // the list has its details: nothing is missing
            }
            std::set<std::string> known;
            for (const KnownTable& table : tables) {
                if (table.name != "instancebaseline") {
                    continue;
                }
                for (const auto& entry : table.entries) {
                    if (entry.second.second) {
                        known.insert(entry.second.first);
                    }
                }
            }
            int count = 0;
            for (const std::string& name : names) {
                if (known.count(name) == 0) {
                    ++count;
                    if (missing != nullptr) {
                        missing->push_back(name);
                    }
                }
            }
            return count;
        }
        // The messages in this packet: a number saying what each is, its
        // length, then the message.
        std::size_t at = 0;
        while (at < block.size()) {
            unsigned long long what = 0;
            unsigned long long size = 0;
            if (!read_varint(block, at, what) || !read_varint(block, at, size) || size > block.size() - at) {
                return -1;
            }
            if (what == kCreateTable || what == kUpdateTable) {
                MessageFields fields;
                if (!read_message_fields(block.substr(at, static_cast<std::size_t>(size)), fields)) {
                    return -1;
                }
                if (what == kCreateTable) {
                    KnownTable table;
                    table.name = fields.blocks[1];
                    table.maxEntries = static_cast<unsigned>(fields.numbers[2]);
                    table.fixedSize = fields.numbers[4] != 0;
                    table.fixedBits = static_cast<unsigned>(fields.numbers[6]);
                    if (table.name == "instancebaseline" &&
                        !apply_table_entries(fields.blocks[8], static_cast<unsigned>(fields.numbers[3]), table)) {
                        return -1;
                    }
                    tables.push_back(std::move(table));
                } else {
                    const unsigned long long id = fields.numbers[1];
                    if (id < tables.size() && tables[static_cast<std::size_t>(id)].name == "instancebaseline" &&
                        !apply_table_entries(fields.blocks[3], static_cast<unsigned>(fields.numbers[2]),
                                             tables[static_cast<std::size_t>(id)])) {
                        return -1;
                    }
                }
            }
            at += static_cast<std::size_t>(size);
        }
    }
    return -1;
}

// The map a recording's name ends in, without the "_2", "_3" the game adds to
// the next file when a recording carries on into a new connection.
std::string recording_base_map(const std::string& recordedMap)
{
    const std::size_t cut = recordedMap.rfind('_');
    if (cut == std::string::npos || cut + 1 >= recordedMap.size() || cut + 4 < recordedMap.size()) {
        return recordedMap;
    }
    for (std::size_t i = cut + 1; i < recordedMap.size(); ++i) {
        if (recordedMap[i] < '0' || recordedMap[i] > '9') {
            return recordedMap;
        }
    }
    return recordedMap.substr(0, cut);
}

// --- Filling in missing starting values from the server's recording ---------
// (11 Oct 2026, see fill_missing_baselines in the header)

namespace {

std::string read_bits_as_bytes(BitReader& b, std::size_t bits)
{
    std::string out((bits + 7) / 8, '\0');
    for (std::size_t i = 0; i < bits && b.ok; ++i) {
        if (b.read(1) != 0) {
            out[i >> 3] = static_cast<char>(static_cast<unsigned char>(out[i >> 3]) | (1U << (i & 7)));
        }
    }
    return out;
}

struct BitWriter {
    std::string out;
    std::size_t at = 0;
    void write(unsigned value, int count)
    {
        for (int i = 0; i < count; ++i) {
            if ((at & 7) == 0) {
                out.push_back('\0');
            }
            if (((value >> i) & 1U) != 0) {
                out.back() = static_cast<char>(static_cast<unsigned char>(out.back()) | (1U << (at & 7)));
            }
            ++at;
        }
    }
    void name(const std::string& text)
    {
        for (const char c : text) {
            write(static_cast<unsigned char>(c), 8);
        }
        write(0, 8);
    }
    void bytes(const std::string& data)
    {
        for (const char c : data) {
            write(static_cast<unsigned char>(c), 8);
        }
    }
};

// One table of starting values as the packets build it: by entry number, the
// name and the details (empty when none were sent).
struct BaselineTable {
    unsigned maxEntries = 0;
    bool fixedSize = false;
    unsigned fixedBits = 0;
    std::map<unsigned, std::pair<std::string, std::string>> entries;
};

// The same reading as apply_table_entries, keeping the details themselves.
// The name history is kept the way the game keeps it: one line per entry.
bool capture_baseline_entries(const std::string& data, unsigned count, BaselineTable& table)
{
    BitReader b(data);
    unsigned entryBits = 0;
    for (unsigned rest = table.maxEntries; rest > 1; rest >>= 1) {
        ++entryBits;
    }
    if (b.read(1) != 0) {
        return false;
    }
    std::vector<std::string> history;
    long long index = -1;
    for (unsigned i = 0; i < count; ++i) {
        if (b.read(1) != 0) {
            ++index;
        } else {
            index = b.read(static_cast<int>(entryBits));
        }
        bool named = false;
        std::string name;
        if (b.read(1) != 0) {
            named = true;
            if (b.read(1) != 0) {
                const unsigned from = b.read(5);
                const unsigned length = b.read(5);
                if (from >= history.size()) {
                    return false;
                }
                name = history[from].substr(0, length) + b.name();
            } else {
                name = b.name();
            }
        }
        std::string detail;
        bool hasDetail = false;
        if (b.read(1) != 0) {
            hasDetail = true;
            if (table.fixedSize) {
                detail = read_bits_as_bytes(b, table.fixedBits);
            } else {
                const unsigned bytes = b.read(14);
                detail = read_bits_as_bytes(b, static_cast<std::size_t>(bytes) * 8);
            }
        }
        if (!b.ok || index < 0) {
            return false;
        }
        std::pair<std::string, std::string>& entry = table.entries[static_cast<unsigned>(index)];
        if (named) {
            entry.first = name;
        }
        if (hasDetail) {
            entry.second = detail;
        }
        history.push_back(entry.first);
        if (history.size() > 32) {
            history.erase(history.begin());
        }
    }
    return true;
}

struct SavedListTable {
    std::string name;
    std::vector<std::pair<std::string, std::string>> entries;  // name, details (empty: none)
    std::vector<std::pair<std::string, std::string>> own;      // the player's own game's entries
};

// Reads the tables the game saves in a recording.
bool read_saved_list_tables(const std::string& block, std::vector<SavedListTable>& out)
{
    BitReader b(block);
    const unsigned tables = b.read(8);
    for (unsigned t = 0; b.ok && t < tables; ++t) {
        SavedListTable table;
        table.name = b.name();
        const unsigned entries = b.read(16);
        for (unsigned i = 0; b.ok && i < entries; ++i) {
            std::pair<std::string, std::string> entry;
            entry.first = b.name();
            if (b.read(1) != 0) {
                entry.second = read_bits_as_bytes(b, static_cast<std::size_t>(b.read(16)) * 8);
            }
            table.entries.push_back(std::move(entry));
        }
        if (b.read(1) != 0) {
            const unsigned own = b.read(16);
            for (unsigned i = 0; b.ok && i < own; ++i) {
                std::pair<std::string, std::string> entry;
                entry.first = b.name();
                if (b.read(1) != 0) {
                    entry.second = read_bits_as_bytes(b, static_cast<std::size_t>(b.read(16)) * 8);
                }
                table.own.push_back(std::move(entry));
            }
        }
        out.push_back(std::move(table));
    }
    return b.ok;
}

// Writes a saved table list holding only `tables`: the tables left out keep
// what the player's game was sent on joining.
std::string write_saved_list(const std::vector<SavedListTable>& tables)
{
    BitWriter w;
    const auto write_entry = [&w](const std::pair<std::string, std::string>& entry) {
        w.name(entry.first);
        if (entry.second.empty()) {
            w.write(0, 1);
        } else {
            w.write(1, 1);
            w.write(static_cast<unsigned>(entry.second.size()), 16);
            w.bytes(entry.second);
        }
    };
    w.write(static_cast<unsigned>(tables.size()), 8);
    for (const SavedListTable& table : tables) {
        w.name(table.name);
        w.write(static_cast<unsigned>(table.entries.size()), 16);
        for (const auto& entry : table.entries) {
            write_entry(entry);
        }
        if (table.own.empty()) {
            w.write(0, 1);
        } else {
            w.write(1, 1);
            w.write(static_cast<unsigned>(table.own.size()), 16);
            for (const auto& entry : table.own) {
                write_entry(entry);
            }
        }
    }
    return w.out;
}

// One player list entry's user id and Steam id, as the game sends them
// (player_info_t, numbers stored biggest byte first): the Steam id at bytes
// 8 to 15, the user id at 144 to 147. False when the entry is too short.
bool player_entry_ids(const std::string& entry, unsigned long long& steamId, unsigned long& userId)
{
    if (entry.size() < 148) {
        return false;
    }
    steamId = 0;
    for (int i = 8; i < 16; ++i) {
        steamId = (steamId << 8) | static_cast<unsigned char>(entry[static_cast<std::size_t>(i)]);
    }
    userId = 0;
    for (int i = 144; i < 148; ++i) {
        userId = (userId << 8) | static_cast<unsigned char>(entry[static_cast<std::size_t>(i)]);
    }
    return true;
}

}  // namespace

// THE SAFETY NET FOR RECORDINGS SAVED INCOMPLETE (11 Oct 2026). The game server
// records every match too (GOTV), and its recording has every starting value the
// server made.
bool fill_missing_baselines(const std::filesystem::path& recording,
                            const std::map<std::string, std::string>& serverBaselines,
                            const std::filesystem::path& out, std::string& why)
{
    constexpr std::streamoff kHeaderBytes = 1072;
    constexpr std::streamoff kViewBytes = 152 + 8;
    static constexpr std::int32_t kLongest = 64 * 1024 * 1024;
    enum : unsigned char { kSignon = 1, kPacket, kSyncTick, kConsoleCommand, kUserCommand, kDataTables, kStop,
                           kCustomData, kStringTables };
    enum : unsigned long long { kCreateTable = 12, kUpdateTable = 13 };
    why.clear();
    if (serverBaselines.empty()) {
        why = "the server sent no starting values for this match";
        return false;
    }
    std::ifstream in(recording, std::ios::binary);
    char magic[8] = {};
    if (!in.read(magic, sizeof(magic)) || std::string(magic, 7) != "HL2DEMO") {
        why = "the recording could not be read";
        return false;
    }
    in.seekg(kHeaderBytes);
    std::vector<std::pair<std::string, BaselineTable>> tables;  // by the number the server gave each
    std::string list;
    std::streamoff lengthAt = -1;
    for (int frame = 0; frame < 200000 && lengthAt < 0; ++frame) {
        char head[6];
        if (!in.read(head, sizeof(head))) {
            break;
        }
        const unsigned char kind = static_cast<unsigned char>(head[0]);
        if (kind == kStop) {
            break;
        }
        if (kind == kSyncTick) {
            continue;
        }
        if (kind == kSignon || kind == kPacket) {
            in.seekg(kViewBytes, std::ios::cur);
        } else if (kind == kUserCommand || kind == kCustomData) {
            in.seekg(4, std::ios::cur);
        } else if (kind != kConsoleCommand && kind != kDataTables && kind != kStringTables) {
            break;
        }
        const std::streamoff here = static_cast<std::streamoff>(in.tellg());
        unsigned char raw[4];
        if (!in.read(reinterpret_cast<char*>(raw), 4)) {
            break;
        }
        const std::int32_t length = static_cast<std::int32_t>(
            static_cast<std::uint32_t>(raw[0]) | (static_cast<std::uint32_t>(raw[1]) << 8) |
            (static_cast<std::uint32_t>(raw[2]) << 16) | (static_cast<std::uint32_t>(raw[3]) << 24));
        if (length < 0 || length > kLongest) {
            break;
        }
        if (kind != kSignon && kind != kPacket && kind != kStringTables) {
            in.seekg(length, std::ios::cur);
            continue;
        }
        std::string block(static_cast<std::size_t>(length), '\0');
        if (length > 0 && !in.read(&block[0], length)) {
            break;
        }
        if (kind == kStringTables) {
            list = std::move(block);
            lengthAt = here;
            break;
        }
        std::size_t at = 0;
        while (at < block.size()) {
            unsigned long long what = 0;
            unsigned long long size = 0;
            if (!read_varint(block, at, what) || !read_varint(block, at, size) || size > block.size() - at) {
                break;
            }
            if (what == kCreateTable || what == kUpdateTable) {
                MessageFields fields;
                if (read_message_fields(block.substr(at, static_cast<std::size_t>(size)), fields)) {
                    if (what == kCreateTable) {
                        BaselineTable table;
                        table.maxEntries = static_cast<unsigned>(fields.numbers[2]);
                        table.fixedSize = fields.numbers[4] != 0;
                        table.fixedBits = static_cast<unsigned>(fields.numbers[6]);
                        const std::string name = fields.blocks[1];
                        // 26 Oct 2026: the player list ("userinfo") is read the same way.
                        if (name == "instancebaseline" || name == "userinfo") {
                            capture_baseline_entries(fields.blocks[8], static_cast<unsigned>(fields.numbers[3]), table);
                        }
                        tables.emplace_back(name, std::move(table));
                    } else {
                        const unsigned long long id = fields.numbers[1];
                        if (id < tables.size() && (tables[static_cast<std::size_t>(id)].first == "instancebaseline" ||
                                                   tables[static_cast<std::size_t>(id)].first == "userinfo")) {
                            capture_baseline_entries(fields.blocks[3], static_cast<unsigned>(fields.numbers[2]),
                                                     tables[static_cast<std::size_t>(id)].second);
                        }
                    }
                }
            }
            at += static_cast<std::size_t>(size);
        }
    }
    if (lengthAt < 0) {
        why = "the recording has no saved table list to fill in";
        return false;
    }
    std::vector<SavedListTable> saved;
    if (!read_saved_list_tables(list, saved)) {
        why = "the recording's saved table list could not be read";
        return false;
    }
    const SavedListTable* baselines = nullptr;
    const SavedListTable* users = nullptr;
    for (const SavedListTable& table : saved) {
        if (table.name == "instancebaseline") {
            baselines = &table;
        } else if (table.name == "userinfo") {
            users = &table;
        }
    }
    if (baselines == nullptr) {
        why = "the recording's saved table list has no starting values";
        return false;
    }
    // What the player's own game was sent, by name.
    std::map<std::string, std::string> own;
    for (const auto& table : tables) {
        if (table.first != "instancebaseline") {
            continue;
        }
        for (const auto& entry : table.second.entries) {
            if (!entry.second.second.empty()) {
                own[entry.second.first] = entry.second.second;
            }
        }
    }
    // THE SAME MATCH, OR NOTHING. Every starting value the player's game has
    // must be in the server's recording, byte for byte. Values from another
    // match (another map load) are never the same.
    int compared = 0;
    for (const auto& value : own) {
        const auto found = serverBaselines.find(value.first);
        if (found == serverBaselines.end() || found->second != value.second) {
            why = "the server's starting values are not from the same match (class " + value.first + " differs)";
            return false;
        }
        ++compared;
    }
    if (compared == 0) {
        why = "the recording has none of its own starting values to check the server's against";
        return false;
    }
    SavedListTable filled;
    filled.name = "instancebaseline";
    filled.own = baselines->own;
    int fromServer = 0;
    int missingValues = 0;
    for (const auto& entry : baselines->entries) {
        if (entry.second.empty() && own.count(entry.first) == 0) {
            ++missingValues;
        }
    }
    for (const auto& entry : baselines->entries) {
        std::pair<std::string, std::string> one(entry.first, entry.second);
        if (one.second.empty()) {
            const auto mine = own.find(entry.first);
            if (mine != own.end()) {
                one.second = mine->second;
            } else {
                const auto found = serverBaselines.find(entry.first);
                if (found == serverBaselines.end() || found->second.empty()) {
                    why = "the server's recording does not have the starting value for class " + entry.first;
                    return false;
                }
                one.second = found->second;
                ++fromServer;
            }
        }
        filled.entries.push_back(std::move(one));
    }
    std::vector<SavedListTable> newTables;
    newTables.push_back(std::move(filled));

    // THE PLAYER LIST (26 Oct 2026, see the header). Only when the saved list
    // was saved without details, the server sent player list entries, and
    // every player the recording does name is the same player in the
    // server's entry for that slot.
    int playersFromServer = 0;
    std::string playersWhy;
    std::map<std::string, std::string> serverPlayers;  // slot -> entry
    for (const auto& value : serverBaselines) {
        if (value.first.size() > 1 && value.first[0] == 'u') {
            serverPlayers[value.first.substr(1)] = value.second;
        }
    }
    bool listBlank = true;
    for (const SavedListTable& table : saved) {
        for (const auto& entry : table.entries) {
            if (!entry.second.empty()) {
                listBlank = false;
            }
        }
    }
    if (users == nullptr || !listBlank) {
        playersWhy = "";
    } else if (serverPlayers.empty()) {
        playersWhy = "the server sent no player list for this match";
    } else {
        std::map<std::string, std::string> ownPlayers;  // slot -> entry, as the player's game was sent them
        for (const auto& table : tables) {
            if (table.first != "userinfo") {
                continue;
            }
            for (const auto& entry : table.second.entries) {
                if (!entry.second.second.empty()) {
                    ownPlayers[entry.second.first] = entry.second.second;
                }
            }
        }
        int samePlayers = 0;
        for (const auto& mine : ownPlayers) {
            const auto theirs = serverPlayers.find(mine.first);
            if (theirs == serverPlayers.end()) {
                continue;
            }
            unsigned long long mySteam = 0, theirSteam = 0;
            unsigned long myUser = 0, theirUser = 0;
            if (!player_entry_ids(mine.second, mySteam, myUser) ||
                !player_entry_ids(theirs->second, theirSteam, theirUser) || mySteam != theirSteam ||
                myUser != theirUser) {
                playersWhy = "the server's player list is not from the same match (slot " + mine.first + " differs)";
                samePlayers = -1;
                break;
            }
            if (mySteam != 0) {
                ++samePlayers;
            }
        }
        if (samePlayers == 0) {
            playersWhy = "the recording names no player to check the server's player list against";
        } else if (samePlayers > 0) {
            SavedListTable list;
            list.name = "userinfo";
            list.own = users->own;
            for (const auto& entry : users->entries) {
                std::pair<std::string, std::string> one(entry.first, entry.second);
                if (one.second.empty()) {
                    const auto mine = ownPlayers.find(entry.first);
                    const auto theirs = serverPlayers.find(entry.first);
                    if (mine != ownPlayers.end()) {
                        one.second = mine->second;
                    } else if (theirs != serverPlayers.end() && theirs->second.size() >= 148) {
                        one.second = theirs->second;
                        ++playersFromServer;
                    }
                }
                list.entries.push_back(std::move(one));
            }
            if (playersFromServer > 0) {
                newTables.push_back(std::move(list));
            }
        }
    }
    if (missingValues == 0 && playersFromServer == 0) {
        why = playersWhy.empty() ? "nothing to fill in" : "nothing to fill in (" + playersWhy + ")";
        return false;
    }

    const std::string newList = write_saved_list(newTables);
    std::vector<SavedListTable> check;
    if (!read_saved_list_tables(newList, check) || check.size() != newTables.size()) {
        why = "the filled-in table list did not read back";
        return false;
    }
    for (std::size_t i = 0; i < check.size(); ++i) {
        if (check[i].name != newTables[i].name || check[i].entries.size() != newTables[i].entries.size()) {
            why = "the filled-in table list did not read back";
            return false;
        }
    }

    std::error_code ec;
    std::filesystem::create_directories(out.parent_path(), ec);
    const std::filesystem::path partial = out.u8string() + ".partial";
    {
        std::ofstream write(partial, std::ios::binary | std::ios::trunc);
        in.clear();
        in.seekg(0);
        std::vector<char> buffer(1 << 20);
        std::streamoff left = lengthAt;
        while (left > 0 && in) {
            const std::streamsize take = static_cast<std::streamsize>(std::min<std::streamoff>(left, buffer.size()));
            in.read(buffer.data(), take);
            write.write(buffer.data(), in.gcount());
            left -= in.gcount();
        }
        const std::uint32_t size = static_cast<std::uint32_t>(newList.size());
        const unsigned char raw[4] = {static_cast<unsigned char>(size & 0xFF), static_cast<unsigned char>((size >> 8) & 0xFF),
                                      static_cast<unsigned char>((size >> 16) & 0xFF),
                                      static_cast<unsigned char>((size >> 24) & 0xFF)};
        write.write(reinterpret_cast<const char*>(raw), 4);
        write.write(newList.data(), static_cast<std::streamsize>(newList.size()));
        in.clear();
        in.seekg(lengthAt + 4 + static_cast<std::streamoff>(list.size()));
        while (in) {
            in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            if (in.gcount() <= 0) {
                break;
            }
            write.write(buffer.data(), in.gcount());
        }
        if (!write) {
            write.close();
            std::filesystem::remove(partial, ec);
            why = "the filled-in copy could not be written (is the disk full?)";
            return false;
        }
    }
    std::filesystem::remove(out, ec);
    std::filesystem::rename(partial, out, ec);
    if (ec) {
        std::filesystem::remove(partial, ec);
        why = "the filled-in copy could not be put in place";
        return false;
    }
    why = std::to_string(fromServer) + " starting value(s) taken from the server's recording, " +
          std::to_string(compared) + " checked against it";
    if (playersFromServer > 0) {
        why += "; " + std::to_string(playersFromServer) + " player name(s) taken from the server's player list";
    } else if (!playersWhy.empty()) {
        why += "; no player names filled in (" + playersWhy + ")";
    }
    return true;
}


namespace {

// THE TEAM MENU OVER THE WHOLE CLIP (12 Oct 2026): see the header.
// The kinds of network message and user message that matter here.
constexpr unsigned long long kUserMessage = 23;  // svc_UserMessage
constexpr unsigned long long kMenuMessage = 1;   // CS_UM_VGUIMenu

// Calls `each` with every field of one network message: its number, its
// kind, and where its value starts in `body` and how many bytes it takes.
// False when the message does not read through.
template <typename Each>
bool each_message_field(const std::string& body, Each each)
{
    std::size_t at = 0;
    while (at < body.size()) {
        unsigned long long key = 0;
        if (!read_varint(body, at, key)) {
            return false;
        }
        const int field = static_cast<int>(key >> 3);
        const int kind = static_cast<int>(key & 7);
        const std::size_t valueAt = at;
        if (kind == 0) {
            unsigned long long ignored = 0;
            if (!read_varint(body, at, ignored)) {
                return false;
            }
        } else if (kind == 2) {
            unsigned long long length = 0;
            if (!read_varint(body, at, length) || length > body.size() - at) {
                return false;
            }
            const std::size_t from = at;
            at += static_cast<std::size_t>(length);
            each(field, kind, from, static_cast<std::size_t>(length));
            continue;
        } else if (kind == 5 && body.size() - at >= 4) {
            at += 4;
        } else if (kind == 1 && body.size() - at >= 8) {
            at += 8;
        } else {
            return false;
        }
        each(field, kind, valueAt, at - valueAt);
    }
    return true;
}

// Looks through one packet of a recording for the server telling the game to
// open the team menu (or the welcome message that comes before it). Where
// each one's "open" byte sits in the file is added to `places`.
void find_join_menus(const std::string& data, std::streamoff dataAt, std::vector<std::streamoff>& places)
{
    std::size_t at = 0;
    while (at < data.size()) {
        unsigned long long type = 0;
        unsigned long long length = 0;
        if (!read_varint(data, at, type) || !read_varint(data, at, length) || length > data.size() - at) {
            return;  // not something this understands: the rest of the packet is left alone
        }
        const std::size_t bodyAt = at;
        at += static_cast<std::size_t>(length);
        if (type != kUserMessage) {
            continue;
        }
        const std::string body = data.substr(bodyAt, static_cast<std::size_t>(length));
        unsigned long long which = 0;
        std::size_t menuAt = 0;
        std::size_t menuLength = 0;
        bool haveMenu = false;
        const bool readThrough =
            each_message_field(body, [&](int field, int kind, std::size_t valueAt, std::size_t valueLength) {
                if (field == 1 && kind == 0) {
                    std::size_t from = valueAt;
                    read_varint(body, from, which);
                } else if (field == 2 && kind == 2) {
                    menuAt = valueAt;
                    menuLength = valueLength;
                    haveMenu = true;
                }
            });
        if (!readThrough || which != kMenuMessage || !haveMenu) {
            continue;
        }
        const std::string menu = body.substr(menuAt, menuLength);
        std::string name;
        std::size_t openAt = std::string::npos;
        const bool menuReadThrough =
            each_message_field(menu, [&](int field, int kind, std::size_t valueAt, std::size_t valueLength) {
                if (field == 1 && kind == 2) {
                    name = menu.substr(valueAt, valueLength);
                } else if (field == 2 && kind == 0 && valueLength == 1 && menu[valueAt] == 1) {
                    openAt = valueAt;
                }
            });
        if (menuReadThrough && openAt != std::string::npos && (name == "team" || name == "info")) {
            places.push_back(dataAt + static_cast<std::streamoff>(bodyAt + menuAt + openAt));
        }
    }
}

}  // namespace

int clean_recording(const std::filesystem::path& recording, const std::filesystem::path& cleaned,
                    std::vector<std::string>* blanked, bool* tablesSkipped, int* menusClosed)
{
    if (tablesSkipped != nullptr) {
        *tablesSkipped = false;
    }
    if (menusClosed != nullptr) {
        *menusClosed = 0;
    }
    // A recording is a 1072 byte header and then a row of pieces. Each piece
    // starts with what it is (one byte), its tick (four) and a player slot
    // (one). What follows depends on what it is; a saved console command is
    // a length and then the text.
    constexpr std::streamoff kHeaderBytes = 1072;
    constexpr std::streamoff kViewBytes = 152 + 8;  // the view and two packet numbers before a packet's length
    static constexpr std::int32_t kLongest = 64 * 1024 * 1024;
    enum : unsigned char { kSignon = 1, kPacket, kSyncTick, kConsoleCommand, kUserCommand, kDataTables, kStop,
                           kCustomData, kStringTables };

    std::ifstream in(recording, std::ios::binary);
    char magic[8] = {};
    if (!in.read(magic, sizeof(magic)) || std::string(magic, 7) != "HL2DEMO") {
        return -1;
    }
    const auto read_length = [&in](std::int32_t& length) {
        unsigned char raw[4];
        if (!in.read(reinterpret_cast<char*>(raw), 4)) {
            return false;
        }
        length = static_cast<std::int32_t>(static_cast<std::uint32_t>(raw[0]) | (static_cast<std::uint32_t>(raw[1]) << 8) |
                                           (static_cast<std::uint32_t>(raw[2]) << 16) |
                                           (static_cast<std::uint32_t>(raw[3]) << 24));
        return length >= 0 && length <= kLongest;
    };

    // Where each risky command's text starts, and how many bytes of it to blank.
    std::vector<std::pair<std::streamoff, std::size_t>> places;
    // Where a table list that was saved without its details starts. The game
    // loads that list over the good tables it has just read from the start
    // of the recording, and then stops with a fatal error. Its first byte,
    // the count of tables, is set to nought in the copy so the game loads
    // nothing from it and keeps the good tables.
    std::vector<std::streamoff> emptyTables;
    // Where the server told the game to open the team menu (12 Oct 2026, see
    // the header). That byte is set to nought in the copy, so the message
    // closes the menu instead.
    std::vector<std::streamoff> menuOpens;
    in.seekg(kHeaderBytes);
    for (;;) {
        char head[6];
        if (!in.read(head, sizeof(head))) {
            break;  // cut short (the game was closed mid-match): what is there still plays
        }
        const unsigned char kind = static_cast<unsigned char>(head[0]);
        if (kind == kStop) {
            break;
        }
        if (kind == kSyncTick) {
            continue;
        }
        if (kind == kSignon || kind == kPacket) {
            in.seekg(kViewBytes, std::ios::cur);
        } else if (kind == kUserCommand || kind == kCustomData) {
            in.seekg(4, std::ios::cur);
        } else if (kind != kConsoleCommand && kind != kDataTables && kind != kStringTables) {
            return -1;  // not a recording this code understands; better not to touch it
        }
        std::int32_t length = 0;
        if (!read_length(length)) {
            if (in.eof()) {
                break;
            }
            return -1;
        }
        if ((kind == kSignon || kind == kPacket) && length > 0) {
            const std::streamoff dataAt = static_cast<std::streamoff>(in.tellg());
            std::string data(static_cast<std::size_t>(length), '\0');
            if (!in.read(&data[0], length)) {
                break;
            }
            find_join_menus(data, dataAt, menuOpens);
            continue;
        }
        if (kind == kStringTables && length > 0) {
            const std::streamoff blockAt = static_cast<std::streamoff>(in.tellg());
            std::string block(static_cast<std::size_t>(length), '\0');
            if (!in.read(&block[0], length)) {
                break;
            }
            if (tables_saved_without_details(block)) {
                emptyTables.push_back(blockAt);
            }
            continue;
        }
        if (kind != kConsoleCommand) {
            in.seekg(length, std::ios::cur);
            continue;
        }
        const std::streamoff textAt = static_cast<std::streamoff>(in.tellg());
        std::string text(static_cast<std::size_t>(length), '\0');
        if (length > 0 && !in.read(&text[0], length)) {
            break;
        }
        const std::size_t shown = text.find('\0');
        if (shown != std::string::npos) {
            text.resize(shown);
        }
        if (!text.empty() && risky_saved_command(text)) {
            places.emplace_back(textAt, text.size());
            if (blanked != nullptr) {
                blanked->push_back(text);
            }
        }
    }
    in.close();
    if (places.empty() && emptyTables.empty() && menuOpens.empty()) {
        return 0;
    }

    std::error_code ec;
    std::filesystem::copy_file(recording, cleaned, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        return -1;
    }
    std::fstream out(cleaned, std::ios::in | std::ios::out | std::ios::binary);
    for (const auto& place : places) {
        // Spaces, and the text's closing zero byte left alone: the game
        // reads a command of nothing but spaces and does nothing.
        const std::string spaces(place.second, ' ');
        out.seekp(place.first);
        out.write(spaces.data(), static_cast<std::streamsize>(spaces.size()));
    }
    for (const std::streamoff tablesAt : emptyTables) {
        const char none = 0;
        out.seekp(tablesAt);
        out.write(&none, 1);
    }
    for (const std::streamoff openAt : menuOpens) {
        const char closed = 0;
        out.seekp(openAt);
        out.write(&closed, 1);
    }
    out.flush();
    if (!out) {
        out.close();
        std::filesystem::remove(cleaned, ec);
        return -1;
    }
    if (tablesSkipped != nullptr) {
        *tablesSkipped = !emptyTables.empty();
    }
    if (menusClosed != nullptr) {
        *menusClosed = static_cast<int>(menuOpens.size());
    }
    return static_cast<int>(places.size() + emptyTables.size() + menuOpens.size());
}

std::string piece_prefix(std::size_t index, std::size_t count)
{
    return count <= 1 ? std::string("frame") : "p" + std::to_string(index + 1) + "_";
}

namespace {

// The script for any number of pieces; `movies` is where each one is filmed.
std::string vdm_from(const std::vector<Piece>& pieces, const std::vector<std::string>& movies, int framesPerSecond,
                     const std::string& pictureEnding = "jpg")
{
    std::ostringstream out;
    out << "demoactions\n{\n";
    int number = 0;
    const auto action = [&out, &number](const char* factory, const char* name, long long startTick,
                                        const std::string& body) {
        out << "\t\"" << ++number << "\"\n\t{\n"
            << "\t\tfactory \"" << factory << "\"\n"
            << "\t\tname \"" << name << "\"\n"
            << "\t\tstarttick \"" << startTick << "\"\n"
            << body << "\t}\n";
    };
    long long previousEnd = 0;
    for (std::size_t i = 0; i < pieces.size() && i < movies.size(); ++i) {
        const Piece& piece = pieces[i];
        const bool last = i + 1 == pieces.size();
        // Jump to a little before the piece, then play up to it slowly so
        // the skins are painted by the time filming starts (see
        // kLandBeforeTicks). After the first piece the jump is only made
        // when there is something worth skipping.
        const long long skipTo = std::max(1LL, piece.fromTick - kLandBeforeTicks);
        const long long skipAt = i == 0 ? 1 : previousEnd + 2;
        if (i == 0 || skipTo > skipAt + 64) {
            action("SkipAhead", i == 0 ? "to the highlight" : "to the next kill", skipAt,
                   "\t\tskiptotick \"" + std::to_string(skipTo) + "\"\n");
            const long long normalAt = piece.fromTick - kNormalSpeedTicks;
            if (normalAt > skipTo + 1) {
                action("PlayCommands", "slow while the skins are painted", skipTo + 1,
                       std::string("\t\tcommands \"demo_timescale ") + (i == 0 ? kFirstSlowSpeed : kLaterSlowSpeed) +
                           "\"\n");
                action("PlayCommands", "normal speed again", normalAt, "\t\tcommands \"demo_timescale 1\"\n");
            }
        }
        const long long startAt = std::max({2LL, piece.fromTick, previousEnd + 3});
        const long long stopAt = std::max(startAt + 1, piece.toTick);
        // The film settings again (the jump can undo some), the sound up for
        // the saved sound track, then the filming itself. Written out here
        // rather than run from the settings file: that file ends the sound
        // ("volume 0"), and if the game ran it a moment late it would undo
        // the "volume 0.5" and the clip would be silent (5 Oct 2026).
        action("PlayCommands", "start filming", startAt,
               "\t\tcommands \"snd_mute_losefocus 0; engine_no_focus_sleep 0; fps_max 0; net_graph 0; cl_showfps 0; "
               "voice_enable 0; setinfo cs_clip 1; volume 0.5; host_framerate " +
                   std::to_string(framesPerSecond) + "; startmovie " + movies[i] + " " +
                   film_picture_words(pictureEnding, kPictureQuality) + "\"\n");
        // No quit here: the launcher sees the pictures stop and closes the
        // game itself, after turning its sound back on in Windows.
        action("PlayCommands", "stop filming", stopAt,
               std::string("\t\tcommands \"endmovie; host_framerate 0") + (last ? "; volume 0" : "") + "\"\n");
        previousEnd = stopAt;
    }
    out << "}\n";
    return out.str();
}

}  // namespace

std::string vdm_text(const std::vector<Piece>& pieces, const std::string& movieFolder, int framesPerSecond)
{
    return vdm_text(pieces, movieFolder, framesPerSecond, "jpg");
}

std::string vdm_text(const std::vector<Piece>& pieces, const std::string& movieFolder, int framesPerSecond,
                     const std::string& pictureEnding)
{
    std::vector<std::string> movies;
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        movies.push_back(movieFolder + "/" + piece_prefix(i, pieces.size()));
    }
    return vdm_from(pieces, movies, framesPerSecond, pictureEnding);
}

// How long a sound file the game saved runs, in seconds. 0 when it is not a
// sound file this code can read.
double wav_seconds(const std::filesystem::path& file)
{
    std::ifstream in(file, std::ios::binary);
    unsigned char head[12];
    if (!in.read(reinterpret_cast<char*>(head), 12) || std::string(reinterpret_cast<char*>(head), 4) != "RIFF" ||
        std::string(reinterpret_cast<char*>(head) + 8, 4) != "WAVE") {
        return 0.0;
    }
    const auto number = [](const unsigned char* at) {
        return static_cast<std::uint32_t>(at[0]) | (static_cast<std::uint32_t>(at[1]) << 8) |
               (static_cast<std::uint32_t>(at[2]) << 16) | (static_cast<std::uint32_t>(at[3]) << 24);
    };
    std::error_code ec;
    const std::uintmax_t fileBytes = std::filesystem::file_size(file, ec);
    std::uint32_t bytesPerSecond = 0;
    // The file is a row of named blocks. "fmt " says how many bytes a second
    // of sound takes; "data" is the sound.
    for (int guard = 0; guard < 64; ++guard) {
        unsigned char block[8];
        if (!in.read(reinterpret_cast<char*>(block), 8)) {
            return 0.0;
        }
        const std::string name(reinterpret_cast<char*>(block), 4);
        const std::uint32_t size = number(block + 4);
        if (name == "fmt ") {
            unsigned char format[16];
            if (size < 16 || !in.read(reinterpret_cast<char*>(format), 16)) {
                return 0.0;
            }
            bytesPerSecond = number(format + 8);
            in.seekg(static_cast<std::streamoff>(size - 16 + (size & 1)), std::ios::cur);
        } else if (name == "data") {
            if (bytesPerSecond == 0) {
                return 0.0;
            }
            // A game that was closed before it finished the file leaves the
            // size unwritten; what is really there is what counts.
            const std::uintmax_t at = static_cast<std::uintmax_t>(static_cast<std::streamoff>(in.tellg()));
            const std::uintmax_t there = (!ec && fileBytes > at) ? fileBytes - at : 0;
            const std::uintmax_t bytes = (size == 0 || size > there) ? there : size;
            return static_cast<double>(bytes) / static_cast<double>(bytesPerSecond);
        } else {
            in.seekg(static_cast<std::streamoff>(size + (size & 1)), std::ios::cur);
        }
    }
    return 0.0;
}

// How much to take off the start of a piece's sound: how much longer the sound
// is than its `frames` pictures. 0 when it is not longer, when the difference is
// under two pictures, or when it is too large to be believed.
double sound_lead_seconds(double soundSeconds, int frames, int framesPerSecond)
{
    if (soundSeconds <= 0.0 || frames <= 0 || framesPerSecond <= 0) {
        return 0.0;
    }
    const double pictures = static_cast<double>(frames) / framesPerSecond;
    const double extra = soundSeconds - pictures;
    // Under two pictures is nothing anybody can hear; more than twenty
    // seconds is not a mixer running behind but something else, left alone.
    if (extra < 2.0 / framesPerSecond || extra > 20.0) {
        return 0.0;
    }
    return extra;
}

std::vector<std::string> join_sound_arguments(const std::vector<std::pair<std::string, int>>& pieces,
                                              int framesPerSecond, const std::string& output)
{
    return join_sound_arguments(pieces, std::vector<double>(), framesPerSecond, output);
}

// The part of the ffmpeg command that joins the sound pieces.
std::vector<std::string> join_sound_arguments(const std::vector<std::pair<std::string, int>>& pieces,
                                              const std::vector<double>& leads, int framesPerSecond,
                                              const std::string& output)
{
    std::vector<std::string> arguments = {"-y", "-loglevel", "error"};
    std::string graph;
    std::string joined;
    int input = 0;
    for (const auto& piece : pieces) {
        const double length = static_cast<double>(piece.second) / framesPerSecond;
        if (piece.first.empty()) {
            // A piece the game saved no sound for: silence of the same length.
            arguments.insert(arguments.end(),
                             {"-f", "lavfi", "-t", seconds_text(length), "-i", "anullsrc=r=44100:cl=stereo"});
        } else {
            arguments.insert(arguments.end(), {"-i", piece.first});
        }
        // Each piece's sound is made exactly as long as its pictures, so the
        // pieces after it do not drift, with a very short fade at each end so
        // the cut does not click.
        const std::string label = "[a" + std::to_string(input) + "]";
        const std::size_t index = static_cast<std::size_t>(input);
        const double lead = (!piece.first.empty() && index < leads.size() && leads[index] > 0.0) ? leads[index] : 0.0;
        // Sound the game saved before the first picture is taken off first.
        const std::string cut = lead > 0.0 ? "atrim=start=" + seconds_text(lead) + ",asetpts=PTS-STARTPTS," : std::string();
        graph += "[" + std::to_string(input) + ":a]" + cut + "aresample=44100,aformat=sample_fmts=s16:channel_layouts=stereo,apad,"
                 "atrim=duration=" + seconds_text(length) + ",afade=t=in:st=0:d=0.040,afade=t=out:st=" +
                 seconds_text(std::max(0.0, length - 0.040)) + ":d=0.040" + label + ";";
        joined += label;
        ++input;
    }
    graph += joined + "concat=n=" + std::to_string(input) + ":v=0:a=1[a]";
    arguments.insert(arguments.end(), {"-filter_complex", graph, "-map", "[a]", "-c:a", "pcm_s16le", output});
    return arguments;
}

std::string vdm_text(long long fromTick, long long toTick, const std::string& moviePath, int framesPerSecond)
{
    Piece piece;
    piece.fromTick = fromTick;
    piece.toTick = toTick;
    return vdm_from({piece}, {moviePath}, framesPerSecond);
}

PlaybackNews playback_news(const std::string& consoleText)
{
    PlaybackNews news;
    news.playing = consoleText.find("Playing demo from ") != std::string::npos ||
                   consoleText.find(" is incomplete") != std::string::npos;
    news.putAside = consoleText.find("Deferring playdemo command!") != std::string::npos;
    news.runsItself = consoleText.find("Executing deferred playdemo") != std::string::npos;
    return news;
}

bool plain_play_name(const std::string& name)
{
    return !name.empty() && name.size() < 200 && name.find_first_of(";\"\r\n") == std::string::npos;
}

std::string film_cfg_text()
{
    // All of this lands in the filming game's own settings folder, never in
    // the player's.
    return "// Written by the CS:GO Project launcher while it films a highlight clip.\n"
           "// It is removed when the filming is done.\n"
           // Quiet until filming starts, so nothing is heard before Windows
           // has silenced the game.
           "volume 0\n"
           "snd_menumusic_volume 0\n"
           // Without this the game goes silent when it is not the window in
           // front, and the clip would have no sound.
           "snd_mute_losefocus 0\n"
           // Without this the game slows itself down when it is not the
           // window in front, and filming would take several times longer.
           "engine_no_focus_sleep 0\n"
           "fps_max 0\n"
           // A clean picture: no net graph, no frame counter, no voice icons.
           "net_graph 0\n"
           "cl_showfps 0\n"
           "voice_enable 0\n"
           "cl_draw_only_deathnotices 0\n"
           // Tells the game's own CS:GO Project script (cs_watermark.js)
           // that this is a clip, so it hides the round-end win chance graph.
           "setinfo cs_clip 1\n";
}

// The video settings for filming, made from the player's own.
std::string film_video_txt(const std::string& playersOwn)
{
    static const std::pair<const char*, const char*> kWanted[] = {
        {"fullscreen", "0"},
        {"nowindowborder", "1"},
        {"defaultres", "1920"},
        {"defaultresheight", "1080"},
        {"aspectratiomode", "1"},
        {"mat_vsync", "0"},
        {"mat_triplebuffered", "0"},
        {"mat_motion_blur_enabled", "0"},
        {"mat_software_aa_strength", "0"},
        {"mat_antialias", "4"},
        {"mat_aaquality", "0"},
        {"mat_forceaniso", "8"},
        {"csm_quality_level", "3"},
        {"gpu_level", "3"},
        {"cpu_level", "2"},
        {"gpu_mem_level", "2"},
        {"mem_level", "2"},
    };
    if (playersOwn.find("\"config\"") == std::string::npos || playersOwn.find('{') == std::string::npos ||
        playersOwn.rfind('}') == std::string::npos) {
        return std::string();
    }
    // Every line is kept except the ones being set here, in either of the
    // two forms the game writes them ("setting.x" and "setauto.x").
    std::ostringstream out;
    std::istringstream in(playersOwn.substr(0, playersOwn.rfind('}')));
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        bool replaced = false;
        for (const auto& wanted : kWanted) {
            if (line.find(std::string("\"setting.") + wanted.first + "\"") != std::string::npos ||
                line.find(std::string("\"setauto.") + wanted.first + "\"") != std::string::npos) {
                replaced = true;
                break;
            }
        }
        if (!replaced && !trimmed(line).empty()) {
            out << line << "\n";
        }
    }
    for (const auto& wanted : kWanted) {
        out << "\t\"setting." << wanted.first << "\"\t\t\"" << wanted.second << "\"\n";
    }
    out << "}\n";
    return out.str();
}

// The same picture settings at another size (28 Nov 2026, the montage maker).
std::string film_video_txt(const std::string& playersOwn, int width, int height)
{
    std::string text = film_video_txt(playersOwn);
    const auto swap = [&text](const std::string& name, int from, int to) {
        const std::string was = "\t\"setting." + name + "\"\t\t\"" + std::to_string(from) + "\"\n";
        const std::size_t at = text.find(was);
        if (at != std::string::npos) {
            text.replace(at, was.size(), "\t\"setting." + name + "\"\t\t\"" + std::to_string(to) + "\"\n");
        }
    };
    if (width != kWidth || height != kHeight) {
        swap("defaultres", kWidth, width);
        swap("defaultresheight", kHeight, height);
    }
    return text;
}

// What ffmpeg is asked to do, run from inside the folder of pictures. `frames`
// pictures at `framesPerSecond`; `sound` when frame.wav is there; The title card
// needs `introCard` (the tall picture from the launcher's page) and `introWipe`
// (the blue panel); `introWhoosh` is the sound that goes with the panel.
std::vector<std::string> encoder_arguments(int frames, int framesPerSecond, bool sound, const std::string& introCard,
                                           const std::string& introWipe, const std::string& introWhoosh,
                                           const std::string& outroCurtain, const std::string& outroLogo,
                                           const std::string& output, const std::string& pictureEnding, double endHold)
{
    const bool intro = !introCard.empty() && !introWipe.empty();
    const bool whoosh = intro && !introWhoosh.empty();
    const bool outro = !outroCurtain.empty() && !outroLogo.empty();
    const std::string fps = std::to_string(framesPerSecond);
    const std::string size = std::to_string(kWidth) + ":" + std::to_string(kHeight);
    const double length = static_cast<double>(frames) / framesPerSecond;
    // How long the title card runs before the cut into the highlight.
    const double lead = intro ? kIntroSeconds : 0.0;
    // The last picture held: under the end card, and before it for as long as
    // the clip was cut short to end before the end-of-match film.
    endHold = std::max(0.0, std::min(endHold, clip_end::kLongestHoldSeconds));
    const double hold = (outro ? kOutroHold : 0.0) + endHold;
    const double total = lead + length + hold;
    // When the ending's sweep starts, and when the logo starts to appear behind it.
    const double sweepAt = lead + length + endHold - kSweepLead;
    const double logoAt = sweepAt + kSweepSeconds * 0.55;

    std::vector<std::string> arguments = {"-y", "-loglevel", "error", "-framerate", fps, "-i",
                                          "frame%04d." + (pictureEnding == "tga" ? std::string("tga") : std::string("jpg"))};
    int next = 1;
    const int soundInput = next++;
    if (sound) {
        arguments.insert(arguments.end(), {"-i", "frame.wav"});
    } else {
        // A silent sound track: some players and websites refuse a video with none.
        arguments.insert(arguments.end(), {"-f", "lavfi", "-t", seconds_text(length), "-i", "anullsrc=r=48000:cl=stereo"});
    }
    int cardInput = -1;
    int wipeInput = -1;
    int whooshInput = -1;
    int curtainInput = -1;
    int logoInput = -1;
    if (intro) {
        cardInput = next++;
        wipeInput = next++;
        arguments.insert(arguments.end(), {"-i", introCard, "-i", introWipe});
        if (whoosh) {
            whooshInput = next++;
            arguments.insert(arguments.end(), {"-i", introWhoosh});
        }
    }
    if (outro) {
        curtainInput = next++;
        logoInput = next++;
        arguments.insert(arguments.end(), {"-i", outroCurtain, "-i", outroLogo});
    }

    // One picture held for as long as it is needed. SPEED (28 Nov 2026,
    // evening): each card picture is put into the video's own colours ONCE,
    // before it is held. Held as it came (red, green, blue and see-through),
    // it was turned into the video's colours afresh for every picture of the
    // clip, the whole clip long, for each of the five card layers. Measured on
    // a real 6 second clip with both cards: the video is made 43% faster, and
    // the highlight and title card come out exactly the same.
    const std::string still = "format=yuva420p,loop=loop=-1:size=1:start=0,setpts=N/" + fps + "/TB";
    // "Slides in": 1 at the start time, easing down to 0 over the duration.
    const auto slide = [](double start, double duration) {
        return "pow(1-clip((t-" + seconds_text(start) + ")/" + seconds_text(duration) + ",0,1),3)";
    };
    std::string graph;
    // The highlight: always the full 1920 by 1080 picture, never bars at the
    // sides. It is filmed in that shape already; if a PC could only film
    // another shape, the picture is stretched to fill, the way a 4:3 game
    // fills a wide screen. Also put in the colour range video players expect,
    // with its last picture held under the end card.
    graph += "[0:v]scale=" + size + ":flags=lanczos:in_range=pc:out_range=tv:out_color_matrix=bt709,"
             "setsar=1,format=yuv420p";
    if (hold > 0.0) {
        graph += ",tpad=stop_mode=clone:stop_duration=" + seconds_text(hold);
    }
    graph += ",fps=" + fps;
    if (intro) {
        const int leadFrames = static_cast<int>(lead * framesPerSecond + 0.5);
        const std::string leadFramesText = std::to_string(leadFrames);
        // The panel starts early enough to cover the whole picture at the cut.
        const double wipeAt =
            lead - kWipeSeconds * static_cast<double>(kWipeWidth - kWipeCoverAt) / static_cast<double>(kWipeWidth + kWidth);
        const std::string card = "[" + std::to_string(cardInput) + ":v]";
        const std::string height = std::to_string(kHeight);
        // Behind the title: the highlight's first picture, blurred, darkened
        // and tinted blue, slowly drawing closer.
        graph += ",split[g][s];"
                 "[s]trim=end_frame=1,gblur=sigma=20,eq=brightness=-0.20:saturation=0.65,colorbalance=bs=0.22:bm=0.10,"
                 "zoompan=z='1+0.07*on/" + leadFramesText + "':x='iw/2-(iw/zoom/2)':y='ih/2-(ih/zoom/2)':d=" +
                 leadFramesText + ":s=" + std::to_string(kWidth) + "x" + height + ":fps=" + fps + ",format=yuv420p[bg];";
        // The title card's three pictures: the slab slams in from the left,
        // the name slides in after it, the rest rises into place.
        graph += card + "format=rgba,split=" + std::to_string(kCardLayers) + "[k1][k2][k3];"
                 "[k1]crop=" + size + ":0:0," + still + "[l1];"
                 "[k2]crop=" + size + ":0:" + height + "," + still + ",fade=t=in:st=0.24:d=0.22:alpha=1[l2];"
                 "[k3]crop=" + size + ":0:" + std::to_string(kHeight * 2) + "," + still +
                 ",fade=t=in:st=0.50:d=0.30:alpha=1[l3];"
                 "[bg][l1]overlay=x='-1750*" + slide(0.06, 0.36) + "':y=0:eval=frame[b1];"
                 "[b1][l2]overlay=x='-700*" + slide(0.24, 0.42) + "':y=0:eval=frame[b2];"
                 "[b2][l3]overlay=x=0:y='24*" + slide(0.50, 0.40) + "':eval=frame:shortest=1,format=yuv420p,trim=duration=" +
                 seconds_text(lead) + ",setpts=N/" + fps + "/TB,fps=" + fps + "[card];"
                 "[card][g]concat=n=2:v=1:a=0[v0];";
        // The blue panel crosses left to right over the cut.
        graph += "[" + std::to_string(wipeInput) + ":v]" + still + "[w];"
                 "[v0][w]overlay=x='-" + std::to_string(kWipeWidth) + "+" + std::to_string(kWipeWidth + kWidth) + "*(t-" +
                 seconds_text(wipeAt) + ")/" + seconds_text(kWipeSeconds) + "':y=0:eval=frame:enable='between(t," +
                 seconds_text(wipeAt) + "," + seconds_text(wipeAt + kWipeSeconds) + ")'[v1];";
    } else {
        graph += "[v1];";
    }
    if (outro) {
        // The dark panel sweeps in from the left, fast then slowing, and the
        // logo rises into place behind its bright edge.
        graph += "[" + std::to_string(curtainInput) + ":v]" + still + "[c];"
                 "[v1][c]overlay=x='if(lt(t," + seconds_text(sweepAt) + "),-w,-w*pow(1-min((t-" + seconds_text(sweepAt) +
                 ")/" + seconds_text(kSweepSeconds) + ",1),3))':y=0:eval=frame:enable='gte(t," + seconds_text(sweepAt) +
                 ")'[v2];"
                 // The logo's pictures only begin when it does, so the fade
                 // is not worked on every picture before it.
                 "[" + std::to_string(logoInput) + ":v]" + still + "+" + seconds_text(logoAt) + "/TB,fade=t=in:st=" +
                 seconds_text(logoAt) + ":d=0.4:alpha=1[l];"
                 "[v2][l]overlay=x=0:y='26*" + slide(logoAt, 0.5) + "':eval=frame:enable='gte(t," + seconds_text(logoAt) +
                 ")',format=yuv420p[v];";
    } else {
        graph += "[v1]format=yuv420p[v];";
    }

    // The sound: evened out to a normal loudness whatever the player's volume was.
    const std::string plain = "aformat=sample_fmts=fltp:sample_rates=48000:channel_layouts=stereo";
    graph += "[" + std::to_string(soundInput) + ":a]aresample=48000,";
    if (sound) {
        graph += "loudnorm=I=-16:TP=-1.5:LRA=11,aresample=48000,";
    }
    graph += plain + "[ga];";
    if (intro) {
        // Held back until the title card has gone by putting REAL silence in
        // front of it, sample for sample. (The first version asked for a
        // "delay" instead, and the encoder quietly dropped it whenever there
        // was a picture as well, so the sound ran ahead of the picture by the
        // length of the title card.)
        graph += "anullsrc=r=48000:cl=stereo,atrim=duration=" + seconds_text(lead) + "," + plain + "[q0];"
                 "[q0][ga]concat=n=2:v=0:a=1[a0];";
        if (whoosh) {
            // The rush of air under the wipe, its loudest moment on the cut.
            graph += "anullsrc=r=48000:cl=stereo,atrim=duration=" + seconds_text(lead - kWhooshPeak) + "," + plain + "[q1];"
                     "[" + std::to_string(whooshInput) + ":a]aresample=48000," + plain + "[wh];"
                     "[q1][wh]concat=n=2:v=0:a=1[a1];"
                     "[a0][a1]amix=inputs=2:duration=first:normalize=0[a2];";
        } else {
            graph += "[a0]anull[a2];";
        }
    } else {
        graph += "[ga]anull[a2];";
    }
    graph += "[a2]";
    if (outro) {
        graph += "afade=t=out:st=" + seconds_text(sweepAt) + ":d=0.9,";
    }
    graph += "apad=whole_dur=" + seconds_text(total) + "[a]";

    arguments.insert(arguments.end(),
                     {"-filter_complex", graph, "-map", "[v]", "-map", "[a]", "-t", seconds_text(total), "-r", fps,
                      // SPEED (7 Oct 2026): "veryfast" at quality 17 in place of "medium"
                      // at 20. Measured on five seconds of a real clip: the
                      // video is made in under half the time and the picture
                      // scores the same against the filmed pictures (0.990);
                      // the file comes out about a third bigger.
                      "-c:v", "libx264", "-preset", "veryfast", "-crf", "17", "-maxrate", "18M", "-bufsize", "36M",
                      "-pix_fmt", "yuv420p", "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709",
                      "-color_range", "tv", "-c:a", "aac", "-b:a", "192k", "-movflags", "+faststart", output});
    return arguments;
}

namespace {

// The match's recording on this PC and the player's best highlight in it.
struct Located {
    std::filesystem::path gameRoot;
    std::filesystem::path recording;
    // The pieces to film, in order (one when the kills are close together).
    std::vector<Piece> pieces;
    double tickRate = 64.0;
    // The reader's own score for the highlight; higher is the better clip.
    double score = 0.0;
    Found found;
    // The player's name, the map, and their kills in the round (22 Oct 2026,
    // from a reader of that date or newer; empty from an older one).
    std::string player;
    std::string mapName;
    std::vector<ClipKill> kills;
    double endHold = 0.0;
};

// The last answer, kept so that "what is the highlight" (for the title card)
// and "make the clip" straight after it read the recording once, not twice.
// A big recording takes several seconds to read.
std::mutex g_locatedMutex;
std::string g_locatedKey;
Located g_located;
// One reading at a time: the reader's answer goes through one file.
std::mutex g_readerMutex;

const char* const kSavedIncomplete =
    "The game saved this match's recording on your PC without some of the details it needs to play it back, "
    "so it cannot be made into a clip, and the game server's own recording of the match could not fill the gap "
    "(it may not have been read yet: try again in a few minutes). Matches you join from the launcher from now on "
    "are recorded in a way that avoids this.";

// A recording made ready to be read and played back (the checks are of 11 and
// 26 Oct 2026; put in one place on 28 Nov 2026 so the montage maker gets them
// too). `usable` is the recording itself, or the copy filled in from the game
// server's recording when the game saved it incomplete. False when it was
// saved without starting values and they could not be filled in: such a
// recording cannot be played back to the end, so it is never filmed.
bool usable_recording(const std::filesystem::path& gameRoot, const std::filesystem::path& recording,
                      const std::function<std::vector<std::map<std::string, std::string>>()>& serverBaselines,
                      std::filesystem::path& usable)
{
    usable = recording;
    // 11 Oct 2026: a recording the game saved without some of its
    // starting values cannot be played back to the end, so it is never
    // filmed (see missing_baselines in the header).
    std::vector<std::string> lost;
    // 26 Oct 2026: a recording whose saved list is blank has also lost the
    // names of the players who joined while this player was connecting,
    // even when no starting value is missing. Those are filled in from the
    // server's player list when the host has it; when it does not, the
    // recording is still read and filmed as it is (the reader counts kills
    // on unnamed players for the killer).
    bool listBlank = false;
    const int missingValues = missing_baselines(recording, &lost, &listBlank);
    if (missingValues > 0 || listBlank) {
        if (missingValues > 0) {
            std::string classes;
            for (std::size_t i = 0; i < lost.size() && i < 12; ++i) {
                classes += (i == 0 ? "" : ", ") + lost[i];
            }
            log_warn("core", "clip: " + recording.filename().u8string() + " was saved by the game without " +
                                 std::to_string(lost.size()) + " of its starting values (classes " + classes +
                                 "); asking the host for the game server's own");
        } else {
            log_info("core", "clip: " + recording.filename().u8string() +
                                 " was saved by the game with its table list blank, so the names of players who "
                                 "joined with this player may be missing; asking the host for the game server's "
                                 "player list");
        }
        // 11 Oct 2026: filled in from the game server's recording of the
        // same match (see fill_missing_baselines). The filled-in copy
        // keeps the recording's name, in a folder of its own, so the
        // clip is named and found exactly as before. One is kept, for
        // the next clip of the same match.
        const std::filesystem::path filledFolder =
            gameRoot / "csgo" / "cs_clips" / kSettingsFolder / "filled";
        const std::filesystem::path filled = filledFolder / recording.filename();
        std::error_code fileError;
        const bool reuse = std::filesystem::exists(filled, fileError) &&
                           std::filesystem::last_write_time(filled, fileError) >=
                               std::filesystem::last_write_time(recording, fileError) &&
                           !fileError && missing_baselines(filled, nullptr) == 0;
        std::string fillWhy;
        bool filledIn = reuse;
        if (!reuse) {
            const std::vector<std::map<std::string, std::string>> candidates =
                serverBaselines ? serverBaselines()
                                        : std::vector<std::map<std::string, std::string>>();
            for (std::filesystem::directory_iterator it(filledFolder, fileError), end; !fileError && it != end;
                 it.increment(fileError)) {
                std::error_code removeError;
                std::filesystem::remove(it->path(), removeError);  // only ever one kept
            }
            // The nearest match first; one that is not the same match is
            // refused by the byte for byte check, and the next is tried.
            for (const auto& server : candidates) {
                filledIn = fill_missing_baselines(recording, server, filled, fillWhy);
                if (filledIn) {
                    break;
                }
            }
            if (candidates.empty()) {
                fillWhy = "the host has no starting values from the game server for this match";
            }
        }
        if (!filledIn && missingValues > 0) {
            log_warn("core", "clip: " + recording.filename().u8string() + " cannot be filmed: " +
                                 (fillWhy.empty() ? std::string("no starting values from the server") : fillWhy));
            return false;
        }
        if (!filledIn) {
            log_info("core", "clip: " + recording.filename().u8string() + ": no player names filled in (" +
                                 (fillWhy.empty() ? std::string("nothing from the server") : fillWhy) +
                                 "); the recording is read as it is");
        } else {
            log_info("core", "clip: " + recording.filename().u8string() +
                                 " filled in from the game server's recording" +
                                 (reuse ? std::string(" (the copy made before)") : " (" + fillWhy + ")"));
            usable = filled;
        }
    }
    return true;
}

// Runs the reader on one recording and fills in what it found.
bool read_highlight(const std::filesystem::path& reader, const std::filesystem::path& recording,
                    unsigned long long steamId, Located& out, std::string& problem,
                    const std::string& playerName = std::string(), bool ourGame = false)
{
    std::lock_guard<std::mutex> oneAtATime(g_readerMutex);
    std::error_code ec;
    const std::filesystem::path answerPath = std::filesystem::temp_directory_path(ec) / "csgo_project_clip.json";
    std::filesystem::remove(answerPath, ec);
    std::vector<std::string> arguments = {"clip", recording.u8string(), std::to_string(steamId), answerPath.u8string()};
    // 10 Nov 2026: the username too, so the reader can find the player by name
    // when the recording has nobody with their Steam id (the Demos page). A
    // reader from before then ignores the extra word.
    // 10 Nov 2026 sweep: not a name with a double quote in it or ending in a
    // backslash. run_hidden puts each word in plain quotes, so such a name
    // would run into the words around it; the reader then looks by id only.
    if (!playerName.empty() && playerName.find('"') == std::string::npos && playerName.back() != '\\') {
        arguments.push_back(playerName);
    }
    if (ourGame) {
        arguments.push_back(clip_end::kOurGameWord);  // see clip_end_before_film.hpp
    }
    const int code = run_hidden(reader, arguments, reader.parent_path(), 180);
    std::string parseError;
    const json::Value answer = json::parse(read_file(answerPath), parseError);
    std::filesystem::remove(answerPath, ec);
    if (code != 0 || !answer.is_object() || !answer["ok"].as_bool()) {
        const std::string said = answer["error"].as_string();
        problem = recording_reader::words_for_player(said);
        if (problem != said) {
            log_warn("core", "clip: " + recording.filename().u8string() + " could not be read: " +
                                 recording_reader::words_for_log(said, code));
        }
        return false;
    }
    const json::Value& highlight = answer["highlight"];
    out.tickRate = answer["tickRate"].as_number(0.0);
    if (out.tickRate < 16.0 || out.tickRate > 256.0) {
        out.tickRate = 64.0;
    }
    out.pieces.clear();
    for (const json::Value& segment : highlight["segments"].items()) {
        Piece piece;
        piece.fromTick = segment["fromTick"].as_integer(0);
        piece.toTick = segment["toTick"].as_integer(0);
        out.pieces.push_back(piece);
    }
    if (out.pieces.empty()) {
        // A reader from before 6 Oct 2026: the highlight is one stretch.
        Piece piece;
        piece.fromTick = highlight["fromTick"].as_integer(0);
        piece.toTick = highlight["toTick"].as_integer(0);
        out.pieces.push_back(piece);
    }
    out.endHold = clip_end::end_before_film(out.pieces, answer["filmTick"].as_integer(0), out.tickRate);
    long long total = 0;
    long long previousEnd = 0;
    for (const Piece& piece : out.pieces) {
        if (piece.fromTick <= previousEnd || piece.toTick <= piece.fromTick) {
            problem = "The highlight in the recording could not be placed.";
            return false;
        }
        total += piece.toTick - piece.fromTick;
        previousEnd = piece.toTick;
    }
    if (static_cast<double>(total) > out.tickRate * kLongestClipSeconds) {
        problem = "The highlight in the recording could not be placed.";
        return false;
    }
    out.score = highlight["score"].as_number(0.0);
    out.player = answer["player"].as_string();
    if (answer["foundBy"].as_string() == "name") {
        log_info("core", "clip: " + recording.filename().u8string() + " has no player with this Steam account; found "
                             "the player by their username (\"" + out.player + "\")");
    }
    out.mapName = answer["map"].as_string();
    out.kills.clear();
    for (const json::Value& kill : answer["kills"].items()) {
        ClipKill one;
        one.tick = kill["tick"].as_integer(0);
        one.victim = kill["victim"].as_string();
        one.weapon = kill["weapon"].as_string();
        one.place = kill["place"].as_string();
        one.headshot = kill["hs"].as_bool(false);
        one.wallbang = kill["wallbang"].as_bool(false);
        one.smoke = kill["smoke"].as_bool(false);
        one.noscope = kill["noscope"].as_bool(false);
        one.blind = kill["blind"].as_bool(false);
        one.air = kill["air"].as_bool(false);
        one.afterPlant = kill["afterPlant"].as_bool(false);
        one.underdog = kill["underdog"].as_bool(false);
        one.hp = kill["hp"].as_integer(0);
        if (one.tick > 0) {
            out.kills.push_back(one);
        }
    }
    out.found = Found();
    out.found.ok = true;
    out.found.round = highlight["round"].as_integer(0);
    out.found.kills = highlight["kills"].as_integer(0);
    out.found.versus = highlight["versus"].as_integer(0);
    out.found.kind = highlight["kind"].as_string();
    out.found.title = highlight["title"].as_string();
    for (const json::Value& tag : highlight["tags"].items()) {
        if (!tag.as_string().empty()) {
            out.found.tags.push_back(tag.as_string());
        }
    }
    return true;
}

// Finds the recording of a match on this PC.
bool locate(const GameLaunchSettings& settings, const std::filesystem::path& launcherDir, const Request& request,
            Located& out, std::string& problem)
{
    if (!game_path_ready_for_launch(settings, problem)) {
        return false;
    }
    out = Located();
    out.gameRoot = std::filesystem::u8path(settings.executablePath).parent_path();
    // 10 Nov 2026: the Demos page names the one recording itself.
    const std::vector<std::filesystem::path> recordings =
        !request.recording.empty() ? std::vector<std::filesystem::path>{request.recording}
                                   : find_recordings(out.gameRoot, request.map, request.endedAt);
    if (recordings.empty()) {
        problem = "There is no recording of this match on this PC. Recordings are saved when \"Save a recording of "
                  "every match\" is on in Settings, and the oldest are removed once the folder passes 10 GB.";
        return false;
    }
    std::error_code ec;
    std::string key = std::to_string(request.steamId) + "|" + request.playerName;
    for (const std::filesystem::path& recording : recordings) {
        key += "|" + recording.u8string() + "|" +
               std::to_string(static_cast<long long>(std::filesystem::file_size(recording, ec)));
    }
    {
        std::lock_guard<std::mutex> lock(g_locatedMutex);
        if (key == g_locatedKey) {
            out = g_located;
            return true;
        }
    }
    const std::filesystem::path reader = launcherDir / "assets" / "tools" / "cs-clip.exe";
    if (!std::filesystem::exists(reader, ec)) {
        problem = "This launcher is missing its clip tool (assets\\tools\\cs-clip.exe).";
        return false;
    }
    // Every recording of the match is read (there is more than one when the
    // player rejoined), and the best highlight of them all is the clip.
    bool any = false;
    std::string firstProblem;
    const std::filesystem::path gameRoot = out.gameRoot;
    for (const std::filesystem::path& recording : recordings) {
        Located one;
        one.gameRoot = gameRoot;
        one.recording = recording;
        std::string why;
        std::filesystem::path usable;
        if (!usable_recording(gameRoot, recording, request.serverBaselines, usable)) {
            if (firstProblem.empty()) {
                firstProblem = kSavedIncomplete;
            }
            continue;
        }
        one.recording = usable;
        if (!read_highlight(reader, usable, request.steamId, one, why, request.playerName,
                            clip_end::made_by_our_game(gameRoot, recording))) {
            if (firstProblem.empty()) {
                firstProblem = why;
            }
            continue;
        }
        if (!any || one.score > out.score) {
            out = one;
            any = true;
        }
    }
    if (!any) {
        problem = firstProblem.empty() ? std::string(recording_reader::kNoHighlight) : firstProblem;
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(g_locatedMutex);
        g_locatedKey = key;
        g_located = out;
    }
    return true;
}

}  // namespace

Found find(const GameLaunchSettings& settings, const std::filesystem::path& launcherDir, const Request& request)
{
    Located located;
    std::string problem;
    if (!locate(settings, launcherDir, request, located, problem)) {
        Found none;
        none.error = problem;
        return none;
    }
    return located.found;
}

Status status()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_status;
}

bool busy()
{
    return g_busy.load();
}

void stop_filming()
{
    // (29 Nov 2026: a film list too, which between two recordings is not
    // "busy" but would start the next one.)
    if (g_busy.load() || g_montageQueueRunning.load()) {
        g_stopFilming = true;
    }
}

std::string fatal_console_line(const std::string& consoleText)
{
    // Lines the game writes just before it stops on an error box.
    static const char* const kFatal[] = {
        "GetDynamicBaseline:", "CL_CopyNewEntity:", "Error reading string table", "Host_Error:",
        "Engine Error", "FATAL ERROR",
    };
    std::size_t at = 0;
    while (at < consoleText.size()) {
        std::size_t end = consoleText.find('\n', at);
        if (end == std::string::npos) {
            end = consoleText.size();
        }
        const std::string line = trimmed(consoleText.substr(at, end - at));
        for (const char* fatal : kFatal) {
            if (line.find(fatal) != std::string::npos) {
                return line.size() > 300 ? line.substr(0, 300) : line;
            }
        }
        at = end + 1;
    }
    return std::string();
}

// What differs between filming a highlight clip and filming montage footage
// (28 Nov 2026): the commands the game runs first, the script that films, and
// whether the watermark is in the picture.
struct FilmPlan {
    std::string cfgText;
    std::string vdmText;
    bool watermark = true;
    std::string logLine;
    // The picture filmed. A highlight clip is always 1920 by 1080.
    int width = kWidth;
    int height = kHeight;
    // Montage footage (12 Dec 2026): the game may use our own movie layers
    // (GameLaunchExtras::movieFilming). Never for a highlight clip.
    bool movieFilming = false;
};

// Everything from the filming game's own settings folder to the game being
// started out of sight and the filming thread watching it. This is the second
// half of start() as it always was, moved here unchanged so the montage maker
// starts the game in exactly the same way. `job` already says where the
// pictures go.
bool launch_filming(GameProcess& game, ClientState& state, const GameLaunchSettings& settings, Job job,
                    const std::filesystem::path& gameRoot, const std::filesystem::path& recording,
                    unsigned long long steamId, const FilmPlan& plan)
{
    const auto fail = [](const std::string& why) {
        set_status("failed", why);
        g_montageRunning = false;
        g_busy = false;
        return false;
    };
    std::error_code ec;
    const std::string stem = recording.stem().string();
    const std::filesystem::path clipsFolder = gameRoot / "csgo" / "cs_clips";
    // The filming game's own settings folder. The player's crosshair, view
    // model and the rest come across in a copy of their config; the picture
    // settings are theirs with the filming ones on top.
    const std::filesystem::path settingsFolder = clipsFolder / kSettingsFolder;
    job.markerPath = settingsFolder / kMutedMarker;
    std::filesystem::create_directories(settingsFolder / "cfg", ec);
    const std::filesystem::path ownCfg = players_cfg_folder(gameRoot, steamId);
    std::string ownVideo;
    if (!ownCfg.empty()) {
        for (const char* name : {"config.cfg", "video.txt"}) {
            if (std::filesystem::exists(ownCfg / name, ec)) {
                job.remembered.emplace_back(ownCfg / name, read_file(ownCfg / name));
            }
        }
        std::filesystem::copy_file(ownCfg / "config.cfg", settingsFolder / "cfg" / "config.cfg",
                                   std::filesystem::copy_options::overwrite_existing, ec);
        ownVideo = read_file(ownCfg / "video.txt");
        // WHY THE FIRST BACKGROUND CLIPS HAD NO GAME SOUND (5 Oct 2026): the
        // player's config says snd_mute_losefocus 1, and the filming game is
        // never the window in front. The game read that setting at start-up
        // and shut its sound off before csgo_project_clip.cfg had run, so
        // the sound saved with the pictures was pure silence. The copy the
        // filming game starts from now says 0 from the very first moment.
        {
            const std::filesystem::path filmConfig = settingsFolder / "cfg" / "config.cfg";
            std::istringstream lines(read_file(filmConfig));
            std::string kept;
            std::string one;
            while (std::getline(lines, one)) {
                if (!one.empty() && one.back() == '\r') {
                    one.pop_back();
                }
                if (one.compare(0, 19, "snd_mute_losefocus ") == 0 || one.compare(0, 22, "engine_no_focus_sleep ") == 0) {
                    continue;
                }
                kept += one + "\n";
            }
            kept += "snd_mute_losefocus \"0\"\nengine_no_focus_sleep \"0\"\n";
            write_file(filmConfig, kept);
        }
    } else {
        log_info("core", "clip: the player's own settings folder was not found; the clip uses the game's defaults");
    }
    if (ownVideo.empty()) {
        ownVideo = read_file(gameRoot / "csgo" / "cfg" / "video.txt");
    }
    const std::string filmVideo = film_video_txt(ownVideo, plan.width, plan.height);
    if (!filmVideo.empty()) {
        write_file(settingsFolder / "cfg" / "video.txt", filmVideo);
    }

    // The commands the game runs before filming, and the script that films.
    job.cfgPath = gameRoot / "csgo" / "cfg" / (std::string(kFilmCfgName) + ".cfg");
    if (!write_file(job.cfgPath, plan.cfgText)) {
        return fail("The clip settings could not be written in the game folder.");
    }
    // A recording that holds commands the filming game must not run again
    // (the player changed the screen size mid-match, say) is filmed from a
    // cleaned copy in the settings folder. Any other recording is filmed
    // itself, exactly as before. See clean_recording in the header.
    std::string playName = std::string("cs_recordings/") + stem;
    {
        // 11 Oct 2026: a recording filled in from the server's sits in
        // cs_clips\_settings\filled, not cs_recordings.
        std::error_code relativeError;
        const std::string folder =
            std::filesystem::relative(recording.parent_path(), gameRoot / "csgo", relativeError).generic_u8string();
        if (!relativeError && (folder.empty() || folder == ".")) {
            // 10 Nov 2026: a recording at the top of the csgo folder (the
            // Demos page lists those too).
            playName = stem;
        } else if (!relativeError && folder != "cs_recordings" && folder.find("..") == std::string::npos) {
            playName = folder + "/" + stem;
        }
    }
    job.vdmPath = recording.parent_path() / (stem + ".vdm");
    {
        const std::filesystem::path cleaned = settingsFolder / (std::string(kCleanedName) + ".dem");
        std::filesystem::remove(cleaned, ec);
        std::filesystem::remove(settingsFolder / (std::string(kCleanedName) + ".vdm"), ec);
        std::vector<std::string> blanked;
        bool tablesSkipped = false;
        int menusClosed = 0;
        const int count = clean_recording(recording, cleaned, &blanked, &tablesSkipped, &menusClosed);
        if (count > 0) {
            job.cleanedRecording = cleaned;
            job.vdmPath = settingsFolder / (std::string(kCleanedName) + ".vdm");
            playName = std::string("cs_clips/") + kSettingsFolder + "/" + kCleanedName;
            if (tablesSkipped) {
                log_info("core", "clip: the recording's saved table list has no details in it; a copy that "
                                 "leaves that list out is filmed");
            }
            if (menusClosed > 0) {
                log_info("core", "clip: the recording starts with the team menu being opened (" +
                                     std::to_string(menusClosed) +
                                     " time(s)); a copy in which it is closed again is filmed, so it does not "
                                     "cover the clip");
            }
            if (!blanked.empty()) {
                log_info("core", "clip: the recording holds " + std::to_string(blanked.size()) +
                                     " saved commands the filming game must not run; a cleaned copy is filmed");
            }
            for (std::size_t i = 0; i < blanked.size() && i < 12; ++i) {
                log_info("core", "clip:   left out: " + blanked[i]);
            }
        } else if (count < 0) {
            log_warn("core", "clip: the recording could not be checked for saved commands; it is filmed as it is");
        }
    }
    if (!write_file(job.vdmPath, plan.vdmText)) {
        std::filesystem::remove(job.cfgPath, ec);
        if (!job.cleanedRecording.empty()) {
            std::filesystem::remove(job.cleanedRecording, ec);
        }
        return fail("The clip instructions could not be written beside the recording.");
    }

    // Started without the player's own start-up options (a full screen or a
    // screen size of theirs would fight the filming ones), with the
    // watermark on and match recording off for this one start.
    GameLaunchSettings film = settings;
    film.launchArgs.clear();
    film.watermark = plan.watermark;
    film.watermarkAlways = plan.watermark;
    film.recordMatches = false;
    film.lockCursor = false;
    GameLaunchExtras extras;
    extras.background = true;
    extras.userLocalFolder = settingsFolder;
    extras.movieFilming = plan.movieFilming;
    extras.args = "-windowed -noborder -w " + std::to_string(plan.width) + " -h " + std::to_string(plan.height) + " -x " +
                  std::to_string(kOffScreen) + " -y " + std::to_string(kOffScreen) +
                  // -condebug: the game writes its console to csgo\console.log,
                  // which is all there is to read if it closes without filming.
                  " -condebug +snd_mute_losefocus 0 +exec " + kFilmCfgName + " +playdemo " + playName;
    job.consoleLog = gameRoot / "csgo" / "console.log";
    job.playName = playName;
    job.consoleWasThere = std::filesystem::exists(job.consoleLog, ec);
    job.consoleFrom = size_or_zero(job.consoleLog);
#ifdef _WIN32
    job.giveBackTo = GetForegroundWindow();
#endif
    const GameLaunchResult launched = game.launch(film, state, extras);
    if (!launched.success) {
        std::filesystem::remove(job.vdmPath, ec);
        std::filesystem::remove(job.cfgPath, ec);
        if (!job.cleanedRecording.empty()) {
            std::filesystem::remove(job.cleanedRecording, ec);
        }
        return fail(launched.message);
    }
    job.processId = static_cast<unsigned long>(game.process_id());
    job.startAgain = [&game, &state, film, extras]() -> unsigned long {
        const GameLaunchResult again = game.launch(film, state, extras);
        return again.success ? static_cast<unsigned long>(game.process_id()) : 0UL;
    };
    log_info("core", plan.logLine);
    set_status("filming", "Getting the recording ready in the background...");
    std::thread(film_and_finish_safely, std::ref(game), settings, std::move(job)).detach();
    return true;}

bool start(GameProcess& game, ClientState& state, const GameLaunchSettings& settings,
           const std::filesystem::path& launcherDir, const Request& request)
{
    if (g_montageRunning.load() || g_montageQueueRunning.load()) {
        // 28 Nov 2026: montage footage is being filmed. The clip's own status
        // says so (set_status would send it to the montage's).
        std::lock_guard<std::mutex> lock(g_mutex);
        g_status = Status();
        g_status.state = "failed";
        g_status.message = "Montage footage is being filmed right now. Make the clip when that has finished.";
        return false;
    }
    if (g_busy.exchange(true)) {
        return false;  // one at a time; status() already says what is happening
    }
    // 10 Nov 2026 sweep: if anything below throws (the bridge catches it and
    // tells the page), "busy" must not stay set. It used to, and then no clip
    // could be made and no recording watched until the launcher was restarted.
    // Only acts while an exception is on its way out; a normal return leaves
    // g_busy exactly as before.
    struct BusyResetOnThrow {
        int exceptionsBefore = std::uncaught_exceptions();
        ~BusyResetOnThrow()
        {
            if (std::uncaught_exceptions() > exceptionsBefore) {
                g_busy = false;
                try {
                    set_status("failed", "The clip could not be got ready. Nothing was saved.");
                } catch (...) {
                }
            }
        }
    } busyResetOnThrow;
    g_stopFilming = false;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_onDone = request.onDone;
    }
    {
        // 7 Oct 2026: forget the name of the clip made before this one. It
        // was only ever set, never cleared, and the Clips page leaves out
        // the file with that name while a clip is being made -- so the clip
        // finished last went missing from the page for as long as the next
        // one was being filmed. The new clip's name is set when its video
        // starts being written (name_for_clip).
        std::lock_guard<std::mutex> lock(g_namesMutex);
        g_makingFile.clear();
    }
    const auto fail = [](const std::string& why) {
        set_status("failed", why);
        g_busy = false;
        return false;
    };
    set_status("working", "Finding your highlight in the recording...");
    if (game.running()) {
        return fail("Close the game first: a clip is filmed by a second copy of the game running out of sight.");
    }
#ifdef _WIN32
    if (!steam_open_and_signed_in()) {
        log_warn("core", "clip: Steam is not open (or nobody is signed in to it), so the filming game could not start");
        return fail("Open Steam and sign in first: the clip is filmed by the game, and the game will not start "
                    "without Steam. Then press Make a clip again.");
    }
#endif
    Located located;
    std::string problem;
    if (!locate(settings, launcherDir, request, located, problem)) {
        return fail(problem);
    }
    const std::filesystem::path& gameRoot = located.gameRoot;
    const std::filesystem::path& recording = located.recording;
    const std::vector<Piece>& pieces = located.pieces;
    const long long round = located.found.round;
    const double tickRate = located.tickRate;
    std::error_code ec;

    Job job;
    job.launcherDir = launcherDir;
    job.gameRoot = gameRoot;
    long long filmedTicks = 0;
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        filmedTicks += pieces[i].toTick - pieces[i].fromTick;
        job.prefixes.push_back(piece_prefix(i, pieces.size()));
    }
    job.expectedFrames =
        std::max(kFramesPerSecond, static_cast<int>(static_cast<double>(filmedTicks) / tickRate * kFramesPerSecond));

    // Where the pictures go.
    const std::string stem = recording.stem().string();
    job.clipName = stem + "_round" + std::to_string(round);
    {
        long long startedAt = 0;
        std::string recordedMap;
        job.title = clip_title(parse_recording_name(stem, startedAt, recordedMap) ? recording_base_map(recordedMap)
                                                                                  : request.map,
                               located.found);
        job.recordingStem = stem;
        job.round = round;
    }
    job.pieces = pieces;
    job.tickRate = tickRate;
    job.endHold = located.endHold;
    job.player = located.player;
    job.steamId = request.steamId;
    job.mapName = located.mapName;
    job.kills = located.kills;
    job.found = located.found;
    const std::filesystem::path clipsFolder = gameRoot / "csgo" / "cs_clips";
    job.clipFolder = clipsFolder / job.clipName;
    std::filesystem::remove_all(job.clipFolder, ec);
    std::filesystem::create_directories(job.clipFolder, ec);
    if (ec) {
        return fail("The clips folder could not be made in the game folder.");
    }
    if (!request.introCardPng.empty()) {
        job.introCard = write_file(job.clipFolder / "intro.png", request.introCardPng);
    }

    {
        // A highlight's pictures are all kept until its video is made, with
        // some over for a piece that runs long.
        std::string why;
        job.pictureEnding = film_picture_ending(job.clipFolder, job.expectedFrames * 1.25 * tga_picture_bytes(kWidth, kHeight), why);
        log_info("core", "clip: the game will save " + std::string(job.pictureEnding == "tga" ? "TGA" : "JPEG") +
                             " pictures (" + why + ")");
    }
    FilmPlan plan;
    plan.cfgText = film_cfg_text();
    plan.vdmText = vdm_text(pieces, "cs_clips/" + job.clipName, kFramesPerSecond, job.pictureEnding);
    plan.logLine = "clip: filming round " + std::to_string(round) + " of " + recording.filename().u8string() + " in " +
                   std::to_string(pieces.size()) + (pieces.size() == 1 ? " piece" : " pieces");
    return launch_filming(game, state, settings, std::move(job), gameRoot, recording, request.steamId, plan);
}

// The finished video of this match's highlight, when one has been made on this
// PC: the newest csgo\cs_clips\<recording>_round<N>.mp4. Empty when there is
// none (5 Oct 2026).
std::filesystem::path existing(const GameLaunchSettings& settings, const Request& request)
{
    if (settings.executablePath.empty() ||
        (request.recording.empty() && (request.map.empty() || request.endedAt <= 0))) {
        return {};
    }
    const std::filesystem::path gameRoot = std::filesystem::u8path(settings.executablePath).parent_path();
    // 10 Nov 2026: the Demos page names the one recording itself.
    const std::vector<std::filesystem::path> recordings =
        !request.recording.empty() ? std::vector<std::filesystem::path>{request.recording}
                                   : find_recordings(gameRoot, request.map, request.endedAt);
    if (recordings.empty()) {
        return {};
    }
    // A clip is named after the recording it was filmed from, and a match
    // can have more than one recording.
    std::vector<std::string> prefixes;
    for (const std::filesystem::path& recording : recordings) {
        const std::string stem = narrow_name_or_empty(recording.stem());
        if (!stem.empty()) {
            prefixes.push_back(stem + "_round");
        }
    }
    const auto ours = [&prefixes](const std::string& stem) {
        for (const std::string& prefix : prefixes) {
            if (stem.compare(0, prefix.size(), prefix) == 0) {
                return true;
            }
        }
        return false;
    };
    std::filesystem::path newest;
    std::filesystem::file_time_type newestTime{};
    std::error_code ec;
    // Clips with the new kind of name (7 Oct 2026) are found through the list
    // of names: the ones filmed from this match's recordings.
    {
        const std::filesystem::path clipsFolder = gameRoot / "csgo" / "cs_clips";
        std::vector<NamedClip> names;
        {
            std::lock_guard<std::mutex> lock(g_namesMutex);
            names = read_names(clipsFolder);
        }
        for (const NamedClip& clip : names) {
            bool fromThisMatch = false;
            for (const std::filesystem::path& recording : recordings) {
                fromThisMatch = fromThisMatch || (!clip.recording.empty() &&
                                                  narrow_name_or_empty(recording.stem()) == clip.recording);
            }
            const std::filesystem::path file = clipsFolder / clip.file;
            std::error_code fileError;
            if (!fromThisMatch || !std::filesystem::is_regular_file(file, fileError) ||
                std::filesystem::file_size(file, fileError) < 1024) {
                continue;
            }
            const auto written = std::filesystem::last_write_time(file, fileError);
            if (newest.empty() || written > newestTime) {
                newest = file;
                newestTime = written;
            }
        }
    }
    for (std::filesystem::directory_iterator it(gameRoot / "csgo" / "cs_clips", ec), end; !ec && it != end;
         it.increment(ec)) {
        std::error_code entryError;
        if (!it->is_regular_file(entryError)) {
            continue;
        }
        const std::filesystem::path& file = it->path();
        std::string extension = file.extension().u8string();
        std::transform(extension.begin(), extension.end(), extension.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (extension != ".mp4" || !ours(narrow_name_or_empty(file.stem()))) {
            continue;
        }
        // A video still being written is not offered: the size is checked too.
        if (it->file_size(entryError) < 1024) {
            continue;
        }
        const auto written = it->last_write_time(entryError);
        if (newest.empty() || written > newestTime) {
            newest = file;
            newestTime = written;
        }
    }
    return newest;
}

// Opens a finished clip in the player's usual video player. Only a .mp4 inside
// the game's own cs_clips folder is opened.
bool open_video(const std::filesystem::path& video)
{
    std::error_code ec;
    std::string extension = video.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension != ".mp4" || video.parent_path().filename() != "cs_clips" ||
        !std::filesystem::is_regular_file(video, ec)) {
        return false;
    }
#ifdef _WIN32
    const HINSTANCE opened = ShellExecuteW(nullptr, L"open", video.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(opened) <= 32) {
        log_info("core", "clip: Windows could not open the video (no program is set for .mp4 files?)");
        return false;
    }
    return true;
#else
    return false;
#endif
}

// The name of a map as people say it.
std::string pretty_map_name(const std::string& map)
{
    std::string name = map_name(map);
    for (const char* prefix : {"de_", "cs_", "ar_", "dz_", "gd_", "wm_"}) {
        if (name.compare(0, 3, prefix) == 0 && name.size() > 3) {
            name.erase(0, 3);
            break;
        }
    }
    if (name == "dust2") {
        return "Dust 2";
    }
    std::string pretty;
    bool startOfWord = true;
    for (const char c : name) {
        if (c == '_') {
            if (!pretty.empty() && pretty.back() != ' ') {
                pretty.push_back(' ');
            }
            startOfWord = true;
        } else {
            pretty.push_back(startOfWord ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c);
            startOfWord = false;
        }
    }
    while (!pretty.empty() && pretty.back() == ' ') {
        pretty.pop_back();
    }
    return pretty.empty() ? "Clip" : pretty;
}

namespace {

// The reader's headline ("ONE TAP CLUTCH", "4K CLUTCH", "1v3 CLUTCH") as it
// goes in a file name: "One Tap Clutch", "4k Clutch", "1v3 Clutch". Short
// words that are always capitals (HP, AWP) stay that way, and anything
// Windows will not have in a file name is left out (12 Oct 2026).
std::string file_name_words(const std::string& headline)
{
    static const std::set<std::string> keepCapitals = {"HP", "AWP", "CT", "M249", "R8", "SSG"};
    std::string out;
    std::string word;
    const auto flush = [&]() {
        if (word.empty()) {
            return;
        }
        if (keepCapitals.count(word) == 0) {
            for (std::size_t i = 0; i < word.size(); ++i) {
                const unsigned char c = static_cast<unsigned char>(word[i]);
                word[i] = static_cast<char>(i == 0 ? std::toupper(c) : std::tolower(c));
            }
        }
        out += word;
        word.clear();
    };
    for (const char c : headline) {
        if (std::string("\\/:*?\"<>|").find(c) != std::string::npos || static_cast<unsigned char>(c) < 32) {
            continue;
        }
        if (c == ' ' || c == ',') {
            flush();
            if (c == ',') {
                out += ',';
            } else if (!out.empty() && out.back() != ' ') {
                out += ' ';
            }
            continue;
        }
        word.push_back(c);
    }
    flush();
    while (!out.empty() && (out.back() == ' ' || out.back() == '.' || out.back() == ',')) {
        out.pop_back();
    }
    return out;
}

}  // namespace

std::string clip_label(const Found& found)
{
    // The reader names the highlight itself (12 Oct 2026: a 4K that ended as
    // a 1v1 is "4k Clutch", three one taps in a 1v3 "One Tap Clutch").
    const std::string named = file_name_words(found.title);
    if (!named.empty()) {
        return named;
    }
    if (found.kind == "ace") {
        return "Ace";
    }
    if (found.kind == "clutch") {
        return found.versus > 0 ? "1v" + std::to_string(found.versus) + " Clutch" : "Clutch";
    }
    if (found.kills >= 2 && found.kills <= 9) {
        return std::to_string(found.kills) + "k";
    }
    return "Highlight";
}

std::string clip_title(const std::string& map, const Found& found)
{
    return pretty_map_name(map) + " " + clip_label(found);
}

std::filesystem::path clips_folder(const GameLaunchSettings& settings)
{
    if (settings.executablePath.empty()) {
        return {};
    }
    return std::filesystem::u8path(settings.executablePath).parent_path() / "csgo" / "cs_clips";
}

namespace {

std::string lower_extension(const std::filesystem::path& file)
{
    // u8string: see narrow_name_or_empty.
    std::string extension = file.extension().u8string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension;
}

// "2026-10-04_21-05_de_mirage_round12" -> the recording's name and the
// round. False for any other name.
bool parse_old_clip_name(const std::string& stem, std::string& recording, long long& round)
{
    const std::size_t at = stem.rfind("_round");
    if (at == std::string::npos || at == 0 || at + 6 >= stem.size() ||
        stem.find_first_not_of("0123456789", at + 6) != std::string::npos) {
        return false;
    }
    long long startedAt = 0;
    std::string map;
    if (!parse_recording_name(stem.substr(0, at), startedAt, map)) {
        return false;
    }
    recording = stem.substr(0, at);
    round = std::strtoll(stem.c_str() + at + 6, nullptr, 10);
    return true;
}

// Gives clips made before 7 Oct 2026 the new kind of name. What each one
// shows is read from its recording when that is still on this PC; otherwise
// it is named for its map and round ("Mirage round 12").
//
// This reads each clip's recording, a few seconds apiece, so the Clips page
// never waits for it (7 Oct 2026 fix: it used to, and the first opening of
// the page took half a minute). The page lists the folder straight away and
// the renaming goes on behind it.
std::atomic<bool> g_renaming{false};
// Clips that could not be renamed this run (open in a video player), so the
// same recording is not read again and again.
std::mutex g_stuckMutex;
std::set<std::string> g_stuck;

std::vector<std::filesystem::path> old_clips(const std::filesystem::path& clipsFolder)
{
    std::vector<std::filesystem::path> old;
    std::error_code ec;
    std::lock_guard<std::mutex> lock(g_stuckMutex);
    for (std::filesystem::directory_iterator it(clipsFolder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entryError;
        std::string recording;
        long long round = 0;
        if (it->is_regular_file(entryError) && lower_extension(it->path()) == ".mp4" &&
            it->file_size(entryError) >= 1024 && parse_old_clip_name(narrow_name_or_empty(it->path().stem()), recording, round) &&
            g_stuck.count(it->path().filename().u8string()) == 0) {
            old.push_back(it->path());
        }
    }
    return old;
}

// Gives clips from older versions their new names.
void rename_old_clips(const std::filesystem::path& gameRoot, const std::filesystem::path& launcherDir,
                      unsigned long long steamId)
{
    static std::mutex oneAtATime;
    std::lock_guard<std::mutex> only(oneAtATime);
    const std::filesystem::path clipsFolder = gameRoot / "csgo" / "cs_clips";
    const std::vector<std::filesystem::path> old = old_clips(clipsFolder);
    std::error_code ec;
    const std::filesystem::path reader = launcherDir / "assets" / "tools" / "cs-clip.exe";
    for (const std::filesystem::path& file : old) {
        if (g_busy.load()) {
            return;
        }
        std::string recording;
        long long round = 0;
        parse_old_clip_name(narrow_name_or_empty(file.stem()), recording, round);
        long long startedAt = 0;
        std::string map;
        parse_recording_name(recording, startedAt, map);
        map = recording_base_map(map);
        std::string title = pretty_map_name(map) + " round " + std::to_string(round);
        const std::filesystem::path demo = gameRoot / "csgo" / "cs_recordings" / (recording + ".dem");
        if (steamId != 0 && std::filesystem::exists(demo, ec) && std::filesystem::exists(reader, ec)) {
            Located read;
            std::string why;
            if (read_highlight(reader, demo, steamId, read, why, std::string(), clip_end::made_by_our_game(gameRoot, demo)) &&
                read.found.round == round) {
                title = clip_title(map, read.found);
            }
        }
        std::lock_guard<std::mutex> lock(g_namesMutex);
        std::vector<NamedClip> names = read_names(clipsFolder);
        NamedClip clip;
        clip.file = free_name(clipsFolder, names, title);
        clip.recording = recording;
        clip.round = round;
        std::error_code renameError;
        std::filesystem::rename(file, clipsFolder / clip.file, renameError);
        if (renameError) {
            log_warn("core", "clip: " + file.filename().u8string() + " could not be renamed (is it open in a video player?)");
            std::lock_guard<std::mutex> stuck(g_stuckMutex);
            g_stuck.insert(file.filename().u8string());
            continue;
        }
        names.push_back(clip);
        write_names(clipsFolder, names);
        log_info("core", "clip: " + file.filename().u8string() + " is now called " + clip.file);
    }
}

}  // namespace

// The list of finished clips.
std::vector<ClipFile> list(const GameLaunchSettings& settings, const std::filesystem::path& launcherDir,
                           unsigned long long steamId)
{
    std::vector<ClipFile> clips;
    const std::filesystem::path clipsFolder = clips_folder(settings);
    if (clipsFolder.empty()) {
        return clips;
    }
    (void)launcherDir;
    (void)steamId;
    std::vector<NamedClip> names;
    std::string beingMade;
    {
        std::lock_guard<std::mutex> lock(g_namesMutex);
        names = read_names(clipsFolder);
        if (g_busy.load()) {
            beingMade = g_makingFile;
        }
    }
    std::error_code ec;
    for (std::filesystem::directory_iterator it(clipsFolder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entryError;
        if (!it->is_regular_file(entryError) || lower_extension(it->path()) != ".mp4") {
            continue;
        }
        // A video still being written is not shown.
        const auto bytes = it->file_size(entryError);
        if (entryError || bytes < 1024 || it->path().filename().u8string() == beingMade) {
            continue;
        }
        ClipFile clip;
        clip.file = it->path().filename().u8string();
        clip.title = it->path().stem().u8string();
        clip.bytes = static_cast<long long>(bytes);
        clip.madeAt = written_at(it->path());
        std::string recording;
        for (const NamedClip& named : names) {
            if (named.file == clip.file) {
                recording = named.recording;
                clip.round = named.round;
            }
        }
        bool oldName = false;
        if (recording.empty()) {
            oldName = parse_old_clip_name(clip.title, recording, clip.round);
        }
        if (!recording.empty()) {
            parse_recording_name(recording, clip.playedAt, clip.map);
            clip.map = recording_base_map(clip.map);
        }
        if (oldName) {
            // Shown under a readable name until the renaming gets to it.
            clip.title = pretty_map_name(clip.map) + " round " + std::to_string(clip.round);
        }
        clips.push_back(std::move(clip));
    }
    std::sort(clips.begin(), clips.end(), [](const ClipFile& a, const ClipFile& b) { return a.madeAt > b.madeAt; });
    return clips;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void rename_old_clips_now(const GameLaunchSettings& settings, const std::filesystem::path& launcherDir,
                          unsigned long long steamId)
{
    const std::filesystem::path clipsFolder = clips_folder(settings);
    if (!clipsFolder.empty() && !g_busy.load()) {
        rename_old_clips(clipsFolder.parent_path().parent_path(), launcherDir, steamId);
    }
}

// Gives clips with an old kind of name the new kind, behind the page: each one's
// recording is read to find out what it shows, a few seconds per clip, once.
bool rename_old_clips_soon(const GameLaunchSettings& settings, const std::filesystem::path& launcherDir,
                           unsigned long long steamId)
{
    if (g_renaming.load()) {
        return true;
    }
    const std::filesystem::path clipsFolder = clips_folder(settings);
    if (clipsFolder.empty() || g_busy.load() || old_clips(clipsFolder).empty()) {
        return false;
    }
    if (g_renaming.exchange(true)) {
        return true;
    }
    const std::filesystem::path gameRoot = clipsFolder.parent_path().parent_path();
    std::thread([gameRoot, launcherDir, steamId] {
        rename_old_clips(gameRoot, launcherDir, steamId);
        g_renaming = false;
    }).detach();
    return true;
}

// The full path of a clip named by the Clips page, or empty unless it is the
// plain name of a .mp4 that is really inside cs_clips.
std::filesystem::path clip_path(const GameLaunchSettings& settings, const std::string& file)
{
    const std::filesystem::path clipsFolder = clips_folder(settings);
    if (clipsFolder.empty() || file.empty() || file.size() > 200 ||
        file.find_first_of("/\\:*?\"<>|") != std::string::npos || file.find("..") != std::string::npos) {
        return {};
    }
    const std::filesystem::path video = clipsFolder / std::filesystem::u8path(file);
    std::error_code ec;
    if (lower_extension(video) != ".mp4" || !std::filesystem::is_regular_file(video, ec)) {
        return {};
    }
    return video;
}

bool show_in_folder(const std::filesystem::path& video)
{
    std::error_code ec;
    if (video.empty() || video.parent_path().filename() != "cs_clips" || !std::filesystem::is_regular_file(video, ec)) {
        return false;
    }
#ifdef _WIN32
    const std::wstring arguments = L"/select,\"" + video.wstring() + L"\"";
    const HINSTANCE opened = ShellExecuteW(nullptr, L"open", L"explorer.exe", arguments.c_str(), nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(opened) > 32;
#else
    return false;
#endif
}

// Deletes a clip and forgets its name.
bool remove_clip(const GameLaunchSettings& settings, const std::string& file)
{
    const std::filesystem::path video = clip_path(settings, file);
    if (video.empty()) {
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::remove(video, ec) || ec) {
        return false;
    }
    const std::filesystem::path clipsFolder = video.parent_path();
    std::lock_guard<std::mutex> lock(g_namesMutex);
    std::vector<NamedClip> names = read_names(clipsFolder);
    const auto gone = std::remove_if(names.begin(), names.end(),
                                     [&file](const NamedClip& clip) { return clip.file == file; });
    if (gone != names.end()) {
        names.erase(gone, names.end());
        write_names(clipsFolder, names);
    }
    return true;
}

// Finds the filming game's sound and turns it off, so the player hears nothing.
void game_started(unsigned long processId, const std::filesystem::path& gameRoot)
{
#ifdef _WIN32
    const std::filesystem::path marker = gameRoot / "csgo" / "cs_clips" / kSettingsFolder / kMutedMarker;
    std::error_code ec;
    if (processId == 0 || !std::filesystem::exists(marker, ec)) {
        return;
    }
    // The game makes its sound a while after it starts, so this looks for it
    // for two minutes.
    std::thread([processId, marker] {
        if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
            return;
        }
        for (int look = 0; look < 60; ++look) {
            if (set_program_muted(static_cast<DWORD>(processId), false)) {
                std::error_code removeError;
                std::filesystem::remove(marker, removeError);
                log_info("core", "clip: the game's sound was turned back on in Windows");
                break;
            }
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
        CoUninitialize();
    }).detach();
#else
    (void)processId;
    (void)gameRoot;
#endif
}

// THE MONTAGE MAKER (28 Nov 2026): see the header. Its code is in a file of
// its own so this one stays readable; it is part of this file when built.
#include "clip_maker_montage.inc"
#include "clip_maker_music.inc"
#include "clip_maker_movie.inc"

}  // namespace clips
}  // namespace cs
