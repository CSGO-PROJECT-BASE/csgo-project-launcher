#pragma once

// ---------------------------------------------------------------------------
// What the bot may send on its no-Discord routes, checked before anything is
// written (23 Dec 2026, inventory_manager_messages.cpp). Kept here so
// tools/bot_messages_rules_tests.cpp can test them without a database.
//
//   POST /v1/bot/messages/unread  {"players":[{"steamId":"7656..","unread":2}]}
//   POST /v1/bot/messages/names   {"steamIds":["7656.."]}
//   POST /v1/bot/web-verified     {"steamId":"7656..","code":"XXXX-XXXX-XXXX"}
//   GET  /v1/bot/features         the host's list of what it understands
// ---------------------------------------------------------------------------

#include "csgo_project/json.hpp"

#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace cs {
namespace bot_messages {

constexpr std::size_t kMostUnreadPlayers = 500;
constexpr std::size_t kMostNames = 100;
constexpr long long kMostUnread = 999;

// A Steam id as the bot sends it: 17 digits as text, starting 7656.
inline bool valid_steam_text(const std::string& text)
{
    if (text.size() != 17 || text.rfind("7656", 0) != 0) {
        return false;
    }
    for (const char c : text) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    return true;
}

// The whole list is checked before anything is written: one bad entry refuses
// the lot, so a half-saved list never happens. Counts over 999 are kept as 999.
inline bool parse_unread(const std::string& body, std::vector<std::pair<unsigned long long, long long>>& out,
                         std::string& errorOut)
{
    out.clear();
    std::string parseError;
    const json::Value request = json::parse(body, parseError);
    const json::Value& players = request["players"];
    if (!parseError.empty() || !players.is_array()) {
        errorOut = "players (a list) is needed.";
        return false;
    }
    if (players.size() > kMostUnreadPlayers) {
        errorOut = "At most 500 players a time.";
        return false;
    }
    for (std::size_t i = 0; i < players.size(); ++i) {
        const std::string steamText = players[i]["steamId"].as_string();
        const long long unread = players[i]["unread"].as_integer(-1);
        if (!valid_steam_text(steamText) || unread < 0) {
            out.clear();
            errorOut = "Each player needs steamId (17 digits, as text) and unread (0 or more).";
            return false;
        }
        out.emplace_back(std::strtoull(steamText.c_str(), nullptr, 10), unread > kMostUnread ? kMostUnread : unread);
    }
    return true;
}

// Reads a list of names or Steam ids from a request.
inline bool parse_names(const std::string& body, std::vector<unsigned long long>& out, std::string& errorOut)
{
    out.clear();
    std::string parseError;
    const json::Value request = json::parse(body, parseError);
    const json::Value& ids = request["steamIds"];
    if (!parseError.empty() || !ids.is_array() || ids.size() > kMostNames) {
        errorOut = "steamIds (a list of at most 100) is needed.";
        return false;
    }
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const std::string text = ids[i].as_string();
        if (!valid_steam_text(text)) {
            out.clear();
            errorOut = "Each Steam id must be 17 digits, as text.";
            return false;
        }
        out.push_back(std::strtoull(text.c_str(), nullptr, 10));
    }
    return true;
}

inline bool parse_web_verified(const std::string& body, unsigned long long& steamOut, std::string& codeOut,
                               std::string& errorOut)
{
    steamOut = 0;
    codeOut.clear();
    std::string parseError;
    const json::Value request = json::parse(body, parseError);
    const std::string steamText = request["steamId"].as_string();
    const std::string code = request["code"].as_string();
    if (!parseError.empty() || !valid_steam_text(steamText) || code.empty() || code.size() > 32) {
        errorOut = "steamId (17 digits, as text) and code are needed.";
        return false;
    }
    steamOut = std::strtoull(steamText.c_str(), nullptr, 10);
    codeOut = code;
    return true;
}

// GET /v1/bot/features. A host without this route answers 404; the bot then
// sends none of these.
// join_in_launcher (27 Dec 2026): POST /v1/bot/join-approved, listed only while
// the host's join_in_launcher setting is on.
// join_closed (30 Dec 2026): with it, the host understands "closed" on join-line.
inline std::string features_json(bool joinInLauncher = false)
{
    return std::string("{\"ok\":true,\"features\":[\"invite_check_state\",\"invite_via_web\",\"messages_unread\","
                       "\"player_names\",\"web_verified_later\",\"disk_space\",\"health_look\",\"owner_admin_reset\"") +
           (joinInLauncher ? ",\"join_in_launcher\",\"join_closed\"" : "") + "]}";
}

}  // namespace bot_messages
}  // namespace cs
