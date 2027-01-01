// ---------------------------------------------------------------------------
// The state dump -- implementation. See launcher_state_report.hpp for why.
// ---------------------------------------------------------------------------

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
// WIN32_LEAN_AND_MEAN leaves out mmsystem; waveOutGetNumDevs lives there.
#include <mmsystem.h>

#include "csgo_project/launcher_state_report.hpp"

#include "csgo_project/app_host.hpp"
#include "csgo_project/client_state.hpp"
#include "csgo_project/launcher_log.hpp"
#include "csgo_project/models.hpp"
#include "csgo_project/web_view_host.hpp"

#include <map>
#include <sstream>
#include <thread>
#include <string>
#include <system_error>
#include <vector>

namespace cs {
namespace {

constexpr char kCategory[] = "state";

std::string yes_no(bool value)
{
    return value ? "yes" : "no";
}

// wide_to_utf8 and path_to_utf8 both already exist in client_state.hpp, and
// this file uses them rather than growing a third copy of the same
// WideCharToMultiByte dance.

std::string path_text(const std::filesystem::path& path)
{
    if (path.empty()) {
        return "(not set)";
    }
    // path_to_utf8, not path::string(): the latter throws on the unpaired
    // surrogates real NTFS volumes contain, and a state dump that throws on a
    // player's oddly-named install folder is a state dump nobody gets.
    return path_to_utf8(path);
}

/**
 * Says whether a path is there AND how big it is.
 *
 * "Missing" and "present but empty" are different failures with the same
 * symptom -- the launcher shows no inventory either way -- and the size is what
 * separates them without asking the player to go and look.
 */
std::string file_state(const std::filesystem::path& path)
{
    if (path.empty()) {
        return "(not set)";
    }
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) || ec) {
        return path_text(path) + " [missing]";
    }
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
        return path_text(path) + " [present, size unknown]";
    }
    return path_text(path) + " [" + std::to_string(size) + " bytes]";
}

/**
 * A secret's shape, never its value.
 *
 * The whole point of a log is that it gets sent to somebody else. A database
 * password or a service token in it is a credential leak with a delivery
 * mechanism attached, and "was a token configured at all" is the only thing any
 * diagnosis has ever needed.
 */
std::string secret_state(const std::string& secret)
{
    if (secret.empty()) {
        return "(not set)";
    }
    return "(set, " + std::to_string(secret.size()) + " characters)";
}

std::string backend_mode_text(InventoryManager::BackendMode mode)
{
    switch (mode) {
    case InventoryManager::BackendMode::Disabled:
        return "disabled (local TSV only)";
    case InventoryManager::BackendMode::HostDatabase:
        return "host database (this machine serves the community)";
    case InventoryManager::BackendMode::RemoteService:
        return "remote service (this machine is a client)";
    }
    return "unknown";
}

// The word for a player status number: online, in a match, searching and so on.
std::string presence_text(int displayStatus)
{
    switch (displayStatus) {
    case 0:
        return "Online";
    case 1:
        return "InMatch";
    case 2:
        return "Queueing";
    case 3:
        return "Away";
    case 4:
        return "Offline";
    case 5:
        return "InParty";
    default:
        break;
    }
    return "unknown (" + std::to_string(displayStatus) + ")";
}

std::string rarity_text(RarityTier tier)
{
    return to_string(tier);
}

// Cents to "$25.00". The wallet is money and reading it as a bare integer in a
// log is how a $25.00 balance gets reported as a 2500 balance in a bug report,
// and then chased as a hundredfold error that never happened.
std::string money_text(long long cents)
{
    if (cents < 0) {
        return "(unknown)";
    }
    std::ostringstream out;
    out << "$" << (cents / 100) << ".";
    const long long remainder = cents % 100;
    if (remainder < 10) {
        out << "0";
    }
    out << remainder;
    return out.str();
}

void log_line(const std::string& label, const std::string& value)
{
    // Padded so the values line up. A forty-line dump read as a column of
    // labels and a column of values is scanned; the same dump ragged is read
    // line by line, and nobody reads forty lines line by line.
    std::string padded = label;
    if (padded.size() < 26) {
        padded.resize(26, ' ');
    }
    log_info(kCategory, "  " + padded + " : " + value);
}

// ---------------------------------------------------------------------------
// Machine and process
// ---------------------------------------------------------------------------

