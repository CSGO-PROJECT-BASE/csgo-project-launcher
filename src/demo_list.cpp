// The Demos page's list of recordings on this PC. What other files may use
// from here is listed in demo_list.hpp.

#include "csgo_project/demo_list.hpp"

#include "csgo_project/clip_maker.hpp"
#include "csgo_project/game_launch.hpp"
#include "csgo_project/launcher_log.hpp"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
#include <system_error>

namespace cs {
namespace demos {

namespace {

constexpr std::size_t kHeaderSize = 1072;
const char* const kRecordingsFolder = "cs_recordings";
const char* const kWatchFolder = "_watch";
// The copy that is played, inside _watch (see WATCHING in the header).
const char* const kWatchName = "watching";
const char* const kFilledName = "filled";
// A recording whose header still says nought seconds is being written when
// the file was touched this recently; older than this it was left unfinished
// (the game closed in the middle of a match).
constexpr long long kWritingSeconds = 180;

long long read_int(const std::string& bytes, std::size_t at)
{
    std::uint32_t value = 0;
    for (int i = 3; i >= 0; --i) {
        value = (value << 8) | static_cast<unsigned char>(bytes[at + static_cast<std::size_t>(i)]);
    }
    return static_cast<long long>(static_cast<std::int32_t>(value));
}

float read_float(const std::string& bytes, std::size_t at)
{
    std::uint32_t raw = static_cast<std::uint32_t>(read_int(bytes, at));
    float value = 0.0f;
    std::memcpy(&value, &raw, sizeof value);
    return value;
}

// A fixed 260 byte text field: up to its first nought, printable letters only.
std::string read_text(const std::string& bytes, std::size_t at)
{
    std::string text;
    for (std::size_t i = at; i < at + 260 && i < bytes.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(bytes[i]);
        if (c == 0) {
            break;
        }
        if (c >= 32) {
            text.push_back(static_cast<char>(c));
        }
    }
    return text;
}

std::string lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

long long unix_time_of(const std::filesystem::path& file)
{
    std::error_code ec;
    const auto written = std::filesystem::last_write_time(file, ec);
    if (ec) {
        return 0;
    }
    const auto fileNow = std::filesystem::file_time_type::clock::now();
    const long long unixNow = static_cast<long long>(std::time(nullptr));
    return unixNow - static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(fileNow - written).count());
}

// "2026-11-10_20-15_de_mirage" -> when it was started (this PC's clock).
bool started_from_name(const std::string& stem, long long& startedAt)
{
    int year = 0, month = 0, day = 0, hour = 0, minute = 0;
    int used = 0;
    if (std::sscanf(stem.c_str(), "%4d-%2d-%2d_%2d-%2d_%n", &year, &month, &day, &hour, &minute, &used) != 5 ||
        used <= 0) {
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
    return true;
}

bool is_dem(const std::filesystem::path& file)
{
    // u8string, not string(): on Windows string() throws for a name with letters
    // the PC's own code page does not have (10 Nov 2026 sweep).
    return lower(file.extension().u8string()) == ".dem";
}

// Plain enough to type after "playdemo": printable letters with no spaces,
// quotes or command separators.
bool typeable(const std::string& name)
{
    if (!clips::plain_play_name(name)) {
        return false;
    }
    for (const char c : name) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u <= 32 || u >= 127) {
            return false;
        }
    }
    return true;
}

// Adds the recordings of one folder to the list.
void add_folder(const std::filesystem::path& csgo, const std::filesystem::path& folder, bool own,
                std::vector<DemoFile>& out)
{
    std::error_code ec;
    const long long now = static_cast<long long>(std::time(nullptr));
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entryError;
        if (!it->is_regular_file(entryError) || !is_dem(it->path())) {
            continue;
        }
        const std::string name = play_name(csgo, it->path());
        if (name.empty()) {
            continue;
        }
        DemoFile demo;
        demo.file = name + it->path().extension().u8string();
        if (!plain_demo_name(demo.file)) {
            continue;  // a name the page could not send back
        }
        const Header header = read_header(it->path());
        if (!header.ok) {
            continue;
        }
        demo.map = header.map;
        demo.title = clips::pretty_map_name(header.map);
        demo.player = header.client;
        demo.server = header.server;
        demo.seconds = header.seconds > 0.0 && header.seconds < 24.0 * 3600.0 ? header.seconds : 0.0;
        demo.tickRate = demo.seconds > 0.0 && header.ticks > 0 ? static_cast<double>(header.ticks) / demo.seconds : 0.0;
        demo.bytes = static_cast<long long>(it->file_size(entryError));
        demo.endedAt = unix_time_of(it->path());
        demo.own = own;
        const std::string client = lower(header.client);
        demo.gotv = client.find("gotv") != std::string::npos || client.find("sourcetv") != std::string::npos;
        demo.writing = demo.seconds <= 0.0 && demo.endedAt > now - kWritingSeconds;
        long long startedAt = 0;
        demo.playedAt = started_from_name(it->path().stem().u8string(), startedAt)
                            ? startedAt
                            : demo.endedAt - static_cast<long long>(demo.seconds);
        out.push_back(std::move(demo));
    }
}

}  // namespace

