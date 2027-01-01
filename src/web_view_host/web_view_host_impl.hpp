#pragma once

// ---------------------------------------------------------------------------
// What src/web_view_host.cpp and the files in src/web_view_host share: the window's
// state (struct WebViewHost::Impl) and small helpers. Not for anyone else to include.
//
// Split out of web_view_host.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "csgo_project/web_view_host.hpp"

#include "csgo_project/watch_evidence_job.hpp"
#include "csgo_project/app_host.hpp"
#include "csgo_project/host_runtime.hpp"
#include "csgo_project/launcher_log.hpp"
#include "csgo_project/power_qos.hpp"
#include "csgo_project/profile.hpp" // Tracy zones, profiling build only (CS_TRACY)
#include "csgo_project/launcher_state_report.hpp"
#include "csgo_project/mint_bridge_host.hpp"
#include "csgo_project/mint_journal.hpp"
#include "csgo_project/mint_service.hpp"
#include "discord_status.hpp"
#include "csgo_project/game_state_feed.hpp"
#include "csgo_project/http_client.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/duel_client.hpp"
#include "csgo_project/demo_list.hpp"
#include <string>

#include <windows.h>
#include <winver.h>
#include <commdlg.h>
#include <windowsx.h>
// ShellExecuteW, for WindowOps::open_external.
#include <shellapi.h>
// SHGetFolderPathW / CSIDL_LOCAL_APPDATA -- the fallback when the LOCALAPPDATA
// environment variable is missing. Deliberately the CSIDL form: it needs no
// GUID symbol, so it adds no link dependency to what shell32 already gives us.
#include <shlobj.h>
#include <dwmapi.h>
#include <objbase.h>
#include <shlwapi.h>

#include <wrl.h>
#include <WebView2.h>

#include "csgo_project/bridge_commands.hpp"
#include "csgo_project/client_session.hpp"
#include "csgo_project/coordinator_event_listener.hpp"
#include "csgo_project/coordinator_bootstrap.hpp"
#include "csgo_project/coordinator_url_utils.hpp"
#include "csgo_project/clip_maker.hpp"
#include "csgo_project/game_launch.hpp"
#include "csgo_project/bridge_dispatcher.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/inventory_price_cache.hpp"
#include "csgo_project/inventory_pricing.hpp"
#include "csgo_project/item_images.hpp"
#include "csgo_project/item_preview.hpp"
#include "csgo_project/season_pass_link.hpp"
#include "csgo_project/startup_trace.hpp"
#include "csgo_project/webview_profile.hpp"
#include "sound_player.hpp"
#include "csgo_project/crash_report.hpp"
#include "csgo_project/game_crash_file.hpp"
#include "csgo_project/fill_alert.hpp"
#include "csgo_project/idle_nudge.hpp"
#include "i18n_catalog.hpp"
#include "locale_defaults.hpp"
#include "csgo_project/match_coach.hpp"
#include "csgo_project/matchmaking_session.hpp"
#include "csgo_project/launcher_activity.hpp"
#include "csgo_project/server_ping.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

#include <cctype>
#include <cwctype>

#include <cstdio>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>
#include <functional>
#include <system_error>
#include <utility>
#include <vector>

namespace cs {
namespace web_view_host_detail {

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

inline std::string wide_to_utf8_simple(const std::wstring& text)
{
    if (text.empty()) {
        return std::string();
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0,
                                         nullptr, nullptr);
    std::string out(static_cast<std::size_t>(std::max(0, size)), '\0');
    if (size > 0) {
        WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &out[0], size, nullptr, nullptr);
    }
    return out;
}

inline std::string pc_basics_json(const std::string& installId)
{
    // Windows: the real version (GetVersionEx lies to programs without a
    // manifest entry), from ntdll's RtlGetVersion.
    std::string windows = "unknown";
    {
        using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        const auto getVersion = ntdll != nullptr
            ? reinterpret_cast<RtlGetVersionFn>(reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion")))
            : nullptr;
        OSVERSIONINFOW info{};
        info.dwOSVersionInfoSize = sizeof(info);
        if (getVersion != nullptr && getVersion(&info) == 0) {
            const bool eleven = info.dwMajorVersion == 10 && info.dwBuildNumber >= 22000;
            windows = std::string(eleven ? "Windows 11" : info.dwMajorVersion == 10 ? "Windows 10" : "Windows") +
                      " (" + std::to_string(info.dwMajorVersion) + "." + std::to_string(info.dwMinorVersion) + "." +
                      std::to_string(info.dwBuildNumber) + ")";
        }
    }
    long long memoryGb = 0;
    {
        MEMORYSTATUSEX memory{};
        memory.dwLength = sizeof(memory);
        if (GlobalMemoryStatusEx(&memory)) {
            memoryGb = static_cast<long long>((memory.ullTotalPhys + (512ULL << 20)) >> 30);
        }
    }
    // Graphics: every distinct adapter Windows lists (a laptop often has two).
    std::string graphics;
    {
        std::vector<std::wstring> seen;
        for (DWORD index = 0; index < 16; ++index) {
            DISPLAY_DEVICEW device{};
            device.cb = sizeof(device);
            if (!EnumDisplayDevicesW(nullptr, index, &device, 0)) {
                break;
            }
            const std::wstring name = device.DeviceString;
            if (name.empty() || std::find(seen.begin(), seen.end(), name) != seen.end()) {
                continue;
            }
            // The primary adapter first.
            if ((device.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) != 0) {
                seen.insert(seen.begin(), name);
            } else {
                seen.push_back(name);
            }
        }
        for (std::size_t i = 0; i < seen.size() && i < 3; ++i) {
            graphics += (graphics.empty() ? "" : " + ") + wide_to_utf8_simple(seen[i]);
        }
    }
    std::string processor;
    {
        wchar_t name[128] = {};
        DWORD size = sizeof(name);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                         L"ProcessorNameString", RRF_RT_REG_SZ, nullptr, name, &size) == ERROR_SUCCESS) {
            processor = wide_to_utf8_simple(name);
            while (!processor.empty() && processor.back() == ' ') {
                processor.pop_back();
            }
        }
    }
    const long long threads = static_cast<long long>(std::thread::hardware_concurrency());
    const std::string screen =
        std::to_string(GetSystemMetrics(SM_CXSCREEN)) + "x" + std::to_string(GetSystemMetrics(SM_CYSCREEN));
    const auto cut = [](std::string text, std::size_t max) { return text.size() > max ? text.substr(0, max) : text; };
    return "{\"installId\":" + LauncherActivity::json_string(installId) +
           ",\"windows\":" + LauncherActivity::json_string(cut(windows, 48)) +
           ",\"memoryGb\":" + std::to_string(memoryGb) +
           ",\"graphics\":" + LauncherActivity::json_string(cut(graphics, 160)) +
           ",\"processor\":" + LauncherActivity::json_string(cut(processor, 96)) +
           ",\"threads\":" + std::to_string(threads) +
           ",\"screen\":" + LauncherActivity::json_string(cut(screen, 16)) + "}";
}

