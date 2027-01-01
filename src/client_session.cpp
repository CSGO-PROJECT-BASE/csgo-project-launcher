// Signing in by itself with the 7 day "keep me signed in", without a screen.
// What other files may use from here is listed in client_session.hpp.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "csgo_project/client_session.hpp"

#include "csgo_project/app_host.hpp"
#include "csgo_project/coordinator_api_client.hpp"
#include "csgo_project/models.hpp"
#include "csgo_project/inventory_manager.hpp"

#include <windows.h>

#include <fstream>
#include <vector>
#include <optional>
#include <sstream>
#include <system_error>

namespace cs {

std::string steam_identity_for_player(const PlayerProfile& player)
{
    return "offline-" + std::to_string(player.playerId);
}

// kRememberMeDurationSeconds is defined in the header.

std::filesystem::path remember_me_path()
{
    return module_directory() / "csgo_project_remember.cfg";
}

void save_remember_me_token(unsigned long long steamId64)
{
    std::ofstream out(remember_me_path(), std::ios::trunc);
    if (out) {
        out << steamId64 << "\t" << static_cast<long long>(now_epoch() + kRememberMeDurationSeconds) << "\n";
    }
}

void clear_remember_me_token()
{
    std::error_code ec;
    std::filesystem::remove(remember_me_path(), ec);
}

// True when a stored token matches this Steam id and has not expired.
// Expired or mismatched tokens are discarded so the user must re-auth.
// So is one that says it lasts longer than 7 days from now, which this
// launcher never writes (20 Dec 2026): the file can be edited by hand.
bool remember_me_token_valid(unsigned long long steamId64)
{
    std::ifstream in(remember_me_path());
    if (!in) {
        return false;
    }
    unsigned long long storedId = 0;
    long long expiresAt = 0;
    in >> storedId >> expiresAt;
    // Closed first: Windows does not delete a file that is still open, so a
    // note that had run out or was for another account used to stay behind.
    in.close();
    const std::time_t now = now_epoch();
    if (storedId == 0 || storedId != steamId64 || now >= static_cast<std::time_t>(expiresAt) ||
        static_cast<std::time_t>(expiresAt) > now + kRememberMeDurationSeconds) {
        clear_remember_me_token();
        return false;
    }
    return true;
}
// Takes over what the host said about the inventory in one go.
AdoptionResult adopt_backend_inventory(
    AppHost& host,
    const std::function<void(const std::string& line)>& log,
    const StateThreadRunner& onStateThread)
{
    AdoptionResult result;

    // Every ClientState write in this function goes through here (4.1).
    const auto on_state_thread = [&onStateThread](const std::function<void()>& work) {
        if (onStateThread) {
            onStateThread(work);
        } else {
            work();
        }
    };

    std::vector<InventoryItem> items;
    std::vector<DefaultEquip> equips;
    long long balanceCents = -1;
    if (host.inventory().load_player_inventory(items, equips, balanceCents)) {
        on_state_thread([&] {
            host.state().adopt_wallet_balance(balanceCents);
            // The database is the source of truth -- INCLUDING when it says
            // nothing.
            //
            // This used to skip an empty result, on the reasoning that an
            // empty inventory is more likely a failed read than a real answer.
            // The economy epoch makes that false: right after the cutover
            // every player's authoritative inventory IS empty, and skipping
            // the adopt left the pre-mint items sitting in local state --
            // visible, unusable, and refused by every mint request. The load
            // returning true is the proof that the answer is real; it is the
            // same proof the version poll's adopt path has always relied on
            // (web_view_host: a failed load returns before adopting, a
            // successful empty one does not).
            host.state().adopt_db_inventory(std::move(items), std::move(equips));
            // The name the host shows this player as -- their chosen display
            // name, or the Steam persona -- becomes the local profile's
            // username, which is what the header, the matchmaking host and
            // the presence line read. Registered once at first sign-in and
            // never refreshed before this, so a renamed Steam account kept
            // its first-ever name here.
            host.state().set_current_username(host.inventory().status().personaName);
        });
        result.adopted = true;
        return result;
    }

    result.error = host.inventory().last_load_error();
    result.rejection = classify_backend_load_error(result.error);
    if (result.rejection == BackendRejection::None) {
        if (log) {
            log("Backend inventory unavailable; continuing on the local inventory. " + result.error);
        }
        return result;
    }

    // Refused, not unreachable. Sign out and drop the auto-login token so the
    // next launch cannot walk straight back in.
    on_state_thread([&host] { host.state().logout(); });
    clear_remember_me_token();
    host.clear_coordinator_session_id();
    if (log) {
        log("Backend refused this account at sign-in: " + result.error);
    }
    return result;
}

// Creates a coordinator session for a signed-in player and stores the id on the
// host. Retries twice with backoff, as it always has.
SessionResult create_coordinator_session(
    AppHost& host,
    const PlayerProfile& player,
    const std::function<void(const std::string& line)>& log)
{
    static constexpr int backoffMilliseconds[] = {250, 750};
    std::optional<std::string> sessionId;
    std::string lastError;

    for (int attempt = 0; attempt < 3; ++attempt) {
        const CoordinatorApiResult<std::string> response =
            host.coordinator_api().createSession(player.username, steam_identity_for_player(player));
        if (response.ok) {
            sessionId = response.data;
            break;
        } else {
            lastError = response.errorMessage.empty() ? "Coordinator session request failed." : response.errorMessage;
        }

        if (attempt < 2) {
            Sleep(backoffMilliseconds[attempt]);
        }
    }

    SessionResult result;
    if (!sessionId.has_value() || sessionId->empty()) {
        host.clear_coordinator_session_id();
        std::ostringstream builder;
        builder << "Unable to create coordinator session after retries; continuing offline. " << lastError;
        result.message = builder.str();
        if (log) {
            log(result.message);
        }
        return result;
    }

    host.set_coordinator_session_id(*sessionId);
    if (log) {
        log("Coordinator session established: " + *sessionId);
    }
    result.ok = true;
    return result;
}

}  // namespace cs
