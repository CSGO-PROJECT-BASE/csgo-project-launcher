#pragma once

// ---------------------------------------------------------------------------
// Signing in, minus the screen.
//
// The auto-login half of sign-in has no UI at all. When a valid 7-day
// remember-me token is on disk for the detected Steam user, the launcher signs
// in without asking anything: check the token, log the player in on
// ClientState, create a coordinator session. GraphicalClient has always done
// exactly that at startup -- the auth screen only appears when there is no
// token.
//
// That non-interactive path is what lives here, so the WebView2 host can take
// it too. The interactive screen (invite codes, the register flow, the remember
// -me checkbox) stays with the front end that draws it.
// ---------------------------------------------------------------------------

#include "csgo_project/backend_rejection.hpp"

#include <ctime>
#include <filesystem>
#include <functional>
#include <string>

namespace cs {

class AppHost;
struct PlayerProfile;

// The auto-login token lasts a week from the sign in the player pressed. The
// launcher signing in by itself at a start neither shortens nor extends it.
constexpr std::time_t kRememberMeDurationSeconds = 7 * 24 * 60 * 60;

std::filesystem::path remember_me_path();
void save_remember_me_token(unsigned long long steamId64);
void clear_remember_me_token();

// True when a stored token matches this Steam id and has not expired. Expired
// or mismatched tokens, and any claiming more than a week, are discarded, so the
// user must re-authenticate.
bool remember_me_token_valid(unsigned long long steamId64);

// The identity string the coordinator is given for a player.
std::string steam_identity_for_player(const PlayerProfile& player);

// The rejection rules live in their own header so they can be unit-tested
// without dragging in Windows, the database, or ClientState.

struct AdoptionResult {
    // The authoritative inventory is now in ClientState.
    bool adopted = false;
    // The server refused this account. The caller has already been signed out
    // and the remember-me token cleared.
    BackendRejection rejection = BackendRejection::None;
    // The raw error, for the caller to present however it presents things.
    std::string error;
};

// Pulls the authoritative inventory for the signed-in player and adopts it into
// ClientState. On an invite/ban rejection it signs out and clears the token,
// because that enforcement must not depend on which front end is running.
//
// Deliberately does NOT migrate a local inventory up when the backend is empty.
// GraphicalClient does that (push_inventory_to_database), and it writes the
// local inventory to the server -- not something to trigger from a front end
// that cannot yet show the result.
// `onStateThread`, when set, is how the ClientState writes below reach the
// thread that owns ClientState: this function is called from a bridge worker
// during auth/sign-in, and the load in the middle of it blocks on MariaDB or
// HTTP, so the whole call cannot simply be marshalled. Only the writes are.
// Unset (the default) runs them inline, which is right for a caller already on
// that thread.
using StateThreadRunner = std::function<void(const std::function<void()>&)>;

AdoptionResult adopt_backend_inventory(
    AppHost& host,
    const std::function<void(const std::string& line)>& log,
    const StateThreadRunner& onStateThread = StateThreadRunner{});

struct SessionResult {
    bool ok = false;
    // Set on failure, and phrased for the player rather than the log.
    std::string message;
};

// Creates a coordinator session for a signed-in player and stores the id on
// the host. Retries twice with backoff, as it always has.
//
// Does NOT start the event listener: that is the caller's, because each front
// end delivers events its own way.
SessionResult create_coordinator_session(
    AppHost& host,
    const PlayerProfile& player,
    const std::function<void(const std::string& line)>& log);

}  // namespace cs