// The install id the installer keeps in %APPDATA%\CsgoProject\install_id.txt
// (32 letters, 0-9 and a-f, made at random on this PC). A launcher installed
// before the installer made one, or copied over by hand, makes one itself in
// the same place and the same form, so the installer's next update uses it
// too. It is only ever sent with the numbers reports: it says "the same PC as
// before", never who.
inline std::string read_or_make_install_id()
{
    try {
        wchar_t buffer[MAX_PATH] = {};
        const DWORD length = GetEnvironmentVariableW(L"APPDATA", buffer, MAX_PATH);
        if (length == 0 || length >= MAX_PATH) {
            return std::string();
        }
        const std::filesystem::path folder = std::filesystem::path(buffer) / L"CsgoProject";
        const std::filesystem::path file = folder / L"install_id.txt";
        std::string value;
        {
            std::ifstream in(file);
            std::getline(in, value);
        }
        while (!value.empty() && (value.back() == '\r' || value.back() == ' ' || value.back() == '\n')) {
            value.pop_back();
        }
        if (LauncherActivity::valid_install_id(value)) {
            return value;
        }
        std::random_device device;
        static const char* const digits = "0123456789abcdef";
        value.clear();
        for (int i = 0; i < 32; ++i) {
            value.push_back(digits[device() & 15u]);
        }
        std::error_code error;
        std::filesystem::create_directories(folder, error);
        std::ofstream out(file, std::ios::trunc);
        out << value;
        return out ? value : std::string();
    } catch (...) {
        return std::string();
    }
}

// H-H6: an exception escaping a std::thread callable is std::terminate --
// process gone, no log line, 0xC0000409 inside ucrtbase and nothing to work
// from. Every worker started by this host does socket I/O, JSON parsing or
// database work, all of which throw. The coordinator and the matchmaking
// service each already had this net; the front end's own four workers did
// not, so one bad payload on the roster poll could kill a community host.
template <typename Callable>
std::thread spawn_guarded_thread(const char* threadName, Callable&& body)
{
    return std::thread([threadName, body = std::forward<Callable>(body)]() mutable {
        try {
            body();
        } catch (const std::exception& exception) {
            log_error("thread", std::string("Worker '") + threadName +
                                    "' stopped: " + exception.what());
            debug_log(std::string("Worker '") + threadName + "' stopped: " + exception.what());
        } catch (...) {
            log_error("thread", std::string("Worker '") + threadName +
                                    "' stopped: non-standard exception");
        }
    });
}

// The virtual host the assets/ folder is mapped to. Everything the UI loads
// lives under it, so the whole app is one origin and the CSP in
// ui/index.html ('self') is enough to forbid anything external.
inline constexpr wchar_t kVirtualHost[] = L"csgoproject.assets";
inline constexpr wchar_t kStartPage[] = L"https://csgoproject.assets/ui/index.html";
// --host-ui loads a DIFFERENT PAGE, not the same page with things hidden.
//
// Hiding is what a sidebar flag would do, and it would still have paid for
// the whole application: every page's code, the item catalog, the translation
// catalog, the avatar and artwork machinery -- parsed and resident in a
// process whose job is to answer other people's requests. host.html is its own
// Vite entry with its own dependency graph, so the shop and the inventory are
// not in the bundle at all rather than merely off screen.
inline constexpr wchar_t kHostStartPage[] = L"https://csgoproject.assets/ui/host.html";

// Which of the two this process is showing. One place decides, so the page
// that is navigated to and the file checked for at startup cannot disagree --
// which they would the first time somebody changed one and not the other.
inline const wchar_t* start_page()
{
    return host_ui_mode() ? kHostStartPage : kStartPage;
}
// Declared in web_view_host.hpp so the single-instance guard in main.cpp
// looks for exactly the class this window is registered under.
inline constexpr const wchar_t* kWindowClassName = cs::kWebHostWindowClassName;

// Present in the Windows 11 SDK; defined here so the launcher still builds
// against an older one rather than failing on a cosmetic attribute.
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

// Matches GraphicalClient: same initial size, same minimum, so switching front
// ends does not change the window the player knows.
inline constexpr int kInitialWidth = 1420;
inline constexpr int kInitialHeight = 900;
inline constexpr int kMinimumWidth = 1180;
inline constexpr int kMinimumHeight = 760;

// theme::bg_primary (#0b0e13). Painted behind the control so the window never
// flashes white before the first frame, and used for the resize gutter below.
inline constexpr COLORREF kBackgroundColor = RGB(0x0b, 0x0e, 0x13);

// Width of the strip of host window left uncovered by the WebView so the
// native resize borders stay hit-testable. A child HWND swallows WM_NCHITTEST
// for everything it covers, which is why frameless WebView2 windows normally
// lose edge resizing entirely. The gutter is painted in the app background
// colour and the shell's own background is the same colour, so it reads as
// padding rather than a border - and it keeps the square control from poking
// through DWM's rounded corners.
inline constexpr int kResizeGutter = 8;

// Off since 2 Nov 2026: the WebView fills the window and the page does its own
// edge resizing (window/resize). Turn back on to bring the old gutter back.
inline constexpr bool kResizeGutterVisible = false;

inline int scale_for_dpi(int value, UINT dpi)
{
    return MulDiv(value, static_cast<int>(dpi), 96);
}

// NOTE: module_directory() comes from client_state.hpp. This file had its own
// copy, which was ambiguous with it from inside namespace cs and -- worse --
// could have resolved a DIFFERENT directory than the one the GDI client passes
// to InventoryManager::initialize_local(). The config directory must be the
// same for both front ends, so they share one helper.

// assets/ sits next to the exe (the CMake POST_BUILD step copies it into
// "LAUNCHER HERE"). Running straight out of a build directory it is one level
// up instead, so try that before giving up.
inline std::wstring resolve_assets_directory()
{
    std::error_code ignored;
    const std::filesystem::path base = module_directory();
    const std::filesystem::path candidates[] = {
        base / L"assets",
        base.parent_path() / L"assets",
    };
    for (const std::filesystem::path& candidate : candidates) {
        if (std::filesystem::is_directory(candidate, ignored)) {
            return candidate.wstring();
        }
    }
    return std::wstring();
}

// The WebView2 user-data directory is resolved by webview_profile.cpp. It
// used to live here, inline, which is how a bug that stopped the launcher
// opening for every properly-installed player stayed buried in a 120 KB file
// about window painting. See csgo_project/webview_profile.hpp for what it
// decides and why the install folder is not on the list.

// utf8_to_wide / wide_to_utf8 come from client_state.hpp. This file had its
// own pair, which became ambiguous with them -- and two conversions that
// must agree are better as one that cannot disagree.

// Messages sent from a worker thread arrive here as a heap-allocated UTF-8
// string; PostWebMessageAsJson may only be called on the thread that owns the
// control, and bridge handlers answer from wherever they happen to be running.
inline constexpr UINT WM_BRIDGE_SEND = WM_APP + 200;

// Posted by the backend-connect worker when it finishes, so the status change
// is applied and announced on the thread that owns the window.
inline constexpr UINT WM_CLIENT_BACKEND_READY = WM_APP + 201;

// One raw coordinator frame, handed from the listener thread to the UI thread.
inline constexpr UINT WM_COORDINATOR_FRAME = WM_APP + 202;

// A backend inventory sync that landed on the poll thread. The payload is a
// heap BackendSync* and ownership transfers to the handler.
inline constexpr UINT WM_BACKEND_SYNC = WM_APP + 203;

// The result of a backend PUSH, carried from the push worker back to the
// thread that owns ClientState. Heap BackendPushResult*, ownership transfers.
inline constexpr UINT WM_BACKEND_PUSH_DONE = WM_APP + 204;

// "Something persisted; snapshot it and push it." Posted rather than acted on
// inline because the persist hook fires from inside persist_state(), and
// re-entering ClientState there is exactly the kind of thing this host does
// not do. Coalesced by pushRequestPosted_.
inline constexpr UINT WM_BACKEND_PUSH_REQUEST = WM_APP + 205;