std::string os_version_text()
{
    // RtlGetVersion, not GetVersionEx: without a compatibility manifest
    // entry naming Windows 11, GetVersionEx reports 6.2 (Windows 8) on every
    // modern machine, and a log full of "Windows 8" is worse than no line.
    using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
    if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
        auto rtlGetVersion =
            reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"));
        if (rtlGetVersion != nullptr) {
            RTL_OSVERSIONINFOW info{};
            info.dwOSVersionInfoSize = sizeof(info);
            if (rtlGetVersion(&info) == 0) {
                std::ostringstream out;
                out << info.dwMajorVersion << "." << info.dwMinorVersion << " build "
                    << info.dwBuildNumber;
                // 10.0 with a build past 22000 is Windows 11 wearing Windows
                // 10's version number, which is a fact worth stating rather
                // than leaving every reader to remember.
                if (info.dwMajorVersion == 10 && info.dwBuildNumber >= 22000) {
                    out << " (Windows 11)";
                } else if (info.dwMajorVersion == 10) {
                    out << " (Windows 10)";
                }
                return out.str();
            }
        }
    }
    return "(could not be determined)";
}

std::string memory_text()
{
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (!GlobalMemoryStatusEx(&status)) {
        return "(could not be determined)";
    }
    const unsigned long long megabyte = 1024ULL * 1024ULL;
    std::ostringstream out;
    out << (status.ullTotalPhys / megabyte) << " MB total, "
        << (status.ullAvailPhys / megabyte) << " MB free (" << status.dwMemoryLoad << "% in use)";
    return out.str();
}

std::string disk_text(const std::filesystem::path& path)
{
    std::error_code ec;
    const std::filesystem::space_info space = std::filesystem::space(path, ec);
    if (ec) {
        return "(could not be determined)";
    }
    const unsigned long long megabyte = 1024ULL * 1024ULL;
    std::ostringstream out;
    out << (space.available / megabyte) << " MB free of " << (space.capacity / megabyte) << " MB";
    return out.str();
}

std::string screen_text()
{
    std::ostringstream out;
    out << GetSystemMetrics(SM_CXSCREEN) << "x" << GetSystemMetrics(SM_CYSCREEN) << ", "
        << GetSystemMetrics(SM_CMONITORS) << " monitor(s)";
    return out.str();
}

std::string sound_devices_text()
{
    const UINT count = waveOutGetNumDevs();
    if (count == 0) {
        return "none found (the accept sound will be silent; the window flash and notification still work)";
    }
    return std::to_string(count) + " output device(s)";
}

std::string user_and_machine_text()
{
    wchar_t machine[MAX_COMPUTERNAME_LENGTH + 1]{};
    DWORD machineLength = MAX_COMPUTERNAME_LENGTH + 1;
    if (!GetComputerNameW(machine, &machineLength)) {
        return "(could not be determined)";
    }
    return wide_to_utf8(std::wstring(machine, machineLength));
}

std::string locale_text()
{
    wchar_t name[LOCALE_NAME_MAX_LENGTH]{};
    if (GetUserDefaultLocaleName(name, LOCALE_NAME_MAX_LENGTH) == 0) {
        return "(could not be determined)";
    }
    return wide_to_utf8(std::wstring(name));
}

std::string elevation_text()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return "(unknown)";
    }
    TOKEN_ELEVATION elevation{};
    DWORD returned = 0;
    const bool ok =
        GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &returned) != 0;
    CloseHandle(token);
    if (!ok) {
        return "(unknown)";
    }
    return elevation.TokenIsElevated ? "elevated (running as administrator)" : "standard";
}

}  // namespace

// Machine and process facts only: OS build, memory, DPI, executable path,
// command line, WebView2 runtime. Split out because main.cpp wants these BEFORE
// an AppHost exists.
void log_environment_report()
{
    log_section("Machine and process");

#if defined(CS_VERSION)
    log_line("Launcher version", CS_VERSION);
#else
    log_line("Launcher version", "0.0.0 (built outside CMake)");
#endif
#if defined(CS_BUILD_STAMP)
    log_line("Build stamp", CS_BUILD_STAMP);
#else
    log_line("Build stamp", "unversioned");
#endif
#if defined(CS_ADMIN_BUILD) && CS_ADMIN_BUILD
    log_line("Build flavour", "ADMIN build");
#else
    log_line("Build flavour", "player build");
#endif
#if defined(_DEBUG)
    log_line("Configuration", "Debug");
#else
    log_line("Configuration", "Release");
#endif

    wchar_t executable[MAX_PATH]{};
    GetModuleFileNameW(nullptr, executable, MAX_PATH);
    log_line("Executable", wide_to_utf8(std::wstring(executable)));

    std::error_code ec;
    const std::filesystem::path working = std::filesystem::current_path(ec);
    log_line("Working directory", ec ? "(could not be determined)" : path_text(working));
    log_line("Command line", log_abbreviate(wide_to_utf8(std::wstring(GetCommandLineW())), 500));
    log_line("Process id", std::to_string(GetCurrentProcessId()));
    log_line("Process token", elevation_text());

    log_line("Windows", os_version_text());
    log_line("Machine name", user_and_machine_text());
    log_line("User locale", locale_text());
    log_line("Memory", memory_text());
    log_line("Disk (install drive)", disk_text(module_directory()));
    log_line("Primary display", screen_text());
    log_line("Sound", sound_devices_text());
    log_line("Processors", std::to_string(std::thread::hardware_concurrency()) + " logical core(s)");

    // The single most common reason a launcher shows nothing at all. Recorded
    // even when it is fine, because "WebView2: ok" at the top of the file is
    // what lets the next question be asked.
    if (WebViewHost::available()) {
        log_line("WebView2 runtime", "available");
    } else {
        log_warn(kCategory, "  WebView2 runtime         : NOT AVAILABLE - " +
                                WebViewHost::unavailable_reason());
    }

    log_line("Log file", path_text(LauncherLog::instance().path()));
}

