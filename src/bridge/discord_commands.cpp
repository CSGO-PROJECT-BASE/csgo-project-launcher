// ---------------------------------------------------------------------------
// Linking a Discord account: "discord/...".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

#include "csgo_project/discord_skip_rules.hpp"

#include <ctime>
#include "discord_link_calls.hpp"

namespace cs {
namespace bridge {

// Registers every command the pages can call about the Discord link.
void register_discord_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    WindowOps& window = context.window;
    const auto discord_base = make_discord_base(host);
    const auto ask_discord_link = make_ask_discord_link(host);

    // -- discord --------------------------------------------------------------

    /**
     * Whether this account is linked, and to whom.
     *
     * `linked: false` is a normal answer, not an error -- it is the state the
     * forced-link interstitial exists for. The command fails only when the
     * backend could not be asked at all, which the page shows as "we could not
     * check" rather than as "you are not linked": defaulting an unknown link
     * state to unlinked would force a linked player back through the flow every
     * time the backend hiccuped.
     */
    dispatcher.register_command("discord/status", Thread::Background,
        [&host, ask_discord_link](const json::Value&, Responder responder) {
            const unsigned long long steamId = host.inventory().status().steamId64;
            json::Value result = json::Value::object();
            if (steamId == 0) {
                result.set("known", false);
                result.set("linked", false);
                result.set("discordUserId", std::string());
                result.set("discordUsername", std::string());
                result.set("reason", "No Steam account is signed in.");
                responder.ok(std::move(result));
                return;
            }

            // 22 Oct 2026: a LINKED answer is kept for ten minutes, and handed
            // back when the Discord service does not answer. Linking is a
            // one-way street in practice, the page asks for this four times as
            // it starts, and the service has spells of answering 502 after
            // three seconds -- 39 of 57 calls in the 21-22 Oct logs, each one
            // holding a worker thread for the full three seconds. An unlinked
            // answer is never kept: the connect flow polls for the change.
            static std::mutex linkedMutex;
            static unsigned long long linkedFor = 0;
            static json::Value linkedAnswer;
            static std::chrono::steady_clock::time_point linkedAt;
            {
                std::lock_guard<std::mutex> lock(linkedMutex);
                if (linkedFor == steamId && std::chrono::steady_clock::now() - linkedAt < std::chrono::minutes(10)) {
                    responder.ok(linkedAnswer);
                    return;
                }
            }
            const auto serve_last_linked = [&]() -> bool {
                std::lock_guard<std::mutex> lock(linkedMutex);
                if (linkedFor != steamId) {
                    return false;
                }
                responder.ok(linkedAnswer);
                return true;
            };

            // 11 Nov 2026: asked of the community host, which asks the bot
            // with its password (ask_discord_link above). The answer the page
            // gets has exactly the shape it always had.
            const discord_link::LinkAnswer answer = ask_discord_link(0);
            if (!answer.answered) {
                if (serve_last_linked()) {
                    return;
                }
                if (answer.error == "This launcher is not connected to a community.") {
                    result.set("known", false);
                    result.set("linked", false);
                    result.set("discordUserId", std::string());
                    result.set("discordUsername", std::string());
                    result.set("reason", answer.error);
                    responder.ok(std::move(result));
                    return;
                }
                log_warn("discord", "Discord link check failed: " + answer.error);
                responder.fail("Could not check your Discord link. Try again shortly.");
                return;
            }

            result.set("known", true);
            result.set("linked", answer.linked);
            // 22 Dec 2026: an account verified on our website instead of
            // Discord (blocked in Russia) may skip the link step. The host
            // decides, by how they verified (invite_state, discordoptional).
            //
            // Review round 2: a yes is kept for this account for the rest of
            // the run and not asked again, so a host that is slow, says "asked
            // too often" or cannot be reached never puts a website player
            // behind the Discord screen with no way past.
            // Review round 3 (23 Dec 2026): the rules are in
            // discord_skip_rules.hpp. Only a clear yes opens "Later"; a clear
            // no stays for the run; a failed ask changes nothing and the host
            // is asked at most once a minute, however often Connect is pressed.
            static std::mutex optionalMutex;
            static discord_skip::Memory optionalMemory;
            bool optional = false;
            bool optionalPending = false;
            if (!answer.linked) {
                const long long now = static_cast<long long>(std::time(nullptr));
                bool ask = false;
                {
                    std::lock_guard<std::mutex> lock(optionalMutex);
                    discord_skip::for_account(optionalMemory, steamId);
                    ask = discord_skip::should_ask(optionalMemory, now);
                    if (ask) {
                        optionalMemory.askedAt = now;  // one ask at a time
                    }
                }
                if (ask) {
                    std::string state;
                    long long retryAt = 0;
                    std::string webUrl;
                    std::string error;
                    bool hostYes = false;
                    const bool answered = host.inventory().invite_state(state, retryAt, webUrl, error, &hostYes);
                    // An older host that does not know the question, or this
                    // PC being the host, is a clear no.
                    const bool clearNo = !answered && (error.find("Unknown action") != std::string::npos ||
                                                       error.find("This launcher is the host") != std::string::npos);
                    const discord_skip::Outcome outcome = answered ? (hostYes ? discord_skip::Outcome::Yes
                                                                              : discord_skip::Outcome::No)
                                                          : clearNo ? discord_skip::Outcome::No
                                                                    : discord_skip::Outcome::Failed;
                    std::lock_guard<std::mutex> lock(optionalMutex);
                    discord_skip::for_account(optionalMemory, steamId);
                    discord_skip::note(optionalMemory, outcome, now);
                }
                std::lock_guard<std::mutex> lock(optionalMutex);
                optional = discord_skip::may_skip(optionalMemory);
                optionalPending = discord_skip::pending(optionalMemory);
            }
            result.set("optional", optional);
            result.set("optionalPending", optionalPending);
            // A snowflake is a 64-bit integer and is NOT safe as a JS number.
            // It crosses as text, the same rule every Steam id here follows.
            result.set("discordUserId", answer.discordUserId);
            result.set("discordUsername", answer.discordUsername);
            result.set("reason", std::string());
            {
                std::lock_guard<std::mutex> lock(linkedMutex);
                if (answer.linked) {
                    linkedFor = steamId;
                    linkedAnswer = result;
                    linkedAt = std::chrono::steady_clock::now();
                } else if (linkedFor == steamId) {
                    linkedFor = 0;  // unlinked since: forget the old answer
                }
            }
            responder.ok(std::move(result));
        });