// A std::function<void()> to run on the window thread. lParam is a heap
// `std::shared_ptr<StateThreadJob>*` that the window thread deletes. The
// sender waits with SendMessageTimeoutW, and a timeout does NOT cancel a
// message the window thread has already started on -- so the job carries its
// own state, and the sender never walks away from work that is running. See
// run_on_state_thread.
inline constexpr UINT WM_RUN_ON_STATE_THREAD = WM_APP + 206;

// One piece of work handed to the window thread. `state` is the handshake
// between the sender and the window thread: pending -> running -> done, or
// pending -> abandoned when the sender gave up before the window thread
// reached it. Only one side can win the move out of pending.
struct StateThreadJob {
    enum : int { kPending = 0, kRunning = 1, kDone = 2, kAbandoned = 3 };
    explicit StateThreadJob(const std::function<void()>& w) : work(w) {}
    std::function<void()> work;
    std::atomic<int> state{kPending};
    std::mutex mutex;
    std::condition_variable finished;
};

// "Write ClientState to disk when you get a moment."
//
// POSTED, never sent, and that is the whole point. persist_state() writes the
// ~120 KB TSV to a temp file, renames it over the real one, and then mirrors
// the entire file into the GAME's folder with a second temp+rename. None of
// that is anything the game needs in order to draw an item it has just been
// told about -- but it all used to happen INSIDE the mint bridge's forwarder,
// which does not answer the game until it returns. So every unbox paid for a
// quarter of a megabyte of disk I/O, in the CS:GO directory where antivirus
// tends to be watching, before the player saw what they had opened.
//
// The adopt itself stays synchronous: the launcher has to know about the item
// before the 1s import tick reads the game's file, or the import calls it a new
// client-created item and the hardened save refuses it (the M7 echo). That
// guarantee is about ClientState in MEMORY. The disk write can follow.
//
// Coalesced by deferredPersistPosted: several mints in flight collapse into one
// write, which is strictly better than the one-write-each they used to force.
inline constexpr UINT WM_DEFERRED_PERSIST = WM_APP + 207;

// Match found: get the player's attention. Posted by the matchmaking poll
// thread on the way INTO a ready check, and WM_MATCH_ATTENTION_END on the way
// out. Until this existed a player who had minimised the launcher got the
// countdown sound and nothing else -- so anyone muted, on the wrong output
// device, or with headphones unplugged missed the accept and was penalised.
inline constexpr UINT WM_MATCH_ATTENTION = WM_APP + 208;
inline constexpr UINT WM_MATCH_ATTENTION_END = WM_APP + 209;
// The notification-area icon that carries the "Match found" notification
// reports clicks here.
inline constexpr UINT WM_MATCH_TRAY_CALLBACK = WM_APP + 210;
inline constexpr UINT kMatchTrayIconId = 0x4353;  // "CS"
// The tray icon's right-click menu (14 Nov 2026, "keep running in the tray").
inline constexpr UINT kTrayMenuOpen = 1;
inline constexpr UINT kTrayMenuQuit = 2;
// "Tell me when it fills up": enough players are searching for the mode the
// player is watching. Posted by the matchmaking poll thread; wParam is the mode.
inline constexpr UINT WM_FILL_ALERT = WM_APP + 211;
// The 10-minute "are you still searching?" prompt appeared (5 Oct 2026): flash
// the taskbar icon, so a player in another window sees it even with the sound
// off. Posted by the matchmaking poll thread; WM_QUEUE_CONFIRM_ATTENTION_END
// when the prompt is answered or gone.
inline constexpr UINT WM_QUEUE_CONFIRM_ATTENTION = WM_APP + 212;
inline constexpr UINT WM_QUEUE_CONFIRM_ATTENTION_END = WM_APP + 213;

// A translated launcher string for code that runs outside the web page: the
// language the player chose (empty = follow Windows), English when that
// language lacks the key, and the key itself only if the catalog is broken.
// Same fallback rule as translate() in ui/src/i18n/i18n.tsx.
inline std::wstring launcher_text(const char* key)
{
    std::string language;
    try {
        const std::map<std::string, std::string> config = read_launcher_config(controller_config_path());
        const auto found = config.find("language");
        if (found != config.end()) {
            language = found->second;
        }
    } catch (...) {
    }
    if (language.empty()) {
        language = default_language_code();
    }
    std::size_t chosen = cs_i18n::kLanguageCount;
    std::size_t english = 0;
    for (std::size_t i = 0; i < cs_i18n::kLanguageCount; ++i) {
        if (language == cs_i18n::kLanguageCodes[i]) {
            chosen = i;
        }
        if (std::string("en") == cs_i18n::kLanguageCodes[i]) {
            english = i;
        }
    }
    for (const cs_i18n::Entry& entry : cs_i18n::kEntries) {
        if (std::string(entry.key) != key) {
            continue;
        }
        const char* text = chosen < cs_i18n::kLanguageCount ? entry.text[chosen] : nullptr;
        if (text == nullptr || *text == '\0') {
            text = entry.text[english];
        }
        return utf8_to_wide(text);
    }
    return utf8_to_wide(key);
}

// ---------------------------------------------------------------------------
// The after-match coach in the game's stats screen (2 Nov 2026).
//
// The host adds a "COACH\t<map>\t<json>" line to the stats screen's answer
// (match_analysis.cpp, read_game_stats): the coach for the player's newest
// map, as codes and numbers. Here it becomes thirteen short lines of text in
// the launcher's language, sent to the game as "Q\t<slot>\tx<hex>" (hex: the
// UTF-8 bytes, so nothing in the text can upset the line protocol or the
// console; see coach_hex for the x). The GC puts each in the cvar cs_coach_<slot>, which the stats
// screen reads (GC/tools/pbin_stats.py):
//   0 the verdict and rating        1 the heading, with the map
//   2-4 what went well              5-7 what to work on
//   8-10 how to improve, for 5-7    11 "What went well"  12 "What to work on"
// ---------------------------------------------------------------------------
inline std::string coach_text(const char* key)
{
    return wide_to_utf8(launcher_text(key));
}

inline std::string coach_replace(std::string text, const std::string& from, const std::string& to)
{
    const std::size_t at = text.find(from);
    if (at != std::string::npos) {
        text.replace(at, from.size(), to);
    }
    return text;
}

inline std::string coach_number(double value, int places)
{
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.*f", places, value);
    return buffer;
}

inline std::string coach_sentence(const std::string& prefix, const cs::json::Value& point)
{
    const std::string id = point["id"].as_string();
    const int places = (id == "enemiesPerFlash" || id == "utilityAdr" || id == "crosshairDegrees") ? 1
                       : (id == "weakT" || id == "weakCT")                                          ? 2
                                                                                                     : 0;
    std::string text = coach_text((prefix + id).c_str());
    text = coach_replace(text, "{value}", coach_number(point["value"].as_number(), places));
    text = coach_replace(text, "{count}", std::to_string(point["count"].as_integer(0)));
    text = coach_replace(text, "{total}", std::to_string(point["total"].as_integer(0)));
    text = coach_replace(text, "{other}", coach_number(static_cast<double>(point["count"].as_integer(0)) / 100.0, 2));
    // 18 Nov 2026: the rebuilt coach names places and sides.
    text = coach_replace(text, "{place}", cs::match_coach::place_name(point["where"]["place"].as_string()));
    text = coach_replace(text, "{side}", point["side"].as_string());
    return text;
}

// "x" and then the hex. The x matters: the engine reads every cvar's value as
// a number too, and hex such as "5768e7..." reads as a huge number, which it
// "clamps", spoiling the text (seen 2 Nov 2026). Nothing starting with x does.
inline std::string coach_hex(const std::string& text)
{
    static const char* const kDigits = "0123456789abcdef";
    if (text.empty()) {
        return std::string();
    }
    std::string out = "x";
    out.reserve(text.size() * 2 + 1);
    for (const unsigned char c : text.substr(0, 400)) {
        out.push_back(kDigits[c >> 4]);
        out.push_back(kDigits[c & 0x0F]);
    }
    return out;
}

