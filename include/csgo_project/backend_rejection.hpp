#pragma once

// ---------------------------------------------------------------------------
// Why the backend refused a sign-in.
//
// Its own translation unit, with nothing but <string> behind it, for one
// reason: this is a security rule -- it decides whether a banned or uninvited
// account gets signed out -- and a rule that cannot be unit-tested on its own
// is a rule nobody checks. Both front ends call these, so an invite gate
// enforced by one and not the other is impossible by construction.
//
// See tools/client_session_tests.cpp.
// ---------------------------------------------------------------------------

#include <string>

namespace cs {

enum class BackendRejection {
    // Empty, or an error that means "could not answer" rather than "no".
    // The player stays signed in on the local inventory, which is the
    // long-standing offline fallback.
    None,
    InviteRequired,
    InviteInvalid,
    Banned,
    // A new account tried to sign up on a PC where another CS:GO Project
    // account has already been used. The signup is refused and an admin is
    // asked to look at it (nobody is banned automatically). The new account
    // must be signed back out, not left on the local inventory.
    // 14 Nov 2026: the account's identity token belongs to another launcher
    // (a new PC, a fresh Windows, a reinstall). The account is locked: the
    // player is signed back out and shown the lock screen, which can open a
    // ticket for a moderator to reset the token. It used to fall through as
    // "could not answer" and carry on with the local inventory.
    IdentityMismatch,
};

// Classifies InventoryManager::last_load_error().
BackendRejection classify_backend_load_error(const std::string& error);

// The invite code the server rejected, from an "invite_invalid|<code>" error.
// Empty for every other rejection.
std::string rejected_invite_detail(const std::string& error);

}  // namespace cs
