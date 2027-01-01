#pragma once

// ---------------------------------------------------------------------------
// ADMIN RIGHTS ONLY WORK FOR A SIGN-IN PROVED THROUGH STEAM (the owner, 22 Dec
// 2026). Being on admin_whitelist says who MAY be an admin. This says whether
// the launcher that is asking showed that it is them.
//
// The host writes down how each sign-in it gave out was proved, with a hash of
// that sign-in, so a reset or a new sign-in ends the proof by itself. An admin
// from before this has none until they press Sign in through Steam once.
//
// WHERE IT IS ASKED. InventoryRepository::get_admin_permissions and
// TeamRepository::get_admin_flags, which are what every door on the host asks,
// so a new door has it without anybody remembering. Without a proof they answer
// "not an admin".
//
// WHO IS NOT ASKED (get_listed_admin_permissions, the bare list):
//   - whether an account needs Steam before it is given out, and marking a
//     reset as an admin's: those have to hold for everybody on the list.
//   - a signup: an admin's account has only just been proved there.
//   - the Discord bot's actions. It has its own key, and says who pressed.
//   - the host's own window, which is on the VPS with the database beside it.
//
// ---------------------------------------------------------------------------

#include <ctime>
#include <string>

namespace cs {

class DatabaseManager;

namespace admin_proof {

inline constexpr const char* kTable =
    "CREATE TABLE IF NOT EXISTS sign_in_proofs ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " token_hash CHAR(64) NOT NULL DEFAULT '' COMMENT 'of the sign-in this proof is about',"
    " proof VARCHAR(8) NOT NULL DEFAULT '' COMMENT 'steam | vps',"
    " proved_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci";

// admin_rights_need_steam in csgo_project_account_claim.cfg. On until the
// host has read otherwise.
void set_required(bool required);
bool required();

// Whether this account's sign-in of this moment gives admin rights. False when
// the database could not answer, and then provedOut is false too.
bool proved(DatabaseManager& database, unsigned long long steamId, bool& provedOut);

// The account's sign-in, just saved, was proved this way.
bool remember(DatabaseManager& database, unsigned long long steamId, const std::string& proof, std::time_t now);

}  // namespace admin_proof
}  // namespace cs
