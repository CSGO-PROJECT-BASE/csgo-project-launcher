// Makes sure only one community host runs on a machine, whichever Windows
// login it is in. What other files may use from here is listed in
// host_instance.hpp.

#include "csgo_project/host_instance.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <sddl.h>
#include <tlhelp32.h>
#include <wtsapi32.h>

#include <algorithm>
#include <set>
#include <utility>

namespace cs {

namespace {

constexpr wchar_t kMachineName[] = L"Global\\CsgoProjectHostOnThisMachine";
// The name hosts took before 20 Dec 2026. Still taken, so an older host in the
// same login is seen, and --launch-reset keeps seeing this one.
constexpr wchar_t kLoginName[] = L"Local\\CsgoProjectHostSingleInstance";

// The system and administrators may do everything with the lock; any other
// login may only wait for it. Without this a host in a normal login could not
// even see the lock of one that runs as administrator.
constexpr wchar_t kWhoMayUseIt[] = L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x00100000;;;AU)";

// A wait shorter than this is not worth a word on screen.
constexpr std::chrono::milliseconds kSayItAfter{1000};

// Opens the machine's lock, making it when it is not there. Not owned yet.
HANDLE open_machine_lock(const std::wstring& name, DWORD& error)
{
    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(kWhoMayUseIt, SDDL_REVISION_1, &descriptor, nullptr)) {
        attributes.lpSecurityDescriptor = descriptor;
    }
    HANDLE lock = CreateMutexW(descriptor != nullptr ? &attributes : nullptr, FALSE, name.c_str());
    error = lock == nullptr ? GetLastError() : 0;
    if (descriptor != nullptr) {
        LocalFree(descriptor);
    }
    if (lock == nullptr && error == ERROR_ACCESS_DENIED) {
        // It is there, made by a login with more rights than this one.
        lock = OpenMutexW(SYNCHRONIZE, FALSE, name.c_str());
        error = lock == nullptr ? GetLastError() : 0;
    }
    return lock;
}

std::string utf8(const std::wstring& text)
{
    if (text.empty()) {
        return std::string();
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(size > 0 ? size : 0), '\0');
    if (size > 0) {
        WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &out[0], size, nullptr, nullptr);
    }
    return out;
}

// Whether the window's program deals with its messages. A program that is
// closing down, or that hangs, does not. Never waits longer than a second.
bool window_answers(HWND window)
{
    DWORD_PTR ignored = 0;
    return SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &ignored) != 0;
}

bool belongs_to_this_program(HWND window)
{
    wchar_t own[MAX_PATH]{};
    GetModuleFileNameW(nullptr, own, MAX_PATH);
    DWORD owner = 0;
    GetWindowThreadProcessId(window, &owner);
    if (owner == 0 || owner == GetCurrentProcessId()) {
        return false;
    }
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, owner);
    if (process == nullptr) {
        return false;
    }
    wchar_t path[MAX_PATH]{};
    DWORD size = MAX_PATH;
    const bool same = QueryFullProcessImageNameW(process, 0, path, &size) && _wcsicmp(path, own) == 0;
    CloseHandle(process);
    return same;
}

std::wstring own_exe_name()
{
    wchar_t path[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    const std::wstring whole(path, length);
    const std::size_t slash = whole.find_last_of(L"\\/");
    return slash == std::wstring::npos ? whole : whole.substr(slash + 1);
}

std::wstring login_of_session(DWORD session)
{
    LPWSTR text = nullptr;
    DWORD bytes = 0;
    std::wstring name;
    if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, session, WTSUserName, &text, &bytes) && text != nullptr) {
        name = text;
    }
    if (text != nullptr) {
        WTSFreeMemory(text);
    }
    return name;
}

}  // namespace

HostInstance::HostInstance() : HostInstance(kMachineName, kLoginName) {}

HostInstance::HostInstance(std::wstring machineName, std::wstring loginName)
    : machineName_(std::move(machineName)), loginName_(std::move(loginName))
{
}

HostInstance::~HostInstance()
{
    release();
}

void HostInstance::release()
{
    if (login_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(login_));
        login_ = nullptr;
    }
    if (machine_ != nullptr) {
        if (owned_) {
            ReleaseMutex(static_cast<HANDLE>(machine_));
        }
        CloseHandle(static_cast<HANDLE>(machine_));
        machine_ = nullptr;
    }
    owned_ = false;
}