    /**
     * Starts the connect flow.
     *
     * Asks the backend for an authorise URL -- which carries a one-time state
     * value the backend minted and will check on the callback, so the launcher
     * cannot forge one -- and opens it in the player's own browser.
     *
     * NOT in this WebView. An OAuth consent screen inside a chromeless window
     * with no address bar is indistinguishable from a phishing page, and
     * teaching players to enter Discord credentials into our window is exactly
     * the habit that gets their accounts taken. The browser shows them
     * discord.com and a padlock.
     *
     * Answering does NOT mean the link succeeded -- the player still has to
     * authorise in a window this process cannot see. The page polls
     * discord/status afterwards.
     */
    dispatcher.register_command("discord/connect", Thread::Background,
        [&host, &window, discord_base](const json::Value&, Responder responder) {
            const unsigned long long steamId = host.inventory().status().steamId64;
            if (steamId == 0) {
                responder.fail("Sign in with Steam first.");
                return;
            }
            const std::string base = discord_base();
            if (base.empty()) {
                responder.fail("This launcher is not connected to a community.");
                return;
            }

            // THEIR IN-GAME NAME GOES WITH THE REQUEST, and this is the only
            // moment it can. The thing at the other end sets their Discord
            // server nickname, and the name the community knows them by is
            // their CS:GO Project username -- which lives in this
            // launcher's session and in the community database, and nowhere
            // that a Discord bot can read. Sent here, remembered against the
            // one-time state, and applied when they come back from Discord.
            //
            // Percent-encoded: usernames contain spaces and worse, and this is
            // going into a query string.
            const std::string displayName = host.inventory().status().personaName;
            std::string encodedName;
            for (const unsigned char c : displayName) {
                if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
                    encodedName.push_back(static_cast<char>(c));
                } else {
                    static const char* kHex = "0123456789ABCDEF";
                    encodedName.push_back('%');
                    encodedName.push_back(kHex[(c >> 4) & 0x0F]);
                    encodedName.push_back(kHex[c & 0x0F]);
                }
            }

            // 7 Oct 2026: the ticket that proves to the bot that this
            // launcher is this player (discord_link_tickets.hpp). If the host
            // is too old to give one, the request goes without, and the bot
            // decides whether that is still allowed.
            std::string linkTicket;
            {
                std::string ticketError;
                if (!host.inventory().discord_link_ticket(linkTicket, ticketError)) {
                    log_warn("discord", "no link ticket from the host: " + ticketError);
                    linkTicket.clear();
                }
            }
            const HttpResponse response = http_get_url(
                base + "/v1/discord/authorize-url?steamId=" + std::to_string(steamId) +
                (encodedName.empty() ? std::string() : "&name=" + encodedName) +
                (linkTicket.empty() ? std::string() : "&ticket=" + linkTicket), 5000);
            if (!response.success || response.statusCode != 200) {
                // Say which of three different problems it is: the bot is
                // not reachable at all, the bot is up but account linking is
                // not switched on (a 404 from its web server, or its own
                // reason when it gives one), or something else.
                //
                // statusCode 0 is "no answer at all": success is false for
                // EVERY non-2xx reply, so testing it here sent the bot's own
                // 404/503 reasons down the "could not reach" branch.
                // The reason is read with the JSON parser, not
                // parse_service_error: the bot's web server writes
                // "error": "..." with a space, which that helper does not match.
                std::string botReason;
                {
                    std::string reasonParseError;
                    const json::Value errorBody = json::parse(response.body, reasonParseError);
                    if (reasonParseError.empty() && errorBody.is_object()) {
                        botReason = errorBody["error"].as_string();
                    }
                }
                if (response.statusCode == 0) {
                    responder.fail("Could not reach the Discord bot. Try again shortly.");
                } else if (!botReason.empty()) {
                    responder.fail(botReason);
                } else if (response.statusCode == 404) {
                    responder.fail("Discord linking is not switched on in the community's Discord bot yet. "
                                   "Staff: the bot needs DISCORD_CLIENT_ID, DISCORD_CLIENT_SECRET and "
                                   "DISCORD_OAUTH_REDIRECT in its .env (see DISCORD-LINK-SETUP.md).");
                } else {
                    responder.fail("Could not start the Discord connection (the bot answered " +
                                   std::to_string(response.statusCode) + "). Try again shortly.");
                }
                return;
            }

            std::string parseError;
            const json::Value payload = json::parse(response.body, parseError);
            const std::string url = payload["url"].as_string();
            if (!parseError.empty() || url.empty()) {
                responder.fail("The community server did not return a Discord link.");
                return;
            }
            // The same scheme rule shell/open-external applies, checked here
            // too: this URL comes from the network, and "the backend sent it"
            // is not the same as "it is safe to hand to the shell".
            if (url.rfind("https://", 0) != 0) {
                responder.fail("The community server returned an address the launcher "
                               "will not open.");
                return;
            }
            if (!window.open_external(url)) {
                responder.fail("Windows could not open your browser.");
                return;
            }

            json::Value result = json::Value::object();
            result.set("opened", true);
            result.set("message", "Finish connecting in your browser, then come back.");
            responder.ok(std::move(result));
        });

