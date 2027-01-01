// ---------------------------------------------------------------------------
// Launch options and the launcher's own settings file: defaults, tidying what a player typed, loading,
// the config the game starts with.
//
// Split out of game_launch.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "game_launch_internal.hpp"

#include "csgo_project/game_problem.hpp"
#include "csgo_project/game_problem_rules.hpp"
#include "csgo_project/interp_choice.hpp"
#include "csgo_project/warmup_quiet_log.hpp"


namespace cs {

// -anon USED TO BE HERE and did nothing at all. main.cpp's runtime argument
// sanitiser lists it among the options that "force Valve account-network flows
// and cause launch-account mismatch errors" and strips it from every launch --
// so the launcher was putting the flag on the command line and then taking it
// straight back off. Removed from the defaults; kRetiredLaunchArgs below takes
// it out of anybody's saved options too, and main.cpp keeps stripping it for a
// player who types it in by hand.
const char* const kDefaultLaunchArgs = "-insecure -nojoy -nomenuvid -novid";
namespace {

// Flags this launcher used to add and no longer does. Dropped from a player's
// saved launch options on the way through, so a retired flag does not sit in
// the settings box looking like it still does something.
const char* const kRetiredLaunchArgs = "-anon";
}  // namespace

// A console command queued AFTER everything else on the command line.
//
// The sniper scope is a VGUI HUD element that takes its bounds from the HUD
// size at the moment its scheme is applied, and players were seeing it drawn
// for a different size than the screen -- the arcs and black bars stopping at
// a line with the game visible past it. `hud_reloadscheme` re-lays the HUD
// out against the mode the game actually ended up in. Queued LAST so it runs
// after the player's own `+exec autoexec` (the usual place a resolution or
// `mat_setvideomode` change lives), and before the `+connect` a match launch
// appends after it. Startup-only: it is a command-line item, so it cannot
// help a size that goes stale mid-session -- typing it in console does.
const char* const kPostLaunchCommands = "+hud_reloadscheme";

const char* const kTileFloatCvar = "cs_tilefloat";
namespace {

const char* const kBuyGridCvar = "cs_buygrid";
}  // namespace

const char* const kWatermarkCvar = "cs_watermark";
const char* const kWatermarkNameCvar = "cs_watermark_name";
const char* const kLaunchCfgName = "csgo_project_launch";
namespace {

// Local match recordings: the cvar the HUD script reads, the folder under
// csgo the recordings go in, and how big that folder may grow.
const char* const kAutoRecordCvar = "cs_autorecord";
}  // namespace

std::string watermark_name_command(const std::string& utf8Name)
{
    // Whole characters only: a UTF-8 lead byte starts a character, a byte
    // of the form 10xxxxxx continues one, so the cut goes before a lead byte.
    std::size_t length = utf8Name.size() < 64 ? utf8Name.size() : 64;
    while (length > 0 && length < utf8Name.size()
           && (static_cast<unsigned char>(utf8Name[length]) & 0xC0) == 0x80) {
        --length;
    }
    if (length == 0) {
        return std::string();
    }
    // 14 Nov 2026: the hex starts with an "n". The game reads every setinfo
    // value as a number as well, and a name whose bytes start like "4e61..."
    // reads as 4 x 10^61 -- too big -- so the console printed "cs_watermark_name
    // is infinite, clamping value" at every start. A letter first makes it read
    // as 0. cs_watermark.js skips the "n" (and still reads the old form).
    static const char* const kDigits = "0123456789abcdef";
    std::string hex = "n";
    hex.reserve(1 + length * 2);
    for (std::size_t i = 0; i < length; ++i) {
        const unsigned char c = static_cast<unsigned char>(utf8Name[i]);
        hex.push_back(kDigits[c >> 4]);
        hex.push_back(kDigits[c & 0x0F]);
    }
    return std::string("setinfo ") + kWatermarkNameCvar + " " + hex;
}

std::vector<std::string> split_launch_args(const std::string& text)
{
    std::vector<std::string> tokens;
    std::istringstream stream(text);
    std::string token;
    while (stream >> token) {
        tokens.push_back(token);
    }
    return tokens;
}

std::string strip_default_launch_args(const std::string& value)
{
    // The fixed flags AND the fixed trailing command: a player who pastes
    // either in by hand must not have it passed twice.
    std::vector<std::string> defaults = split_launch_args(kDefaultLaunchArgs);
    for (const std::string& token : split_launch_args(kPostLaunchCommands)) {
        defaults.push_back(token);
    }
    for (const std::string& token : split_launch_args(kRetiredLaunchArgs)) {
        defaults.push_back(token);
    }
    std::string result;
    for (const std::string& token : split_launch_args(value)) {
        if (std::find(defaults.begin(), defaults.end(), token) != defaults.end()) {
            continue;
        }
        if (!result.empty()) {
            result.push_back(' ');
        }
        result += token;
    }
    return result;
}

std::string normalize_launch_args(const std::string& value, std::vector<std::string>* notes)
{
    // Console commands people commonly write with a '-'.
    static const char* const kConsoleCommands[] = {
        "exec", "connect", "map", "fps_max", "rate", "cl_updaterate", "cl_cmdrate",
        "cl_interp", "cl_interp_ratio", "mat_queue_mode", "con_enable",
        "host_writeconfig", "violence_hblood", "engine_no_focus_sleep", "r_dynamic",
    };

    // Console commands this game no longer has (14 Nov 2026). Old setting
    // guides still list them; the game only answers each with "Unknown
    // command" in the console. Dropped with the value after them.
    static const char* const kRemovedCommands[] = {
        "cl_forcepreload", "r_threaded_renderables", "r_threaded_particles", "demo_enabledemos",
    };

    // Old "FPS boost" start options from setting guides (22 Dec 2026, the
    // crash analyst's list). Each one hurts this game; dropped with its value
    // when it takes one, with the reason in plain words.
    struct FpsBoostOption {
        const char* name;
        bool takesValue;
        const char* why;
    };
    static const FpsBoostOption kFpsBoostOptions[] = {
        {"disable_d3d9ex", false, "it brings back the old alt-tab that reloads every texture, which can crash the game"},
        {"dxlevel", true, "it forces an old graphics mode and can break your video settings"},
        {"high", false, "it puts the game ahead of Windows itself, which makes sound, voice and the mouse stutter"},
        {"threads", true, "the game picks the right number itself, and a wrong number causes stutter and crashes"},
        {"nopreload", false, "it makes the game load things in the middle of a round, which causes stutter"},
        {"preload", false, "it does nothing useful in this game and only makes loading slower"},
    };

    std::vector<std::string> out;
    bool droppingValue = false;
    for (const std::string& token : split_launch_args(value)) {
        if (droppingValue) {
            if (token.size() > 1 && (token[0] == '+' || token[0] == '-')
                && !(token[1] >= '0' && token[1] <= '9') && token[1] != '.') {
                droppingValue = false;
            } else {
                continue;
            }
        }
        if (token.size() > 1 && (token[0] == '+' || token[0] == '-')) {
            const std::string name = token.substr(1);
            bool removed = false;
            for (const char* command : kRemovedCommands) {
                if (name == command) {
                    removed = true;
                    break;
                }
            }
            if (removed) {
                droppingValue = true;
                if (notes) {
                    notes->push_back(name + " is not in this version of the game, so it was taken out");
                }
                continue;
            }
            const FpsBoostOption* boost = nullptr;
            if (token[0] == '-') {
                for (const FpsBoostOption& option : kFpsBoostOptions) {
                    if (game_problem::lower_ascii(name) == option.name) {
                        boost = &option;
                        break;
                    }
                }
            }
            if (boost != nullptr) {
                droppingValue = boost->takesValue;
                if (notes) {
                    notes->push_back("-" + std::string(boost->name) + " was taken out: " + boost->why);
                }
                continue;
            }
            // 2 Dec 2026: CS:GO Project always runs at 128 tick (the owner's
            // call), so a player's own -tickrate is taken out with its number and
            // effective_args() adds -tickrate 128 to every start.
            if (name == "tickrate") {
                droppingValue = true;
                if (notes) {
                    notes->push_back("CS:GO Project always runs at 128 tick, so " + token + " was taken out");
                }
                continue;
            }
        }
        // "-autoexec" / "+autoexec": there is no such parameter and no such
        // console command. The intent is always "run my autoexec.cfg".
        if (token == "-autoexec" || token == "+autoexec") {
            out.push_back("+exec");
            out.push_back("autoexec");
            if (notes) {
                notes->push_back(token + " is not a CS:GO option - using +exec autoexec instead");
            }
            continue;
        }
        bool rewritten = false;
        if (token.size() > 1 && token[0] == '-') {
            const std::string name = token.substr(1);
            for (const char* command : kConsoleCommands) {
                if (name == command) {
                    out.push_back("+" + name);
                    if (notes) {
                        notes->push_back(name + " is a console command, so it needs +" + name +
                                         " (not -" + name + ")");
                    }
                    rewritten = true;
                    break;
                }
            }
        }
        if (!rewritten) {
            out.push_back(token);
        }
    }

    std::string result;
    for (const std::string& token : out) {
        if (!result.empty()) {
            result.push_back(' ');
        }
        result += token;
    }
    return result;
}

namespace {

// 8 Nov 2026: WHERE THE SETTINGS LIVE.
//
// Players said every launcher update reset their settings: language,
// currency, launch options, everything. All of those are in this one file,
// and it used to sit beside the launcher, inside the game folder. That folder
// belongs to the installer. Older installer copies (the one in a player's game
// folder is whatever version they first installed with, and none has ever
// been offered a newer one), "Reinstall", and the full download unpacked with
// "overwrite everything" could each remove the file or put the owner's August
// copy over it.
//
// So the player launcher now keeps it in %APPDATA%\CsgoProject, the same
// folder the sign-in tokens and install id already live in for the same
// reason. Nothing the installer does ever touches that folder.
//
// The first time a launcher with this change starts, the old file beside the
// launcher is copied across, so nobody loses what they have now. If the
// profile folder cannot be used at all, the old place beside the launcher is
// used, exactly as before.
//
// The admin launcher and the host keep the file beside themselves: they are
// not installed by the installer, and the owner runs them from their own
// folders next to the player launcher on the same PC.

std::filesystem::path legacy_controller_config_path()
{
    return module_directory() / "csgo_project_controller.cfg";
}

}  // namespace

#if !(defined(CS_ADMIN_BUILD) && CS_ADMIN_BUILD)
namespace {

std::filesystem::path player_settings_folder()
{
    wchar_t buffer[MAX_PATH] = {};
    const DWORD length = GetEnvironmentVariableW(L"APPDATA", buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return std::filesystem::path();
    }
    return std::filesystem::path(buffer) / L"CsgoProject";
}

// Finds the controller settings file.
std::filesystem::path choose_controller_config_path()
{
    const std::filesystem::path legacy = legacy_controller_config_path();
    const std::filesystem::path folder = player_settings_folder();
    if (folder.empty()) {
        log_warn("settings", "APPDATA is not set, so settings stay beside the launcher: " +
                                 legacy.u8string());
        return legacy;
    }
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    if (!std::filesystem::is_directory(folder, ec)) {
        log_warn("settings", "could not make " + folder.u8string() +
                                 ", so settings stay beside the launcher: " + legacy.u8string());
        return legacy;
    }
    const std::filesystem::path moved = folder / L"csgo_project_controller.cfg";
    if (std::filesystem::is_regular_file(moved, ec)) {
        return moved;
    }
    if (std::filesystem::is_regular_file(legacy, ec)) {
        // Copied, not moved: an older launcher started by hand from the same
        // folder still finds its file.
        std::filesystem::copy_file(legacy, moved, std::filesystem::copy_options::skip_existing, ec);
        if (ec) {
            log_warn("settings", "could not copy the settings to " + moved.u8string() + " (" +
                                     ec.message() + "), so they stay beside the launcher");
            return legacy;
        }
        log_info("settings", "settings moved out of the game folder to " + moved.u8string() +
                                 " so updates cannot reset them");
    }
    return moved;
}

}  // namespace

#endif

// Where csgo_project_controller.cfg lives.
std::filesystem::path controller_config_path()
{
#if defined(CS_ADMIN_BUILD) && CS_ADMIN_BUILD
    return legacy_controller_config_path();
#else
    // Worked out once per run: every settings read and write goes through
    // here, and the copy across must only ever happen once.
    static std::once_flag chosenOnce;
    static std::filesystem::path chosen;
    std::call_once(chosenOnce, [] { chosen = choose_controller_config_path(); });
    return chosen;
#endif
}

// csgo_project_controller.cfg, as key/value pairs. One parser, so a front end
// reading two keys and a front end reading eight cannot disagree about the
// file's format.
std::map<std::string, std::string> read_launcher_config(const std::filesystem::path& path)
{
    std::map<std::string, std::string> values;
    std::FILE* input = _wfopen(path.c_str(), L"r");
    if (input == nullptr) {
        return values;
    }

    // 7 Oct 2026: 8192, was 1024. A line longer than the buffer is read in
    // pieces, and the second piece of a long launch options line could be
    // taken for a setting of its own.
    char buffer[8192]{};
    while (std::fgets(buffer, sizeof(buffer), input) != nullptr) {
        std::string line(buffer);
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        const std::size_t separator = line.find('=');
        if (separator == std::string::npos) {
            continue;
        }
        values[trim_copy(line.substr(0, separator))] = trim_copy(line.substr(separator + 1));
    }
    std::fclose(input);
    return values;
}

bool write_launcher_config(const std::map<std::string, std::string>& changes)
{
    // 7 Oct 2026: one writer at a time. Settings are saved from several
    // background threads, and this reads the file, changes it and writes it
    // back through one spare file. Two at once could lose one of the two
    // changes, or trip over each other's spare file.
    static std::mutex writeMutex;
    std::lock_guard<std::mutex> writeLock(writeMutex);
    // Read first. Anything already in the file that this caller does not
    // mention has to survive -- see the header for why.
    const std::filesystem::path path = controller_config_path();
    std::map<std::string, std::string> values = read_launcher_config(path);
    for (const auto& change : changes) {
        // 7 Oct 2026: the file is one "name=value" per line, so a value with
        // a line break in it would write extra lines, and those would be read
        // back as other settings. Line breaks and other control characters
        // are turned into spaces before anything is saved.
        std::string value = change.second;
        for (char& c : value) {
            if (static_cast<unsigned char>(c) < 32) {
                c = ' ';
            }
        }
        values[change.first] = value;
    }

    // Written to a temporary and moved into place. A config truncated by a
    // crash between fopen and fclose is a launcher that has forgotten where the
    // game is, and this file is rewritten on every settings change.
    const std::filesystem::path temporary = std::filesystem::path(path).concat(L".tmp");
    std::FILE* output = _wfopen(temporary.c_str(), L"w");
    if (output == nullptr) {
        return false;
    }
    for (const auto& value : values) {
        std::fprintf(output, "%s=%s\n", value.first.c_str(), value.second.c_str());
    }
    const bool flushed = std::fflush(output) == 0;
    std::fclose(output);
    if (!flushed) {
        _wremove(temporary.c_str());
        return false;
    }
    if (MoveFileExW(temporary.c_str(), path.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == 0) {
        _wremove(temporary.c_str());
        return false;
    }
    return true;
}

// FIRST OPEN (22 Dec 2026). the owner: "set to monitor refresh rate when first
// opened and then its up to them to change settings after". The game has no
// refresh rate setting of its own (only the -refresh start option), so the
// first time this launcher opens, -refresh with the screen's best rate is
// added to the player's launch options, where they can change or remove it.
// "refresh_set=1" in the settings file means it is never done again. Old
// "FPS boost" options are taken out of the saved line at every start too, so
// Settings shows what the game really gets.
namespace {

// Launcher logs from a run before this one (the owner, 22 Dec 2026: only a
// brand-new install gets the refresh rate). Session logs start with
// "CSGO Project Launcher log (" in the logs folder; launchers before
// those wrote csgo_project_debug.log beside themselves.
int earlier_launcher_logs()
{
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
        return 1;  // cannot tell: treat it as an existing install
    }
    const auto older = [&created](const std::filesystem::path& file) {
        WIN32_FILE_ATTRIBUTE_DATA data{};
        return GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &data) &&
               CompareFileTime(&data.ftLastWriteTime, &created) < 0;
    };
    int count = 0;
    if (older(LauncherLog::directory().parent_path() / L"csgo_project_debug.log")) {
        ++count;
    }
    std::error_code ec;
    for (std::filesystem::directory_iterator it(LauncherLog::directory(), ec), end; !ec && it != end; it.increment(ec)) {
        const std::wstring name = it->path().filename().wstring();
        if (name.rfind(L"CSGO Project Launcher log (", 0) == 0 && older(it->path())) {
            ++count;
        }
    }
    return count;
}

}  // namespace

