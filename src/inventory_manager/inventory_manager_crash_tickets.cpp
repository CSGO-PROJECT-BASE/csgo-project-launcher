// ---------------------------------------------------------------------------
// Crash tickets (22 Dec 2026): the launcher's "Open a ticket for me" button
// after a new kind of game crash, and the Discord bot's side of it.
// See crash_tickets.hpp for the whole road and the rules.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

#include "csgo_project/crash_tickets.hpp"

namespace cs {

// The launcher's two invsvc actions:
//   crash_ticket        place, code, reason, crashed, lversion, gversion,
//                       dump, filesize (round 2, may be missing), log,
//                       inmatch, sig
//     -> ok=1 state=new|waiting|soon|busy|no_discord ticket=<id> wait=<s>
//        soonKind=recent|limit with state=soon (round 3): a ticket was opened
//        recently, or the player used their 3 tries this hour. Older
//        launchers ignore the line and read "soon" as before.
//   crash_ticket_state  ticket
//     -> ok=1 state=new|posted|not_in_server|failed|unknown channel=<url>
std::string InventoryManager::handle_crash_ticket_locked(const std::string& action,
                                                         const std::vector<std::string>& lines,
                                                         unsigned long long steamId64,
                                                         const std::string& presentedToken)
{
#ifndef CS_ADMIN_BUILD
    (void)action;
    (void)lines;
    (void)steamId64;
    (void)presentedToken;
    return error_response("This launcher build cannot host the inventory service.");
#else
    // Only the launcher that holds this account's identity token: a signed-in
    // player asking for themselves. An empty stored token never matches.
    bool tokenMatches = false;
    if (!player_token_matches_locked(steamId64, presentedToken, tokenMatches)) {
        return error_response("Identity lookup failed: " + repository_->last_error());
    }
    if (!tokenMatches) {
        return error_response("Identity token mismatch — load the inventory first to register this launcher.");
    }
    const std::time_t now = std::time(nullptr);
    std::string error;

    if (action == "crash_ticket_state") {
        const unsigned long long ticketId = std::strtoull(line_value(lines, "ticket").c_str(), nullptr, 10);
        crash_tickets::TicketState state;
        if (ticketId != 0 && !crash_tickets::ticket_state(database_, ticketId, steamId64, now, state, error)) {
            return error_response("The crash ticket could not be read just now. Try again in a minute.");
        }
        std::ostringstream response;
        response << "ok=1\nstate=" << state.state << '\n';
        if (!state.channelUrl.empty()) {
            response << "channel=" << state.channelUrl << '\n';
        }
        return response.str();
    }

    // action == "crash_ticket"
    PlayerDiscordRow discordRow;
    bool discordFound = false;
    if (!repository_->get_player_discord(steamId64, discordRow, discordFound)) {
        return error_response("The Discord link could not be read just now. Try again in a minute.");
    }
    const bool linked = discordFound && crash_tickets::valid_discord_id(discordRow.discordUserId) &&
                        discordRow.unlinkedAt == 0;
    if (!linked) {
        return "ok=1\nstate=no_discord\n";
    }

    crash_tickets::NewTicket ticket;
    ticket.steamId = steamId64;
    ticket.crashedAt = std::strtoll(line_value(lines, "crashed").c_str(), nullptr, 10);
    ticket.place = decode_field(line_value(lines, "place"));
    ticket.code = decode_field(line_value(lines, "code"));
    ticket.reason = decode_field(line_value(lines, "reason"));
    ticket.launcherVersion = decode_field(line_value(lines, "lversion"));
    ticket.gameVersion = decode_field(line_value(lines, "gversion"));
    ticket.dumpPath = decode_field(line_value(lines, "dump"));
    ticket.fileSize = crash_tickets::clean_file_size(line_value(lines, "filesize"));
    ticket.logPath = decode_field(line_value(lines, "log"));
    ticket.inMatch = line_value(lines, "inmatch") == "1";
    ticket.signature = decode_field(line_value(lines, "sig"));

    unsigned long long ticketId = 0;
    long long wait = 0;
    const crash_tickets::OpenResult opened = crash_tickets::open_ticket(database_, ticket, now, ticketId, wait, error);
    if (opened == crash_tickets::OpenResult::Failed) {
        log_warn("invsvc", "A crash ticket for " + std::to_string(steamId64) + " could not be saved: " + error);
        return error_response("The request could not be saved just now. Try again in a minute.");
    }
    if (opened == crash_tickets::OpenResult::Busy) {
        log_warn("invsvc", "Crash tickets: the hourly limit for everybody was reached.");
        return "ok=1\nstate=busy\n";
    }
    const char* state = opened == crash_tickets::OpenResult::Created          ? "new"
                      : opened == crash_tickets::OpenResult::AlreadyWaiting ? "waiting"
                                                                              : "soon";
    if (opened == crash_tickets::OpenResult::Created) {
        log_info("invsvc", "Crash ticket request #" + std::to_string(ticketId) + " saved for " +
                               std::to_string(steamId64));
    }
    std::ostringstream response;
    response << "ok=1\nstate=" << state << "\nticket=" << ticketId << '\n';
    if (opened == crash_tickets::OpenResult::TooSoon) {
        response << "soonKind=recent\n";
    } else if (opened == crash_tickets::OpenResult::TooManyTries) {
        response << "soonKind=limit\n";
    }
    if (wait > 0) {
        response << "wait=" << wait << '\n';
    }
    return response.str();
#endif
}

// The bot's routes, behind the bot's invite password (host_runtime.cpp):
//   GET  /v1/bot/crash/feed
//   POST /v1/bot/crash/done  {"id":"7","result":"posted","guildId":"..","channelId":".."}
std::pair<int, std::string> InventoryManager::handle_bot_crash(const std::string& method, const std::string& action,
                                                               const std::string& body)
{
#ifndef CS_ADMIN_BUILD
    (void)method;
    (void)action;
    (void)body;
    return {404, "{\"ok\":false,\"error\":\"not_found\"}"};
#else
    const auto refuse = [](int status, const std::string& error) {
        json::Value out = json::Value::object();
        out.set("ok", false);
        out.set("error", error);
        return std::make_pair(status, out.serialize());
    };
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        return refuse(503, "This launcher does not host the inventory service.");
    }
    const std::time_t now = std::time(nullptr);
    std::string error;
    if (action == "feed") {
        if (method != "GET") {
            return refuse(405, "GET only");
        }
        std::string feed;
        if (!crash_tickets::feed_json(database_, now, feed, error)) {
            return refuse(503, "The crash tickets could not be read: " + error);
        }
        return std::make_pair(200, feed);
    }
    if (action == "done") {
        if (method != "POST") {
            return refuse(405, "POST only");
        }
        std::string parseError;
        const json::Value request = json::parse(body, parseError);
        const unsigned long long ticketId = std::strtoull(request["id"].as_string().c_str(), nullptr, 10);
        const std::string result = request["result"].as_string();
        const std::string guildId = request["guildId"].as_string();
        const std::string channelId = request["channelId"].as_string();
        if (ticketId == 0 || !crash_tickets::valid_result(result)) {
            return refuse(400, "id (as text) and result (posted, not_in_server or failed) are needed.");
        }
        if (result == "posted" &&
            (!crash_tickets::valid_discord_id(guildId) || !crash_tickets::valid_discord_id(channelId))) {
            return refuse(400, "guildId and channelId are needed, as text, when result is posted.");
        }
        bool found = false;
        bool tooLate = false;
        if (!crash_tickets::mark_done(database_, ticketId, result, guildId, channelId, now, found, tooLate, error)) {
            return refuse(503, "The crash ticket could not be updated: " + error);
        }
        json::Value out = json::Value::object();
        out.set("ok", true);
        out.set("changed", found);
        // Round 3: answered after the launcher stopped waiting. The bot tells
        // the player in the ticket it opened that it is the one to use.
        out.set("tooLate", tooLate);
        return std::make_pair(200, out.serialize());
    }
    return refuse(404, "not_found");
#endif
}

}  // namespace cs