inline std::string coach_map_title(std::string map)
{
    if (map.rfind("de_", 0) == 0 || map.rfind("cs_", 0) == 0) {
        map = map.substr(3);
    }
    if (!map.empty()) {
        map[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(map[0])));
    }
    return map;
}

// The coach's words for the game's own stats screen.
inline std::vector<std::string> coach_game_lines(const std::string& map, const std::string& body)
{
    std::string parseError;
    const cs::json::Value coach = cs::json::parse(body, parseError);
    std::vector<std::string> slots(13);
    if (!coach.is_object() || !coach["ok"].as_bool()) {
        return {};
    }
    const std::string verdict = coach["verdict"].as_string();
    std::string head = coach_text(("coach.v." + (verdict.empty() ? std::string("average") : verdict)).c_str());
    head += " · " + coach_replace(coach_text("coach.rating"), "{rating}", coach_number(coach["rating"].as_number(), 2));
    const long long better = coach["ratingBetter"].as_integer(-1);
    if (better >= 0) {
        const std::string against = coach["against"].as_string();
        std::string line = against.empty() ? coach_text("coach.betterAll")
                                           : coach_replace(coach_text("coach.betterRank"), "{tier}", against);
        head += " · " + coach_replace(line, "{n}", std::to_string(better));
    }
    slots[0] = head;
    slots[1] = coach_text("coach.tab") + (map.empty() ? std::string() : " · " + coach_map_title(map));
    int index = 0;
    // 22 Dec 2026, the personal coach (version 3): its own points, in the
    // same slots: praise under "what went well", fixes and the tip for each.
    if (coach["points"].is_array()) {
        const auto moment = [](const cs::json::Value& point) {
            const std::string place = point["place"].as_string();
            const std::string where =
                place.empty() ? std::string()
                              : coach_replace(coach_text("coach.at"), "{place}", cs::match_coach::place_name(place));
            std::string text = coach_text(("coach.moment." + point["what"].as_string()).c_str());
            text = coach_replace(text, "{round}", std::to_string(point["moment"]["round"].as_integer(0)));
            text = coach_replace(text, "{side}", point["side"].as_string());
            // The coach check numbers: {m} of your {n}, {mates}, {kills} ... (22 Dec 2026).
            for (const auto& member : point["vals"].members()) {
                text = coach_replace(text, "{" + member.first + "}", std::to_string(member.second.as_integer(0)));
            }
            return coach_replace(text, "{where}", where);
        };
        int good = 0;
        int work = 0;
        for (const cs::json::Value& point : coach["points"].items()) {
            if (point["kind"].as_string() == "praise") {
                if (good < 3) slots[2 + good++] = moment(point);
            } else if (work < 3) {
                slots[5 + work] = moment(point);
                // A point repeated from last map: "Same focus as last match." in place of the tip again.
                slots[8 + work] = point["still"].as_bool() ? coach_text("coach.still")
                                                           : coach_text(("coach.tip." + point["tip"].as_string()).c_str());
                ++work;
            }
        }
        if (good == 0) slots[2] = coach_text("coach.noGood");
        if (work == 0) {
            const std::string note = coach["note"].as_string();
            slots[5] = coach_text(("coach.note." + (note.empty() || note == "rough" ? std::string("noClear") : note)).c_str());
        }
        slots[11] = coach_text("coach.good");
        slots[12] = coach_text("coach.work");
        std::vector<std::string> lines;
        for (std::size_t slot = 0; slot < slots.size(); ++slot) {
            lines.push_back("Q\t" + std::to_string(slot) + "\t" + coach_hex(slots[slot]));
        }
        return lines;
    }
    for (const cs::json::Value& point : coach["good"].items()) {
        if (index >= 3) break;
        slots[2 + index++] = coach_sentence("coach.g.", point);
    }
    if (index == 0) {
        slots[2] = coach_text("coach.noGood");
    }
    index = 0;
    for (const cs::json::Value& point : coach["work"].items()) {
        if (index >= 3) break;
        slots[5 + index] = coach_sentence("coach.w.", point);
        slots[8 + index] = coach_text("coach.how") + ": " + coach_text(("coach.tip." + point["id"].as_string()).c_str());
        ++index;
    }
    if (index == 0) {
        slots[5] = coach_text("coach.noWork");
    }
    slots[11] = coach_text("coach.good");
    slots[12] = coach_text("coach.work");
    std::vector<std::string> lines;
    for (std::size_t slot = 0; slot < slots.size(); ++slot) {
        lines.push_back("Q\t" + std::to_string(slot) + "\t" + coach_hex(slots[slot]));
    }
    return lines;
}

// True when the window in front is another program covering its whole
// monitor -- a game, a video, a presentation. The launcher then does not jump
// on top of it (that would knock a fullscreen game out of fullscreen); it
// still flashes on the taskbar and shows the notification.
inline bool foreground_is_fullscreen_other(HWND self)
{
    HWND front = GetForegroundWindow();
    if (front == nullptr || front == self || front == GetDesktopWindow() || front == GetShellWindow()) {
        return false;
    }
    RECT bounds{};
    if (!GetWindowRect(front, &bounds)) {
        return false;
    }
    HMONITOR monitor = MonitorFromWindow(front, MONITOR_DEFAULTTONULL);
    if (monitor == nullptr) {
        return false;
    }
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info)) {
        return false;
    }
    return bounds.left <= info.rcMonitor.left && bounds.top <= info.rcMonitor.top &&
           bounds.right >= info.rcMonitor.right && bounds.bottom >= info.rcMonitor.bottom;
}

// One backend inventory snapshot, carried from the poll thread to the thread
// that owns ClientState.
struct BackendSync {
    unsigned long long steamId = 0;
    std::vector<InventoryItem> items;
    std::vector<DefaultEquip> defaultEquips;
    long long walletBalanceCents = -1;
};

// One inventory push, window thread -> push worker. Snapshotted on the window
// thread because ClientState belongs to it; the blocking save happens on the
// worker because MariaDB/HTTP under backendMutex_ must never run on the thread
// drawing the window.
struct BackendPush {
    unsigned long long steamId = 0;
    std::vector<InventoryItem> items;
    std::vector<DefaultEquip> defaultEquips;
    long long walletBalanceCents = -1;
};

// What comes back, push worker -> window thread.
struct BackendPushResult {
    unsigned long long steamId = 0;
    // The manager merged on top of fresher server state and saved that: the
    // caller MUST adopt `items` as the new authoritative inventory.
    bool inventoryReplaced = false;
    std::vector<std::pair<int, long long>> assignedIds;
    std::vector<InventoryItem> items;
    std::vector<DefaultEquip> defaultEquips;
    // M31: (localId, dbItemId) rows the host says are no longer this
    // player's -- deleted, traded away, consumed -- that the launcher was
    // still sending. Dropped from the current state (ClientState::
    // remove_dead_rows) so they are not sent again on the next save.
    std::vector<std::pair<int, long long>> deadRows;
    // The host answered this save with a different inventory voucher (see
    // InventoryManager::Status::gcVoucher): inventory.txt is rewritten so
    // the game carries the new one to the server.
    bool voucherChanged = false;
    // M27 (F18): rows the host still holds that the save did not name, in
    // the HOST's id space. Adopted onto the current state one by one
    // (ClientState::adopt_host_rows), never by replacing the state with the
    // snapshot they were fetched against.
    std::vector<InventoryItem> restoredRows;
};

}  // namespace web_view_host_detail

