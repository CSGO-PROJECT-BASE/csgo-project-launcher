// Why the host refused a sign-in, and whether that signs the player out. What
// other files may use from here is listed in backend_rejection.hpp.

#include "csgo_project/backend_rejection.hpp"

namespace cs {

// Classifies InventoryManager::last_load_error().
BackendRejection classify_backend_load_error(const std::string& error)
{
    if (error.empty()) {
        return BackendRejection::None;
    }
    if (error == "invite_required") {
        return BackendRejection::InviteRequired;
    }
    if (error.rfind("invite_invalid|", 0) == 0) {
        return BackendRejection::InviteInvalid;
    }
    if (error.rfind("You are banned", 0) == 0) {
        return BackendRejection::Banned;
    }
    // 14 Nov 2026: the identity token belongs to another launcher. The host
    // marks it "identity_mismatch|"; the old wording is matched too, so this
    // launcher locks the account against a host that has not been updated.
    // 22 Dec 2026: "steam_proof_needed|" and "steam_proof_bad|" lead to the same
    // screen, which has the Sign in through Steam button.
    if (error.rfind("identity_mismatch|", 0) == 0 || error.rfind("steam_proof_", 0) == 0 ||
        error.rfind("This Steam account is already registered from another launcher", 0) == 0) {
        return BackendRejection::IdentityMismatch;
    }
    // Anything else -- a timeout, a socket error, a 500 -- means the backend
    // could not answer, not that it said no. The player stays signed in on the
    // local inventory, which is the long-standing offline fallback.
    return BackendRejection::None;
}

std::string rejected_invite_detail(const std::string& error)
{
    static const std::string prefix = "invite_invalid|";
    if (error.rfind(prefix, 0) != 0) {
        return std::string();
    }
    return error.substr(prefix.size());
}

}  // namespace cs
