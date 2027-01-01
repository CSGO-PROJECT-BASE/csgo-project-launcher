// ---------------------------------------------------------------------------
// The tray icon, the Windows notifications and the flashing taskbar button.
//
// Split out of web_view_host.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#if defined(CS_HAVE_WEBVIEW2)

#include "web_view_host_impl.hpp"

namespace cs {

// A match was found: brings the launcher to the front.
void WebViewHost::Impl::draw_attention_to_match()
{
    if (hwnd == nullptr) {
        return;
    }
    const bool fullscreenInFront = foreground_is_fullscreen_other(hwnd);
    if (!fullscreenInFront) {
        if (IsIconic(hwnd) || !IsWindowVisible(hwnd)) {
            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        }
        // Above everything, then back to normal stacking: on top now, but
        // not pinned there for the rest of the session.
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    FLASHWINFO flash{};
    flash.cbSize = sizeof(flash);
    flash.hwnd = hwnd;
    flash.dwFlags = FLASHW_ALL | FLASHW_TIMERNOFG;  // until the window comes to the front
    flash.uCount = 0;
    flash.dwTimeout = 0;
    FlashWindowEx(&flash);
    show_tray_notification("notify.matchFound.title", "notify.matchFound.body");
    log_info("matchmaking", std::string("Match found: flashed the window") +
                                (fullscreenInFront ? " (a fullscreen program is in front, so it was not raised)" : " and raised it") +
                                (matchTrayIconShown ? ", and showed a notification." : "."));
}

// The 10-minute "are you still searching?" prompt: flash the taskbar icon
// until the launcher is brought to the front. The window is NOT raised
// over whatever the player is doing. A launcher that is hidden has no
// taskbar button to flash, so it is put back on the taskbar, minimised.
void WebViewHost::Impl::draw_attention_to_queue_confirm()
{
    if (hwnd == nullptr) {
        return;
    }
    if (!IsWindowVisible(hwnd)) {
        ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
    }
    FLASHWINFO flash{};
    flash.cbSize = sizeof(flash);
    flash.hwnd = hwnd;
    flash.dwFlags = FLASHW_ALL | FLASHW_TIMERNOFG;
    FlashWindowEx(&flash);
    log_info("matchmaking", "Still-searching prompt: played the queue warning and flashed the taskbar icon.");
}

// The prompt was answered or is gone. Only the flashing is stopped: the
// match-found notification icon is not this prompt's to remove.
void WebViewHost::Impl::end_queue_confirm_attention()
{
    if (hwnd == nullptr) {
        return;
    }
    FLASHWINFO flash{};
    flash.cbSize = sizeof(flash);
    flash.hwnd = hwnd;
    flash.dwFlags = FLASHW_STOP;
    FlashWindowEx(&flash);
}

// "Tell me when it fills up" fired: flash the taskbar and show a
// notification. The window is NOT raised: nothing is waiting on the player
// yet, so it is an invitation, not an interruption.
void WebViewHost::Impl::draw_attention_to_filling(int mode)
{
    if (hwnd == nullptr) {
        return;
    }
    FLASHWINFO flash{};
    flash.cbSize = sizeof(flash);
    flash.hwnd = hwnd;
    flash.dwFlags = FLASHW_ALL | FLASHW_TIMERNOFG;
    FlashWindowEx(&flash);
    show_tray_notification("notify.filling.title",
                           mode == kFillAlertWingman ? "notify.filling.bodyWingman" : "notify.filling.body");
    log_info("matchmaking", std::string("Filling-up alert fired for ") + fill_alert_name(mode) + ".");
}

// The one notification-area icon, shared by the match notifications and
// "keep running in the tray". True when it is there.
bool WebViewHost::Impl::ensure_tray_icon()
{
    if (matchTrayIconShown) {
        return true;
    }
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data);
    data.hWnd = hwnd;
    data.uID = kMatchTrayIconId;
    data.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    data.uCallbackMessage = WM_MATCH_TRAY_CALLBACK;
    data.hIcon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON,
                                               GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
                                               LR_DEFAULTCOLOR | LR_SHARED));
    if (data.hIcon == nullptr) {
        data.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));  // IDI_APPLICATION
    }
    wcsncpy_s(data.szTip, L"CS:GO Project", _TRUNCATE);
    if (!Shell_NotifyIconW(NIM_ADD, &data)) {
        return false;
    }
    matchTrayIconShown = true;
    return true;
}