// 22 Dec 2026, at every launcher start: the first time only, -refresh with the
// screen's best rate goes in the launch options (the owner: "set to monitor
// refresh rate when first opened and then its up to them"); and old "FPS boost"
// options are taken out of the saved line.
void apply_first_open_launch_fixes()
{
    try {
        std::error_code there;
        const bool settingsThere = std::filesystem::is_regular_file(controller_config_path(), there);
        const std::map<std::string, std::string> values = read_launcher_config(controller_config_path());
        const auto argsAt = values.find("args");
        const std::string saved = argsAt == values.end() ? std::string() : argsAt->second;
        std::string args = saved;
        std::map<std::string, std::string> changes;
        const auto done = values.find("refresh_set");
        const bool newInstall = (done == values.end() || done->second != "1") &&
                                game_problem::counts_as_new_install(settingsThere, earlier_launcher_logs());
        if ((done == values.end() || done->second != "1") && !newInstall) {
            // the owner (22 Dec 2026): someone updating keeps their settings as
            // they are; -refresh is never added for them.
            log_info("launch", "first open after an update: the refresh rate is left as the player has it");
            changes["refresh_set"] = "1";
        }
        if (newInstall) {
            DEVMODEW current{};
            current.dmSize = sizeof(current);
            unsigned best = 0;
            if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &current)) {
                std::vector<game_problem::DisplayMode> modes;
                DEVMODEW mode{};
                mode.dmSize = sizeof(mode);
                for (DWORD i = 0; i < 4096 && EnumDisplaySettingsW(nullptr, i, &mode); ++i) {
                    modes.push_back({mode.dmPelsWidth, mode.dmPelsHeight, mode.dmDisplayFrequency});
                }
                best = game_problem::best_refresh_rate(modes, current.dmPelsWidth, current.dmPelsHeight);
            }
            const std::string option = game_problem::refresh_option_for(best);
            if (!option.empty() && !game_problem::has_refresh_option(args)) {
                args = trim_copy(args.empty() ? option : args + " " + option);
                log_info("launch", "first open: the screen's best refresh rate is " + std::to_string(best) +
                                       " Hz, so " + option + " was added to the launch options");
            } else {
                log_info("launch", "first open: the refresh rate was left alone (best " + std::to_string(best) +
                                       " Hz" + (game_problem::has_refresh_option(args) ? ", already chosen" : "") +
                                       ")");
            }
            changes["refresh_set"] = "1";
        }
        std::vector<std::string> notes;
        const std::string cleaned = normalize_launch_args(strip_default_launch_args(args), &notes);
        if (cleaned != saved) {
            changes["args"] = cleaned;
            // Round 2 review (22 Dec 2026): the player is told once which old
            // FPS boost options were taken out, in a window on the page.
            game_problem::Problem told;
            told.kind = "options";
            told.at = static_cast<long long>(std::time(nullptr));
            for (const std::string& note : notes) {
                log_info("launch", "launch options: " + note);
                for (const char* name : {"disable_d3d9ex", "dxlevel", "high", "threads", "nopreload", "preload"}) {
                    if (note.rfind("-" + std::string(name) + " was taken out: ", 0) == 0) {
                        told.removedOptions.push_back("-" + std::string(name));
                    }
                }
            }
            if (!told.removedOptions.empty()) {
                game_problem::set(std::move(told));
            }
        }
        if (!changes.empty() && !write_launcher_config(changes)) {
            log_warn("launch", "first open: the settings file could not be written");
        }
    } catch (...) {
    }
}

