// ---------------------------------------------------------------------------
// The website's Messages page, unread counts only (23 Dec 2026).
//
//   bot      -> POST /v1/bot/messages/unread {"players":[{"steamId":"7656..","unread":2}]}
//               at most 500 players a time; 0 means all read. Answers {"ok":true}.
//   launcher -> messages_unread (own identity token) -> unread=N
//   bot      -> POST /v1/bot/messages/names {"steamIds":["7656.."]}, at most 100
//               -> {"ok":true,"names":{"7656..":"Launcher name"}}. For staff
//               tickets and messages of players with no Discord: their
//               launcher name stands in for a Discord nickname. Players the
//               host does not know are left out.
//
// One small table, made here the first time it is needed:
//   player_message_unread  steam_id, unread, updated_at
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

#include "csgo_project/bot_messages_rules.hpp"
#include "csgo_project/message_important_rules.hpp"

namespace cs {

namespace {

const char* const kUnreadTable =
    "CREATE TABLE IF NOT EXISTS player_message_unread ("
    " steam_id BIGINT UNSIGNED NOT NULL,"
    " unread INT NOT NULL DEFAULT 0,"
    " updated_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (steam_id)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci";

}  // namespace

// Crash tickets for the Discord bot (22 Dec 2026), crash_tickets.hpp. action is
// "feed" (GET) or "done" (POST, JSON body). 23 Dec 2026: the website's Messages
// page, unread counts only (inventory_manager_messages.cpp).
std::pair<int, std::string> InventoryManager::handle_bot_messages(const std::string& method,
                                                                  const std::string& action,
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
    if (action != "unread" && action != "names") {
        return refuse(404, "not_found");
    }
    if (method != "POST") {
        return refuse(405, "POST only");
    }
    if (action == "names") {
        std::vector<unsigned long long> wanted;
        std::string problem;
        if (!bot_messages::parse_names(body, wanted, problem)) {
            return refuse(400, problem);
        }
        std::lock_guard<std::mutex> lock(backendMutex_);
        if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
            return refuse(503, "This launcher does not host the inventory service.");
        }
        json::Value names = json::Value::object();
        for (const unsigned long long steamId : wanted) {
            std::vector<DbRow> rows;
            if (!database_.query("SELECT COALESCE(NULLIF(display_name, ''), persona_name, '') FROM players"
                                 " WHERE steam_id=?",
                                 {steamId}, rows)) {
                return refuse(503, "The names could not be read just now.");
            }
            const std::string name = rows.empty() ? std::string() : rows.front().columns[0].value_or(std::string());
            if (!name.empty()) {
                names.set(std::to_string(steamId), name);
            }
        }
        json::Value out = json::Value::object();
        out.set("ok", true);
        out.set("names", std::move(names));
        return std::make_pair(200, out.serialize());
    }
    std::vector<std::pair<unsigned long long, long long>> counts;
    std::string problem;
    if (!bot_messages::parse_unread(body, counts, problem)) {
        return refuse(400, problem);
    }

    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        return refuse(503, "This launcher does not host the inventory service.");
    }
    static bool tableMade = false;
    if (!tableMade) {
        if (!database_.execute(kUnreadTable)) {
            return refuse(503, "The unread counts could not be saved just now.");
        }
        tableMade = true;
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    for (const auto& [steamId, unread] : counts) {
        if (!database_.execute("REPLACE INTO player_message_unread (steam_id, unread, updated_at) VALUES (?,?,?)",
                               {steamId, unread, now})) {
            return refuse(503, "The unread counts could not be saved just now.");
        }
    }
    // 27 Dec 2026: the important number beside it (inventory_manager_important_messages.cpp).
    if (!save_important_locked(body)) {
        return refuse(503, "The unread counts could not be saved just now.");
    }
    json::Value out = json::Value::object();
    out.set("ok", true);
    out.set("saved", static_cast<long long>(counts.size()));
    return std::make_pair(200, out.serialize());
#endif
}

