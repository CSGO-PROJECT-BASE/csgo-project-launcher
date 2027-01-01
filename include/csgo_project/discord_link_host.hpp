#pragma once

// ---------------------------------------------------------------------------
// The community host's side of reading Discord links (11 Nov 2026).
//
// See discord_link_rules.hpp for why. In short: the Discord bot only tells
// the host (which holds its password) who a player's Discord account is, and
// the host only tells a launcher about its own player, or about anybody when
// the launcher is signed in as an admin.
//
// THE SETTINGS live in csgo_project_discord_status.cfg beside the host
// exe, made empty on the first start:
//
//   bot_url=https://discord.example.com
//   token=<the same password as DISCORD_STATUS_TOKEN in the bot's .env>
//
// Read again at most once a minute, so a change needs no restart. Until both
// are filled in, every look-up answers "not set up yet" and the launcher
// shows "Could not check right now".
// ---------------------------------------------------------------------------

#include "csgo_project/discord_link_rules.hpp"

#include <string>

namespace cs {

class AppHost;

namespace discord_link_host {

/**
 * The "discord_status" service action, answered OUTSIDE the host lock because
 * it waits for the bot. Body: the launcher's usual request header, plus an
 * optional "target=<steam id>" for an admin look-up. Answers service lines
 * (discord_link::service_answer_lines).
 */
std::string handle_service_request(AppHost& host, const std::string& body);

/**
 * Asks the bot about one player, saves what it said in player_discord, and
 * returns it. With `storedFallback` (admin look-ups only) a bot that cannot
 * be asked is answered from the saved row instead, marked fromStore with the
 * date it was last confirmed.
 */
discord_link::LinkAnswer lookup(AppHost& host, unsigned long long subject, bool storedFallback);
/**
 * 27 Dec 2026: the Discord bot's address and the host's password header, from
 * csgo_project_discord_status.cfg, for join in the launcher. False when
 * it is not set up. The header is never logged.
 */
bool bot_address(std::string& urlOut, std::string& headerOut);

/**
 * The daily copy: every proven link the bot holds (GET /v1/discord/links) is
 * saved in player_discord, and saved links the bot no longer has are marked
 * unlinked. First run a few minutes after start, then once a day. Both are
 * safe to call twice.
 */
void start_daily_copy(AppHost& host);
void stop_daily_copy();

}  // namespace discord_link_host
}  // namespace cs
