// The program's first code: reads the start options, stops a second copy, sets
// up crash catching, and starts the launcher or the host.

#include <windows.h>
#include <shellapi.h>

#include "csgo_project/app.hpp"
#include "csgo_project/closing_limit.hpp"
#include "csgo_project/host_instance.hpp"
#include "csgo_project/host_runtime.hpp"
#include "csgo_project/invite_link.hpp"
#include "csgo_project/webview_profile.hpp"
#include "csgo_project/coordinator_api_client.hpp"
#include "csgo_project/launch_reset.hpp"
#include "csgo_project/launcher_log.hpp"
#include "csgo_project/launcher_state_report.hpp"
#include "csgo_project/coordinator_settings.hpp"
#include "csgo_project/crash_report.hpp"
#include "csgo_project/game_launch.hpp"
#include "csgo_project/local_coordinator.hpp"
#include "csgo_project/web_view_host.hpp"

#include <cctype>
#include <cstdio>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <cwctype>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <typeinfo>
#include <unordered_set>
#include <vector>

namespace {

constexpr wchar_t kCoordinatorBootstrapMutexName[] = L"Local\\CsgoProjectCoordinatorBootstrapMutex";

// ---------------------------------------------------------------------------
// One launcher at a time.
//
// Two copies of this process are not merely untidy: they are two WebView2
// hosts on ONE webview_data profile directory, two matchmaking pollers
// answering the same coordinator as the same player, two bridges writing
// csgo_project_state.tsv, and two Discord presence heartbeats fighting
// over one pipe. Every one of those is a real corruption, and none of them
// looks like "you opened it twice" when it goes wrong.
//
// Local\ rather than Global\: the guard is per Windows session, so two people
// fast-user-switched on one machine still each get a launcher. That is the
// right boundary -- their profiles, their queues and their state files are
// already separate.
//
// The HOST has a check of its own, for the whole machine (host_instance.hpp). A community host and a player launcher on the
// same box are different programs that happen to share an exe, and refusing to
// start the host because somebody has the launcher open would be a rule nobody
// asked for.
// ---------------------------------------------------------------------------

constexpr wchar_t kLauncherInstanceMutexName[] = L"Local\\CsgoProjectLauncherSingleInstance";

class SingleInstanceGuard {
public:
    SingleInstanceGuard() = default;

    SingleInstanceGuard(const SingleInstanceGuard&) = delete;
    SingleInstanceGuard& operator=(const SingleInstanceGuard&) = delete;

    ~SingleInstanceGuard()
    {
        // Releasing is a courtesy, not the mechanism. Windows drops the handle
        // when the process ends however it ends -- including a crash, which is
        // exactly the case where a guard that relied on tidy shutdown would
        // lock the player out of their own launcher until a reboot.
        if (handle_ != nullptr) {
            CloseHandle(handle_);
            handle_ = nullptr;
        }
    }

    // True when THIS process is the one that gets to run.
    //
    // Named-mutex ownership, not a window search: the window does not exist
    // for the first second or so of startup, and two launchers started
    // together would both look around, see nothing, and both continue.
    bool acquire(const wchar_t* name)
    {
        handle_ = CreateMutexW(nullptr, TRUE, name);
        if (handle_ == nullptr) {
            // The guard could not be established at all. Let the launcher
            // start: refusing to run because a mutex could not be created
            // turns an unexplained OS failure into a launcher that never
            // opens, which is strictly worse than the duplicate it prevents.
            cs::log_warn("startup", "Single-instance guard unavailable (error " +
                                        std::to_string(GetLastError()) + "); continuing.");
            return true;
        }
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(handle_);
            handle_ = nullptr;
            return false;
        }
        return true;
    }

private:
    HANDLE handle_ = nullptr;
};

// Brings the launcher that IS running to the front.
//
// Because the second double-click is somebody asking to see their launcher,
// and a process that exits silently is indistinguishable from one that
// crashed. Restore first -- the running copy is very often minimised, which
// is precisely why they clicked the icon again.
//
// SW_RESTORE only when actually minimised: calling it on a maximised window
// un-maximises it, which would punish the player for asking.
void focus_running_launcher()
{
    const HWND existing = FindWindowW(cs::kWebHostWindowClassName, nullptr);
    if (existing == nullptr) {
        return;
    }
    if (IsIconic(existing)) {
        ShowWindow(existing, SW_RESTORE);
    } else if (!IsWindowVisible(existing)) {
        // HIDDEN, not minimised, and the two are not the same thing.
        //
        // A launcher that is hosting the community services hides its window
        // on close rather than exiting (see the WM_CLOSE prompt in
        // web_view_host_window.cpp), so the one case where somebody is most likely
        // to click the icon again -- "where did it go?" -- was the one case
        // this function did nothing about: IsIconic is false for a hidden
        // window, so it fell through to SetForegroundWindow on a window with
        // nothing on screen, and the second click looked like a dead icon.
        ShowWindow(existing, SW_SHOW);
    }
    // SetForegroundWindow is allowed to refuse for a process that does not own
    // the foreground. Nothing to do about that beyond asking: the taskbar
    // button flashes instead, which is still the launcher answering.
    SetForegroundWindow(existing);
}

// The same for the host, and only for a window of this very program: an
// ordinary launcher open in the same login must not be taken for the host.
bool raise_running_host()
{
    return cs::raise_window_that_stays(cs::kWebHostWindowClassName);
}

struct BootstrapLaunchOutcome {
    bool launched = false;
    bool alreadyRunning = false;
    unsigned long lastError = 0;
};

struct BootstrapCheckResult {
    bool coordinatorReady = false;
    bool parseFailure = false;
    std::string errorMessage;
};

struct ChainLaunchConfig {
    bool chainLaunchEnabled = true;
    bool chainLaunchMinimizeToTray = false;
    std::string chainLaunchTarget = "CSGO Project.exe";
    std::string fallbackExecutable;
    std::string fallbackArgs;
};

enum class ChainLaunchStatus {
    Launched,
    BlockedValveRuntimeClone,
    Failed
};

std::string lower_copy(std::string value)
{
    for (char& character : value) {
        character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    }
    return value;
}

std::wstring lower_copy_wide(std::wstring value)
{
    for (wchar_t& character : value) {
        character = static_cast<wchar_t>(std::towlower(character));
    }
    return value;
}

void append_argument_force(std::vector<std::wstring>& arguments, std::wstring_view flag)
{
    arguments.emplace_back(flag);
}

void append_argument_pair_force(std::vector<std::wstring>& arguments, std::wstring_view flag, const std::wstring& value)
{
    arguments.emplace_back(flag);
    arguments.push_back(value);
}

std::string trim_copy(const std::string& value)
{
    std::size_t first = 0;
    while (first < value.size() && std::isspace(static_cast<unsigned char>(value[first])) != 0) {
        ++first;
    }

    std::size_t last = value.size();
    while (last > first && std::isspace(static_cast<unsigned char>(value[last - 1])) != 0) {
        --last;
    }

    return value.substr(first, last - first);
}

bool string_to_bool(const std::string& value)
{
    const std::string normalized = lower_copy(trim_copy(value));
    return normalized == "1" || normalized == "true" || normalized == "yes" || normalized == "on";
}