// CSGO Project.exe (or, failing that, the old csgo_runtime.exe) in the
// launcher's own folder, or empty when it is not there (a developer's layout
// with the launcher kept apart from the game).
std::filesystem::path bundled_game_executable()
{
    wchar_t buffer[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return std::filesystem::path();
    }
    const std::filesystem::path folder = std::filesystem::path(buffer).parent_path();
    // The new name first. The old one only for a game folder that has not
    // been updated since the rename (29 Sep 2026).
    for (const wchar_t* name : { kGameExeName, kOldGameExeName }) {
        const std::filesystem::path candidate = folder / name;
        std::error_code ec;
        if (std::filesystem::is_regular_file(candidate, ec)) {
            return candidate;
        }
    }
    return std::filesystem::path();
}

namespace {

// A game path saved in Settings before 29 Sep 2026 ends in csgo_runtime.exe.
// Once the game beside it has been updated, that file is gone and the new
// CSGO Project.exe is in its place, so the saved path is moved over to it.
// Any other path is returned as it is.
static std::string renamed_game_path(const std::string& saved)
{
    const std::filesystem::path path = std::filesystem::u8path(saved);
    if (_wcsicmp(path.filename().wstring().c_str(), kOldGameExeName) != 0) {
        return saved;
    }
    std::error_code ec;
    if (std::filesystem::is_regular_file(path, ec)) {
        return saved;
    }
    const std::filesystem::path renamed = path.parent_path() / kGameExeName;
    return std::filesystem::is_regular_file(renamed, ec) ? wide_to_utf8(renamed.wstring()) : saved;
}

}  // namespace