using namespace web_view_host_detail;

// ---------------------------------------------------------------------------

struct WebViewHost::Impl : public WindowOps, public SessionOps {
    explicit Impl(AppHost& appHost)
        : host(appHost)
    {
        // Read (or made) before the interface loads, so the very first screen
        // it reports can already be tied to this install.
        LauncherActivity::get().set_install_id(read_or_make_install_id());
    }

    AppHost& host;

    HWND hwnd = nullptr;
    UINT dpi = 96;
    bool comInitialized = false;
    bool quitPosted = false;
    std::wstring startupError;

    // The folder WebView2 was actually handed. Kept so a failure can name it:
    // "the control could not be created" and "the control could not be created
    // because it was given a folder it cannot write to" are the same dialog to
    // a player, and only one of them can be acted on.
    std::wstring userDataDirectory;

    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> webView;
    EventRegistrationToken webMessageToken{};
    EventRegistrationToken processFailedToken{};

    // Native double-click detection for the header. The web side cannot do it:
    // the first pointerdown hands the mouse to a modal move loop, so the page
    // never sees a second click and onDoubleClick never fires.
    ULONGLONG lastDragTick = 0;
    POINT lastDragPoint{};

    std::unique_ptr<BridgeDispatcher> bridge;
    std::thread backendThread;

    // -- the host window keeps trying (8 Nov 2026) ------------------------------
    //
    // A host window used to try the database ONCE. On 8 Nov the database was
    // still busy when the new host started, the start-up tidy-up timed out,
    // and the host sat at "Not hosting" for good. Pressing Reconnect then did
    // connect, but nothing switched the hosting on: in the player launcher
    // that is the one-second import tick's job, and the host window does not
    // run that tick. So the host window now tries again every 15 seconds until
    // it is hosting, and a two-second tick of its own switches the hosting on
    // (or off) whenever the database state says so, Reconnect included.
    std::atomic<bool> backendRetryStop{false};
    std::mutex backendRetryMutex;
    std::condition_variable backendRetryWake;
    static constexpr UINT_PTR kHostServicesTimerId = 3;
    bool hostServicesTimerStarted = false;
    int hostServicesTicks = 0;
    std::string lastHostStatusSeen;

    // -- the one-second GC import tick -------------------------------------
    //
    // The GDI renderer owned this tick, and Stage 10 deleted it with the
    // renderer. Nothing replaced it, so from that commit onwards NOTHING a
    // player did in game -- unbox, trade-up, sticker, StatTrak kill -- ever
    // reached the launcher, and the launcher's own writes then erased it.
    //
    // On the window thread because ClientState belongs to the window thread,
    // and at 1s because sync_inventory_from_gc's post-game grace window
    // (gcPostGameImportTicks_) counts CALLS, not seconds: hanging this off the
    // ten-second social poll would silently turn "10 seconds" into 100.
    // It is cheap when idle -- the mtime early-out runs before the parse.
    static constexpr UINT_PTR kGcImportTimerId = 1;
    bool gcImportTimerStarted = false;
    // M27 (Phase 2.6): the backend push is DEBOUNCED. An unbox persists twice
    // within a second -- the adopt of the minted row, then the game's
    // write-back that binds it -- and each persist asked for a push, so every
    // unbox cost two full 107 KB saves (three with a rewrite). A request now
    // arms this timer instead of pushing at once; requests that arrive while
    // it is armed fold into the one snapshot it takes when it fires. The
    // latest state always wins (the snapshot is taken at fire time), so
    // nothing is lost by waiting, and kPushDebounceMs ❓ is under the game's
    // own write-back latency so the two persists of an unbox become one push.
    static constexpr UINT_PTR kPushDebounceTimerId = 2;
    static constexpr UINT kPushDebounceMs = 750;

    // The loopback listener the game's csgc.dll sends mint requests to, and
    // the game folder it is currently paired with (empty = not paired).
    MintBridgeHost mintBridge;
    std::filesystem::path mintBridgeFolder;
    // M40: what this launcher already forwarded, so a re-sent or re-clicked
    // mint gets the answer the host already gave (see mint_journal.hpp).
    MintJournal mintJournal;
    // The Season Pass, linked to the game (6 Nov 2026,
    // season_pass_link.hpp): the "cs_operation" block inventory.txt
    // carries, from the host's last pass_state answer ("" = off). ClientState's
    // writer copies it under the lock (set_gc_operation_provider); a worker
    // thread replaces it (refresh_pass_link), at most one at a time -- a
    // request made while one is running sets passLinkAgain and is folded in.
    std::mutex passLinkMutex;
    std::string passLinkBlock;
    std::atomic<bool> passLinkBusy{false};
    std::atomic<bool> passLinkAgain{false};
    std::atomic<long long> passLinkLastTriedMs{0};
    std::atomic<long long> passLinkLastOkMs{0};
    // 10 Nov 2026 (the Armory "item not retrievable" fix): while the game's
    // Armory or pass page is buying (mint_op_redeem / mint_pass_claim), and for
    // kArmoryHoldMs after its last answer, the full inventory save and the pass
    // refresh wait. Each of them holds backendMutex_ for a whole host round trip
    // (a save of a big inventory, and the fresh voucher the host signs over it,
    // takes seconds), and a Buy 5 / Buy 10 used to queue every next buy behind
    // the save and the pass refresh the previous buy had started. Both still
    // run, once, as soon as the buying stops (the one-second tick re-raises
    // them), so the new items get their voucher a moment later, as after a
    // quick open (bulk_mint_run_active).
    static constexpr long long kArmoryHoldMs = 2500;
    std::atomic<long long> armoryHoldUntilMs{0};
    std::atomic<bool> passLinkAfterArmory{false};
    bool passLinkGameWasRunning = false;  // window thread only (pass_link_tick)
    // 10 Nov 2026: the pass refresh worker is kept, not detached, so the
    // shutdown in run() can wait for it before the window and `bridge` go.
    // passLinkThreadMutex guards the handle (refresh_pass_link is called from
    // the window thread, bridge workers and the mint bridge). Once
    // backgroundJobsStop is set, no new background job is started.
    std::mutex passLinkThreadMutex;
    std::thread passLinkThread;
    std::atomic<bool> backgroundJobsStop{false};
    // M24: a GC pings every ~30 s; three missed pings and the game is gone.
    static constexpr long long kGameHeartbeatSeconds = 100;
    // M40: how long a copy of a mint waits for the original to come back from
    // the host -- longer than the host call itself (8 s) plus the window-thread
    // hops either side of it (up to 5 s each).
    static constexpr long long kMintJournalWaitMs = 20000;

    // -- the backend push worker -------------------------------------------
    //
    // The mirror image of poll_backend_inventory: that one loads on a worker
    // and adopts on the window thread; this one snapshots on the window thread
    // and saves on a worker. One thread with a single-slot mailbox, so a burst
    // of persists coalesces into one save of the latest state.
    std::thread pushThread;
    std::mutex pushMutex;
    std::condition_variable pushWake;
    std::unique_ptr<BackendPush> pendingPush;
    std::atomic<bool> pushStop{false};
    // Set while apply_backend_push is writing the results back, so the persist
    // that write triggers does not bounce straight back into another push.
    // GraphicalClient called this dbSyncGuard_ and it is here for the same
    // reason.
    std::atomic<bool> pushGuard{false};
    std::atomic<bool> pushRequestPosted{false};
    // One outstanding WM_DEFERRED_PERSIST at a time; see the message's note.
    std::atomic<bool> deferredPersistPosted{false};
    // A request that arrived while a sign-in held ClientState. Re-raised by the
    // one-second tick, because the request that carries a first-run migration
    // (or a previous session's delete) is raised from inside sign-in itself.
    std::atomic<bool> pushDeferred{false};

