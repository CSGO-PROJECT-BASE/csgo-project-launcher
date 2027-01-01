// Reads which Steam account is signed in on this PC. What other files may use
// from here is listed in steam_auth.hpp.

#include "csgo_project/steam_auth.hpp"

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

namespace cs {

namespace {

constexpr unsigned long long kSteam64Base = 76561197960265728ULL;

// Reads a DWORD registry value from HKCU; returns 0 when missing.
DWORD read_registry_dword(const wchar_t* subKey, const wchar_t* valueName)
{
    DWORD value = 0;
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, subKey, valueName, RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS) {
        return 0;
    }
    return value;
}

// Reads a string registry value from HKCU; returns empty when missing.
std::wstring read_registry_string(const wchar_t* subKey, const wchar_t* valueName)
{
    DWORD size = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, subKey, valueName, RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS || size == 0) {
        return {};
    }
    std::wstring value(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, subKey, valueName, RRF_RT_REG_SZ, nullptr, value.data(), &size) != ERROR_SUCCESS) {
        return {};
    }
    while (!value.empty() && value.back() == L'\0') {
        value.pop_back();
    }
    return value;
}

// One account block parsed from loginusers.vdf.
struct LoginUserEntry {
    unsigned long long steamId64 = 0;
    std::string personaName;
    bool mostRecent = false;
    long long timestamp = 0;
};

// Minimal tokenizer for Valve KeyValues text: emits quoted strings and the
// structural tokens "{" / "}". Comments (//) are skipped.
std::vector<std::string> tokenize_keyvalues(const std::string& text)
{
    std::vector<std::string> tokens;
    std::size_t i = 0;
    while (i < text.size()) {
        const char c = text[i];
        if (c == '"') {
            std::string token;
            ++i;
            while (i < text.size() && text[i] != '"') {
                if (text[i] == '\\' && i + 1 < text.size()) {
                    ++i;
                }
                token.push_back(text[i]);
                ++i;
            }
            ++i;  // closing quote
            tokens.push_back(std::move(token));
            // Mark quoted tokens implicitly by position; structural tokens are
            // single-character strings pushed below, which can never be confused
            // with a quoted empty/brace value in loginusers.vdf in practice.
        } else if (c == '{' || c == '}') {
            tokens.push_back(std::string(1, c));
            ++i;
        } else if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
            while (i < text.size() && text[i] != '\n') {
                ++i;
            }
        } else {
            ++i;
        }
    }
    return tokens;
}

// Parses config/loginusers.vdf into per-account entries.
std::vector<LoginUserEntry> parse_login_users(const std::filesystem::path& vdfPath)
{
    std::vector<LoginUserEntry> entries;

    std::ifstream file(vdfPath, std::ios::binary);
    if (!file) {
        return entries;
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    const std::string text = buffer.str();

    const std::vector<std::string> tokens = tokenize_keyvalues(text);

    int depth = 0;
    LoginUserEntry current;
    bool inAccount = false;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        const std::string& token = tokens[i];
        if (token == "{") {
            ++depth;
            continue;
        }
        if (token == "}") {
            --depth;
            if (depth == 1 && inAccount) {
                if (current.steamId64 != 0) {
                    entries.push_back(current);
                }
                inAccount = false;
            }
            continue;
        }

        // depth 1: account key ("7656119..."), followed by "{"
        if (depth == 1 && i + 1 < tokens.size() && tokens[i + 1] == "{") {
            current = LoginUserEntry{};
            current.steamId64 = std::strtoull(token.c_str(), nullptr, 10);
            inAccount = true;
            continue;
        }

        // depth 2 inside an account: key/value pairs
        if (depth == 2 && inAccount && i + 1 < tokens.size() && tokens[i + 1] != "{" && tokens[i + 1] != "}") {
            const std::string& value = tokens[i + 1];
            if (token == "PersonaName") {
                current.personaName = value;
            } else if (token == "MostRecent" || token == "mostrecent") {
                current.mostRecent = value == "1";
            } else if (token == "Timestamp" || token == "timestamp") {
                current.timestamp = std::strtoll(value.c_str(), nullptr, 10);
            }
            ++i;  // consume value
        }
    }

    return entries;
}

}  // namespace

std::optional<SteamIdentity> detect_steam_identity()
{
    // 1. Live Steam client: ActiveUser holds the 32-bit account id of the
    //    signed-in user (0 when Steam is not running or nobody is logged in).
    const DWORD activeAccountId = read_registry_dword(L"Software\\Valve\\Steam\\ActiveProcess", L"ActiveUser");

    // 2. Steam install path for loginusers.vdf (persona name + offline fallback).
    const std::wstring steamPath = read_registry_string(L"Software\\Valve\\Steam", L"SteamPath");
    std::vector<LoginUserEntry> loginUsers;
    if (!steamPath.empty()) {
        loginUsers = parse_login_users(std::filesystem::path(steamPath) / "config" / "loginusers.vdf");
    }

    // 11 Oct 2026: ActiveUser stays set when Steam is shut down by force, so
    // the launcher said "Steam running: yes" with Steam closed. Steam's
    // process (ActiveProcess\pid) is looked for as well.
    bool steamAlive = false;
    if (activeAccountId != 0) {
        const DWORD steamPid = read_registry_dword(L"Software\\Valve\\Steam\\ActiveProcess", L"pid");
        if (steamPid != 0) {
            const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, steamPid);
            if (process == nullptr) {
                steamAlive = GetLastError() == ERROR_ACCESS_DENIED;
            } else {
                DWORD code = 0;
                steamAlive = GetExitCodeProcess(process, &code) != 0 && code == STILL_ACTIVE;
                CloseHandle(process);
            }
        }
    }

    if (activeAccountId != 0 && steamAlive) {
        SteamIdentity identity;
        identity.steamId64 = kSteam64Base + static_cast<unsigned long long>(activeAccountId);
        identity.steamRunning = true;
        for (const auto& entry : loginUsers) {
            if (entry.steamId64 == identity.steamId64) {
                identity.personaName = entry.personaName;
                break;
            }
        }
        return identity;
    }

    // Steam not running: fall back to the most recently used account.
    const LoginUserEntry* best = nullptr;
    for (const auto& entry : loginUsers) {
        if (entry.mostRecent) {
            best = &entry;
            break;
        }
        if (!best || entry.timestamp > best->timestamp) {
            best = &entry;
        }
    }
    if (best && best->steamId64 != 0) {
        SteamIdentity identity;
        identity.steamId64 = best->steamId64;
        identity.personaName = best->personaName;
        identity.steamRunning = false;
        return identity;
    }

    return std::nullopt;
}

}  // namespace cs
