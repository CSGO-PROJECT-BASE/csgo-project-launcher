#pragma once

// ---------------------------------------------------------------------------
// The admin every database has (22 Dec 2026).
//
// PUT YOUR OWN SteamID64 HERE, in place of 76561190000000001 (which is nobody),
// and in sql/csgo_project_schema.sql too.
//
// Only the main owner's account, at every start when it is missing: on a brand
// new database it is the only one, and on any other he can never lock himself
// out by editing the list. It never changes a row that is there, his own
// included.
//
// Being on the list is not being signed in: an admin's account can only be
// claimed with a Steam sign-in (account_claim_rules.hpp), and has no admin
// rights without one (admin_proof.hpp).
//
// It does not name can_credit_wallet, which very old databases do not have yet;
// see the note where this is run. tools/admin_seed_tests.cpp checks it.
// ---------------------------------------------------------------------------

namespace cs {
namespace admin_seed {

inline constexpr const char* kMainOwner =
    "INSERT IGNORE INTO admin_whitelist"
    " (steam_id, can_spawn_items, can_ban_players, can_manage_invites, can_moderate_reports,"
    "  added_by, added_at, note)"
    " VALUES (76561190000000001,1,1,1,1,0,UNIX_TIMESTAMP(),'main owner')";

}  // namespace admin_seed
}  // namespace cs