    /** Drops the link. The backend owns the row; this asks it to delete one. */
    dispatcher.register_command("discord/unlink", Thread::Background,
        [&host, &dispatcher, discord_base](const json::Value&, Responder responder) {
            const unsigned long long steamId = host.inventory().status().steamId64;
            if (steamId == 0) {
                responder.fail("You are not signed in.");
                return;
            }
            const std::string base = discord_base();
            if (base.empty()) {
                responder.fail("This launcher is not connected to a community.");
                return;
            }

            // 7 Oct 2026: with the ticket that proves who is asking, as in
            // "discord/connect".
            std::string linkTicket;
            {
                std::string ticketError;
                if (!host.inventory().discord_link_ticket(linkTicket, ticketError)) {
                    log_warn("discord", "no unlink ticket from the host: " + ticketError);
                    linkTicket.clear();
                }
            }
            const HttpResponse response = http_post_url(
                base + "/v1/discord/unlink",
                "{\"steamId\":\"" + std::to_string(steamId) + "\"" +
                    (linkTicket.empty() ? std::string() : ",\"ticket\":\"" + linkTicket + "\"") + "}",
                5000);
            if (!response.success || response.statusCode != 200) {
                responder.fail(response.statusCode == 403
                                   ? "Discord could not check that this is your account. Update the launcher "
                                     "and try again."
                                   : "Could not disconnect Discord. Try again shortly.");
                return;
            }

            json::Value result = json::Value::object();
            result.set("message", "Discord disconnected.");
            responder.ok(std::move(result));

            dispatcher.emit("discord.changed");
        });
}

}  // namespace bridge
}  // namespace cs
