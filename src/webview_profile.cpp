#include "csgo_project/webview_profile.hpp"

// Both must be defined BEFORE windows.h, and this file is the first thing in
// its own translation unit -- so it is the one that has to do it.
//
// Without NOMINMAX, windows.h defines min and max as function-like macros.
// client_state.hpp below is 6000 lines that use std::min/std::max freely, and
// the preprocessor turns every one of them into std::(...) -- which MSVC
// reports as "C2589: '(': illegal token on right side of '::'" at twenty-odd
// lines inside a header this file barely uses. client_state.hpp does define
// NOMINMAX itself, but a #define only helps the first time windows.h is seen
// in a translation unit, and here that was already this file's own include.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// SHGetFolderPathW / CSIDL_LOCAL_APPDATA -- the fallback when the LOCALAPPDATA
// environment variable is missing. Deliberately the CSIDL form: it needs no
// GUID symbol, so it adds no link dependency to what shell32 already gives us.
#include <shlobj.h>

#include <cstdint>
#include <cwctype>
#include <system_error>

#include "csgo_project/client_state.hpp"   // module_directory, path_to_utf8
#include "csgo_project/launcher_log.hpp"

namespace cs {
namespace {

// Environment variable that overrides everything below it. Support can hand a
// player one line to set and move the profile off a broken volume without a
// new build.
constexpr wchar_t kOverrideVariable[] = L"CS_WEBVIEW2_USER_DATA";

// The folder name WebView2 itself creates inside whatever user-data directory
// it is handed. Named here only so the legacy purge can recognise a profile
// that older builds dropped straight into the install root.
constexpr wchar_t kRuntimeProfileFolder[] = L"EBWebView";

// Our own wrapper directory, the one we pass to WebView2.
constexpr wchar_t kProfileFolder[] = L"webview2_data";

std::wstring lowercased(const std::wstring& text)
{
    std::wstring lower = text;
    for (wchar_t& c : lower) {
        c = static_cast<wchar_t>(std::towlower(c));
    }
    return lower;
}

std::wstring environment_value(const wchar_t* name)
{
    // Two calls rather than a fixed buffer: a path can exceed MAX_PATH, and
    // the version this replaces silently treated "too long" as "not set".
    const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) {
        return std::wstring();
    }
    std::wstring value(needed, L'\0');
    const DWORD written = GetEnvironmentVariableW(name, value.data(), needed);
    if (written == 0 || written >= needed) {
        return std::wstring();
    }
    value.resize(written);
    return value;
}

}  // namespace

// True when the path sits under Program Files, Program Files (x86), the 64-bit
// program files on a WOW64 process, or the Windows directory.
bool inside_system_protected_root(const std::filesystem::path& path)
{
    static const wchar_t* const kRoots[] = {
        L"ProgramFiles", L"ProgramFiles(x86)", L"ProgramW6432", L"SystemRoot",
    };
    if (path.empty()) {
        return false;
    }
    const std::wstring candidate = lowercased(path.lexically_normal().wstring());
    for (const wchar_t* name : kRoots) {
        const std::wstring raw = environment_value(name);
        if (raw.empty()) {
            continue;
        }
        std::wstring root = lowercased(std::filesystem::path(raw).lexically_normal().wstring());
        while (!root.empty() && (root.back() == L'\\' || root.back() == L'/')) {
            root.pop_back();
        }
        if (root.empty()) {
            continue;
        }
        // The folder itself counts, not just what is under it.
        if (candidate == root) {
            return true;
        }
        if (candidate.size() > root.size() && candidate.compare(0, root.size(), root) == 0 &&
            (candidate[root.size()] == L'\\' || candidate[root.size()] == L'/')) {
            return true;
        }
    }
    return false;
}

// Creates a directory and PROVES it can be written to, rather than assuming.
// Existing is not the same as writable, and writable is the thing that actually
// matters -- so it writes a probe file and deletes it again.
bool directory_is_usable(const std::filesystem::path& directory, std::string& whyNot)
{
    whyNot.clear();
    if (directory.empty()) {
        whyNot = "no path";
        return false;
    }
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error && !std::filesystem::is_directory(directory, error)) {
        whyNot = error.message();
        return false;
    }
    // Existing is not the same as writable, and writable is the thing that
    // actually matters -- so write something. FILE_FLAG_DELETE_ON_CLOSE takes
    // the probe away again when the handle closes, including if we crash.
    const std::filesystem::path probe = directory / L"cs_write_probe.tmp";
    const HANDLE handle = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                      FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        whyNot = "cannot create a file in it (Windows error " + std::to_string(code) + ")";
        return false;
    }
    CloseHandle(handle);
    return true;
}

