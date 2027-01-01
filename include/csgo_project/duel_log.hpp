#pragma once

// ---------------------------------------------------------------------------
// Reading the game server's own log lines for honour duels (2 Nov 2026).
//
// A duel server sends its log to the host over UDP (logaddress_add, the
// game's own feature; no plugin). Each packet is one line such as
//
//   L 11/02/2026 - 20:15:01: "Ann<3><STEAM_1:0:12345><CT>" [1 2 3] killed
//       "Bob<4><STEAM_1:1:999><TERRORIST>" [4 5 6] with "ak47" (headshot)
//
// This file only turns a packet into a line and a line into an event. What
// the events mean for a duel is duel_service.cpp's job.
// ---------------------------------------------------------------------------

#include <cstddef>
#include <map>
#include <string>

namespace cs::duel_log {

struct Player {
    std::string name;
    int userId = -1;
    unsigned long long steamId = 0;  // 0 for a bot or anything unreadable
    std::string team;                // "CT", "TERRORIST", "Unassigned", "Spectator" or ""
};

enum class Kind {
    None,
    Kill,          // a killed b
    Connected,     // a connected
    Validated,     // a's Steam id was confirmed
    Entered,       // a entered the game
    SwitchedTeam,  // a moved to `team`
    Disconnected,  // a left
    TeamScored,    // `team` has `score` rounds
    MatchStart,    // warmup is over and the match has started
    GameOver,      // the match has ended
    StartedMap,    // `map` has loaded
    Plugin,        // a line from the Honour Duels plugin: "HonourDuel <word> key=value ..."
};

struct Event {
    Kind kind = Kind::None;
    Player a;
    Player b;
    std::string weapon;
    bool headshot = false;
    std::string team;
    int score = 0;
    std::string map;
    std::string word;                            // Plugin: arenas, paired, refused, live, score, left, end, cancelled
    std::map<std::string, std::string> fields;   // Plugin: the key=value pairs
};

// Takes one UDP packet. True, with the line, when it is a log line carrying
// `secret` (sv_logsecret on the server). An empty `secret` accepts only
// packets sent without one.
bool unwrap_packet(const char* data, std::size_t size, const std::string& secret, std::string& lineOut);

// One log line, with or without the "L 11/02/2026 - 20:15:01: " in front.
Event parse_line(const std::string& line);

// "STEAM_1:0:12345" or "[U:1:24690]" as a 64-bit Steam id; 0 for anything else.
unsigned long long steam_id_from(const std::string& text);

}  // namespace cs::duel_log