// Writes the opening picture: machine, build, configuration, backend, session,
// inventory, game folder.
void log_launcher_state(AppHost& host, const std::string& phase)
{
    log_section(("Launcher state (" + phase + ")").c_str());

    // ---- where things live -------------------------------------------------
    const std::filesystem::path installDirectory = module_directory();
    log_line("Install directory", path_text(installDirectory));
    // The path ClientState::storage_path() computes, recomputed rather than
    // asked for: that accessor is private, and widening a class's interface so
    // a log line can be written is the wrong direction to push. The expression
    // is one line and lives beside the fact that it must match.
    const std::filesystem::path stateFile = installDirectory / "csgo_project_state.tsv";
    log_line("State file", file_state(stateFile));
    log_line("Database config", file_state(installDirectory / "csgo_project_db.cfg"));
    log_line("Service config", file_state(installDirectory / "csgo_project_service.cfg"));
    log_line("UI bundle", file_state(installDirectory / "assets" / "ui" / "index.html"));

    // ---- coordinator -------------------------------------------------------
    const CoordinatorSettings& settings = host.settings();
    log_line("Coordinator URL", settings.coordinatorUrl.empty() ? "(not set)"
                                                                : settings.coordinatorUrl);
    log_line("Coordinator hosted here", yes_no(host.local_coordinator().is_running()));
    log_line("Coordinator session", host.coordinator_session_id().empty()
                                        ? "(none - not signed in to the coordinator)"
                                        : host.coordinator_session_id());
    log_line("Steam Web API key", secret_state(settings.steamWebApiKey));
    log_line("App id", std::to_string(settings.appId));
    log_line("Required app version", std::to_string(settings.requiredAppIdVersion) + " / " +
                                         std::to_string(settings.requiredAppIdVersion2));
    log_line("Price sheet version", std::to_string(settings.priceSheetVersion));
    log_line("Release date", settings.releaseDate.empty() ? "(not set)" : settings.releaseDate);

    {
        std::ostringstream depots;
        depots << "client=" << settings.depotClient << " server=" << settings.depotServer
               << " windows=" << settings.depotWindows << " linux=" << settings.depotLinux
               << " common=" << settings.depotCommon;
        log_line("Depots", depots.str());
    }

    // ---- backend -----------------------------------------------------------
    const InventoryManager::Status& status = host.inventory().status();
    log_line("Backend mode", backend_mode_text(status.backendMode));
    log_line("Backend connected", yes_no(status.databaseConnected));
    log_line("Backend schema ready", yes_no(status.schemaReady));
    log_line("Backend message", status.message.empty() ? "(none)" : status.message);
    log_line("Configured service URL", host.inventory().configured_service_url().empty()
                                           ? "(none - local play)"
                                           : host.inventory().configured_service_url());
    log_line("Inventory syncs", yes_no(host.inventory().ready()));
    log_line("Hosting for community", yes_no(host.inventory().host_mode()));
    if (!host.inventory().last_load_error().empty()) {
        log_warn(kCategory, "  Last inventory load error: " + host.inventory().last_load_error());
    }

    // ---- Steam -------------------------------------------------------------
    log_line("Steam detected", yes_no(status.steamDetected));
    log_line("Steam running", yes_no(status.steamRunning));
    log_line("Steam id", status.steamId64 == 0 ? "(none)" : std::to_string(status.steamId64));
    log_line("Steam persona", status.personaName.empty() ? "(none)" : status.personaName);
    log_line("Server-granted admin", yes_no(status.isAdmin));
    log_line("Inventory version", std::to_string(status.inventoryVersion));

    // ---- the signed-in player ---------------------------------------------
    const ClientState& state = host.state();
    const PlayerProfile* player = state.current_player();
    if (player == nullptr) {
        log_line("Signed in as", "(nobody - the page will offer sign-in)");
    } else {
        log_line("Signed in as", player->username + " (player id " +
                                     std::to_string(player->playerId) + ")");
        log_line("Account email", player->email);
        log_line("Strike rating", std::to_string(player->strikeRating));
        log_line("Record", std::to_string(player->wins) + "W / " +
                               std::to_string(player->losses) + "L, " +
                               std::to_string(player->totalMvpStars) + " MVP stars");
        log_line("Wallet", money_text(player->walletBalanceCents));
        log_line("Tier", std::string(player->premiumTier ? "premium" : "standard") +
                             (player->supporterBadge ? ", supporter badge" : ""));
        log_line("Admin (local flag)", yes_no(player->isAdmin) + ", admin UI reachable: " +
                                           yes_no(state.can_access_admin()));
        log_line("Presence", presence_text(player->displayStatus));
        log_line("Friends", std::to_string(state.friends().size()) + " friend(s), " +
                                std::to_string(state.incoming_requests().size()) +
                                " incoming request(s)");
        log_line("Trades pending", std::to_string(state.incoming_trade_requests().size()) +
                                       " incoming, " +
                                       std::to_string(state.outgoing_trade_requests().size()) +
                                       " outgoing");
        if (player->banned) {
            log_warn(kCategory, "  ACCOUNT IS BANNED       : reason='" + player->banReason +
                                    "' expires=" +
                                    (player->banExpiresAt == 0
                                         ? std::string("never")
                                         : format_timestamp(player->banExpiresAt)));
        }
    }
    log_line("Invite-only mode", yes_no(state.invite_only_mode_enabled()));
    log_line("Registered accounts", std::to_string(state.all_players().size()));

    // ---- inventory ---------------------------------------------------------
    const std::vector<InventoryItem> inventory = state.active_inventory_snapshot();
    log_line("Inventory size", std::to_string(inventory.size()) + " item(s)");
    if (!inventory.empty()) {
        // A tally by rarity rather than a list. A full inventory is thousands of
        // lines and nobody reads them; the distribution is what tells you
        // whether a load worked, and it fits on one line.
        std::map<std::string, int> byRarity;
        int lockedCount = 0;
        int gameAuthored = 0;
        for (const InventoryItem& item : inventory) {
            ++byRarity[rarity_text(item.rarity)];
            if (item.locked) {
                ++lockedCount;
            }
            if (item.gcItemId != 0) {
                ++gameAuthored;
            }
        }
        std::ostringstream tally;
        bool first = true;
        for (const auto& entry : byRarity) {
            if (!first) {
                tally << ", ";
            }
            tally << entry.first << "=" << entry.second;
            first = false;
        }
        log_line("Inventory by rarity", tally.str());
        log_line("Locked items", std::to_string(lockedCount));
        log_line("Seen by the game", std::to_string(gameAuthored) + " item(s) carry a csgo_gc id");
    }
    log_line("Default equips", std::to_string(state.active_default_equips_snapshot().size()) +
                                   " loadout choice(s)");
    log_line("Wallet (state)", money_text(state.active_wallet_balance()));

    // ---- the game ----------------------------------------------------------
    //
    // The launcher's actual job is getting what the player owns into the game's
    // inventory.txt. When that path is empty every write is silently skipped --
    // items are stored, priced and drawn, and never reach the game. It is the
    // one failure that looks exactly like everything working.
    log_line("GC binding deferred", yes_no(state.gc_binding_deferred()));

    // ---- lobby / matchmaking ----------------------------------------------
    if (state.active_lobby().has_value()) {
        const Lobby& lobby = *state.active_lobby();
        log_line("Active lobby", "id " + std::to_string(lobby.lobbyId) + ", " +
                                     std::to_string(lobby.memberIds.size()) + " member(s), " +
                                     (state.is_active_lobby_leader() ? "this client leads"
                                                                     : "led by someone else"));
    } else {
        log_line("Active lobby", "(none)");
    }

    log_info(kCategory, "  ---- end of state ----");
}

// The closing picture: what changed over the run. Deliberately shorter than the
// opening one.
void log_launcher_shutdown_state(AppHost& host, const std::string& reason)
{
    log_section("Launcher state at shutdown");
    log_line("Reason", reason);

    const InventoryManager::Status& status = host.inventory().status();
    const ClientState& state = host.state();
    const PlayerProfile* player = state.current_player();

    log_line("Signed in as", player == nullptr ? "(nobody)" : player->username);
    log_line("Wallet", money_text(state.active_wallet_balance()));
    log_line("Inventory size", std::to_string(state.active_inventory_snapshot().size()) +
                                   " item(s)");
    log_line("Backend connected", yes_no(status.databaseConnected));
    log_line("Coordinator hosted here", yes_no(host.local_coordinator().is_running()));
    log_line("State file", file_state(module_directory() / "csgo_project_state.tsv"));
    log_info(kCategory, "  ---- end of state ----");
}

}  // namespace cs