// Call before anything else of the host starts, on a thread that lives as long
// as the host does.
HostInstance::Result HostInstance::acquire(std::chrono::milliseconds wait, const std::function<bool()>& raiseWindow,
                                           const std::function<void()>& onWaiting)
{
    const auto startedAt = std::chrono::steady_clock::now();
    const auto giveUpAt = startedAt + wait;
    bool told = false;
    for (;;) {
        DWORD error = 0;
        machine_ = open_machine_lock(machineName_, error);
        bool machineBusy = false;
        if (machine_ != nullptr) {
            const DWORD got = WaitForSingleObject(static_cast<HANDLE>(machine_), 0);
            // Abandoned: its owner crashed or was ended. It is ours now.
            owned_ = got == WAIT_OBJECT_0 || got == WAIT_ABANDONED;
            machineBusy = got == WAIT_TIMEOUT;
            if (got == WAIT_FAILED) {
                error = GetLastError();
            }
        } else if (error == ERROR_ACCESS_DENIED) {
            machineBusy = true;  // somebody's, and not even to be looked at
        }

        login_ = CreateMutexW(nullptr, TRUE, loginName_.c_str());
        const bool inThisLogin = login_ != nullptr && GetLastError() == ERROR_ALREADY_EXISTS;

        if (!machineBusy && !inThisLogin) {
            if (!owned_) {
                why_ = "Windows error " + std::to_string(error);
                return Result::Unavailable;
            }
            return Result::Acquired;
        }
        release();

        if (inThisLogin && raiseWindow && raiseWindow()) {
            return Result::Raised;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= giveUpAt) {
            return inThisLogin ? Result::RunsInThisLogin : Result::RunsElsewhere;
        }
        if (!told && onWaiting && now - startedAt >= kSayItAfter) {
            told = true;
            onWaiting();
        }
        Sleep(static_cast<DWORD>(std::min<long long>(
            250, std::chrono::duration_cast<std::chrono::milliseconds>(giveUpAt - now).count() + 1)));
    }
}

// Brings up the window of another copy of this very program.
bool raise_window_that_stays(const wchar_t* className)
{
    for (HWND window = nullptr; (window = FindWindowExW(nullptr, window, className, nullptr)) != nullptr;) {
        if (!belongs_to_this_program(window) || !window_answers(window)) {
            continue;
        }
        // Asked for, not waited for: ShowWindow itself would wait on a window
        // that hangs.
        ShowWindowAsync(window, IsIconic(window) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(window);
        // A host that is closing still has its window for a moment.
        Sleep(1000);
        if (IsWindow(window) && belongs_to_this_program(window) && window_answers(window)) {
            return true;
        }
        return false;  // it was closing; the caller looks again soon
    }
    return false;
}

// Closes the "waiting for the other host" window.
HostWaitNotice::~HostWaitNotice()
{
    if (!thread_.joinable()) {
        return;
    }
    // The box may not be there yet, so it is asked again until it is gone.
    while (!closed_.load()) {
        if (threadId_.load() == 0) {
            Sleep(10);
            continue;
        }
        EnumThreadWindows(
            threadId_.load(),
            [](HWND window, LPARAM) -> BOOL {
                wchar_t kind[16]{};
                GetClassNameW(window, kind, 16);
                if (std::wstring(kind) == L"#32770") {  // the box, not a helper window
                    PostMessageW(window, WM_CLOSE, 0, 0);
                }
                return TRUE;
            },
            0);
        Sleep(50);
    }
    thread_.join();
}

void HostWaitNotice::show()
{
    if (thread_.joinable()) {
        return;
    }
    thread_ = std::thread([this] {
        threadId_.store(GetCurrentThreadId());
        const std::string text = host_waiting_message();
        MessageBoxW(nullptr, std::wstring(text.begin(), text.end()).c_str(), L"CS:GO Project - community host",
                    MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
        closed_.store(true);
    });
}

std::string host_waiting_message()
{
    return "Another host is still running or closing on this PC.\n\n"
           "A host that closes saves everything first. This one waits up to 2 minutes for it, and starts by itself when it is done.";
}

// Where the other host runs, for the message: "the Windows login Administrator",
// or "another Windows login" when that can not be told.
std::string other_host_login()
{
    DWORD ownSession = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &ownSession);
    const std::wstring own = own_exe_name();
    std::set<DWORD> sessions;
    const HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (list != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        for (BOOL more = Process32FirstW(list, &entry); more; more = Process32NextW(list, &entry)) {
            DWORD session = 0;
            if ((_wcsicmp(entry.szExeFile, own.c_str()) == 0 || _wcsicmp(entry.szExeFile, L"CsgoProjectHost.exe") == 0)
                && ProcessIdToSessionId(entry.th32ProcessID, &session) && session != ownSession) {
                sessions.insert(session);
            }
        }
        CloseHandle(list);
    }
    // More than one would be a guess.
    const std::string name = sessions.size() == 1 ? utf8(login_of_session(*sessions.begin())) : std::string();
    return name.empty() ? "another Windows login" : "the Windows login " + name;
}

std::string host_refused_message(HostInstance::Result result)
{
    if (result == HostInstance::Result::RunsElsewhere) {
        return "The host is already running on this PC, in " + other_host_login()
               + ". There can only be one, so this one was not started and nothing was changed.\n\n"
                 "To use it, sign in to that login. To run it here instead, close it there first.";
    }
    return "The host is already running in this login, or is still closing. This one was not started and nothing was "
           "changed. Try again in a minute.";
}

}  // namespace cs