    // False until adopt_backend_inventory has succeeded for the signed-in
    // player. Two things depend on it and both are destructive without it:
    //
    //   * the push -- writing the local TSV inventory over the server's before
    //     the server's has been read is a silent, irreversible overwrite
    //     (MIGRATION 12.3 says so in as many words);
    //   * the deferred GC bind -- importing the game's file on top of a stale
    //     local inventory and then pushing THAT has the same effect.
    //
    // Reset on sign-out and whenever the active account changes.
    bool backendAdopted = false;

    // Set for the duration of an auth/sign-in, which runs on a bridge worker.
    // The import tick and the push both stand down while it is set rather than
    // racing a half-applied sign-in.
    std::atomic<bool> signingIn{false};

    // H-H1: set once the operator has explicitly answered "stop hosting" to
    // the WM_CLOSE prompt, and when Windows itself is ending the session --
    // the two cases where closing this window really does mean shut down.
    bool hostShutdownConfirmed = false;
    bool systemShuttingDown = false;

    // KEEP RUNNING IN THE TRAY (14 Nov 2026). With the setting on (it is on
    // unless turned off: "close_to_tray" in the settings file), closing the
    // launcher hides it instead of shutting it down, the way Battle.net and
    // Discord do. It stays signed in and online, so friends see it, party
    // invites and the queue keep working, and a match found brings it back.
    // Its icon sits in the notification area (the hidden icons arrow at the
    // bottom right) the whole time the setting is on: a click opens the
    // launcher, a right-click has Open and Quit. Not in the host window,
    // which has its own close rules (the hosting prompt in WM_CLOSE).
    bool trayResident = false;
    // Quit from the tray menu, or the updater closing the launcher: this
    // close is for real, whatever the setting says.
    bool quitRequested = false;
    // Explorer sends this when the taskbar is made again (Explorer restarted
    // or crashed); every program has to put its tray icon back then.
    UINT taskbarCreatedMessage = 0;

    // The 60-second aggregate line + database liveness probe, shared with the
    // headless host (host_runtime.hpp).
    HostHeartbeat heartbeat;

    // Whether the hosted inventory/Elo services are currently installed on the
    // coordinator. Hosting can change while the launcher runs, so this is the
    // edge detector that installs and TEARS DOWN.
    bool inventoryServiceHosted = false;

    // -- friends poll ------------------------------------------------------
    //
    // The GDI client refreshes the roster every 10 seconds and after every
    // social action. That poll belongs to GraphicalClient, so this host runs
    // its own -- on a thread, because list_friends blocks on MariaDB or HTTP.
    //
    // What crosses to the page is a nudge, never the roster: React re-reads
    // friends/list when it sees one. And the nudge is only sent when the
    // roster actually CHANGED, so a page sitting on the Friends screen does no
    // work at all while nothing is happening. A setInterval in JavaScript would
    // have re-fetched every ten seconds forever whether or not anything moved.
    std::thread socialThread;
    std::atomic<bool> socialStop{false};
    std::mutex socialWakeMutex;
    std::condition_variable socialWake;
    // B1: the nudge itself, not just the notify.
    //
    // The wait predicate was `return socialStop.load()`, which is exactly the
    // shape that makes a wait spurious-wakeup-proof -- and a notify_all with no
    // state behind it IS a spurious wakeup as far as that predicate is
    // concerned. The loop woke, re-read the predicate, saw false, and went back
    // to sleep for the REMAINDER of the ten seconds. Every nudge this host has
    // ever sent was swallowed; a grant always waited out the full poll.
    std::atomic<bool> socialNudged{false};
    // The host said this player was banned (the player.banned event). The
    // event arrives on the listener's own thread, which cannot sign anybody
    // out -- signing out stops that listener -- so it only raises this, and
    // the social poll does the work. See enforce_ban_if_refused.
    std::atomic<bool> banCheckRequested{false};
    // The server's sentence for why this account is banned; empty when it is
    // not. What the ban screen shows (SessionOps::ban_notice).
    mutable std::mutex banNoticeMutex;
    std::string banNotice;
    // 14 Nov 2026: the account's identity token belongs to another launcher,
    // so it is locked and the page shows the lock screen with its ticket
    // button (SessionOps::identity_locked). Guarded by banNoticeMutex.
    bool identityLocked = false;

    // -- matchmaking poll ---------------------------------------------------
    //
    // The coordinator's `mm.state` is a NUDGE, not a delivery. GraphicalClient
    // says so in as many words and polls /v1/mm/state once a second anyway,
    // treating REST as the single source of truth.
    //
    // This host was first built nudge-only, and it failed exactly the way that
    // design anticipates: a player sat on "searching" while the rest of the
    // lobby reached the map veto. So the poll is here too. The nudge still
    // matters -- it wakes this thread immediately instead of waiting out the
    // interval -- but nothing depends on it arriving.
    std::thread matchmakingThread;
    std::atomic<bool> matchmakingStop{false};
    std::mutex matchmakingWakeMutex;
    std::condition_variable matchmakingWake;
    // B1: identical defect, identical fix. `mm.state` and `party.state` nudges
    // were swallowed by the same predicate shape.
    std::atomic<bool> matchmakingNudged{false};
    CoordinatorBootstrap coordinatorBootstrap;
    CoordinatorEventListener coordinatorEvents;
    // 7 Oct 2026: a second listener, for the community host's own push feed
    // (see start_coordinator_events). Only running when a service address is
    // set and it is not this machine's own coordinator.
    //
    // Held by pointer, with its window kept in a shared slot, so that stopping
    // it never makes the window wait: the community host can be slow or down,
    // and a listener that is half way through dialling it can take many
    // seconds to notice it has been told to stop. stop_service_events() cuts
    // it off from the window and lets it finish stopping on its own thread.
    std::shared_ptr<CoordinatorEventListener> serviceEvents;
    std::shared_ptr<std::atomic<HWND>> serviceEventsWindow;

    void stop_service_events();
    // Owned per host, like GraphicalClient's own handle: the guard that matters
    // is "did I already start one".
    GameProcess game;

    // Queue, party and veto state. The coordinator owns all of it; this holds
    // the last snapshot it sent and the one way to ask it for another.
    MatchmakingSession matchmaking{matchmaking_config()};

    // Item pricing: the rules and both local tables, plus the cache and worker
    // that fill in whatever the tables do not cover.
    InventoryPricing pricing;
    InventoryPriceCache prices{pricing};

    // Artwork URLs, resolved from the same item sheet the classic client uses.
    ItemImageResolver itemImages;

    // The launcher's click / message / match-found clips. One per process --
    // MCI aliases are process-global, see sound_player.hpp. Opened in
    // start_services() once the saved volume has been read from config.
    SoundPlayer sounds;

    // Startup timings. Declared early on purpose: its clock starts when it is
    // constructed, so a mark can never predate the zero it is measured from.
    StartupTrace startup;

    // -- matchmaking --------------------------------------------------------