// %LOCALAPPDATA%, falling back to SHGetFolderPathW when the environment variable
// is missing (a service, a scheduled task, a shell started oddly).
std::filesystem::path local_app_data_directory()
{
    const std::wstring fromEnvironment = environment_value(L"LOCALAPPDATA");
    if (!fromEnvironment.empty()) {
        return std::filesystem::path(fromEnvironment);
    }
    wchar_t folder[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, folder))) {
        return std::filesystem::path(folder);
    }
    return std::filesystem::path();
}

// Picks the profile directory without logging or touching global state, so it
// can be tested. See resolve_webview_user_data_directory for the ladder.
WebViewProfileLocation find_webview_profile_directory()
{
    struct Candidate {
        std::filesystem::path path;
        const char* what;
    };

    std::vector<Candidate> candidates;

    if (const std::wstring forced = environment_value(kOverrideVariable); !forced.empty()) {
        candidates.push_back({std::filesystem::path(forced), "from %CS_WEBVIEW2_USER_DATA%"});
    }
    if (const std::filesystem::path localAppData = local_app_data_directory(); !localAppData.empty()) {
        candidates.push_back({localAppData / L"CSGO Project" / kProfileFolder, "in %LOCALAPPDATA%"});
    }
    {
        // GetTempPathW's documented buffer is MAX_PATH+1; anything longer is
        // reported by returning the required size, which we treat as "no temp
        // folder" rather than guessing.
        wchar_t temp[MAX_PATH + 1]{};
        const DWORD length = GetTempPathW(MAX_PATH + 1, temp);
        if (length != 0 && length <= MAX_PATH) {
            candidates.push_back({std::filesystem::path(temp) / L"CSGO Project" / kProfileFolder,
                                  "in the temp folder"});
        }
    }

    WebViewProfileLocation result;
    for (const Candidate& candidate : candidates) {
        WebViewProfileAttempt attempt;
        attempt.path = candidate.path;
        attempt.what = candidate.what;

        // An override that points somewhere Windows protects is refused for
        // the same reason the install folder is: WebView2's sandboxed children
        // could not read it. Better to say so than to fail three dialogs later.
        if (inside_system_protected_root(candidate.path)) {
            attempt.refusal =
                "it is under a protected Windows folder, where WebView2's sandboxed processes "
                "are denied access";
            result.attempts.push_back(attempt);
            continue;
        }

        std::string whyNot;
        if (directory_is_usable(candidate.path, whyNot)) {
            result.attempts.push_back(attempt);
            result.chosen = candidate.path;
            return result;
        }
        attempt.refusal = whyNot;
        result.attempts.push_back(attempt);
    }
    return result;
}

// find_webview_profile_directory, plus a line in the session log for every
// candidate. Returns the wide string CreateCoreWebView2EnvironmentWithOptions
// wants, or an empty string when nothing was usable.
std::wstring resolve_webview_user_data_directory()
{
    const WebViewProfileLocation location = find_webview_profile_directory();
    for (const WebViewProfileAttempt& attempt : location.attempts) {
        const std::string where = attempt.what + " (" + path_to_utf8(attempt.path) + ")";
        if (attempt.refusal.empty()) {
            log_info("webview", "WebView2 profile " + where);
        } else {
            log_warn("webview", "WebView2 profile " + where + " is unusable: " + attempt.refusal);
        }
    }
    if (location.chosen.empty()) {
        log_error("webview", "No usable WebView2 profile directory was found.");
        return std::wstring();
    }
    return location.chosen.wstring();
}

// Best-effort removal of profiles left in the install folder by older builds
// (and by manifests that shipped a developer's own EBWebView tree).
std::size_t purge_legacy_webview_profiles()
{
    const std::filesystem::path exeDirectory = module_directory();
    if (exeDirectory.empty() || !inside_system_protected_root(exeDirectory)) {
        // A portable copy's old profile is left alone on purpose: it is
        // harmless where it sits, and removing it would cost a re-login.
        return 0;
    }

    // Both shapes: the wrapper directory this launcher used to pass to
    // WebView2, and the runtime's own folder for builds (and manifests) that
    // put it straight in the install root.
    const std::filesystem::path stale[] = {
        exeDirectory / kProfileFolder,
        exeDirectory / kRuntimeProfileFolder,
    };

    std::size_t removed = 0;
    for (const std::filesystem::path& directory : stale) {
        std::error_code error;
        if (!std::filesystem::is_directory(directory, error)) {
            continue;
        }
        const std::uintmax_t count = std::filesystem::remove_all(directory, error);
        if (error) {
            // Not an error worth interrupting startup for. The profile is no
            // longer used either way; it is only taking up disk.
            log_warn("webview", "Could not remove the stale WebView2 profile at " +
                                    path_to_utf8(directory) + ": " + error.message());
            continue;
        }
        log_info("webview", "Removed a stale WebView2 profile left in the install folder (" +
                                path_to_utf8(directory) + ", " + std::to_string(count) +
                                " entries). Older builds kept it here, where WebView2 could not "
                                "use it.");
        ++removed;
    }
    return removed;
}

}  // namespace cs
