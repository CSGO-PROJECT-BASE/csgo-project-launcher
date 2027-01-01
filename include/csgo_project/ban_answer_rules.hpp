#pragma once

// ---------------------------------------------------------------------------
// Who the host tells about a ban (30 Dec 2026). Pure rules and words, no
// database: tools/ban_proof_tests.cpp asks the real host.
//
// A ban, its reason and its end are told only to somebody who has shown that
// the account is theirs: the sign-in this launcher holds for it, a good Steam
// sign-in, or the key of a request staff said yes to. Everybody else gets the
// answer any account gets without proof. A banned account is refused either way.
// ---------------------------------------------------------------------------

#include <string>

namespace cs {
namespace ban_answer {

// "load", the same words as account_claim's own (inventory_manager_account_claim.cpp).
inline constexpr const char* kShowSteam =
    "steam_proof_needed|Show that this Steam account is yours. Press Sign in through Steam.";
// The same for a launcher from before the Steam sign-in, which knows only the lock screen.
inline constexpr const char* kUpdateFirst =
    "identity_mismatch|Update the launcher to sign in to this account. Close it from the tray, open it again and let "
    "it update.";
inline constexpr const char* kSearchNotSignedIn =
    "Your sign-in could not be confirmed. Restart the launcher and try again.";

// The live message line goes to everybody who listens. A ban goes out as "your
// inventory changed", which it sends all day: that player's launcher asks the
// host at once with its own sign-in, and is told of the ban there. Launchers of
// Older ones do the same.
inline std::string event_for_everybody(const std::string& name)
{
    return name == "player.banned" ? "inv.update" : name;
}

}  // namespace ban_answer
}  // namespace cs
