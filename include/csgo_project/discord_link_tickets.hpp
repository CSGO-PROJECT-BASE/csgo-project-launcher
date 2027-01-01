#pragma once

// ---------------------------------------------------------------------------
// Discord link tickets (7 Oct 2026).
//
// WHY. The Discord bot's "connect" and "disconnect" addresses took a Steam id
// and nothing else. Anyone who knew a player's Steam id could link that
// player's account to their OWN Discord (and collect that player's Supporter
// role and name), or disconnect somebody else's Discord.
//
// HOW IT WORKS NOW.
//   1. The launcher asks the host for a ticket (the "discord_ticket" action).
//      The host only answers a launcher that has proved who it is with its
//      identity token, the same check that guards missions and commends.
//   2. The launcher passes the ticket to the bot with the Steam id.
//   3. The bot asks the host "whose ticket is this?"
//      (GET /v1/discord/ticket-check?ticket=...) and only carries on when the
//      host names the same Steam id.
//
// A ticket is 32 random characters, works once, and runs out after five
// minutes. Tickets are kept in memory only: a host restart just means the
// player presses Connect again.
// ---------------------------------------------------------------------------

#include <string>

namespace cs::discord_link {

// A new ticket for this player. Empty when steamId is 0.
std::string issue_ticket(unsigned long long steamId);

// The Steam id the ticket was made for, or 0 when it is unknown, used already
// or run out. A ticket can only be redeemed once.
unsigned long long redeem_ticket(const std::string& ticket);

}  // namespace cs::discord_link