void WebViewHost::Impl::show_tray_notification(const char* titleKey, const char* bodyKey)
{
    if (!ensure_tray_icon()) {
        return;
    }
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data);
    data.hWnd = hwnd;
    data.uID = kMatchTrayIconId;
    data.uFlags = NIF_INFO;
    const std::wstring title = launcher_text(titleKey);
    const std::wstring body = launcher_text(bodyKey);
    wcsncpy_s(data.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(data.szInfo, body.c_str(), _TRUNCATE);
    data.dwInfoFlags = NIIF_INFO;
    Shell_NotifyIconW(NIM_MODIFY, &data);
}

void WebViewHost::Impl::end_match_attention()
{
    if (hwnd != nullptr) {
        FLASHWINFO flash{};
        flash.cbSize = sizeof(flash);
        flash.hwnd = hwnd;
        flash.dwFlags = FLASHW_STOP;
        FlashWindowEx(&flash);
    }
    remove_match_tray_icon();
}

// The match notification is over. The icon goes too, unless the launcher
// keeps it for "keep running in the tray".
void WebViewHost::Impl::remove_match_tray_icon()
{
    if (trayResident) {
        return;
    }
    delete_tray_icon();
}

void WebViewHost::Impl::delete_tray_icon()
{
    if (!matchTrayIconShown) {
        return;
    }
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data);
    data.hWnd = hwnd;
    data.uID = kMatchTrayIconId;
    Shell_NotifyIconW(NIM_DELETE, &data);
    matchTrayIconShown = false;
}

// On unless the player turned it off. Never in the host window.
bool WebViewHost::Impl::close_to_tray_setting()
{
    if (host_ui_mode()) {
        return false;
    }
    try {
        const std::map<std::string, std::string> config = read_launcher_config(controller_config_path());
        const auto found = config.find("close_to_tray");
        return found == config.end() || found->second != "0";
    } catch (...) {
        return true;
    }
}

// The setting at start-up, and whenever Settings changes it: the icon is
// there for as long as the setting is on.
void WebViewHost::Impl::set_tray_resident(bool on)
{
    trayResident = on && !host_ui_mode();
    if (trayResident) {
        if (!ensure_tray_icon()) {
            log_warn("window", "Keep running in the tray is on, but Windows did not take the tray icon.");
        }
        return;
    }
    delete_tray_icon();
    // Turned off while hidden: there would be no way back to the window.
    if (hwnd != nullptr && !IsWindowVisible(hwnd)) {
        show_from_tray();
    }
}

void WebViewHost::Impl::show_from_tray()
{
    if (hwnd == nullptr) {
        return;
    }
    if (!IsWindowVisible(hwnd)) {
        ShowWindow(hwnd, SW_SHOW);
    }
    if (IsIconic(hwnd)) {
        ShowWindow(hwnd, SW_RESTORE);
    }
    // A click on the tray icon is user input, so Windows allows the
    // launcher to come to the front here.
    SetForegroundWindow(hwnd);
    update_page_visibility();
}

void WebViewHost::Impl::hide_to_tray()
{
    if (!ensure_tray_icon()) {
        // No icon means no way back but a second double-click; stay open
        // rather than vanish.
        log_warn("window", "Close to the tray refused: Windows did not take the tray icon, so the "
                           "window is minimised instead.");
        ShowWindow(hwnd, SW_MINIMIZE);
        return;
    }
    ShowWindow(hwnd, SW_HIDE);
    log_info("window", "The launcher was closed to the system tray; it keeps running. Quit from the tray "
                       "icon closes it for real.");
}

// The menu of the icon by the clock.
void WebViewHost::Impl::show_tray_menu()
{
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }
    const std::wstring openText = launcher_text("tray.open");
    const std::wstring quitText = launcher_text("tray.quit");
    AppendMenuW(menu, MF_STRING, kTrayMenuOpen, openText.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kTrayMenuQuit, quitText.c_str());
    SetMenuDefaultItem(menu, kTrayMenuOpen, FALSE);
    POINT at{};
    GetCursorPos(&at);
    // Windows' own rule for tray menus: the window goes to the front
    // first, or the menu does not close when the player clicks away, and
    // a message afterwards, or it can need two clicks next time.
    SetForegroundWindow(hwnd);
    const UINT chosen = static_cast<UINT>(TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, at.x, at.y, 0, hwnd, nullptr));
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
    if (chosen == kTrayMenuOpen) {
        show_from_tray();
    } else if (chosen == kTrayMenuQuit) {
        log_info("window", "Quit chosen from the tray icon.");
        quitRequested = true;
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }
}

void WebViewHost::Impl::close_to_tray_changed(bool enabled)
{
    set_tray_resident(enabled);
}

}  // namespace cs

#endif  // CS_HAVE_WEBVIEW2