// The same from the first bytes of a file, for the tests.
Header parse_header(const std::string& bytes)
{
    Header header;
    if (bytes.size() < kHeaderSize || bytes.compare(0, 8, std::string("HL2DEMO\0", 8)) != 0) {
        return header;
    }
    header.server = read_text(bytes, 16);
    header.client = read_text(bytes, 276);
    header.map = read_text(bytes, 536);
    header.seconds = static_cast<double>(read_float(bytes, 1056));
    if (!(header.seconds >= 0.0) || header.seconds > 1.0e7) {
        header.seconds = 0.0;  // not a number, or nonsense
    }
    header.ticks = std::max(0LL, read_int(bytes, 1060));
    header.frames = std::max(0LL, read_int(bytes, 1064));
    header.ok = true;
    return header;
}

Header read_header(const std::filesystem::path& file)
{
    std::ifstream in(file, std::ios::binary);
    std::string bytes(kHeaderSize, '\0');
    if (!in.read(&bytes[0], static_cast<std::streamsize>(kHeaderSize))) {
        return Header();
    }
    return parse_header(bytes);
}

std::filesystem::path csgo_folder(const GameLaunchSettings& settings)
{
    if (settings.executablePath.empty()) {
        return {};
    }
    return std::filesystem::u8path(settings.executablePath).parent_path() / "csgo";
}

// What "playdemo" is given for a recording inside csgo: its place without
// ".dem", with forward slashes. Empty when it is not inside csgo.
std::string play_name(const std::filesystem::path& csgo, const std::filesystem::path& recording)
{
    std::error_code ec;
    const std::filesystem::path relative = std::filesystem::relative(recording, csgo, ec);
    if (ec || relative.empty()) {
        return {};
    }
    std::string name = relative.generic_u8string();
    if (name.empty() || name.find("..") != std::string::npos || name.find(':') != std::string::npos) {
        return {};
    }
    if (is_dem(relative)) {
        name.resize(name.size() - 4);
    }
    return name;
}

// Whether `file` is a name demo_path() would accept, without looking at the
// disk. For the tests.
bool plain_demo_name(const std::string& file)
{
    if (file.size() < 5 || file.size() > 240 || lower(file.substr(file.size() - 4)) != ".dem") {
        return false;
    }
    if (file.find('\\') != std::string::npos || file.find("..") != std::string::npos ||
        file.find(':') != std::string::npos) {
        return false;
    }
    for (const char c : file) {
        if (static_cast<unsigned char>(c) < 32) {
            return false;
        }
    }
    const std::size_t slash = file.find('/');
    std::string leaf = file;
    if (slash != std::string::npos) {
        if (file.compare(0, slash, kRecordingsFolder) != 0 || file.find('/', slash + 1) != std::string::npos) {
            return false;
        }
        leaf = file.substr(slash + 1);
    }
    return leaf.size() > 4 && leaf[0] != '.';
}

// The full path of a recording named by the page, or empty unless it is a .dem
// file really in one of the two folders above. Nothing else is accepted, so the
// page can never name some other file.
std::filesystem::path demo_path(const GameLaunchSettings& settings, const std::string& file)
{
    const std::filesystem::path csgo = csgo_folder(settings);
    if (csgo.empty() || !plain_demo_name(file)) {
        return {};
    }
    const std::filesystem::path path = csgo / std::filesystem::u8path(file);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        return {};
    }
    // Really in one of the two folders, after anything the file system does
    // with the name (a folder link, say).
    const std::filesystem::path folder = std::filesystem::weakly_canonical(path, ec).parent_path();
    if (ec) {
        return {};
    }
    const std::filesystem::path top = std::filesystem::weakly_canonical(csgo, ec);
    const std::filesystem::path recordings = std::filesystem::weakly_canonical(csgo / kRecordingsFolder, ec);
    if (ec || (folder != top && folder != recordings)) {
        return {};
    }
    return path;
}

std::vector<DemoFile> list(const GameLaunchSettings& settings)
{
    std::vector<DemoFile> out;
    const std::filesystem::path csgo = csgo_folder(settings);
    if (csgo.empty()) {
        return out;
    }
    add_folder(csgo, csgo / kRecordingsFolder, true, out);
    add_folder(csgo, csgo, false, out);
    std::sort(out.begin(), out.end(), [](const DemoFile& a, const DemoFile& b) {
        return a.playedAt != b.playedAt ? a.playedAt > b.playedAt : a.file < b.file;
    });
    return out;
}

