#pragma once

// ---------------------------------------------------------------------------
// Asking about, and telling, the Discord bot. Shared by the Discord, profile, shop and admin commands.
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

namespace cs {
namespace bridge {

/**
 * The Steam <-> Discord link.
 *
 * WHAT THE LAUNCHER DOES AND DOES NOT DO. It never sees the Discord client
 * secret, an authorisation code, or an access token, and it must not: it is
 * software that runs on a player's machine and can be read. The OAuth
 * exchange happens on the backend. The launcher's entire involvement is
 *
 *   1. ask the backend whether this Steam account is linked,
 *   2. ask it for an authorise URL and open that in the player's browser,
 *   3. ask again afterwards whether a row appeared.
 *
 * That is why connect returns a URL rather than a token, and why there is
 * no callback listener in this process.
 *
 * WHY THE LINK EXISTS. Rich presence needs to know which Discord account
 * to publish the activity on, and the community bot needs a Discord user id
 * to set a server nickname from the player's in-game persona. See the
 * player_discord table in sql/.
 */
inline auto make_discord_base(AppHost& host)
{
    const auto discord_base = [&host]() -> std::string {
        // discord_url FIRST, because the Discord endpoints are not on the
        // inventory service and never were. They need an OAuth client secret
        // and the ability to rename members in the Discord server, and only
        // the community bot has either -- so the bot answers them, from
        // wherever it happens to be hosted. See csgo_project_service.cfg.
        //
        // The old order is kept underneath it, so a launcher whose config has
        // no discord_url behaves exactly as it used to.
        const std::string& discordUrl = host.inventory().configured_discord_url();
        if (!discordUrl.empty()) {
            return discordUrl;
        }
        const std::string& serviceUrl = host.inventory().configured_service_url();
        return serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
    };
    return discord_base;
}

/**
 * 11 Nov 2026: a Discord link, asked of the community HOST, never of the
 * bot directly (discord_link_rules.hpp). The bot only answers the host,
 * which holds its password; the host only tells this launcher about its
 * own player, or about anybody when this account is an admin. `target` 0
 * is our own account.
 *
 * On a launcher that IS the database host there is no host to ask, so
 * it asks the bot itself through the same code the host uses (the
 * password is then in csgo_project_discord_status.cfg beside it).
 */
inline auto make_ask_discord_link(AppHost& host)
{
    const auto ask_discord_link = [&host](unsigned long long target) -> discord_link::LinkAnswer {
        std::vector<std::string> lines;
        std::string error;
        switch (host.inventory().discord_link_status(target, lines, error)) {
        case 1:
            return discord_link::parse_service_lines(lines);
        case 0: {
            discord_link::LinkAnswer failed;
            failed.error = error;
            return failed;
        }
        default:
            break;
        }
        const unsigned long long self = host.inventory().status().steamId64;
        if (host.inventory().status().backendMode == InventoryManager::BackendMode::HostDatabase && self != 0) {
            const unsigned long long subject = target == 0 ? self : target;
            if (subject != self && !host.inventory().is_staff(self)) {
                discord_link::LinkAnswer refused;
                refused.error = "Only admins can see another player's Discord account.";
                return refused;
            }
            return discord_link_host::lookup(host, subject, subject != self);
        }
        discord_link::LinkAnswer offline;
        offline.error = "This launcher is not connected to a community.";
        return offline;
    };
    return ask_discord_link;
}

/**
 * Tells the community Discord bot that this player's name just changed,
 * so their server nickname follows it (27 Sep 2026).
 *
 * ONLY THE STEAM ID IS SENT, never the name. The bot reads the name from
 * the host's own profile route and applies that, so nobody can use this
 * poke to put an arbitrary nickname on somebody else -- the worst a forged
 * poke can do is make the bot re-apply the right name.
 *
 * Fire and forget, off this thread: a slow or missing bot must never hold
 * up a rename. A poke that is lost is caught by the bot's own periodic
 * name sync.
 */
inline auto make_notify_discord_name(AppHost& host)
{
    const auto discord_base = make_discord_base(host);
    const auto notify_discord_name = [discord_base](unsigned long long steamId) {
        if (steamId == 0) {
            return;
        }
        const std::string base = discord_base();
        if (base.empty()) {
            return;
        }
        std::thread([base, steamId]() {
            // A detached thread that throws is std::terminate: the launcher
            // would close over a Discord nickname (sweep, 27 Sep 2026).
            try {
                http_post_url(base + "/v1/discord/name-sync",
                              "{\"steamId\":\"" + std::to_string(steamId) + "\"}", 5000);
            } catch (...) {
            }
        }).detach();
    };
    return notify_discord_name;
}

}  // namespace bridge
}  // namespace cs
