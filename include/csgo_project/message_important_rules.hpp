#pragma once
// ---------------------------------------------------------------------------
// Important staff messages pop-up (27 Dec 2026, the lead's yes): pure rules.
//
// The Discord bot adds "important" to the unread counts it already sends:
//   POST /v1/bot/messages/unread {"players":[{"steamId":"7656..","unread":2,"important":1}]}
// important = unread messages that staff marked important. Left out when 0, so
// a missing one means 0. The host keeps it (inventory_manager_important_messages.cpp)
// and gives the launcher important=N beside unread=N. The launcher shows a
// pop-up while it is above 0 (ImportantMessagePopup.tsx).
//
// the owner's rules: staff messages only, never news (the Discord bot only
// counts staff messages as important), never over a match being found or a
// running game. Off while messages_page_open is off.
// ---------------------------------------------------------------------------

#include "csgo_project/json.hpp"

#include <string>
#include <utility>
#include <vector>

namespace cs {
namespace message_important {

constexpr long long kMostImportant = 99;

// The important number for each player in an unread body that
// bot_messages::parse_unread has already accepted. Missing, wrong or below 0
// counts as 0; above 99 counts as 99. Players without a usable steamId are
// skipped (parse_unread has refused those already).
inline std::vector<std::pair<unsigned long long, long long>> parse_important(const std::string& body)
{
    std::vector<std::pair<unsigned long long, long long>> out;
    std::string parseError;
    const json::Value request = json::parse(body, parseError);
    const json::Value& players = request["players"];
    if (!parseError.empty() || !players.is_array()) {
        return out;
    }
    for (std::size_t i = 0; i < players.size(); ++i) {
        const std::string steamText = players[i]["steamId"].as_string();
        if (steamText.size() != 17 || steamText.find_first_not_of("0123456789") != std::string::npos) {
            continue;
        }
        long long important = players[i]["important"].as_integer(0);
        if (important < 0) {
            important = 0;
        }
        if (important > kMostImportant) {
            important = kMostImportant;
        }
        out.emplace_back(std::strtoull(steamText.c_str(), nullptr, 10), important);
    }
    return out;
}

// The line the host adds to its messages_unread answer.
inline std::string important_line(bool pageOpen, long long important)
{
    if (!pageOpen || important < 0) {
        important = 0;
    }
    return "important=" + std::to_string(important > kMostImportant ? kMostImportant : important) + "\n";
}

}  // namespace message_important
}  // namespace cs