// Reads the start settings. The game is found by itself: the launcher sits in
// its folder.
GameLaunchSettings GameLaunchSettings::load()
{
    GameLaunchSettings settings;
    const std::map<std::string, std::string> values = read_launcher_config(controller_config_path());

    // THE GAME IS FOUND, NOT CHOSEN (26 Sep 2026). A player's launcher lives
    // in the game folder, so CSGO Project.exe is right beside it and there is
    // nothing for them to point at. The configured path is only a fallback
    // for layouts where the launcher is kept apart from the game.
    const std::filesystem::path bundled = bundled_game_executable();
    const auto executable = values.find("executable");
    if (!bundled.empty()) {
        settings.executablePath = wide_to_utf8(bundled.wstring());
        settings.executableAuto = true;
    } else if (executable != values.end() && !executable->second.empty()) {
        settings.executablePath = renamed_game_path(executable->second);
    }
    const auto args = values.find("args");
    if (args != values.end()) {
        // Configs written before the defaults became fixed have them stored
        // in here; strip so they are not passed twice.
        settings.launchArgs = strip_default_launch_args(args->second);
    }
    const auto floats = values.find("tile_floats");
    settings.showItemFloats = floats != values.end() && floats->second == "1";
    const auto buyGrid = values.find("buy_grid");
    settings.buyGrid = buyGrid == values.end() || buyGrid->second != "0";
    const auto lockCursor = values.find("lock_cursor");
    settings.lockCursor = lockCursor == values.end() || lockCursor->second != "0";
    const auto watermark = values.find("watermark");
    settings.watermark = watermark == values.end() || watermark->second != "0";
    const auto watermarkAlways = values.find("watermark_always");
    settings.watermarkAlways = watermarkAlways == values.end() || watermarkAlways->second != "0";
    const auto recordMatches = values.find("record_matches");
    settings.recordMatches = recordMatches == values.end() || recordMatches->second != "0";
    const auto normalLevel = values.find("game_normal_level");
    settings.normalLevel = normalLevel == values.end() || normalLevel->second != "0";
    const auto smooth = values.find("smooth_players");
    settings.smoothPlayers = smooth != values.end() && smooth->second == "1";
    settings.warmupQuietLog = warmup::quiet_log::on(values);
    return settings;
}

