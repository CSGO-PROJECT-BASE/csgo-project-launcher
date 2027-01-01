// The classifier decides whether the backend said "no" or merely "not now".
// Getting that wrong in the permissive direction means a banned or uninvited
// account stays signed in; in the strict direction, a network blip signs a
// legitimate player out. Both matter, so both are asserted.
#include "csgo_project/backend_rejection.hpp"

#include <iostream>
#include <string>

static int failures = 0, checks = 0;
static void expect(const std::string& error, cs::BackendRejection want, const char* label)
{
    ++checks;
    if (cs::classify_backend_load_error(error) != want) {
        std::cout << "FAIL: " << label << "  (input: \"" << error << "\")\n";
        ++failures;
    }
}
static void expect_detail(const std::string& error, const std::string& want, const char* label)
{
    ++checks;
    if (cs::rejected_invite_detail(error) != want) {
        std::cout << "FAIL: " << label << "\n";
        ++failures;
    }
}

int main()
{
    using R = cs::BackendRejection;

    // Refusals -- these MUST sign the player out.
    expect("invite_required", R::InviteRequired, "invite_required");
    expect("invite_invalid|ABC123", R::InviteInvalid, "invite_invalid with code");
    expect("invite_invalid|", R::InviteInvalid, "invite_invalid with empty code");
    expect("You are banned from this community.", R::Banned, "banned");
    expect("You are banned", R::Banned, "banned, bare prefix");
    // 14 Nov 2026: the identity token belongs to another launcher. Locks the
    // account (lock screen with a ticket button) instead of carrying on.
    expect("identity_mismatch|This Steam account is linked to a different launcher.", R::IdentityMismatch,
           "identity mismatch, new host wording");
    expect("This Steam account is already registered from another launcher. Contact an admin to reset it.",
           R::IdentityMismatch, "identity mismatch, old host wording");

    // Not refusals -- these must NOT sign anyone out.
    expect("", R::None, "empty means unreachable");
    expect("Connection timed out", R::None, "timeout");
    expect("HTTP 500", R::None, "server error");
    expect("Failed to connect to coordinator.", R::None, "connect failure");

    // Near misses that must not be mistaken for refusals.
    expect("invite_requiredx", R::None, "invite_required must match exactly");
    expect("xinvite_required", R::None, "no substring match");
    expect("please invite_required", R::None, "not a suffix match");
    expect("invite_invalid", R::None, "invite_invalid needs the pipe");
    expect("xinvite_invalid|A", R::None, "invite_invalid must be a prefix");
    expect("you are banned", R::None, "ban check is case-sensitive, as it always was");
    expect("Reason: You are banned", R::None, "ban must be a prefix, not anywhere");
    expect("Identity token mismatch — load the inventory first to register this launcher.", R::None,
           "a save's token refusal is not a sign-in refusal");
    expect("xidentity_mismatch|", R::None, "identity mismatch must be a prefix");

    expect_detail("invite_invalid|ABC123", "ABC123", "detail extracted");
    expect_detail("invite_invalid|", "", "empty detail");
    expect_detail("invite_required", "", "no detail for other rejections");
    expect_detail("", "", "no detail for empty");

    std::cout << (failures == 0 ? "ALL CLASSIFIER TESTS PASSED" : "CLASSIFIER TESTS FAILED")
              << " (" << (checks - failures) << "/" << checks << ")\n";
    return failures == 0 ? 0 : 1;
}