std::string wide_to_utf8(const wchar_t* text)
{
    if (text == nullptr) {
        return std::string();
    }

    const int requiredSize = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (requiredSize <= 0) {
        return std::string();
    }

    std::string converted(static_cast<std::size_t>(requiredSize), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, converted.data(), requiredSize, nullptr, nullptr);
    converted.pop_back();
    return converted;
}

std::wstring utf8_to_wide(const std::string& text)
{
    if (text.empty()) {
        return std::wstring();
    }

    const int requiredSize = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    if (requiredSize <= 0) {
        return std::wstring();
    }

    std::wstring converted(static_cast<std::size_t>(requiredSize), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, converted.data(), requiredSize);
    converted.pop_back();
    return converted;
}

std::wstring quote_command_argument(const std::wstring& argument)
{
    if (argument.find_first_of(L" \t\"") == std::wstring::npos) {
        return argument;
    }

    std::wstring quoted = L"\"";
    for (wchar_t character : argument) {
        if (character == L'"') {
            quoted += L"\\\"";
        } else {
            quoted.push_back(character);
        }
    }
    quoted.push_back(L'"');
    return quoted;
}

// Splits the start options the way Windows does.
std::vector<std::wstring> split_command_line_wide(const std::wstring& commandLine)
{
    if (commandLine.empty()) {
        return {};
    }

    const std::wstring wrapped = L"x " + commandLine;
    int argumentCount = 0;
    LPWSTR* parsed = CommandLineToArgvW(wrapped.c_str(), &argumentCount);
    if (parsed == nullptr) {
        return {};
    }

    std::vector<std::wstring> arguments;
    for (int index = 1; index < argumentCount; ++index) {
        arguments.push_back(parsed[index]);
    }

    LocalFree(parsed);
    return arguments;
}

std::vector<std::wstring> command_line_arguments_wide()
{
    int argumentCount = 0;
    LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &argumentCount);
    if (arguments == nullptr) {
        return {};
    }

    std::vector<std::wstring> converted;
    converted.reserve(argumentCount > 0 ? static_cast<std::size_t>(argumentCount - 1) : 0);
    for (int index = 1; index < argumentCount; ++index) {
        converted.push_back(arguments[index]);
    }

    LocalFree(arguments);
    return converted;
}

std::vector<std::string> command_line_arguments()
{
    int argumentCount = 0;
    LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &argumentCount);
    if (arguments == nullptr) {
        return {};
    }

    std::vector<std::string> converted;
    converted.reserve(argumentCount > 0 ? static_cast<std::size_t>(argumentCount - 1) : 0);

    for (int index = 1; index < argumentCount; ++index) {
        converted.push_back(wide_to_utf8(arguments[index]));
    }

    LocalFree(arguments);
    return converted;
}

// H2: --headless (also accepted as --host and -headless) turns this process
// into a community host with no window, no WebView2 and no message loop.
// Parsed here, before anything can open a dialog, because "is anyone at the
// screen?" is the question every fatal path below has to ask.
bool wants_headless(const std::vector<std::string>& arguments)
{
    for (const std::string& argument : arguments) {
        const std::string normalized = lower_copy(argument);
        if (normalized == "--headless" || normalized == "-headless" ||
            normalized == "--host" || normalized == "/headless") {
            return true;
        }
    }
    return false;
}

// --host-ui: a community host WITH a window, but only the operator's half of
// one. Same hosting work as --headless -- same coordinator, same services,
// same heartbeat -- and a window showing the diagnostics page instead of the
// launcher, with no sign-in and none of the player features started.
//
// Parsed beside wants_headless and checked after it, because --headless wins:
// a machine told to do both has been told to have no window, and a window is
// the thing the operator asked --host-ui for. Answering "no window" to
// "--headless --host-ui" is the reading that cannot surprise anyone.
// The executable's own file name, lower case, without the extension.
//
// Needed here rather than through module_directory() below because this
// function runs before it in the file, and because the NAME is the only part
// wanted -- see host_build_by_name.
// Wide throughout: path::string() converts through the active code page and
// can throw on a path this process did not choose. Nothing here needs narrow
// text, so nothing here risks it.
std::wstring module_stem_lower()
{
    wchar_t buffer[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return std::wstring();
    }
    return lower_copy_wide(std::filesystem::path(buffer).stem().wstring());
}

// An executable called CsgoProjectHost.exe IS the host, flag or no flag.
//
// This is what makes the "HOST LAUNCHER HERE" folder work the way somebody
// would expect a folder called that to work: double-click the thing inside
// it and you get the host, with no shortcut to set up, no command line to
// remember, and nothing to go wrong when a shortcut is copied to another
// machine and loses its arguments.
//
// The name is checked as a PREFIX so a versioned or renamed copy
// (CsgoProjectHost-1.6.0.exe) still behaves as itself. It is the copied
// admin binary either way: the file name decides the mode, not the build.
bool host_build_by_name()
{
    const std::wstring stem = module_stem_lower();
    return stem.rfind(L"csgoprojecthost", 0) == 0;
}

bool wants_host_ui(const std::vector<std::string>& arguments)
{
    if (host_build_by_name()) {
        return true;
    }
    for (const std::string& argument : arguments) {
        const std::string normalized = lower_copy(argument);
        if (normalized == "--host-ui" || normalized == "-host-ui" ||
            normalized == "--hostui" || normalized == "/host-ui") {
            return true;
        }
    }
    return false;
}

// `--ui web`, `--ui=web` and `--ui gdi` are still ACCEPTED, and now do nothing.
//
// Stage 10 of docs/MIGRATION.md deleted the GDI client, so there is one front
// end and nothing to select. The flag is not rejected because shortcuts,
// scripts and pinned taskbar entries in the wild pass it, and failing to start
// over an argument that used to be correct would be a worse migration than the
// one this flag existed for. `--ui gdi` is logged, because somebody asking for
// a UI that no longer exists should be able to find out why they did not get
// it.
void note_ui_argument(const std::vector<std::string>& arguments)
{
    for (std::size_t index = 0; index < arguments.size(); ++index) {
        const std::string& argument = arguments[index];
        std::string value;
        if (argument == "--ui" || argument == "-ui") {
            if (index + 1 < arguments.size()) {
                value = arguments[index + 1];
            }
        } else if (argument.rfind("--ui=", 0) == 0) {
            value = argument.substr(5);
        } else {
            continue;
        }

        const std::string normalized = lower_copy(value);
        if (normalized == "gdi") {
            // OutputDebugStringA directly: main.cpp's own debug_log is defined
            // further down this file, and the launcher's file logger lives in
            // client_state.hpp, which nothing else here needs.
            OutputDebugStringA("--ui gdi was requested, but the classic interface has been "
                               "removed. Starting the current one.\n");
        }
        return;
    }
}

// The start options as they were typed.
std::wstring command_line_arguments_tail_raw()
{
    const wchar_t* commandLine = GetCommandLineW();
    if (commandLine == nullptr) {
        return std::wstring();
    }

    const wchar_t* cursor = commandLine;
    bool inQuotes = false;

    while (*cursor != L'\0') {
        if (*cursor == L'"') {
            inQuotes = !inQuotes;
            ++cursor;
            continue;
        }

        if (!inQuotes && (*cursor == L' ' || *cursor == L'\t')) {
            break;
        }

        ++cursor;
    }

    while (*cursor == L' ' || *cursor == L'\t') {
        ++cursor;
    }

    return std::wstring(cursor);
}