    /**
     * The three questions MatchmakingSession asks, answered exactly as
     * GraphicalClient answers them (mm_target_base_url / mm_identity /
     * mm_display_name).
     *
     * All three are lambdas rather than values because all three can change
     * while the launcher runs: the service URL is re-read from config, and the
     * identity and name arrive with sign-in, which happens seconds after this
     * object is built.
     */
    std::atomic<bool> steppedBack{false};
    int stepBackTicks = 0;
    // A price that landed while a game runs, not yet told to the page.
    std::atomic<bool> pricesWaiting{false};
    // The game's Looking to Play button put this player on the host's
    // "looking for group" list (2 Nov 2026). When the game closes they come
    // off it again, so nobody is offered a player who has gone.
    std::atomic<bool> gameLookingToPlay{false};
    // The removal request's worker (10 Nov 2026): kept so shutdown can wait
    // for it. Window thread only.
    std::thread lookingToPlayRemoveThread;
    std::thread gameFailedThread;  // send_game_failed_reports, joined at shutdown
    std::atomic<bool> gameFailedSending{false};

    void step_back_while_game_runs();
    void set_webview_processes_background(bool background);

    // THE PAGE STOPS DRAWING WHILE THE GAME COVERS IT (22 Oct 2026). With a
    // game running and the launcher minimised, or under the game on the same
    // screen, nobody can see the page -- but it kept drawing: CSS animations,
    // the shop and auction countdowns, three.js previews, every re-render,
    // all composited on the GPU the game is using. The page is hidden then
    // (WebView2 stops painting it, stops animation frames and slows its
    // timers), and shown again the moment the launcher is in front, restored,
    // or wants attention for a ready check or a filling lobby.
    //
    // Only while a game runs. Outside a game the 28 Sep decision stands (see
    // WM_SIZE): a minimised launcher keeps its page live, because a hidden
    // page's timers slow to once a minute after five minutes. A launcher on a
    // second screen beside the game is left visible -- someone may be
    // watching it.
    bool pageHiddenForGame = false;
    bool attentionHoldsPage = false;

    bool launcher_hidden_behind_game() const;
    void update_page_visibility();
    void hold_page_for_attention(bool hold);

    // The match recording of the running game is looked after (8 Oct 2026):
    // see GameProcess::watch_match_recording. Every third second is plenty.
    int recordWatchTicks = 0;

    void watch_match_recording_if_game_runs();
    void report_game_exit_if_any();
    void send_game_failed_reports();

    std::chrono::steady_clock::time_point pingMeasuredAt{};
    void maybe_measure_ping();

    // No keyboard or mouse input anywhere on the PC for this long counts as
    // away. Two minutes: long enough to read a page, short enough that a
    // launcher left open over dinner is not counted as someone using it.
    static constexpr DWORD kAwayAfterMs = 120000;

    std::string activity_state();
    MatchmakingSession::Config matchmaking_config();

    // -- window ------------------------------------------------------------

    // -- match found: attention ----------------------------------------------
    //
    // Runs on the window thread (posted by the matchmaking poll). Three things,
    // each of which works when the others do not:
    //   1. flash the taskbar button until the player looks at the launcher;
    //   2. restore a minimised window and lift it above other windows WITHOUT
    //      taking the keyboard -- unless a fullscreen program is in front, which
    //      a window jumping on top would knock out of fullscreen;
    //   3. a Windows notification ("Match found"), which shows even when the
    //      sound is muted and the launcher is behind everything.
    bool matchTrayIconShown = false;

    void draw_attention_to_match();
    void draw_attention_to_queue_confirm();
    void end_queue_confirm_attention();
    void draw_attention_to_filling(int mode);
    bool ensure_tray_icon();
    void show_tray_notification(const char* titleKey, const char* bodyKey);
    void end_match_attention();
    void remove_match_tray_icon();
    void delete_tray_icon();

    // -- keep running in the tray (14 Nov 2026) --------------------------------

