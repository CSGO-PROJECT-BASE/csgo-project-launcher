// ---------------------------------------------------------------------------
// CSGO Project Link.exe (22 Dec 2026): opens csgoproject://invite/<CODE>
// without asking Windows for administrator rights.
//
// The launcher always runs as administrator (its manifest), so a browser link
// that opened it straight away made Windows ask for permission every time,
// even with the launcher already open. This small program runs as the player.
// It takes only a code in our exact shape (invite_link.hpp), leaves it for the
// sign-up screen in %LOCALAPPDATA%\CSGO Project\pending_invite.txt, and:
//   - launcher already open: brings its window up, nothing else, no prompt;
//   - launcher not open: starts it as a normal start would (that one start
//     asks for permission, as starting the launcher always does).
// Nothing from the link is run, opened or passed on. Anything else is ignored.
// ---------------------------------------------------------------------------

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>

#include "csgo_project/invite_link.hpp"

namespace {

std::string narrow(const wchar_t* text)
{
    std::string out;
    for (; text && *text; ++text) {
        if (*text > 126 || *text < 32) {
            return std::string();  // our links are plain ASCII; anything else is not ours
        }
        out.push_back(static_cast<char>(*text));
        if (out.size() > cs::invite_link::kMaxLinkLength) {
            return std::string();
        }
    }
    return out;
}

std::filesystem::path local_app_data()
{
    wchar_t folder[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, folder))) {
        return std::filesystem::path(folder);
    }
    return std::filesystem::path();
}

bool raise_open_launcher()
{
    // The same names the launcher uses (main.cpp, web_view_host.hpp).
    HANDLE mutex = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\CsgoProjectLauncherSingleInstance");
    if (mutex == nullptr) {
        return false;
    }
    CloseHandle(mutex);
    if (HWND window = FindWindowW(L"CsgoProjectWebHost", nullptr)) {
        if (IsIconic(window)) {
            ShowWindow(window, SW_RESTORE);
        } else if (!IsWindowVisible(window)) {
            ShowWindow(window, SW_SHOW);
        }
        SetForegroundWindow(window);
    }
    return true;
}

}  // namespace

// A small program that opens the launcher from an invite link in the browser.
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    int count = 0;
    LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    std::string code;
    if (arguments != nullptr) {
        if (count == 2) {
            code = cs::invite_link::code_from_link(narrow(arguments[1]));
        }
        LocalFree(arguments);
    }
    if (code.empty()) {
        return 0;  // not our link: do nothing at all
    }
    const std::filesystem::path base = local_app_data();
    if (base.empty()) {
        return 0;
    }
    std::error_code error;
    std::filesystem::create_directories(base / "CSGO Project", error);
    {
        std::ofstream pending(base / "CSGO Project" / "pending_invite.txt", std::ios::trunc);
        pending << static_cast<long long>(std::time(nullptr)) << ' ' << code << '\n';
    }
    if (raise_open_launcher()) {
        return 0;
    }
    // Not open: start the launcher beside this program, with no arguments.
    wchar_t self[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, self, MAX_PATH) == 0) {
        return 0;
    }
    const std::filesystem::path folder = std::filesystem::path(self).parent_path();
    for (const wchar_t* name : {L"CsgoProjectLauncher.exe", L"CsgoProjectAdminLauncher.exe"}) {
        const std::filesystem::path launcher = folder / name;
        if (std::filesystem::exists(launcher, error)) {
            ShellExecuteW(nullptr, L"open", launcher.c_str(), nullptr, folder.c_str(), SW_SHOWNORMAL);
            break;
        }
    }
    return 0;
}
