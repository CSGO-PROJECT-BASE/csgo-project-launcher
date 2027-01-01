// ---------------------------------------------------------------------------
// File pickers, outside links and the updater.
//
// Split out of web_view_host.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#if defined(CS_HAVE_WEBVIEW2)

#include "web_view_host_impl.hpp"

#include "csgo_project/game_problem_rules.hpp"

#include <fstream>
#include <iterator>

namespace cs {

// Moved verbatim from GraphicalClient::browse_for_executable_path, with
// the return type flattened: std::nullopt and "" both mean "cancelled",
// and one of them is enough.
//
// Runs on the UI thread (settings/browse-path is Thread::Caller) because
// GetOpenFileNameW is modal and owns the message loop while it is open.
std::string WebViewHost::Impl::browse_for_executable()
{
    wchar_t selectedPath[MAX_PATH]{};
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = hwnd;
    dialog.lpstrFile = selectedPath;
    dialog.nMaxFile = MAX_PATH;
    dialog.lpstrFilter = L"Executable Files (*.exe)\0*.exe\0All Files (*.*)\0*.*\0";
    dialog.nFilterIndex = 1;
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;
    dialog.lpstrTitle = L"Select CSGO Project.exe";

    if (!GetOpenFileNameW(&dialog)) {
        return std::string();
    }
    return wide_to_utf8(selectedPath);
}

// The Montage page's own music (12 Dec 2026): a song for the frag movie.
std::string WebViewHost::Impl::browse_for_music()
{
    wchar_t selectedPath[MAX_PATH]{};
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = hwnd;
    dialog.lpstrFile = selectedPath;
    dialog.nMaxFile = MAX_PATH;
    dialog.lpstrFilter =
        L"Music (*.mp3;*.wav;*.ogg;*.flac;*.m4a;*.aac;*.opus;*.wma)\0*.mp3;*.wav;*.ogg;*.flac;*.m4a;*.aac;*.opus;*.wma\0"
        L"All Files (*.*)\0*.*\0";
    dialog.nFilterIndex = 1;
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;
    dialog.lpstrTitle = L"Pick the music for your frag movie";

    if (!GetOpenFileNameW(&dialog)) {
        return std::string();
    }
    return wide_to_utf8(selectedPath);
}

// Makes the game's clips folder reachable by the page as web addresses, so the
// Clips page can play the videos inside the launcher (7 Oct 2026). `folder` is
// the full path of csgo\cs_clips, in UTF-8.
std::string WebViewHost::Impl::map_clips_folder(const std::string& folder)
{
    static const wchar_t kClipsHost[] = L"csgoproject.clips";
    const std::wstring wide = utf8_to_wide(folder);
    ComPtr<ICoreWebView2_3> webView3;
    if (wide.empty() || !webView || FAILED(webView.As(&webView3)) || !webView3) {
        return std::string();
    }
    if (wide != mappedClipsFolder) {
        if (clipsMappedLate) {
            // The page is already up (the game folder was set or moved
            // in Settings), so it will not see this until a restart.
            log_warn("webview", "clips: the clips folder was given its web address after the page loaded; "
                                "clips play inside the launcher after it is restarted");
        }
        // ALLOW: the page is served from csgoproject.assets and the
        // videos are under another name, and the folder only ever holds
        // clips this launcher made.
        if (FAILED(webView3->SetVirtualHostNameToFolderMapping(kClipsHost, wide.c_str(),
                                                               COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW))) {
            debug_log("clips: could not map the clips folder to its web address");
            return std::string();
        }
        mappedClipsFolder = wide;
    }
    return "https://csgoproject.clips/";
}

bool WebViewHost::Impl::open_external(const std::string& url)
{
    const std::wstring wide = utf8_to_wide(url);
    const HINSTANCE result =
        ShellExecuteW(hwnd, L"open", wide.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(result) > 32;
}

// The installer's own copy in the game folder (see WindowOps). The name is
// the one the installer gives it: kInstallerCopyName in the installer's
// engine.cpp.
std::filesystem::path WebViewHost::Impl::updater_path() const
{
    return module_directory() / L"CSGO Project Installer.exe";
}

bool WebViewHost::Impl::updater_copy_exists() const
{
    std::error_code error;
    return std::filesystem::is_regular_file(updater_path(), error);
}

// True when the installer in this folder is an older version.
bool WebViewHost::Impl::updater_outdated() const
{
    if (!updater_copy_exists()) {
        return false;
    }
    const std::wstring file = updater_path().wstring();
    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeW(file.c_str(), &ignored);
    if (size == 0) {
        return true;
    }
    std::vector<unsigned char> data(size);
    if (!GetFileVersionInfoW(file.c_str(), 0, size, data.data())) {
        return true;
    }
    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length) || !info ||
        length < sizeof(VS_FIXEDFILEINFO)) {
        return true;
    }
    const DWORD major = HIWORD(info->dwFileVersionMS);
    return major < 2;
}

bool WebViewHost::Impl::updater_available() const
{
    return updater_copy_exists() && !updater_outdated();
}

// Starts the installer copy with --update --then-play.
bool WebViewHost::Impl::start_updater()
{
    if (!updater_available()) {
        return false;
    }
    const std::wstring file = updater_path().wstring();
    const std::wstring folder = module_directory().wstring();
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOASYNC;
    info.hwnd = hwnd;
    info.lpVerb = L"runas";
    info.lpFile = file.c_str();
    info.lpParameters = L"--update --then-play";
    info.lpDirectory = folder.c_str();
    info.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&info) != FALSE;
}

// 22 Dec 2026: the installer on its own screen, for Check and fix files.
// 22 Dec 2026 (the owner): an installer that knows --repair goes straight into
// Check and fix files and opens the launcher again when done. An older one
// is started plainly, as before, and the player presses the button.
bool WebViewHost::Impl::installer_can_repair()
{
    if (!updater_available()) {
        return false;
    }
    std::ifstream in(updater_path(), std::ios::binary);
    if (!in) {
        return false;
    }
    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return game_problem::installer_knows_repair(bytes);
}

// 22 Dec 2026: the same installer copy started with nothing after its name, so
// it opens on its own screen with "Check and fix files" at the top right (the
// damaged game files window).
bool WebViewHost::Impl::start_installer_check()
{
    if (!updater_available()) {
        return false;
    }
    const bool repair = installer_can_repair();
    log_info("core", repair ? "check and fix files: the installer starts the check by itself"
                            : "check and fix files: an older installer, opened plainly");
    const std::wstring file = updater_path().wstring();
    const std::wstring folder = module_directory().wstring();
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOASYNC;
    info.hwnd = hwnd;
    info.lpVerb = L"runas";
    info.lpFile = file.c_str();
    info.lpParameters = repair ? L"--repair --then-play" : nullptr;
    info.lpDirectory = folder.c_str();
    info.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&info) != FALSE;
}

}  // namespace cs

#endif  // CS_HAVE_WEBVIEW2