std::string GameLaunchSettings::ui_commands() const
{
    // The settings go in a config file the launcher writes at every launch
    // (launch_cfg()), because a +command on the start-up line only ever gets
    // one argument and setinfo needs two. See kLaunchCfgName in the header.
    return std::string("+exec ") + kLaunchCfgName;
}

std::string GameLaunchSettings::launch_cfg(const std::string& utf8Name) const
{
    // Always written, in both states: "off" has to be said as plainly as "on".
    std::string text = "// Written by the CS:GO Project launcher every time it starts the game.\n"
                       "// Anything changed here is replaced at the next start.\n";
    text += std::string("setinfo ") + kTileFloatCvar + (showItemFloats ? " 1\n" : " 0\n");
    // The buy menu: 1 the new grid, 0 the original wheel.
    text += std::string("setinfo ") + kBuyGridCvar + (buyGrid ? " 1\n" : " 0\n");
    // The watermark: 0 off, 1 only during matches, 2 always.
    text += std::string("setinfo ") + kWatermarkCvar
            + (!watermark ? " 0\n" : (watermarkAlways ? " 2\n" : " 1\n"));
    const std::string name = watermark_name_command(utf8Name);
    // An empty name still has to replace the one from the last game.
    text += name.empty() ? std::string("setinfo ") + kWatermarkNameCvar + " \"\"\n" : name + "\n";
    // Local match recordings: 1 the game records every match on this PC.
    text += std::string("setinfo ") + kAutoRecordCvar + (recordMatches ? " 1\n" : " 0\n");
    // The warm-up WATCH key (3 Dec 2026): during a routine R is bound to
    // +wu_r, which reloads and, in Utility Hub, has a bot throw the lineup.
    // If a game closed in the middle of a routine and R was left on +wu_r,
    // these plain versions keep R reloading as normal in every later game.
    text += "alias +wu_r \"+reload\"\nalias -wu_r \"-reload\"\n";
    // The after-match coach in the stats screen (2 Nov 2026): thirteen empty
    // cvars the GC fills (cs_coach_0 to cs_coach_12, see GC/client_progress.cpp
    // and GC/tools/pbin_stats.py). Made empty at every start so an old
    // match's coach never shows.
    for (int slot = 0; slot < 13; ++slot) {
        text += "setinfo cs_coach_" + std::to_string(slot) + " \"\"\n";
    }
    // Honour duels from the scoreboard (2 Nov 2026): what the player menu
    // pressed (cs_duel_out) and the challenge waiting for this player
    // (cs_duel_in). See GC/gc_duel.cpp and GC/tools/pbin_duel.py.
    text += "setinfo cs_duel_out \"\"\nsetinfo cs_duel_in \"\"\n";
    // Case Watch in the Watch tab (8 Dec 2026): the case (cs_watch_in),
    // the panel's buttons (cs_watch_out), a message (cs_watch_note) and the
    // player's recordings (cs_rec_0 to cs_rec_29). See GC/client_progress.h
    // and GC/tools/pbin_watch.py. spec_lock_to_accountid is put back to 0 in
    // case a game closed in the middle of a review, which locks the view.
    text += "setinfo cs_watch_in \"\"\nsetinfo cs_watch_out \"\"\nsetinfo cs_watch_note \"\"\n";
    for (int slot = 0; slot < 30; ++slot) {
        text += "setinfo cs_rec_" + std::to_string(slot) + " \"\"\n";
    }
    text += "spec_lock_to_accountid 0\n";
    // 14 Nov 2026: "demo_enabledemos 1" used to go here (6 Oct 2026, so
    // "record" would never be refused). This game has no such command -- the
    // console said "Unknown command" at every start -- and recording works
    // without it, so it is gone.
    // Netcode and threading, on every start (24 Oct 2026). Not shown in
    // Settings and not part of the launch-options line: this file runs after
    // the player's own autoexec, so these are what the game plays with.
    //   cl_interp 0 + cl_interp_ratio 1: the smallest interpolation the
    //   server's update rate allows (one tick), instead of the default two.
    //   cl_threaded_bone_setup 0 (4 Dec 2026, was 1 since 24 Oct): bone
    //   setup stays on the main thread. With it on, the game crashed twice
    //   in one night of warm-up testing, both times in the same place
    //   (client.dll+1c10a0, the bone merge that puts guns and gloves on a
    //   player model) on a worker thread, a moment after bots were placed.
    //   (14 Nov 2026: r_threaded_renderables and r_threaded_particles used to
    //   be here too. This game does not have them -- each start printed
    //   "Unknown command" for both -- so they did nothing and are gone.)
    // Only with "My connection is bad: smoother players" on: ratio 2, or the
    // values of the player's own autoexec (interp_choice.hpp).
    text += interp_choice::lines(smoothPlayers, interp_choice::read_own_settings(executablePath));
    text += "cl_threaded_bone_setup 0\n";
    // 2 Dec 2026: always 128 tick. The game starts with -tickrate 128 (see
    // effective_args), and these make the player's own game send and take 128
    // updates a second as well -- the game's defaults are 64, which on a local
    // game (warm-ups, practice) left it at 64 whatever the server ran at. Our
    // match servers force the same on their side (gamemode_*_server.cfg).
    text += "cl_updaterate 128\n"
            "cl_cmdrate 128\n"
            "rate 786432\n";
    // Said here as well as on the start-up line (see game_client_port),
    // unless the player chose their own port in the launch options.
    if (launchArgs.find("clientport") == std::string::npos) {
        text += "clientport " + game_client_port() + "\n";
    }
    return text;
}

