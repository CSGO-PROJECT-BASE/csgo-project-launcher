// Reads which Steam account is signed in on this PC.

#pragma once

#include <optional>
#include <string>

namespace cs {

// Identity of the Steam user currently signed in on this machine.
//
// Detection is SDK-free: the launcher reads the account id that the running
// Steam client publishes in the registry (HKCU\Software\Valve\Steam\
// ActiveProcess\ActiveUser) and resolves the persona name from Steam's
// config/loginusers.vdf. If Steam is not running, the most recently used
// account from loginusers.vdf is used instead so the launcher still knows who
// the machine's player is.
struct SteamIdentity {
    unsigned long long steamId64 = 0;  // Steam64 ID (76561197960265728 + account id)
    std::string personaName;           // Current persona name from loginusers.vdf
    bool steamRunning = false;         // true when taken from the live Steam client
};

// Returns the detected Steam identity, or std::nullopt when no Steam
// installation / logged-in account could be found.
std::optional<SteamIdentity> detect_steam_identity();

}  // namespace cs