void show_error(const std::string& message)
{
    MessageBoxA(nullptr, message.c_str(), "CS:GO Project", MB_OK | MB_ICONERROR);
}

void show_chain_launch_error(const std::string& reason, const std::filesystem::path& executablePath, const std::wstring& commandLine)
{
    std::ostringstream builder;
    builder << "Failed to chain-launch game runtime.\n\n"
            << "Reason: " << reason << "\n"
            << "Executable: " << wide_to_utf8(executablePath.c_str()) << "\n"
            << "Arguments: " << wide_to_utf8(commandLine.c_str());
    MessageBoxA(nullptr, builder.str().c_str(), "CS:GO Project - Chain Launch Failed", MB_OK | MB_ICONERROR);
}

std::filesystem::path module_directory()
{
    wchar_t buffer[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (length == 0) {
        return std::filesystem::current_path();
    }

    return std::filesystem::path(buffer).parent_path();
}

std::string local_timestamp();

// Appends one line to csgo_project_debug.log. Used by every fatal-path
// handler below, so a crash always leaves a trace even when the normal
// logging in the app object is already gone.
void write_fatal_line(const std::string& line)
{
    try {
        OutputDebugStringA((line + "\n").c_str());
        // Into this run's own file too. The append below is the belt: it is
        // written directly, with no logger state involved, so it survives a
        // crash that happened while the session log was mid-write or already
        // closed. Both, because a fatal line that only exists in the file
        // nobody sends is a fatal line nobody reads.
        cs::log_error("fatal", line);
        for (const std::filesystem::path base : {module_directory(), std::filesystem::current_path()}) {
            std::ofstream out(base / "csgo_project_debug.log", std::ios::app);
            if (out) {
                out << "[" << local_timestamp() << "] " << line << "\n";
                out.flush();
                break;
            }
        }
    } catch (...) {
    }
}

// std::terminate is what actually kills this process when a background thread
// lets an exception escape: the CRT calls abort(), which __fastfail()s inside
// ucrtbase.dll. __fastfail bypasses SetUnhandledExceptionFilter entirely, so
// without this handler the crash is invisible - Event Viewer names ucrtbase
// as the faulting module and nothing else is recorded anywhere. Rethrowing the
// in-flight exception here recovers what() (and, for filesystem errors, the
// offending path) before the process goes down.
void on_terminate()
{
    std::string detail = "std::terminate called";
    if (std::current_exception()) {
        try {
            std::rethrow_exception(std::current_exception());
        } catch (const std::filesystem::filesystem_error& error) {
            detail += std::string(" - std::filesystem::filesystem_error: ") + error.what();
            std::error_code code = error.code();
            detail += " [code=" + std::to_string(code.value()) + " (" + code.message() + ")";
            if (!error.path1().empty()) {
                detail += " path1=" + wide_to_utf8(error.path1().c_str());
            }
            if (!error.path2().empty()) {
                detail += " path2=" + wide_to_utf8(error.path2().c_str());
            }
            detail += "]";
        } catch (const std::system_error& error) {
            detail += std::string(" - std::system_error: ") + error.what() +
                      " [code=" + std::to_string(error.code().value()) + "]";
        } catch (const std::exception& exception) {
            detail += std::string(" - ") + typeid(exception).name() + ": " + exception.what();
        } catch (...) {
            detail += " - non-standard exception object";
        }
    } else {
        detail += " with no exception in flight (double throw, or a rethrow with no active exception)";
    }

    write_fatal_line("FATAL: " + detail);
    cs::crash_report_note("terminate", nullptr);

    // Hand back to the default behaviour so Windows Error Reporting still sees
    // a crash; the cause is now on disk either way.
    std::abort();
}

// The UCRT calls this instead of returning an error when a CRT function is
// handed something invalid (a null buffer, a bad file handle, a bogus format
// string). The default handler also terminates through ucrtbase, silently.
void on_invalid_parameter(
    const wchar_t* expression,
    const wchar_t* function,
    const wchar_t* file,
    unsigned int line,
    uintptr_t)
{
    std::string detail = "FATAL: CRT invalid parameter";
    detail += " function=" + (function != nullptr ? wide_to_utf8(function) : std::string("<unknown>"));
    detail += " expression=" + (expression != nullptr ? wide_to_utf8(expression) : std::string("<unknown>"));
    if (file != nullptr) {
        detail += " at " + wide_to_utf8(file) + ":" + std::to_string(line);
    }
    write_fatal_line(detail);
    cs::crash_report_note("invalid parameter", nullptr);
    std::abort();
}

void install_crash_diagnostics()
{
    std::set_terminate(on_terminate);
    _set_invalid_parameter_handler(on_invalid_parameter);
    // Drop the modal "abort() has been called" dialog; the log line above is
    // the useful artefact and a blocking message box on a worker thread is not.
    _set_abort_behavior(0, _WRITE_ABORT_MSG);
}

// Last-resort crash logger. Structured exceptions (access violations, etc.)
// unwind past the C++ try/catch in WinMain and would otherwise terminate the
// process silently. Recording the exception code, faulting address and the
// module the address lives in turns an invisible crash into a diagnosable one.
LONG WINAPI log_unhandled_exception(EXCEPTION_POINTERS* info)
{
    try {
        const auto* record = info ? info->ExceptionRecord : nullptr;
        const void* address = record ? record->ExceptionAddress : nullptr;

        wchar_t moduleName[MAX_PATH]{};
        uintptr_t moduleBase = 0;
        if (address != nullptr) {
            HMODULE module = nullptr;
            if (GetModuleHandleExW(
                    GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    reinterpret_cast<LPCWSTR>(address), &module) &&
                module != nullptr) {
                GetModuleFileNameW(module, moduleName, MAX_PATH);
                moduleBase = reinterpret_cast<uintptr_t>(module);
            }
        }

        std::ostringstream builder;
        builder << "FATAL: unhandled exception 0x" << std::hex << std::uppercase
                << (record ? record->ExceptionCode : 0)
                << " at address 0x" << reinterpret_cast<uintptr_t>(address);
        if (moduleBase != 0) {
            builder << " (" << wide_to_utf8(moduleName) << "+0x"
                    << (reinterpret_cast<uintptr_t>(address) - moduleBase) << ")";
        }
        if (record != nullptr &&
            (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION ||
             record->ExceptionCode == EXCEPTION_IN_PAGE_ERROR) &&
            record->NumberParameters >= 2) {
            builder << std::dec << " [op=" << record->ExceptionInformation[0]
                    << " addr=0x" << std::hex << record->ExceptionInformation[1] << "]";
        }
        // 0xE06D7363 is the MSVC "a C++ exception was thrown" code. For a
        // std::exception-derived throw the object pointer lives in
        // ExceptionInformation[1]; recover its what() so the log names the
        // actual cause instead of just KERNELBASE's RaiseException site.
        if (record != nullptr && record->ExceptionCode == 0xE06D7363 &&
            record->NumberParameters >= 2 && record->ExceptionInformation[1] != 0) {
            try {
                const auto* thrown = reinterpret_cast<const std::exception*>(
                    record->ExceptionInformation[1]);
                const char* what = thrown->what();
                if (what != nullptr) {
                    builder << " : " << what;
                }
            } catch (...) {
            }
        }

        const std::string line = builder.str();
        OutputDebugStringA((line + "\n").c_str());
        cs::log_error("fatal", line);
        for (const std::filesystem::path base : {module_directory(), std::filesystem::current_path()}) {
            std::ofstream out(base / "csgo_project_debug.log", std::ios::app);
            if (out) {
                out << "[" << local_timestamp() << "] " << line << "\n";
                out.flush();
                break;
            }
        }
    } catch (...) {
    }
    // A summary for the team's Health numbers (sent on the next start) and a
    // small dump file kept on this PC.
    cs::crash_report_note("exception", info);
    return EXCEPTION_CONTINUE_SEARCH;
}

// Writes a text so it is safe inside JSON.
std::string json_escape(const std::string& value)
{
    std::string escaped;
    escaped.reserve(value.size() + 8);
    for (unsigned char character : value) {
        switch (character) {
        case '"': escaped += "\\\""; break;
        case '\\': escaped += "\\\\"; break;
        case '\b': escaped += "\\b"; break;
        case '\f': escaped += "\\f"; break;
        case '\n': escaped += "\\n"; break;
        case '\r': escaped += "\\r"; break;
        case '\t': escaped += "\\t"; break;
        default:
            if (character < 0x20) {
                static constexpr char hex[] = "0123456789abcdef";
                escaped += "\\u00";
                escaped.push_back(hex[(character >> 4) & 0x0F]);
                escaped.push_back(hex[character & 0x0F]);
            } else {
                escaped.push_back(static_cast<char>(character));
            }
            break;
        }
    }
    return escaped;
}

// True when --coordinator-url was given on the command line, in either the
// "--coordinator-url X" or the "--coordinator-url=X" form.
bool has_coordinator_url_argument(const std::vector<std::string>& args)
{
    for (const std::string& arg : args) {
        if (arg == "--coordinator-url" || arg.rfind("--coordinator-url=", 0) == 0) {
            return true;
        }
    }
    return false;
}

// The line in the log that says how the host was started.
std::string build_startup_log_line(const cs::CoordinatorSettings& settings)
{
    std::ostringstream builder;
    builder << "Coordinator startup resolved: "
            << "url=" << settings.coordinatorUrl
            << " appId=" << settings.appId
            << " depots(client=" << settings.depotClient
            << ",server=" << settings.depotServer
            << ",windows=" << settings.depotWindows
            << ",linux=" << settings.depotLinux
            << ",common=" << settings.depotCommon << ")"
            << " manifests(client=" << settings.manifestClient
            << ",server=" << settings.manifestServer
            << ",windows=" << settings.manifestWindows
            << ",linux=" << settings.manifestLinux
            << ",common=" << settings.manifestCommon << ")"
            << " versions(requiredAppIdVersion=" << settings.requiredAppIdVersion
            << ",requiredAppIdVersion2=" << settings.requiredAppIdVersion2
            << ",priceSheetVersion=" << settings.priceSheetVersion << ")"
            << " releaseDate=" << settings.releaseDate;
    return builder.str();
}

// Saves the host's address to its settings file.
void persist_runtime_config(const cs::CoordinatorSettings& settings)
{
    const std::filesystem::path outputPath = module_directory() / "coordinator_runtime_last.json";
    std::ofstream output(outputPath, std::ios::binary | std::ios::trunc);
    if (!output) {
        return;
    }

    output << "{\n"
           << "  \"coordinatorUrl\": \"" << json_escape(settings.coordinatorUrl) << "\",\n"
           << "  \"appId\": " << settings.appId << ",\n"
           << "  \"depotClient\": " << settings.depotClient << ",\n"
           << "  \"depotServer\": " << settings.depotServer << ",\n"
           << "  \"depotWindows\": " << settings.depotWindows << ",\n"
           << "  \"depotLinux\": " << settings.depotLinux << ",\n"
           << "  \"depotCommon\": " << settings.depotCommon << ",\n"
           << "  \"manifestClient\": " << settings.manifestClient << ",\n"
           << "  \"manifestServer\": " << settings.manifestServer << ",\n"
           << "  \"manifestWindows\": " << settings.manifestWindows << ",\n"
           << "  \"manifestLinux\": " << settings.manifestLinux << ",\n"
           << "  \"manifestCommon\": " << settings.manifestCommon << ",\n"
           << "  \"requiredAppIdVersion\": " << settings.requiredAppIdVersion << ",\n"
           << "  \"requiredAppIdVersion2\": " << settings.requiredAppIdVersion2 << ",\n"
           << "  \"priceSheetVersion\": " << settings.priceSheetVersion << ",\n"
           << "  \"releaseDate\": \"" << json_escape(settings.releaseDate) << "\"\n"
           << "}\n";
}

void debug_log(const std::string& message)
{
    OutputDebugStringA((message + "\n").c_str());
}

std::string local_timestamp()
{
    SYSTEMTIME localTime{};
    GetLocalTime(&localTime);

    std::ostringstream builder;
    builder << std::setfill('0')
            << std::setw(4) << localTime.wYear << '-'
            << std::setw(2) << localTime.wMonth << '-'
            << std::setw(2) << localTime.wDay << ' '
            << std::setw(2) << localTime.wHour << ':'
            << std::setw(2) << localTime.wMinute << ':'
            << std::setw(2) << localTime.wSecond << '.'
            << std::setw(3) << localTime.wMilliseconds;
    return builder.str();
}

void append_bootstrap_diagnostics(const std::string& message)
{
    const std::filesystem::path diagnosticsPath = module_directory() / "coordinator_bootstrap_diagnostics.log";
    std::ofstream output(diagnosticsPath, std::ios::app);
    if (!output) {
        return;
    }

    output << '[' << local_timestamp() << "] " << message << "\n";
}

ChainLaunchConfig load_chain_launch_config()
{
    ChainLaunchConfig config;
    // 8 Nov 2026: the same file the Settings page writes, wherever it now
    // lives (see controller_config_path in game_launch_options.cpp).
    const std::filesystem::path configPath = cs::controller_config_path();

    std::ifstream input(configPath);
    if (!input) {
        return config;
    }

    std::string line;
    while (std::getline(input, line)) {
        const std::size_t separator = line.find('=');
        if (separator == std::string::npos) {
            continue;
        }

        const std::string key = trim_copy(line.substr(0, separator));
        const std::string value = trim_copy(line.substr(separator + 1));
        if (key == "chainLaunchEnabled") {
            config.chainLaunchEnabled = string_to_bool(value);
        } else if (key == "chainLaunchTarget") {
            config.chainLaunchTarget = value;
        } else if (key == "chainLaunchMinimizeToTray") {
            config.chainLaunchMinimizeToTray = string_to_bool(value);
        } else if (key == "executable") {
            config.fallbackExecutable = value;
        } else if (key == "args") {
            config.fallbackArgs = value;
        }
    }

    return config;
}

bool has_explicit_dev_flags(const std::vector<std::string>& arguments)
{
    for (const std::string& argument : arguments) {
        if (argument.rfind("--", 0) == 0) {
            return true;
        }
    }
    return false;
}

// True when Steam started the program as if it were the game.
bool is_steam_style_launch(const std::vector<std::string>& arguments)
{
    wchar_t modulePath[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, modulePath, MAX_PATH);
    if (length == 0) {
        return false;
    }

    const std::filesystem::path executablePath(modulePath);
    // 7 Oct 2026: the file name is kept in a string of its own. It used to be
    // a pointer into the temporary that filename() returns, which is gone by
    // the end of that line, so the comparisons below read freed memory.
    const std::wstring executableNameText = executablePath.filename().wstring();
    const wchar_t* executableName = executableNameText.c_str();
    if (_wcsicmp(executableName, L"csgo.exe") != 0 && _wcsicmp(executableName, L"csgo_runtime.exe") != 0 &&
        _wcsicmp(executableName, L"CSGO Project.exe") != 0) {
        return false;
    }

    return !has_explicit_dev_flags(arguments);
}

bool has_argument(const std::vector<std::wstring>& arguments, std::wstring_view expected)
{
    for (const std::wstring& argument : arguments) {
        if (_wcsicmp(argument.c_str(), expected.data()) == 0) {
            return true;
        }
    }
    return false;
}

bool has_argument_pair(const std::vector<std::wstring>& arguments, std::wstring_view key, const std::wstring& expectedValue)
{
    for (std::size_t index = 0; index + 1 < arguments.size(); ++index) {
        if (_wcsicmp(arguments[index].c_str(), key.data()) == 0 && arguments[index + 1] == expectedValue) {
            return true;
        }
    }
    return false;
}

bool is_switch_argument(const std::wstring& argument)
{
    return !argument.empty() && (argument.front() == L'-' || argument.front() == L'+');
}

// Takes start options out that would connect to Valve's servers.
std::vector<std::wstring> sanitize_runtime_arguments(const std::vector<std::wstring>& arguments, std::vector<std::wstring>& removed)
{
    std::vector<std::wstring> sanitized;
    sanitized.reserve(arguments.size());

    std::unordered_set<std::wstring> seenSwitches;

    for (std::size_t index = 0; index < arguments.size(); ++index) {
        const std::wstring argument = arguments[index];
        const std::wstring normalized = lower_copy_wide(argument);

        // These options force Valve account-network flows and cause launch-account mismatch errors.
        if (normalized == L"-anon") {
            removed.push_back(argument);
            continue;
        }

        if (normalized == L"+connect_lobby" || normalized == L"+connect") {
            removed.push_back(argument);
            if (index + 1 < arguments.size() && !is_switch_argument(arguments[index + 1])) {
                removed.push_back(arguments[index + 1]);
                ++index;
            }
            continue;
        }

        if (is_switch_argument(argument)) {
            const auto inserted = seenSwitches.insert(normalized);
            if (!inserted.second) {
                removed.push_back(argument);
                continue;
            }
        }

        sanitized.push_back(argument);
    }

    return sanitized;
}

// Starts the host part once.
BootstrapLaunchOutcome launch_coordinator_background_once(const cs::CoordinatorSettings& settings)
{
    BootstrapLaunchOutcome outcome;

    HANDLE mutex = CreateMutexW(nullptr, TRUE, kCoordinatorBootstrapMutexName);
    if (mutex == nullptr) {
        outcome.lastError = GetLastError();
        return outcome;
    }

    const DWORD lastError = GetLastError();
    if (lastError == ERROR_ALREADY_EXISTS) {
        outcome.alreadyRunning = true;
        outcome.lastError = lastError;
        CloseHandle(mutex);
        return outcome;
    }

    // The coordinator is fully embedded in this executable now -- no separate
    // directory or Node.js process is spawned anymore.
    static cs::LocalCoordinator localCoordinator;
    std::string errorMessage;
    outcome.launched = localCoordinator.start(settings, errorMessage);
    if (!outcome.launched) {
        outcome.lastError = GetLastError();
    }

    ReleaseMutex(mutex);
    CloseHandle(mutex);
    return outcome;
}

// Checks that the host answers and has what it needs.
BootstrapCheckResult run_coordinator_bootstrap_checks(const cs::CoordinatorSettings& settings)
{
    BootstrapCheckResult result;
    append_bootstrap_diagnostics("Bootstrap start. coordinatorUrl=" + settings.coordinatorUrl);

    const auto start = std::chrono::steady_clock::now();
    auto elapsed_ms = [&start]() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
    };

    cs::CoordinatorApiClient client(settings);
    const cs::CoordinatorApiResult<std::string> initialHealth = client.getHealth(1500);
    if (initialHealth.ok) {
        append_bootstrap_diagnostics("Initial health check OK at " + std::to_string(elapsed_ms()) + "ms");
        result.coordinatorReady = true;
        return result;
    }

    append_bootstrap_diagnostics(
        "Initial health check failed at " + std::to_string(elapsed_ms()) +
        "ms errorCode=" + std::to_string(static_cast<int>(initialHealth.errorCode)) +
        " message=" + initialHealth.errorMessage);

    if (initialHealth.errorCode == cs::CoordinatorApiErrorCode::InvalidUrl) {
        result.parseFailure = true;
        result.errorMessage = initialHealth.errorMessage;
        append_bootstrap_diagnostics("Coordinator URL parse failure detected during initial check. strict coordinator-only gate activated.");
        return result;
    }

    const BootstrapLaunchOutcome launchOutcome = launch_coordinator_background_once(settings);
    if (launchOutcome.alreadyRunning) {
        append_bootstrap_diagnostics("Coordinator launch skipped: already running (mutex exists)");
    } else if (launchOutcome.launched) {
        append_bootstrap_diagnostics("Embedded coordinator started in-process (no external directory or process required).");
    } else {
        append_bootstrap_diagnostics("Coordinator launch failed. lastError=" + std::to_string(launchOutcome.lastError));
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    int attempt = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        ++attempt;

        const cs::CoordinatorApiResult<std::string> retryHealth = client.getHealth(1500);
        if (retryHealth.ok) {
            append_bootstrap_diagnostics(
                "Retry health check OK on attempt " + std::to_string(attempt) +
                " at " + std::to_string(elapsed_ms()) + "ms");
            result.coordinatorReady = true;
            return result;
        }

        append_bootstrap_diagnostics(
            "Retry health check failed on attempt " + std::to_string(attempt) +
            " at " + std::to_string(elapsed_ms()) +
            "ms errorCode=" + std::to_string(static_cast<int>(retryHealth.errorCode)) +
            " message=" + retryHealth.errorMessage);

        if (retryHealth.errorCode == cs::CoordinatorApiErrorCode::InvalidUrl) {
            result.parseFailure = true;
            result.errorMessage = retryHealth.errorMessage;
            append_bootstrap_diagnostics("Coordinator URL parse failure detected during retry check. strict coordinator-only gate activated.");
            return result;
        }
    }

    debug_log("Coordinator remained unavailable after bootstrap retry.");
    append_bootstrap_diagnostics("Coordinator unavailable after 10s bootstrap window. Continuing offline mode.");
    return result;
}