std::string GameLaunchSettings::effective_args() const
{
    std::string args = kDefaultLaunchArgs;
    // Corrected on the way out as well as when saved (14 Nov 2026), so a line
    // saved before a correction existed (a removed command such as
    // +cl_forcepreload) is fixed without the player opening Settings.
    const std::string extras = trim_copy(normalize_launch_args(launchArgs, nullptr));
    if (!extras.empty()) {
        args += " " + extras;
    }
    // 1 Dec 2026: the game's own local server (warm-up routines, practice)
    // runs at 128 ticks a second, like our servers and the Major demos the
    // grenade lineups came from. At 64 a jump throw flies differently, so a
    // pro lineup copied exactly still missed.
    // 2 Dec 2026: always 128, whatever the player typed (the owner's call).
    // normalize_launch_args has already taken out a player's own -tickrate.
    args += " -tickrate 128";
    // 9 Dec 2026: the game does not listen on 27005 but on a fresh port
    // picked for each start (see game_client_port). On the start-up line so
    // it is set before the game opens its network port; a player's own
    // +clientport in their launch options wins.
    if (extras.find("clientport") == std::string::npos) {
        args += " +clientport " + game_client_port();
    }
    args += " ";
    args += kPostLaunchCommands;
    return args;
}

}  // namespace cs