    static bool close_to_tray_setting();
    void set_tray_resident(bool on);
    void show_from_tray();
    void hide_to_tray();
    void show_tray_menu();
    static LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT handle_message(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    void layout_controller();
    void apply_frame_styling();

    // -- bridge ------------------------------------------------------------
    //
    // Everything the page asks for goes through BridgeDispatcher; this class
    // only supplies the two things the dispatcher cannot know about: how to get
    // a message onto the UI thread, and what the window operations mean.

    void send_to_page(const std::string& json);

    // -- WindowOps ---------------------------------------------------------

    bool begin_drag_or_toggle() override;
    void begin_resize(const std::string& edge) override;
    void minimize() override;
    bool toggle_maximize() override;
    void close() override;
    void quit() override;
    void close_to_tray_changed(bool enabled) override;
    bool is_maximized() const override;
    std::string browse_for_executable() override;
    std::string browse_for_music() override;

    /**
     * Hands a URL to whatever the player has set as their browser.
     *
     * The scheme has already been checked by the shell/open-external command;
     * this is the mechanism only. Note the return convention: ShellExecuteW
     * answers with an HINSTANCE for historical reasons, it is NOT a handle,
     * and anything <= 32 is an error code.
     */
    // The Clips page plays videos straight from the game's cs_clips folder,
    // through a web address of its own. Set again only when the folder
    // changes (the game was moved in Settings).
    std::wstring mappedClipsFolder;
    // Set once the page has been sent for; see install_virtual_host.
    bool clipsMappedLate = false;
    std::string map_clips_folder(const std::string& folder) override;
    bool open_external(const std::string& url) override;
    std::filesystem::path updater_path() const;
    bool updater_copy_exists() const;

    /**
     * 19 Dec 2026: players who installed before 23 Sep 2026 still have the old
     * Python installer (1.x) as their copy, because nothing ever replaced it.
     * It cannot clear its own half-finished downloads, so one cut-short update
     * leaves it failing with "HTTP 416 Range Not Satisfiable" every time after.
     * The new installer fixes that and replaces the copy, so
     * an old copy is not started: the page sends the player to the download.
     * A copy with no version at all is treated as old (every new one has one).
     */
    bool updater_outdated() const override;
    bool updater_available() const override;

    /**
     * Starts the installer copy with --update --then-play. "runas" asks for
     * administrator rights up front (the installer needs them to change files
     * under Program Files); the player saying no comes back as a failure, and
     * the launcher stays open.
     */
    bool start_updater() override;
    bool start_installer_check() override;
    bool installer_can_repair() override;

    // -- startup -----------------------------------------------------------

    bool create_window();
    void create_bridge();
    void start_client_backend();

    /**
     * Emits `trade.changed` when the set of offers is not what it was.
     *
     * Fingerprinted rather than counted: an offer accepted and another arriving
     * between two ticks leaves the count identical and the list completely
     * different. Status is in the fingerprint too, so an offer being declined
     * elsewhere is a change.
     *
     * Like the roster poll, the first success only SEEDS. The page read the
     * list itself when it mounted, and nudging it to read the same thing again
     * is work with no answer attached.
     */
    void poll_trade_offers(std::string& fingerprint, bool& seeded);
    void apply_game_sync_paths();

    // ------------------------------------------------------------------
    // The mint bridge (launcher end).
    //
    // Armed as soon as a game folder is known, because that is the folder the
    // pairing file lives in and the game reads it at startup. Re-armed
    // whenever the folder changes; a no-op when it has not.
    //
    // The FORWARDER is where the two halves meet. It runs on a bridge worker
    // thread, so it does two things in a deliberate order: ask the host, then
    // marshal the resulting items onto the state thread and adopt them BEFORE
    // answering the game. That ordering is what stops the game's next
    // inventory.txt write looking like a client-minted item to the launcher's
    // own import -- see ClientState::adopt_host_minted_items.
    // ------------------------------------------------------------------
    /**
     * Rewrites the item ids in a mint request body.
     *
     * `crate=`, `input=` and `gift=` arrive from the game as inventory.txt FILE
     * KEYS. They leave as permanent database ids. Every other line -- `uid=`,
     * `def=`, `recipient=`, `rolls=` -- is passed through untouched: those are
     * not item ids and translating them would be nonsense.
     *
     * State thread only.
     */
    bool translate_mint_item_ids(const std::string& body, std::string& translated,
                                 std::string& errorOut, std::vector<long long>* consumedOut = nullptr);
    void start_mint_bridge();
    static long long pass_link_now_ms();
    void pass_link_tick();
    void refresh_pass_link(const char* why);
    void sign_in_if_remembered();
    SignInOutcome sign_in(const SignInRequest& request) override;
    void sign_out() override;
    SignInOutcome finish_sign_in(const std::string& successMessage);
    std::string ban_notice() const override;
    void set_ban_notice(const std::string& notice);
    bool identity_locked() const override;
    void set_identity_locked(bool locked);

    /**
     * Banned while the launcher is open.
     *
     * Runs on the social poll thread, when the host's player.banned event
     * named this player or when the community server answered any request
     * with "You are banned". It asks the server the one question that settles
     * it -- the same inventory load a sign-in makes -- and only acts on a
     * refusal that is a ban. A ban that covers matchmaking alone does not
     * refuse this (the launcher still works for that player), and neither
     * does a server that simply cannot be reached.
     *
     * On a ban: the game is closed first, because getting a cheater out of
     * the match is the point and the game server's own kick may be a second
     * behind; then the player is signed out, and the page shows the ban
     * screen with the reason.
     *
     * This is the polite half. A launcher that has been tampered with can
     * skip it, which is why the host also has the game server kick the
     * player (MatchmakingService::enforce_community_ban).
     */
    void enforce_ban_if_refused();
    static std::string rejection_message(const AdoptionResult& adoption);
    void start_coordinator_events();
    void forward_coordinator_event(const std::string& frame);

    // A nudge, not a payload: the page re-reads client/status when it sees
    // this. Same discipline as the coordinator's own /events channel, where
    // mm.state and party.state carry nothing and exist purely to make the
    // client re-fetch.
    /**
     * The host window's page, kept up to date without it having to ask
     * (8 Nov 2026).
     *
     * Every host log on 8 Nov showed the host page never calling ui/ready, so
     * every "status changed" notice was held back for good and the window
     * showed the status from its first read -- "Not hosting", "Connecting to
     * the community backend..." -- while it was hosting. The page on the VPS
     * is an older copy than the exe (only the exe gets copied over), so the
     * fix has to be in the exe. Ten seconds after the window opens the host
     * counts the page as ready itself, and from then on it sends a notice
     * whenever the status it would show has changed. A page that does say
     * ui/ready gets there sooner; asking twice is harmless.
     */
    void host_window_status_tick();
    void announce_client_status();

    /**
     * Queue / lobby poll.
     *
     * One second while there is something to watch -- a search running or a
     * lobby live -- and five seconds otherwise, which is what lets a party
     * member's search show up without the page asking. GraphicalClient stops
     * polling entirely when it is not on the Play view; this host has no way to
     * know which page is showing, so the idle cadence is the substitute.
     *
     * `mm.changed` is emitted only when the snapshot actually moves, so an idle
     * queue costs the page nothing.
     */
    void start_matchmaking_poll();
    void load_price_tables();

    /**
     * Asks the backend whether this player's inventory moved, and loads it if
     * it did.
     *
     * Runs on the poll thread; the ADOPT happens on the window thread through
     * WM_BACKEND_SYNC, because ClientState belongs to it.
     *
     * The version check is cheap -- one round trip returning a number -- so
     * running it every ten seconds costs about as much as the roster poll it
     * shares a tick with. The load only happens when the number moved.
     */
    void poll_backend_inventory();

    /** Brings the next poll forward. Called when the coordinator nudges. */
    void wake_matchmaking_poll();

    /**
     * Adopts an inventory the backend changed underneath us -- a trade the
     * other side accepted, an admin grant, an unbox in the classic client.
     *
     * On the thread that owns ClientState, never the poll thread. Every other
     * ClientState touch in this host is a Thread::Caller command, and adopting
     * a whole inventory from a worker would race every one of them.
     */
    void adopt_backend_sync(BackendSync& sync);


    // -- the GC seam -------------------------------------------------------

    /**
     * Runs `work` on the thread that owns ClientState and returns once it has.
     *
     * SendMessage rather than Post because every caller needs the work
     * COMPLETE before it continues -- the acknowledgement has to be on disk
     * before the game process exists. The work travels in a shared
     * StateThreadJob, and this function never returns while the window thread
     * is running it, because the work uses the caller's variables.
     *
     * The timeout is not decoration: a bridge worker calling in while the
     * window thread is inside bridge->shutdown() joining that same worker is a
     * deadlock. After a timeout the work is NOT run (it is claimed, so the
     * window thread cannot start it later) and the caller is told so.
     */
    bool run_on_state_thread(const std::function<void()>& work);

    /**
     * One tick of the game -> launcher import, on the thread that owns
     * ClientState.
     *
     * Deliberately NOT gated on game.running(). GameProcess only knows about a
     * game THIS launcher started, so a chain-launched (Steam) session and the
     * post-exit flush -- the write carrying everything unboxed in that session
     * -- would both be invisible to that predicate. The gates that matter are
     * inside sync_inventory_from_gc: the baseline rule, the ten-tick grace
     * window, the late-window "subset of GCKNOWN u ack" rule and the
     * first-observation rule. It self-gates; this only has to call it, once a
     * second, because the grace window counts CALLS rather than seconds.
     */
    void gc_import_tick();

    /**
     * Asks for a backend push without performing one.
     *
     * Safe from any thread, and specifically safe from inside persist_state(),
     * which is where it is called from most: the request is a posted message,
     * so the snapshot happens on the window thread after the persist that
     * triggered it has finished.
     */
    /** Asks the window thread to write ClientState to disk, off this thread. */
    void queue_deferred_persist();
    void queue_backend_push();

    /**
     * Snapshots the signed-in player's inventory and hands it to the push
     * worker. Window thread only -- ClientState belongs to it.
     *
     * Nothing here blocks. sync_player_inventory takes backendMutex_ and talks
     * to MariaDB or HTTP behind it, which is why it happens on the worker and
     * not two lines below the snapshot.
     */
    void request_backend_push();
    void start_backend_push_worker();

    /**
     * Applies a push's results, on the thread that owns ClientState.
     *
     * The two outcomes are not interchangeable. `assignedIds` means the server
     * accepted our items and gave the new ones permanent ids -- which is what
     * lifts an imported unbox out of the "dbItemId == 0 and file-sourced" state
     * that adopt_db_inventory DELETES. `inventoryReplaced` means the backend
     * moved underneath us and the manager merged and saved on top of the fresh
     * server state: its result is authoritative and must be adopted.
     */
    void apply_backend_push(BackendPushResult& result);

    /**
     * Installs -- and tears down -- the services a community HOST serves
     * through the embedded coordinator.
     *
     * Never wired in this host at all, which meant a React-build launcher that
     * won the host mutex in database mode answered every POST /v1/invsvc/*
     * with "This coordinator does not host the inventory service": remote
     * players could not sign in, load or save against it. The event broadcaster
     * and the Elo route were wired in NEITHER front end.
     *
     * Install and tear down, because host_mode() can change while the launcher
     * runs -- which is exactly why the warning at the top of app_host.hpp says
     * this wiring belongs to the front end that owns the lifecycle and not to
     * AppHost's constructor.
     */
    void update_inventory_service_hosting();
    void start_social_poll();
    HRESULT on_controller_created(HRESULT result, ICoreWebView2Controller* createdController);
    void configure_settings();
    bool install_virtual_host();
    bool start_environment();
};

}  // namespace cs
