#pragma once

// Connection quality to the game servers, measured from the player's PC
// before they search: the Play screen shows "34 ms, no packet loss".
//
// Each server is asked a few times with the normal Source server query
// (A2S_INFO over UDP, the same question the server browser asks), and the
// time to each answer is the round trip. Handles the challenge step newer
// servers use. Nothing is sent that a server browser would not send.
// When the server query gets no answer (our servers do not answer it), an
// ordinary network ping to the machine is used, then the time to open a
// connection to the game port.

#include <string>
#include <vector>

namespace cs {

struct ServerPing {
    std::string address;  // ip:port
    int bestMs = -1;      // fastest answer; -1 when none came back
    int averageMs = -1;   // average of the answers that came back
    int sent = 0;
    int answered = 0;
    std::string method;  // the way the fastest answer came: "server query", "network ping" or "connection"
    std::string silent;  // the ways that got no answer at all, for the launcher log
};

std::vector<ServerPing> ping_game_servers(const std::vector<std::string>& addresses, int probes = 3,
                                          int timeoutMs = 800, bool onlyServerQuery = false);

}  // namespace cs