// POST /v1/bot/web-verified: the "verified on our website" mark added later,
// with the account's own code as proof (inventory_manager_messages.cpp).
std::pair<int, std::string> InventoryManager::handle_bot_web_verified(const std::string& method,
                                                                      const std::string& body)
{
#ifndef CS_ADMIN_BUILD
    (void)method;
    (void)body;
    return {404, "{\"ok\":false,\"error\":\"not_found\"}"};
#else
    const auto refuse = [](int status, const std::string& error) {
        json::Value out = json::Value::object();
        out.set("ok", false);
        out.set("error", error);
        return std::make_pair(status, out.serialize());
    };
    if (method != "POST") {
        return refuse(405, "POST only");
    }
    unsigned long long steamId64 = 0;
    std::string code;
    std::string problem;
    if (!bot_messages::parse_web_verified(body, steamId64, code, problem)) {
        return refuse(400, problem);
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_) {
        return refuse(503, "This launcher does not host the inventory service.");
    }
    // The proof (review round 3): a code the bot asked for through the
    // website's check, made for this account, not cancelled, and used by it.
    bool proves = false;
    if (!repository_->web_code_proves(code, steamId64, proves)) {
        return refuse(503, "The codes could not be read just now.");
    }
    if (!proves) {
        return refuse(409, "That code is not this account's website code.");
    }
    if (!repository_->mark_web_verified(steamId64)) {
        return refuse(503, "The mark could not be saved just now.");
    }
    repository_->audit_admin_action(0, "invite_web_verified_later", steamId64, "code " + code.substr(0, 4) + "-...");
    json::Value out = json::Value::object();
    out.set("ok", true);
    return std::make_pair(200, out.serialize());
#endif
}

// 22 Dec 2026: crash_ticket and crash_ticket_state (crash_tickets.hpp). 22 Dec
// 2026: accepting the terms (legal_rules.hpp), host side.
std::string InventoryManager::handle_messages_unread_locked(unsigned long long steamId64,
                                                            const std::string& presentedToken)
{
#ifndef CS_ADMIN_BUILD
    (void)steamId64;
    (void)presentedToken;
    return error_response("This launcher build cannot host the inventory service.");
#else
    bool tokenMatches = false;
    if (!player_token_matches_locked(steamId64, presentedToken, tokenMatches)) {
        return error_response("Identity lookup failed: " + repository_->last_error());
    }
    if (!tokenMatches) {
        return error_response("Identity token mismatch — load the inventory first to register this launcher.");
    }
    // The button stays hidden until the website's page is live (open=0).
    if (!settings_.messagesPageOpen) {
        return "ok=1\nopen=0\nunread=0\nimportant=0\n";
    }
    std::vector<DbRow> rows;
    // No table yet means the bot has never sent a count: nothing unread.
    if (!database_.query("SELECT unread FROM player_message_unread WHERE steam_id=?", {steamId64}, rows)) {
        return "ok=1\nopen=1\nunread=0\nimportant=0\n";
    }
    const long long unread = rows.empty() ? 0 : std::atoll(rows.front().columns[0].value_or("0").c_str());
    return "ok=1\nopen=1\nunread=" + std::to_string(unread < 0 ? 0 : unread) + "\n" +
           // 27 Dec 2026: important staff messages (inventory_manager_important_messages.cpp).
           message_important::important_line(true, important_count_locked(steamId64));
#endif
}

// Review of 23 Dec 2026: the quick lock-free read (remote_read), never the
// locked path, so asking can never wait behind a slow inventory call. With no
// usable connection yet it simply does not ask.
bool InventoryManager::messages_unread(int& unreadOut, bool& openOut, std::string& errorOut)
{
    unreadOut = 0;
    openOut = false;
    errorOut.clear();
    std::vector<std::string> lines;
    switch (remote_read("messages_unread", std::string(), lines, errorOut)) {
    case 1:
        break;
    case 0:
        return false;
    default:
        errorOut = "The launcher is not connected to the community server yet.";
        return false;
    }
    openOut = line_value(lines, "open") == "1";
    const int unread = std::atoi(line_value(lines, "unread").c_str());
    unreadOut = unread < 0 ? 0 : (unread > 999 ? 999 : unread);
    return true;
}

}  // namespace cs
