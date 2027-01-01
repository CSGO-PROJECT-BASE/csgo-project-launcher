#pragma once

// ---------------------------------------------------------------------------
// Reading a player's Discord link through the community host (11 Nov 2026).
//
// WHY. The Discord bot's GET /v1/discord/status answered anybody. Anyone who
// knew a player's Steam id could read that player's Discord id and Discord
// name from it. Now:
//
//   * the bot only answers with a password (DISCORD_STATUS_TOKEN in its .env),
//   * only the community host holds that password
//     (csgo_project_discord_status.cfg beside the host exe),
//   * a launcher asks the HOST (the "discord_status" service action). The host
//     checks who the launcher is with its identity token and only tells a
//     player about their own account. Admins can ask about anybody.
//
// No password is in the launcher or on the website, so there is nothing to
// pull out of a player's copy.
//
// The host also keeps each player's Discord id in player_discord whenever it
// learns it, so bans can still be matched to the right Discord account later
// (the owner's request, 11 Nov 2026).
//
// This header holds the small rules both ends share: reading the bot's
// answers, the lines the host sends back, the per-minute limits and the date
// on an admin's "last seen" line. Plain C++ with no Windows and no database,
// so tools/discord_link_rules_tests.cpp runs it for real on Linux.
// ---------------------------------------------------------------------------

#include "csgo_project/json.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <vector>