bool is_valve_default_runtime_target(const std::filesystem::path& targetPath)
{
    const std::wstring fileName = targetPath.filename().wstring();
    return _wcsicmp(fileName.c_str(), L"csgo.exe") == 0 || _wcsicmp(fileName.c_str(), L"cs2.exe") == 0;
}

bool is_known_valve_runtime_path(const std::filesystem::path& targetPath)
{
    std::error_code error;
    const std::filesystem::path canonical = std::filesystem::weakly_canonical(targetPath, error);
    // generic_u8string, not generic_string (sweep, 27 Sep 2026): the latter
    // converts to the ANSI code page and throws on a path it cannot map -- a
    // Windows user name in another alphabet was enough.
    const std::string lowered = lower_copy((error ? targetPath : canonical).generic_u8string());

    if (lowered.find("/steamapps/common/counter-strike") != std::string::npos &&
        (lowered.find("/csgo.exe") != std::string::npos || lowered.find("/cs2.exe") != std::string::npos)) {
        return true;
    }

    if (lowered.find("/game/bin/win64/cs2.exe") != std::string::npos) {
        return true;
    }

    return false;
}

bool is_existing_executable(const std::filesystem::path& targetPath)
{
    std::error_code error;
    if (!std::filesystem::exists(targetPath, error) || error) {
        return false;
    }

    if (!std::filesystem::is_regular_file(targetPath, error) || error) {
        return false;
    }

    const std::wstring extension = targetPath.extension().wstring();
    return _wcsicmp(extension.c_str(), L".exe") == 0;
}

