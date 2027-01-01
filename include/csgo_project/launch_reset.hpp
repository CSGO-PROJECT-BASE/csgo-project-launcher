#pragma once

// ---------------------------------------------------------------------------
// The launch wipe: --launch-reset
//
// One command, run ONCE, on the machine that holds csgo_project_db.cfg,
// the day the community leaves beta. It clears everything players
// accumulated during the beta -- items, wallets, ratings, match history, the
// season-reward and mission ledgers, trades, and the admin mint / integrity
// feeds -- and leaves everything that is an ACCOUNT or a CONFIGURATION exactly
// as it is: the players table (minus the money), friends, bios, bans, invite
// codes, reports, the audit log, the seasons, the shop, the reward table and
// the mission rewards.
//
//     CsgoProjectAdminLauncher.exe --launch-reset
//         connects, counts what would go, prints it, changes NOTHING
//     CsgoProjectAdminLauncher.exe --launch-reset --confirm=WIPE-THE-BETA
//         the same, then does it, in one transaction, and writes an
//         admin_audit_log row saying it did
//
// A FLAG ON THE HOST BINARY AND NOT A BUTTON, deliberately. Every other admin
// power on this project is a service action a remote launcher can reach; this
// one is the one that must not be, because there is no permission flag that
// should mean "may erase the community", and a button is a thing that gets
// pressed. Needing a shell on the database host, with the config beside the
// exe, plus a token typed in full, is the right amount of friction.
//
// The host must be STOPPED while this runs: a live host holds inventories in
// memory and would write them back. The command refuses if it cannot take the
// host's single-instance mutex.
// ---------------------------------------------------------------------------

#include <string>
#include <vector>

namespace cs {

/** True when `arguments` asks for the launch reset (`--launch-reset`). */
bool wants_launch_reset(const std::vector<std::string>& arguments);

/**
 * Runs it. Returns the process exit code: 0 for a completed wipe or a clean
 * dry run, non-zero for a refusal or a failure. Everything it has to say goes
 * to the console (attached or created) and the launcher log.
 */
int run_launch_reset(const std::vector<std::string>& arguments);

}  // namespace cs