namespace cs::discord_link {

// What one look-up found.
struct LinkAnswer {
    bool answered = false;        // the bot (or the host's own record) answered
    std::string error;            // why not, when answered is false
    bool linked = false;
    std::string discordUserId;    // digits only, or empty
    std::string discordUsername;  // one line, at most 64 bytes
    bool fromStore = false;       // admin only: the host's saved row, the bot could not be asked
    bool storedUnlinked = false;  // that saved row is marked unlinked (the player pressed Disconnect)
    long long lastSeenAt = 0;     // when that saved row was last confirmed (epoch seconds)
};

// One proven link, from the bot's GET /v1/discord/links.
struct BotLink {
    unsigned long long steamId = 0;
    std::string discordUserId;
    std::string discordUsername;
};

// A Discord id as text, or "" when it is not one. Ids are 64-bit numbers, so
// they travel as text; anything that is not 1 to 20 digits, is 0, or does not
// fit in 64 bits is treated as no id at all.
inline std::string clean_discord_id(const std::string& raw)
{
    if (raw.empty() || raw.size() > 20 || raw.find_first_not_of("0123456789") != std::string::npos) {
        return std::string();
    }
    if (raw.size() == 20 && raw > "18446744073709551615") {
        return std::string();
    }
    if (raw.find_first_not_of('0') == std::string::npos) {
        return std::string();
    }
    return raw;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
inline unsigned long long discord_id_number(const std::string& cleanId)
{
    return cleanId.empty() ? 0ULL : std::strtoull(cleanId.c_str(), nullptr, 10);
}

// Tabs and line breaks become spaces, so a value can never start a new line
// of the service protocol.
inline std::string one_line(std::string text)
{
    for (char& c : text) {
        if (c == '\t' || c == '\r' || c == '\n') {
            c = ' ';
        }
    }
    return text;
}

// A Discord name made safe for a one-line field and the 64-character column:
// one line, cut at 64 bytes without splitting a letter in half.
inline std::string clean_discord_name(std::string name)
{
    name = one_line(std::move(name));
    if (name.size() > 64) {
        std::size_t cut = 64;
        while (cut > 0 && (static_cast<unsigned char>(name[cut]) & 0xC0) == 0x80) {
            --cut;
        }
        name.resize(cut);
    }
    return name;
}

// A Steam id in text, or 0. Seventeen digits, like everywhere else.
inline unsigned long long parse_steam_id_text(const std::string& text)
{
    if (text.size() != 17 || text.find_first_not_of("0123456789") != std::string::npos) {
        return 0;
    }
    return std::strtoull(text.c_str(), nullptr, 10);
}

// The bot's answer to GET /v1/discord/status. False when it is not one.
inline bool parse_bot_status(const std::string& body, LinkAnswer& out)
{
    out = LinkAnswer();
    std::string parseError;
    const json::Value payload = json::parse(body, parseError);
    if (!parseError.empty() || !payload.is_object() || !payload["linked"].is_bool()) {
        out.error = "The community Discord bot sent something unreadable.";
        return false;
    }
    out.answered = true;
    const std::string id = clean_discord_id(payload["discordUserId"].as_string());
    out.linked = payload["linked"].as_bool() && !id.empty();
    if (out.linked) {
        out.discordUserId = id;
        out.discordUsername = clean_discord_name(payload["discordUsername"].as_string());
    }
    return true;
}

// The bot's answer to GET /v1/discord/links. False when it is not one.
inline bool parse_bot_links(const std::string& body, std::vector<BotLink>& out)
{
    out.clear();
    std::string parseError;
    const json::Value payload = json::parse(body, parseError);
    if (!parseError.empty() || !payload.is_object() || !payload["ok"].as_bool() ||
        !payload["links"].is_array()) {
        return false;
    }
    for (const json::Value& entry : payload["links"].items()) {
        BotLink link;
        link.steamId = parse_steam_id_text(entry["steamId"].as_string());
        link.discordUserId = clean_discord_id(entry["discordUserId"].as_string());
        if (link.steamId == 0 || link.discordUserId.empty()) {
            continue;
        }
        link.discordUsername = clean_discord_name(entry["discordUsername"].as_string());
        out.push_back(std::move(link));
    }
    return true;
}

// The host's answer to the "discord_status" action, as service lines. An
// empty value is written as <empty>, the service protocol's own spelling.
inline std::string service_answer_lines(const LinkAnswer& answer)
{
    if (!answer.answered) {
        const std::string error = one_line(answer.error.empty()
                                               ? std::string("Could not check the Discord link.")
                                               : answer.error);
        return "ok=0\nerror=" + error + "\n";
    }
    const std::string name = clean_discord_name(answer.discordUsername);
    return std::string("ok=1\n") +
           "linked=" + (answer.linked ? "1" : "0") + "\n" +
           "discordUserId=" + (answer.discordUserId.empty() ? std::string("<empty>") : answer.discordUserId) + "\n" +
           "discordUsername=" + (name.empty() ? std::string("<empty>") : name) + "\n" +
           "stored=" + (answer.fromStore ? "1" : "0") + "\n" +
           "storedUnlinked=" + (answer.storedUnlinked ? "1" : "0") + "\n" +
           "lastSeenAt=" + std::to_string(answer.lastSeenAt) + "\n";
}

// The other way round, for the launcher: the lines of an "ok=1" answer.
inline LinkAnswer parse_service_lines(const std::vector<std::string>& lines)
{
    const auto value = [&lines](const std::string& key) -> std::string {
        const std::string prefix = key + "=";
        for (const std::string& line : lines) {
            if (line.rfind(prefix, 0) == 0) {
                std::string text = line.substr(prefix.size());
                if (!text.empty() && text.back() == '\r') {
                    text.pop_back();
                }
                return text == "<empty>" ? std::string() : text;
            }
        }
        return std::string();
    };
    LinkAnswer answer;
    answer.answered = true;
    answer.discordUserId = clean_discord_id(value("discordUserId"));
    answer.linked = value("linked") == "1" && !answer.discordUserId.empty();
    if (!answer.linked) {
        answer.discordUserId.clear();
    } else {
        answer.discordUsername = clean_discord_name(value("discordUsername"));
    }
    answer.fromStore = value("stored") == "1";
    answer.storedUnlinked = answer.fromStore && value("storedUnlinked") == "1";
    answer.lastSeenAt = std::strtoll(value("lastSeenAt").c_str(), nullptr, 10);
    return answer;
}

// "3 Nov 2026" for an admin's "last seen" line. UTC calendar day; 0 gives "".
// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
inline std::string short_date(long long epochSeconds)
{
    if (epochSeconds <= 0) {
        return std::string();
    }
    // Days since 1970-01-01 to a calendar date (Howard Hinnant's method).
    long long z = epochSeconds / 86400 + 719468;
    const long long era = (z >= 0 ? z : z - 146096) / 146097;
    const long long doe = z - era * 146097;
    const long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long year = yoe + era * 400;
    const long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const long long mp = (5 * doy + 2) / 153;
    const long long day = doy - (153 * mp + 2) / 5 + 1;
    const long long month = mp < 10 ? mp + 3 : mp - 9;
    if (month <= 2) {
        ++year;
    }
    static const char* const kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                          "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    char text[64];
    std::snprintf(text, sizeof(text), "%lld %s %lld", day, kMonths[month - 1], year);
    return text;
}

// At most `limit` asks per key in any one minute (a fixed one-minute window).
// Not thread safe on its own: the caller holds a lock.
class MinuteLimiter {
public:
    explicit MinuteLimiter(int limit) : limit_(limit) {}

    bool allow(unsigned long long key, long long nowSeconds)
    {
        const long long minute = nowSeconds / 60;
        if (seen_.size() > 20000) {
            seen_.clear();
        }
        Window& window = seen_[key];
        if (window.minute != minute) {
            window.minute = minute;
            window.count = 0;
        }
        if (window.count >= limit_) {
            return false;
        }
        ++window.count;
        return true;
    }

private:
    struct Window {
        long long minute = -1;
        int count = 0;
    };
    int limit_;
    std::unordered_map<unsigned long long, Window> seen_;
};

}  // namespace cs::discord_link