// A quick fingerprint of a program file.
std::uint64_t quick_binary_fingerprint(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return 0;
    }

    std::uint64_t hash = 1469598103934665603ull;
    char buffer[4096]{};
    while (input) {
        input.read(buffer, sizeof(buffer));
        const std::streamsize count = input.gcount();
        for (std::streamsize i = 0; i < count; ++i) {
            hash ^= static_cast<unsigned char>(buffer[i]);
            hash *= 1099511628211ull;
        }
    }

    return hash;
}

// True when two program files are the same.
bool has_same_binary_fingerprint(const std::filesystem::path& left, const std::filesystem::path& right)
{
    std::error_code error;
    if (!std::filesystem::exists(left, error) || error) {
        return false;
    }
    if (!std::filesystem::exists(right, error) || error) {
        return false;
    }

    const auto leftSize = std::filesystem::file_size(left, error);
    if (error) {
        return false;
    }
    const auto rightSize = std::filesystem::file_size(right, error);
    if (error) {
        return false;
    }
    if (leftSize != rightSize) {
        return false;
    }

    return quick_binary_fingerprint(left) == quick_binary_fingerprint(right);
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool is_valve_runtime_clone_target(const std::filesystem::path& targetPath)
{
    const std::filesystem::path valveBackup = module_directory() / "csgo.exe.valve.bak";
    return has_same_binary_fingerprint(targetPath, valveBackup);
}

std::filesystem::path resolve_chain_launch_target_path(const ChainLaunchConfig& config)
{
    std::filesystem::path target = trim_copy(config.chainLaunchTarget);
    if (target.empty()) {
        target = std::filesystem::path(L"CSGO Project.exe");
    }

    if (target.is_absolute()) {
        return target;
    }

    return module_directory() / target;
}

// Starts the game directly. Switched off, see kChainLaunchAllowed.
ChainLaunchStatus chain_launch_game_runtime(const ChainLaunchConfig& config,
                                            const cs::CoordinatorSettings& settings,
                                            const std::vector<std::wstring>& originalArgs,
                                            const std::wstring& originalArgsRaw)
{
    const std::filesystem::path targetPath = resolve_chain_launch_target_path(config);
    std::vector<std::wstring> mergedArgs = originalArgs;
    const std::wstring fallbackArgsWide = utf8_to_wide(config.fallbackArgs);
    const std::vector<std::wstring> parsedFallbackArgs = split_command_line_wide(fallbackArgsWide);
    mergedArgs.insert(mergedArgs.end(), parsedFallbackArgs.begin(), parsedFallbackArgs.end());

    std::vector<std::wstring> removedArgs;
    std::vector<std::wstring> launchArgs = sanitize_runtime_arguments(mergedArgs, removedArgs);

    if (!removedArgs.empty()) {
        std::ostringstream removedLog;
        removedLog << "Sanitized runtime args removed=";
        for (std::size_t index = 0; index < removedArgs.size(); ++index) {
            if (index > 0) {
                removedLog << ',';
            }
            removedLog << wide_to_utf8(removedArgs[index].c_str());
        }
        append_bootstrap_diagnostics(removedLog.str());
        debug_log(removedLog.str());
    }

    // The same HUD re-layout the launcher's own Start Game appends (see
    // kPostLaunchCommands in game_launch_options.cpp): after the player's args, so a
    // resolution change in their autoexec has already happened, and before
    // the coordinator flags, which the engine ignores.
    append_argument_force(launchArgs, L"+hud_reloadscheme");

    // Append coordinator flags at the end so they have explicit precedence.
    append_argument_force(launchArgs, L"--coordinator-only");
    append_argument_force(launchArgs, L"--disable-valve-bootstrap");
    append_argument_force(launchArgs, L"--disable-valve-auth");
    append_argument_pair_force(launchArgs, L"--coordinator-url", utf8_to_wide(settings.coordinatorUrl));

    const std::wstring coordinatorUrlWide = utf8_to_wide(settings.coordinatorUrl);
    if (!has_argument(launchArgs, L"--coordinator-only") ||
        !has_argument(launchArgs, L"--disable-valve-bootstrap") ||
        !has_argument(launchArgs, L"--disable-valve-auth") ||
        !has_argument_pair(launchArgs, L"--coordinator-url", coordinatorUrlWide)) {
        show_chain_launch_error(
            "Coordinator-only flags are missing from Steam-style runtime launch command",
            targetPath,
            std::wstring());
        append_bootstrap_diagnostics("Coordinator-only flag verification failed before CreateProcessW.");
        return ChainLaunchStatus::Failed;
    }
    append_bootstrap_diagnostics("Coordinator-only flag verification passed before CreateProcessW.");

    std::wstring commandLine = quote_command_argument(targetPath.wstring());
    for (const std::wstring& argument : launchArgs) {
        commandLine.push_back(L' ');
        commandLine += quote_command_argument(argument);
    }

    std::ostringstream argumentLog;
    argumentLog << "Chain launch args original(raw)=" << wide_to_utf8(originalArgsRaw.c_str())
                << " final=" << wide_to_utf8(commandLine.c_str());
    debug_log(argumentLog.str());
    append_bootstrap_diagnostics(argumentLog.str());

    if (targetPath.empty() || !is_existing_executable(targetPath)) {
        show_chain_launch_error("chainLaunchTarget must resolve to an existing .exe", targetPath, commandLine);
        return ChainLaunchStatus::Failed;
    }

    if (is_valve_default_runtime_target(targetPath) || is_known_valve_runtime_path(targetPath)) {
        append_bootstrap_diagnostics("Blocked chain launch target because it resolves to known Valve runtime path. Falling back to embedded coordinator app.");
        return ChainLaunchStatus::BlockedValveRuntimeClone;
    }

    wchar_t selfPathBuffer[MAX_PATH]{};
    const DWORD selfPathLength = GetModuleFileNameW(nullptr, selfPathBuffer, MAX_PATH);
    if (selfPathLength > 0) {
        std::error_code canonicalError;
        const std::filesystem::path selfPath = std::filesystem::weakly_canonical(std::filesystem::path(selfPathBuffer), canonicalError);
        const std::filesystem::path canonicalTarget = std::filesystem::weakly_canonical(targetPath, canonicalError);
        if (!canonicalError && selfPath == canonicalTarget) {
            show_chain_launch_error(
                "chainLaunchTarget resolves to launcher host executable (recursion protection)",
                targetPath,
                commandLine);
            return ChainLaunchStatus::Failed;
        }
    }

    // Enforce coordinator-only mode through environment as well.
    SetEnvironmentVariableW(L"CSGO_COORDINATOR_ONLY", L"1");
    SetEnvironmentVariableW(L"CSGO_COORDINATOR_URL", utf8_to_wide(settings.coordinatorUrl).c_str());
    SetEnvironmentVariableW(L"CSGO_DISABLE_VALVE_BOOTSTRAP", L"1");
    SetEnvironmentVariableW(L"CSGO_DISABLE_VALVE_AUTH", L"1");

    std::ostringstream coordinatorModeLog;
    coordinatorModeLog << "Coordinator-only mode active with endpoint=" << settings.coordinatorUrl
                       << " runtimeTarget=" << wide_to_utf8(targetPath.c_str());
    debug_log(coordinatorModeLog.str());
    append_bootstrap_diagnostics(coordinatorModeLog.str());

    STARTUPINFOW startupInfo{};
    startupInfo.cb = sizeof(startupInfo);
    PROCESS_INFORMATION processInfo{};

    std::wstring mutableCommandLine = commandLine;
    const BOOL created = CreateProcessW(
        targetPath.c_str(),
        mutableCommandLine.data(),
        nullptr,
        nullptr,
        FALSE,
        0,
        nullptr,
        nullptr,
        &startupInfo,
        &processInfo);

    if (!created) {
        show_chain_launch_error("CreateProcessW failed", targetPath, commandLine);
        return ChainLaunchStatus::Failed;
    }

    CloseHandle(processInfo.hThread);
    CloseHandle(processInfo.hProcess);
    return ChainLaunchStatus::Launched;
}

}  // namespace

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
{
    // FIRST, before the crash handlers and before anything is parsed. The
    // launcher's log is meant to cover one open/close sequence, and "open"
    // means the moment the player double-clicked -- not the moment the launcher
    // finished deciding it was going to work. A failure during argument parsing
    // or coordinator bootstrap is precisely the kind that leaves no trace, and
    // it happens before every other line in this function.
    //
    // The guard closes the log on all six of WinMain's exits and on the way out
    // of an exception, so none of them has to remember to.
    cs::LauncherLogSession logSession;

    SetUnhandledExceptionFilter(log_unhandled_exception);
    install_crash_diagnostics();

    // The machine, the build and the command line, before an AppHost exists. A
    // run that dies in bootstrap never constructs one, and those runs are
    // exactly where knowing the machine matters most.
    cs::log_environment_report();

    try {
        // 22 Dec 2026, review round 2: started by a csgoproject:// link
        // (the website's verify page, through CSGO Project Link.exe or a
        // browser). Whatever came with it is not the player's: when ANY
        // argument is such a link, every argument is ignored -- no
        // --coordinator-url, no host mode, nothing -- and only a code in our
        // exact shape is kept (invite_link.hpp), for the sign-up screen.
        std::string inviteLinkCode;
        bool startedByLink = false;
        for (const std::string& argument : command_line_arguments()) {
            std::string start = argument.substr(0, 16);
            for (char& c : start) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            if (start == "csgoproject:") {
                startedByLink = true;
                if (inviteLinkCode.empty()) {
                    inviteLinkCode = cs::invite_link::code_from_link(argument);
                }
            }
        }
        const std::vector<std::string> args = startedByLink ? std::vector<std::string>() : command_line_arguments();
        const std::vector<std::wstring> originalArgsWide =
            startedByLink ? std::vector<std::wstring>() : command_line_arguments_wide();
        const std::wstring originalArgsRaw = startedByLink ? std::wstring() : command_line_arguments_tail_raw();
#if defined(CS_ADMIN_BUILD) && CS_ADMIN_BUILD
        // The launch wipe. Handled before anything else starts -- no window,
        // no coordinator, no instance guard of its own (it takes the host's
        // mutexes itself and refuses if either is held). Admin build only:
        // the player launcher has no business carrying a command that erases
        // the community, even one that needs the database config to work.
        // See launch_reset.hpp.
        if (cs::wants_launch_reset(args)) {
            const int resetCode = cs::run_launch_reset(args);
            logSession.set_exit_reason("--launch-reset finished (exit code " +
                                       std::to_string(resetCode) + ")");
            return resetCode;
        }
#endif
        cs::set_headless_mode(wants_headless(args));
        // Only when there is a window to put it in. See wants_host_ui.
        cs::set_host_ui_mode(!cs::headless_mode() && wants_host_ui(args));
        cs::CoordinatorSettings settings = cs::resolve_coordinator_settings(args);
        // A HOST listens on every network card unless told otherwise.
        if ((cs::headless_mode() || cs::host_ui_mode()) && !has_coordinator_url_argument(args)) {
            settings.listenOnAllAddresses = true;
        }
        persist_runtime_config(settings);
        const std::string startupLine = build_startup_log_line(settings);
        OutputDebugStringA((startupLine + "\n").c_str());
        cs::log_info("startup", startupLine);
        cs::log_info("startup",
                     "Steam-style launch: " + std::string(is_steam_style_launch(args) ? "yes" : "no"));

        const ChainLaunchConfig chainConfig = load_chain_launch_config();
    append_bootstrap_diagnostics(
        "Loaded chain config: enabled=" + std::to_string(chainConfig.chainLaunchEnabled ? 1 : 0) +
        " target='" + chainConfig.chainLaunchTarget + "' args='" + chainConfig.fallbackArgs + "'");
        // A headless host never chain-launches the game runtime: it IS the
        // service, it is not a launcher standing in front of csgo.exe.
        // A host window is a host, not a launcher standing in front of the
        // game -- the same reason the headless host never chain-launches. A
        // Steam-style launch of the host build would otherwise hand off to
        // the game exe and exit, taking the community's coordinator with
        // it.
        // SWITCHED OFF ON PURPOSE (finished code, true brings it back): the game is only ever started by the launcher's own
        // launch path, so a Steam-style launch simply opens the launcher.
        constexpr bool kChainLaunchAllowed = false;
        if (!cs::headless_mode() && !cs::host_ui_mode() && is_steam_style_launch(args)
            && chainConfig.chainLaunchEnabled && !kChainLaunchAllowed) {
            cs::log_info("startup", "Steam-style launch: opening the launcher; the game is started "
                                    "from it.");
        }
        if (kChainLaunchAllowed && !cs::headless_mode() && !cs::host_ui_mode() &&
            is_steam_style_launch(args) && chainConfig.chainLaunchEnabled) {
            const BootstrapCheckResult bootstrap = run_coordinator_bootstrap_checks(settings);
            if (!bootstrap.coordinatorReady) {
                if (bootstrap.parseFailure) {
                    const std::string parseMessage = bootstrap.errorMessage.empty()
                        ? "Coordinator URL parse failed during Steam-style startup."
                        : bootstrap.errorMessage;
                    cs::report_fatal_startup_error(
                        "CS:GO Project - Coordinator URL Parse Error", parseMessage);
                    append_bootstrap_diagnostics("Coordinator parse error surfaced to user; startup aborted for Steam-style launch.");
                    logSession.set_exit_reason("coordinator URL could not be parsed during a Steam-style launch");
                    return 1;
                }

                // H-H1: this was a modal warning on a path a HOST reaches. On an
                // unattended box a MessageBox is not a warning, it is a process
                // that stops until someone flies out to click OK. Logged
                // instead; a host that cannot reach its coordinator fails
                // loudly further in (run_headless_host returns non-zero).
                if (cs::headless_mode()) {
                    cs::log_warn("startup",
                                 "Local coordinator is unavailable after startup retries.");
                } else {
                    MessageBoxA(
                        nullptr,
                        "Local coordinator is unavailable after startup retries. Continuing in offline mode.",
                        "CS:GO Project - Coordinator Warning",
                        MB_OK | MB_ICONWARNING);
                }
                append_bootstrap_diagnostics("Warning shown to user: coordinator unavailable, offline mode selected");
                debug_log("Coordinator unavailable after bootstrap retries; continuing offline mode.");
            }

            if (bootstrap.coordinatorReady) {
                const ChainLaunchStatus launchStatus = chain_launch_game_runtime(chainConfig, settings, originalArgsWide, originalArgsRaw);
                if (launchStatus == ChainLaunchStatus::Launched) {
                    cs::log_info("startup", "Chain-launched '" + chainConfig.chainLaunchTarget +
                                                "'; this process is done and exiting.");
                    logSession.set_exit_reason("chain-launched the game runtime and handed off");
                    return 0;
                }

                if (launchStatus == ChainLaunchStatus::BlockedValveRuntimeClone) {
                    append_bootstrap_diagnostics("Falling back to embedded coordinator app because runtime target is Valve binary clone.");
                    debug_log("Runtime target blocked as Valve clone; starting embedded coordinator app fallback.");
                } else {
                    cs::log_error("startup", "Chain launch failed; nothing to fall back to.");
                    logSession.set_exit_reason("chain launch of the game runtime failed");
                    return 1;
                }
            }
        }

        note_ui_argument(args);

        // ONE AT A TIME -- and only here, at the point this process has
        // committed to being the launcher.
        //
        // Deliberately AFTER the chain-launch branch above. A Steam-style
        // launch hands off to the game runtime and returns 0 without ever
        // opening a window; a guard taken at the top of WinMain would have
        // been held across that handoff and would have refused the launcher
        // the player opens next.
        //
        // The guard's lifetime is this scope, which is the rest of the
        // process: it is released by its destructor on every exit below,
        // and by Windows itself if there is no orderly exit at all.
        SingleInstanceGuard instanceGuard;
        // Host windows and headless hosts share one lock, for the whole machine
        // and not only this login: see host_instance.hpp. A player launcher
        // keeps its own name, so an operator can still open the ordinary
        // launcher beside the host.
        const bool hostingProcess = cs::headless_mode() || cs::host_ui_mode();
        cs::HostInstance hostInstance;
        if (hostingProcess) {
            using Result = cs::HostInstance::Result;
            // Somebody who starts the host again in the same login most likely
            // wants its window back, so that is brought up. A host that is
            // still closing is waited for instead of refused.
            Result result;
            const auto waitStartedAt = std::chrono::steady_clock::now();
            {
                cs::HostWaitNotice waitNotice;  // gone again before anything else is said
                result = hostInstance.acquire(
                    cs::kWaitForOldHost, cs::headless_mode() ? std::function<bool()>() : raise_running_host, [&] {
                        cs::log_info("startup", "Another host is still running on this PC, or is closing and saving its "
                                                "last results. Waiting up to 2 minutes for it to be gone; this one starts "
                                                "nothing before that.");
                        if (cs::headless_mode()) {
                            cs::say_in_host_console(cs::host_waiting_message());
                        } else {
                            waitNotice.show();
                        }
                    });
            }
            const auto waited = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::steady_clock::now() - waitStartedAt).count();
            if (waited > 0) {
                cs::log_info("startup", result == Result::Acquired
                                            ? "The other host is gone after " + std::to_string(waited) + " seconds; starting."
                                            : "Done waiting for the other host after " + std::to_string(waited) + " seconds.");
            }
            if (result == Result::Raised) {
                cs::log_info("startup", "A community host is already running in this login; raised its window "
                                        "instead of starting a second host.");
                logSession.set_exit_reason("a community host was already running; raised its window and exited");
                return 0;
            }
            if (result == Result::Unavailable) {
                // The host still needs the port before it touches the
                // database (InventoryManager::connect_backend), which no
                // second host on this machine can have.
                cs::log_warn("startup", "The one-host check could not be made (" + hostInstance.why()
                                            + "); continuing, the port still allows only one host.");
            } else if (result != Result::Acquired) {
                logSession.set_exit_reason("another community host is already running");
                cs::report_fatal_startup_error("CS:GO Project - host already running",
                                               cs::host_refused_message(result));
                return 1;
            }
        }
        // 22 Dec 2026: started by csgoproject://invite/<CODE> from the
        // website's verify page. Only a code in our exact shape is taken
        // (invite_link.hpp); it is left in the player's own folder for the
        // sign-up screen, which shows it and waits for the player. Done
        // before the one-launcher check, so a launcher that is already open
        // picks it up too.
        if (!hostingProcess && !inviteLinkCode.empty()) {
            const std::filesystem::path folder = cs::local_app_data_directory() / "CSGO Project";
            std::error_code folderError;
            std::filesystem::create_directories(folder, folderError);
            std::ofstream pending(folder / "pending_invite.txt", std::ios::trunc);
            pending << static_cast<long long>(std::time(nullptr)) << ' ' << inviteLinkCode << '\n';
            cs::log_info("startup", "Opened from an invite link; the code waits on the sign-up screen.");
        } else if (startedByLink) {
            cs::log_info("startup", "Opened from a csgoproject:// link that held no code; it was ignored.");
        }
        if (!hostingProcess && !instanceGuard.acquire(kLauncherInstanceMutexName)) {
            cs::log_info("startup",
                         "The launcher is already running in this session; raising that window "
                         "instead of opening a second one.");
            focus_running_launcher();
            logSession.set_exit_reason("the launcher was already running; focused it and exited");
            // Zero, not an error. Asking for the launcher when the launcher is
            // already open is a request that was honoured, and a non-zero exit
            // here makes Steam and the shell report a failed launch for what
            // is the ordinary second double-click.
            return 0;
        }

        cs::log_info("startup",
                     cs::headless_mode()  ? "Starting the headless community host."
                     : cs::host_ui_mode() ? "Starting the community host window (--host-ui): "
                                            "hosting only, no sign-in, no player features."
                                          : "Starting the launcher window.");
        cs::CsgoProjectApp app(settings);
        const int exitCode = app.run();
        if (cs::headless_mode()) {
            cs::log_info("shutdown", "The headless host has stopped; unwinding.");
            logSession.set_exit_reason("the headless host stopped (exit code " +
                                       std::to_string(exitCode) + ")");
            return exitCode;
        }
        cs::log_info("shutdown", "The launcher window has closed; unwinding.");
        logSession.set_exit_reason("the launcher window was closed");
        if (exitCode != 0) {
            return exitCode;
        }
    } catch (const std::exception& exception) {
        write_fatal_line(std::string("FATAL: unhandled exception on the UI thread: ") + exception.what());
        logSession.set_exit_reason(std::string("FATAL: unhandled exception - ") + exception.what());
        show_error(exception.what());
        return 1;
    } catch (...) {
        write_fatal_line("FATAL: unhandled non-standard exception on the UI thread");
        logSession.set_exit_reason("FATAL: unhandled non-standard exception");
        show_error("Unknown fatal error during startup.");
        return 1;
    }
    return 0;
}
