#pragma once

// What the matchmaking host tells the numbers recorder (StatsService).
//
// Kept in its own small header so MatchmakingService can hand these over
// without knowing anything about databases, and StatsService can store them
// without knowing anything about queues.

#include "csgo_project/match_start_rules.hpp"

#include <map>
#include <string>
#include <vector>

namespace cs {

// What one online account was doing in a minute.
//   state   in_match, loading, searching (from the queue itself), or what the
//           launcher said: game (the game is open, not in one of our matches),
//           away (no keyboard or mouse for two minutes), active (the launcher
//           is in front and being used), background (open behind another
//           window), minimised (minimised or in the tray). "unknown" is a
//           launcher too old to say.
//   screen  the launcher screen on show ("home", "play", ...), "" if not known
//   installId  the installer's random id, "" if not known
struct StatsPlayerMinute {
    std::string steamId;
    std::string state;
    std::string screen;
    std::string installId;
    // Best ping to our game servers from the player's PC, and the share of
    // lost answers, from the launcher's last measurement. -1 = not known.
    int pingMs = -1;
    int lossPercent = -1;
    std::string country;  // two letters, "" when not known
};

// One seat of a match that reached the server handoff, when the match record
// ends: did that player ever reach the game server? "Match found but never
// arrived".
//   outcome  played (the match finished), cancelled (called off, usually
//            because players did not connect in time), no_server (no server
//            could take it)
//   known    false when the host cannot see who is on the servers (no RCON
//            password), so "arrived" means nothing
struct StatsMatchArrival {
    std::string lobbyId;
    std::string steamId;
    std::string mode;
    std::string outcome;
    long long handedOverAt = 0;   // when the connect window opened
    bool arrived = false;
    long long arrivedAfterSeconds = -1;
    bool known = true;
    int partySize = 1;
    // 23 Dec 2026: every seat is recorded now, not only those still held at the end.
    bool movedOn = false;   // had already left this lobby when it ended
    int thereAtEnd = -1;    // on the server at the end: 1 yes, 0 no, -1 the host could not tell
};

// One lobby that ended, however far it got, and why (23 Dec 2026).
//   phase    where it was: ready_check, veto, changing_map, complete, failed
//   outcome  played, cancelled, no_server
//   reason   the server's own word when a start failed (match_start_rules.hpp),
//            else ready_expired, declined, launcher_closed, player_left,
//            no_server, map_change_failed, nobody_connected, everyone_left,
//            ceiling, admin_cancel, banned_player, played, other
struct StatsLobbyEnd {
    std::string lobbyId;
    std::string mode;
    std::string phase;
    std::string outcome;
    std::string reason;
    int players = 0;
    int accepted = 0;
    match_start::ServerCount server;
};

// One minute of the community, counted at the end of that minute.
//
// Every online account is in exactly one of idle / searching / loading /
// inMatch, so time spent in each state is simply the number of minutes
// counted in it. "loading" is from the accepted ready check through the map
// ban and the map change; "inMatch" is from the server handoff to the end.
struct StatsMinute {
    long long minuteAt = 0;  // unix seconds, start of the minute
    int online = 0;
    int idle = 0;
    int searching = 0;
    int loading = 0;
    int inMatch = 0;
    int serversBusy = 0;
    int serversTotal = 0;
    bool serversFull = false;
    int teamsSearching = 0;
    int longestWaitSeconds = 0;  // the longest search still running
    // Two-letter country ("--" when the launcher did not say) -> counts.
    struct CountryCounts {
        int online = 0;
        int searching = 0;
        int inMatch = 0;
    };
    std::map<std::string, CountryCounts> byCountry;
    // Mode ("competitive", "wingman", "team") -> counts.
    struct ModeCounts {
        int searching = 0;
        int inMatch = 0;
    };
    std::map<std::string, ModeCounts> byMode;
    // Every account online this minute (Steam ids). Only used to count how
    // many different players were online each day; never stored per minute.
    std::vector<std::string> onlineIds;
    // The same accounts, with what each was doing. Counted by state and screen
    // each minute, and followed player by player to make play sessions.
    std::vector<StatsPlayerMinute> players;
    // Match seats whose match record ended since the last minute.
    std::vector<StatsMatchArrival> arrivals;
    // Lobbies that ended since the last minute, and why.
    std::vector<StatsLobbyEnd> lobbyEnds;
};

// One search that has ended, however it ended.
//   match_found      the map ban started (the ready check was accepted by all)
//   cancelled        the player pressed cancel
//   no_confirm       the "still searching?" prompt was not answered
//   accept_missed    a match was found and this player did not accept it
//   launcher_closed  the launcher stopped answering
//   left_queue       anything else (joined a party that was not searching, ...)
struct StatsSearchEnd {
    std::string steamId;
    std::string mode;
    std::string country;
    std::string outcome;
    long long startedAt = 0;
    long long endedAt = 0;
    int partySize = 1;  // how many searched together (1 = on their own)
};

}  // namespace cs
