// Reads the duel server's own log lines. What other files may use from here is
// listed in duel_log.hpp.

#include "csgo_project/duel_log.hpp"

#include <cstdlib>
#include <regex>

namespace cs::duel_log {
namespace {

constexpr unsigned long long kSteamBase = 76561197960265728ULL;

// "Name<12><STEAM_1:0:1><CT>" with the quotes. The name may itself hold odd
// characters, so the three or four <fields> are read from the right.
const char* const kPlayer4 = "\"(.*?)<(\\d+)><([^<>]*)><([^<>]*)>\"";
const char* const kPlayer3 = "\"(.*?)<(\\d+)><([^<>]*)>\"";

Player player_from(const std::smatch& match, std::size_t first, bool hasTeam)
{
    Player player;
    player.name = match[first].str();
    player.userId = std::atoi(match[first + 1].str().c_str());
    player.steamId = steam_id_from(match[first + 2].str());
    if (hasTeam) {
        player.team = match[first + 3].str();
    }
    return player;
}

std::string strip(const std::string& line)
{
    std::string text = line;
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == '\0' || text.back() == ' ')) {
        text.pop_back();
    }
    static const std::regex prefix("^L \\d\\d/\\d\\d/\\d{4} - \\d\\d:\\d\\d:\\d\\d: ");
    std::smatch match;
    if (std::regex_search(text, match, prefix)) {
        text = match.suffix().str();
    }
    return text;
}

}  // namespace

// "STEAM_1:0:12345" or "[U:1:24690]" as a 64-bit Steam id; 0 for anything else.
unsigned long long steam_id_from(const std::string& text)
{
    static const std::regex legacy("^STEAM_[0-5]:([01]):(\\d+)$");
    static const std::regex modern("^\\[U:1:(\\d+)\\]$");
    std::smatch match;
    if (std::regex_match(text, match, legacy)) {
        const unsigned long long y = std::strtoull(match[1].str().c_str(), nullptr, 10);
        const unsigned long long z = std::strtoull(match[2].str().c_str(), nullptr, 10);
        return kSteamBase + z * 2 + y;
    }
    if (std::regex_match(text, match, modern)) {
        return kSteamBase + std::strtoull(match[1].str().c_str(), nullptr, 10);
    }
    return 0;
}

// Takes one UDP packet. True, with the line, when it is a log line carrying
// `secret` (sv_logsecret on the server). An empty `secret` accepts only packets
// sent without one.
bool unwrap_packet(const char* data, std::size_t size, const std::string& secret, std::string& lineOut)
{
    lineOut.clear();
    if (data == nullptr || size < 7) {
        return false;
    }
    for (int i = 0; i < 4; ++i) {
        if (static_cast<unsigned char>(data[i]) != 0xFF) {
            return false;
        }
    }
    const std::string rest(data + 5, size - 5);
    if (data[4] == 'S') {
        // "S" + the secret + "L 11/02/...". The secret is a number, so it can
        // never run into the "L" that follows it.
        if (secret.empty() || rest.compare(0, secret.size(), secret) != 0) {
            return false;
        }
        lineOut = rest.substr(secret.size());
    } else if (data[4] == 'R') {
        if (!secret.empty()) {
            return false;
        }
        lineOut = rest;
    } else {
        return false;
    }
    const std::size_t nul = lineOut.find('\0');
    if (nul != std::string::npos) {
        lineOut.resize(nul);
    }
    return lineOut.rfind("L ", 0) == 0;
}

// Reads one line the duel server wrote.
Event parse_line(const std::string& rawLine)
{
    Event event;
    const std::string line = strip(rawLine);
    std::smatch match;

    // The Honour Duels plugin's own lines (honour_duels.sp, LogToGame).
    if (line.rfind("HonourDuel ", 0) == 0) {
        event.kind = Kind::Plugin;
        std::size_t at = 11;
        const std::size_t space = line.find(' ', at);
        event.word = line.substr(at, space == std::string::npos ? std::string::npos : space - at);
        at = space;
        while (at != std::string::npos && at < line.size()) {
            const std::size_t start = line.find_first_not_of(' ', at);
            if (start == std::string::npos) {
                break;
            }
            const std::size_t end = line.find(' ', start);
            const std::string pair = line.substr(start, end == std::string::npos ? std::string::npos : end - start);
            const std::size_t equals = pair.find('=');
            if (equals != std::string::npos && equals > 0) {
                event.fields[pair.substr(0, equals)] = pair.substr(equals + 1);
            }
            at = end;
        }
        if (event.word.empty()) {
            event.kind = Kind::None;
        }
        return event;
    }

    static const std::regex kill(std::string("^") + kPlayer4 + " \\[[^\\]]*\\] killed " + kPlayer4 +
                                 " \\[[^\\]]*\\] with \"([^\"]*)\"(.*)$");
    if (std::regex_match(line, match, kill)) {
        event.kind = Kind::Kill;
        event.a = player_from(match, 1, true);
        event.b = player_from(match, 5, true);
        event.weapon = match[9].str();
        event.headshot = match[10].str().find("headshot") != std::string::npos;
        return event;
    }
    static const std::regex switched(std::string("^") + kPlayer3 + " switched from team <([^<>]*)> to <([^<>]*)>");
    if (std::regex_search(line, match, switched)) {
        event.kind = Kind::SwitchedTeam;
        event.a = player_from(match, 1, false);
        event.team = match[5].str();
        event.a.team = event.team;
        return event;
    }
    static const std::regex scored("^Team \"([^\"]+)\" scored \"(\\d+)\" with \"(\\d+)\" players");
    if (std::regex_search(line, match, scored)) {
        event.kind = Kind::TeamScored;
        event.team = match[1].str();
        event.score = std::atoi(match[2].str().c_str());
        return event;
    }
    if (line.rfind("World triggered \"Match_Start\"", 0) == 0) {
        event.kind = Kind::MatchStart;
        return event;
    }
    if (line.rfind("Game Over:", 0) == 0) {
        event.kind = Kind::GameOver;
        return event;
    }
    static const std::regex started("^Started map \"([^\"]+)\"");
    if (std::regex_search(line, match, started)) {
        event.kind = Kind::StartedMap;
        event.map = match[1].str();
        return event;
    }
    static const std::regex player(std::string("^") + kPlayer4 + " (.*)$");
    if (std::regex_match(line, match, player)) {
        const std::string what = match[5].str();
        Kind kind = Kind::None;
        if (what.rfind("connected, address", 0) == 0) kind = Kind::Connected;
        else if (what.rfind("STEAM USERID validated", 0) == 0) kind = Kind::Validated;
        else if (what.rfind("entered the game", 0) == 0) kind = Kind::Entered;
        else if (what.rfind("disconnected", 0) == 0) kind = Kind::Disconnected;
        if (kind != Kind::None) {
            event.kind = kind;
            event.a = player_from(match, 1, true);
        }
    }
    return event;
}

}  // namespace cs::duel_log