// Puts a recording where the game can play it.
Prepared prepare_to_watch(const GameLaunchSettings& settings, const std::filesystem::path& recording,
                          const BaselineAsker& askServer)
{
    Prepared prepared;
    const std::filesystem::path csgo = csgo_folder(settings);
    if (csgo.empty() || recording.empty()) {
        prepared.error = "Set where the game is in Settings first.";
        return prepared;
    }
    std::error_code ec;
    const std::filesystem::path watch = csgo / kRecordingsFolder / kWatchFolder;
    std::filesystem::create_directories(watch, ec);
    // Only the latest copy is kept. One the game still has open will not go,
    // which is fine: it is replaced next time.
    for (std::filesystem::directory_iterator it(watch, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code removeError;
        std::filesystem::remove(it->path(), removeError);
    }

    // A clip's script left beside the recording (the launcher was closed in
    // the middle of filming) would make the game film instead of play.
    const std::filesystem::path script = recording.parent_path() / (recording.stem().u8string() + ".vdm");
    if (!clips::busy() && std::filesystem::exists(script, ec)) {
        std::ifstream in(script, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        in.close();
        if (text.find("cs_clips/") != std::string::npos) {
            std::filesystem::remove(script, ec);
            log_info("core", "demos: removed a clip script left beside " + recording.filename().u8string());
        }
    }

    // Starting values the game saved without their details: filled in from
    // the game server's recording of the same match when the host has it.
    std::filesystem::path source = recording;
    std::vector<std::string> lost;
    bool listBlank = false;
    const int missing = clips::missing_baselines(recording, &lost, &listBlank);
    if ((missing > 0 || listBlank) && askServer) {
        const std::filesystem::path filled = watch / (std::string(kFilledName) + ".dem");
        std::string why;
        for (const auto& server : askServer()) {
            if (clips::fill_missing_baselines(recording, server, filled, why)) {
                source = filled;
                log_info("core", "demos: " + recording.filename().u8string() +
                                     " filled in from the game server's recording (" + why + ")");
                break;
            }
        }
    }
    if (missing > 0 && source == recording) {
        prepared.note = "The game saved this recording without some of the details it needs, so it may stop part "
                        "way through.";
        log_warn("core", "demos: " + recording.filename().u8string() + " is missing " + std::to_string(missing) +
                             " starting values and could not be filled in; playing it anyway");
    }

    // Commands that would close or change the game, an empty table list and
    // the team menu: dealt with in a copy (see clips::clean_recording).
    const std::filesystem::path watching = watch / (std::string(kWatchName) + ".dem");
    std::filesystem::path playFrom = source;
    const int cleaned = clips::clean_recording(source, watching);
    if (cleaned > 0) {
        playFrom = watching;
        log_info("core", "demos: " + recording.filename().u8string() + " is played from a cleaned copy (" +
                             std::to_string(cleaned) + " thing(s) taken out)");
    }

    // A name with spaces or odd letters cannot be typed after "playdemo", so
    // such a recording is played from a copy with a plain name.
    std::string name = play_name(csgo, playFrom);
    if (!typeable(name)) {
        if (playFrom != watching) {
            std::filesystem::copy_file(playFrom, watching, std::filesystem::copy_options::overwrite_existing, ec);
            if (ec) {
                prepared.error = "The recording could not be copied to play it. Is the disk full?";
                return prepared;
            }
        }
        playFrom = watching;
        name = play_name(csgo, playFrom);
    }
    if (!typeable(name)) {
        prepared.error = "This recording could not be opened in the game.";
        return prepared;
    }
    prepared.ok = true;
    prepared.playName = name;
    return prepared;
}

long long ended_at(const std::filesystem::path& file)
{
    return unix_time_of(file);
}

// Deletes a recording (and a copy made to watch it, if any).
bool remove_demo(const GameLaunchSettings& settings, const std::string& file)
{
    const std::filesystem::path path = demo_path(settings, file);
    if (path.empty()) {
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::remove(path, ec) || ec) {
        return false;
    }
    // Its clip script, if one was ever left beside it.
    std::filesystem::remove(path.parent_path() / (path.stem().u8string() + ".vdm"), ec);
    log_info("core", "demos: deleted " + file);
    return true;
}

bool show_in_folder(const std::filesystem::path& recording)
{
    std::error_code ec;
    if (recording.empty() || !std::filesystem::is_regular_file(recording, ec)) {
        return false;
    }
#ifdef _WIN32
    const std::wstring arguments = L"/select,\"" + recording.wstring() + L"\"";
    const HINSTANCE opened = ShellExecuteW(nullptr, L"open", L"explorer.exe", arguments.c_str(), nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(opened) > 32;
#else
    return false;
#endif
}

}  // namespace demos
}  // namespace cs
