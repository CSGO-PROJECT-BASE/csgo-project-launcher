// ---------------------------------------------------------------------------
// Getting a game server ready for a match: choosing it, changing its map, its match config, and
// watching who is on it.
//
// Split out of matchmaking_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "matchmaking_service_internal.hpp"
#include "matchmaking_service_rcon.hpp"

namespace cs {

namespace {

// The server browser takes a server name of up to 63 bytes.
constexpr std::size_t kServerNameBytes = 63;

// The game server's name in the server browser and in game:
// ".gg/your-invite | <MODE> - <match id>". The plugin sets the same thing
// itself from the "kind" key; this copy is for an older plugin.
std::string game_server_name(const std::string& kind, const std::string& matchId)
{
    return utf8_cut(".gg/your-invite | " + kind + " - " + matchId, kServerNameBytes);
}

// Diagnostic-only A2S_INFO ping over UDP ("ip[:port]", default 27015). RCON
// runs on TCP; when the TCP connect fails this tells apart "server offline"
// from "server up but RCON not listening" (missing -usercon / TCP firewalled).
bool game_server_answers_a2s(const std::string& address)
{
    std::string host = address;
    std::string port = "27015";
    if (const std::size_t colon = address.rfind(':'); colon != std::string::npos) {
        host = address.substr(0, colon);
        port = address.substr(colon + 1);
    }

    WSADATA wsaData{};
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        return false;
    }
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;
    addrinfo* addressList = nullptr;
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &addressList) != 0 || addressList == nullptr) {
        WSACleanup();
        return false;
    }

    bool replied = false;
    static const char kQuery[] = "\xFF\xFF\xFF\xFFTSource Engine Query";
    for (addrinfo* entry = addressList; entry != nullptr && !replied; entry = entry->ai_next) {
        const SOCKET socketHandle = socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol);
        if (socketHandle == INVALID_SOCKET) {
            continue;
        }
        const DWORD receiveTimeoutMs = 3000;
        setsockopt(socketHandle, SOL_SOCKET, SO_RCVTIMEO,
                   reinterpret_cast<const char*>(&receiveTimeoutMs), sizeof(receiveTimeoutMs));
        // sizeof includes the trailing '\0' the protocol requires.
        if (sendto(socketHandle, kQuery, static_cast<int>(sizeof(kQuery)), 0,
                   entry->ai_addr, static_cast<int>(entry->ai_addrlen)) != SOCKET_ERROR) {
            char reply[64]{};
            if (answer_within(socketHandle, 3000) && recv(socketHandle, reply, sizeof(reply), 0) > 0) {
                replied = true;  // any answer (info or challenge) proves the server is up
            }
        }
        closesocket(socketHandle);
    }
    freeaddrinfo(addressList);
    WSACleanup();
    return replied;
}

// Parses the human player count from RCON `status` output (a line like
// "players : 2 humans, 0 bots (10/0 max)"). knownOut is false when no count
// could be located — callers should treat such servers as unavailable.
bool server_status_is_empty(const std::string& statusBody, bool& knownOut)
{
    knownOut = false;
    const std::size_t humansPos = statusBody.find("humans");
    if (humansPos == std::string::npos) {
        return false;
    }
    std::size_t end = humansPos;
    while (end > 0 && !std::isdigit(static_cast<unsigned char>(statusBody[end - 1]))) {
        --end;
    }
    std::size_t start = end;
    while (start > 0 && std::isdigit(static_cast<unsigned char>(statusBody[start - 1]))) {
        --start;
    }
    if (start == end) {
        return false;
    }
    knownOut = true;
    try {
        return std::stoi(statusBody.substr(start, end - start)) == 0;
    } catch (...) {
        knownOut = false;
        return false;
    }
}

// Parses the current map from RCON `status` output (a line like
// "map     : de_mirage at: 0 x, 0 y, 0 z"). Empty when not found.
std::string server_status_map(const std::string& statusBody)
{
    std::istringstream stream(statusBody);
    std::string line;
    while (std::getline(stream, line)) {
        const std::string entry = trim(line);
        if (entry.rfind("map", 0) != 0) {
            continue;
        }
        std::size_t pos = 3;
        while (pos < entry.size() && (entry[pos] == ' ' || entry[pos] == '\t')) {
            ++pos;
        }
        if (pos >= entry.size() || entry[pos] != ':') {
            continue;
        }
        ++pos;
        while (pos < entry.size() && (entry[pos] == ' ' || entry[pos] == '\t')) {
            ++pos;
        }
        std::size_t end = pos;
        while (end < entry.size() && !std::isspace(static_cast<unsigned char>(entry[end]))) {
            ++end;
        }
        if (end > pos) {
            return entry.substr(pos, end - pos);
        }
    }
    return std::string();
}

// Steam64 ids of the humans connected to a server, parsed from RCON `status`
// player rows (lines starting with '#').
std::vector<std::string> server_status_steam_ids(const std::string& statusBody)
{
    std::vector<std::string> ids;
    std::istringstream stream(statusBody);
    std::string line;
    while (std::getline(stream, line)) {
        const std::string entry = trim(line);
        if (entry.empty() || entry[0] != '#') {
            continue;
        }
        std::istringstream tokens(entry);
        std::string token;
        while (tokens >> token) {
            const std::string steamId = status_uniqueid_to_steam64(token);
            if (!steamId.empty()) {
                ids.push_back(steamId);
                break;
            }
        }
    }
    return ids;
}

// Those of them who are in the game: the state at the end of their line is
// "active". Somebody still on the loading screen is "connecting" or
// "spawning". A line with no state counts as in.
std::vector<std::string> server_status_ids_in_game(const std::string& statusBody)
{
    std::vector<std::string> ids;
    std::istringstream stream(statusBody);
    std::string line;
    while (std::getline(stream, line)) {
        const std::string entry = trim(line);
        if (entry.empty() || entry[0] != '#') {
            continue;
        }
        const std::size_t lastQuote = entry.rfind('"');
        std::istringstream tokens(lastQuote == std::string::npos ? entry : entry.substr(lastQuote + 1));
        std::string token;
        std::string steamId;
        while (steamId.empty() && tokens >> token) {
            steamId = status_uniqueid_to_steam64(token);
        }
        std::string connected;
        std::string ping;
        std::string loss;
        std::string state;
        tokens >> connected >> ping >> loss >> state;
        if (!steamId.empty() && (state.empty() || state == "active")) {
            ids.push_back(steamId);
        }
    }
    return ids;
}

// The server's own name, from the `hostname:` line of RCON `status`.
std::string server_status_hostname(const std::string& statusBody)
{
    std::istringstream stream(statusBody);
    std::string line;
    while (std::getline(stream, line)) {
        const std::string entry = trim(line);
        if (entry.rfind("hostname", 0) != 0) {
            continue;
        }
        const std::size_t colon = entry.find(':');
        if (colon == std::string::npos) {
            continue;
        }
        return trim(entry.substr(colon + 1));
    }
    return std::string();
}

// The three numbers on the `players :` line:
//   "players : 7 humans, 0 bots (10/0 max)"
// Anything it cannot find is left as it was, so a server that words the line
// differently degrades to zeroes rather than to nonsense.
void server_status_counts(const std::string& statusBody, int& humansOut, int& botsOut,
                          int& maxOut)
{
    std::istringstream stream(statusBody);
    std::string line;
    while (std::getline(stream, line)) {
        const std::string entry = trim(line);
        if (entry.rfind("players", 0) != 0 || entry.find("humans") == std::string::npos) {
            continue;
        }
        // Pull the numbers out in order: humans, bots, then the first number
        // inside the bracketed maximum.
        std::vector<int> numbers;
        for (std::size_t i = 0; i < entry.size();) {
            if (!std::isdigit(static_cast<unsigned char>(entry[i]))) {
                ++i;
                continue;
            }
            std::size_t end = i;
            while (end < entry.size() && std::isdigit(static_cast<unsigned char>(entry[end]))) {
                ++end;
            }
            try {
                numbers.push_back(std::stoi(entry.substr(i, end - i)));
            } catch (...) {
                // A count too large to be one. Ignored rather than fatal.
            }
            i = end;
        }
        if (numbers.size() > 0) humansOut = numbers[0];
        if (numbers.size() > 1) botsOut = numbers[1];
        if (numbers.size() > 2) maxOut = numbers[2];
        return;
    }
}

// The player rows of RCON `status`, with the names and pings the presence
// probe's id-only parser threw away.
//
// A CS:GO row looks like:
//   # 12 3 "SomePlayer" STEAM_1:0:12345 08:41 47 0 active 196608
// The name is quoted, which is the only reliable anchor -- it can contain
// spaces, digits and whatever else survived the server's own sanitiser -- so
// the parse is: everything between the first and LAST quote on the line is the
// name, and the tokens after it are uniqueid, connected, ping, loss, state.
// A row that has no quotes at all (an unusual build, a bot line) still yields
// its steam id through the same token scan the probe has always used.
std::vector<MatchmakingService::ServerPlayerView> server_status_players(const std::string& statusBody)
{
    std::vector<MatchmakingService::ServerPlayerView> players;
    std::istringstream stream(statusBody);
    std::string line;
    while (std::getline(stream, line)) {
        const std::string entry = trim(line);
        if (entry.empty() || entry[0] != '#') {
            continue;
        }
        // "# userid name" is a header row on some builds, not a player.
        if (entry.rfind("# userid", 0) == 0) {
            continue;
        }
        MatchmakingService::ServerPlayerView player;
        const std::size_t firstQuote = entry.find('"');
        const std::size_t lastQuote = entry.rfind('"');
        std::string rest = entry;
        if (firstQuote != std::string::npos && lastQuote > firstQuote) {
            player.name = entry.substr(firstQuote + 1, lastQuote - firstQuote - 1);
            rest = entry.substr(lastQuote + 1);
        }
        std::istringstream tokens(rest);
        std::string token;
        int afterId = 0;
        bool haveId = false;
        while (tokens >> token) {
            if (!haveId) {
                const std::string steamId = status_uniqueid_to_steam64(token);
                if (!steamId.empty()) {
                    player.steamId = steamId;
                    haveId = true;
                }
                continue;
            }
            // uniqueid, connected ("08:41"), ping, loss, state. The ping is
            // the second token after the id.
            ++afterId;
            if (afterId == 2) {
                try {
                    player.ping = std::stoi(token);
                } catch (...) {
                    player.ping = 0;
                }
                break;
            }
        }
        if (player.name.empty() && player.steamId.empty()) {
            continue;  // nothing identifiable on this line
        }
        players.push_back(std::move(player));
    }
    return players;
}

// The community plugin's scoreboard, parsed out of an RCON reply.
//
// The reply is console output, so it can carry an echo of the command and a
// line of plugin chatter around the payload; the JSON is located by its outer
// braces rather than by assuming the whole body is the answer. Anything that
// is not a single well-formed object -- including the "Unknown command"
// a server whose plugin predates this gives -- reports false, and the caller
// keeps whatever `status` told it.
bool parse_plugin_scoreboard(const std::string& body, MatchmakingService::ServerView& viewInOut)
{
    const std::size_t open = body.find('{');
    const std::size_t close = body.rfind('}');
    if (open == std::string::npos || close == std::string::npos || close <= open) {
        return false;
    }
    std::string parseError;
    const json::Value root = json::parse(body.substr(open, close - open + 1), parseError);
    if (!root.is_object() || !root["players"].is_array()) {
        return false;
    }

    if (root["map"].is_string() && !root["map"].as_string().empty()) {
        viewInOut.map = root["map"].as_string();
    }
    const json::Value& score = root["score"];
    if (score.is_object() && (score.has("ct") || score.has("t"))) {
        viewInOut.scoreCt = static_cast<int>(score["ct"].as_integer(0));
        viewInOut.scoreT = static_cast<int>(score["t"].as_integer(0));
        viewInOut.scoreKnown = true;
    }

    // Merged onto the `status` rows by steam id rather than replacing them:
    // `status` is the engine's own answer about who is connected, and a plugin
    // that misses somebody (mid-connect, say) must not make them disappear.
    // A scoreboard entry with no matching status row is appended, because the
    // opposite miss is just as possible.
    for (const json::Value& entry : root["players"].items()) {
        const std::string id = entry["id"].as_string();
        MatchmakingService::ServerPlayerView* target = nullptr;
        for (MatchmakingService::ServerPlayerView& player : viewInOut.players) {
            if (!id.empty() && player.steamId == id) {
                target = &player;
                break;
            }
        }
        if (target == nullptr) {
            viewInOut.players.push_back(MatchmakingService::ServerPlayerView{});
            target = &viewInOut.players.back();
            target->steamId = id;
        }
        if (target->name.empty()) {
            target->name = entry["name"].as_string();
        }
        target->team = static_cast<int>(entry["team"].as_integer(0));
        target->kills = static_cast<int>(entry["kills"].as_integer(0));
        target->deaths = static_cast<int>(entry["deaths"].as_integer(0));
        target->statsKnown = true;
        // -1 stays -1. A plugin that scores only some players is the normal
        // case while a match is warming up, and defaulting the rest to 0 would
        // report "looked at, nothing found" about players nobody looked at.
        if (entry.has("suspicion")) {
            const int raw = static_cast<int>(entry["suspicion"].as_integer(-1));
            target->suspicion = raw < 0 ? -1 : (raw > 100 ? 100 : raw);
        }
        target->suspicionReason = entry["why"].as_string();
    }

    // 23 Dec 2026: results and drops that have not reached the host. An older
    // plugin says nothing, and that stays -1.
    viewInOut.waitingForHost = static_cast<int>(root["waiting"].as_integer(-1));
    viewInOut.notSent = static_cast<int>(root["notSent"].as_integer(-1));

    viewInOut.pluginAnswered = true;
    return true;
}

// Worst first, then by what is left when nothing has been scored.
//
// Three keys in order: scored players above unscored ones, higher suspicion
// first, then more kills. The last key is not a judgement -- it is simply the
// order a scoreboard is normally read in, so a server whose plugin has not
// answered still looks like a scoreboard rather than like a random list.
void sort_players_by_suspicion(std::vector<MatchmakingService::ServerPlayerView>& players)
{
    std::stable_sort(players.begin(), players.end(),
        [](const MatchmakingService::ServerPlayerView& a,
           const MatchmakingService::ServerPlayerView& b) {
            const bool aScored = a.suspicion >= 0;
            const bool bScored = b.suspicion >= 0;
            if (aScored != bScored) return aScored;
            if (aScored && a.suspicion != b.suspicion) return a.suspicion > b.suspicion;
            if (a.kills != b.kills) return a.kills > b.kills;
            return a.name < b.name;
        });
}

}  // namespace

// Allocates an empty/idle game server from the pool to the lobby on a detached
// worker: candidates are servers not assigned to another live lobby; with an
// RCON password each candidate is probed via "status" and only picked when it
// has zero human players (protects servers whose lobby record was already
// garbage-collected mid-match).
void MatchmakingService::start_server_allocation_locked(Lobby& lobby)
{
    if (lobby.serverAllocationPending || !lobby.serverConnect.empty()) {
        return;
    }
    if (servers_.empty()) {
        log("MM: lobby " + lobby.lobbyId + " - no game servers configured (add server=<ip:port> lines to "
            "csgo_project_matchmaking.cfg); the CONNECT button will stay disabled.");
        return;
    }

    // Candidates: pool entries not already assigned to another live lobby.
    // A lobby record disappearing (GC 5 min after complete) releases the
    // reservation; the idle probe below protects servers whose match is
    // still running at that point (humans connected => skipped).
    std::vector<GameServer> candidates;
    for (const GameServer& server : servers_) {
        bool assigned = false;
        for (const auto& [otherId, other] : lobbiesById_) {
            if (other->phase == "complete" || other->phase == "failed") {
                continue;  // finished lobby: release the seat now instead of at GC
            }
            if (other->serverConnect == server.connect && otherId != lobby.lobbyId) {
                assigned = true;
                break;
            }
        }
        if (!assigned) {
            candidates.push_back(server);
        }
    }
    // 18 Nov 2026: spread matches over the servers. The probe below takes the
    // first empty server it finds, and the list was always in the cfg's order,
    // so nearly every match went to server 1. Now the free servers are tried in
    // a random order, with any server whose match ended in the last
    // server_rest_seconds tried last -- so it gets time to finish its
    // recording, demo upload and match analysis -- unless it is the only one.
    if (candidates.size() > 1) {
        static std::mt19937 shuffleEngine{std::random_device{}()};
        std::shuffle(candidates.begin(), candidates.end(), shuffleEngine);
        if (serverRestSeconds_ > 0) {
            const long long now = now_epoch_seconds();
            std::stable_partition(candidates.begin(), candidates.end(), [&](const GameServer& server) {
                const auto freed = serverLastFreedAt_.find(server.connect);
                return freed == serverLastFreedAt_.end() || now - freed->second >= serverRestSeconds_;
            });
        }
    }
    // 9 Dec 2026: the lent deathmatch server is the last resort, behind every
    // real match server, so a match server that frees up meanwhile wins.
    const std::string lentConnect = lentDm_.active ? lentDm_.server.connect : std::string();
    if (!lentConnect.empty() && candidates.size() > 1) {
        std::stable_partition(candidates.begin(), candidates.end(),
                              [&](const GameServer& server) { return server.connect != lentConnect; });
    }
    if (candidates.empty()) {
        log("MM: lobby " + lobby.lobbyId + " - all " + std::to_string(servers_.size()) +
            " game servers are reserved by other lobbies; no server assigned (retrying when the veto completes).");
        if (lobby.configPushPending) {
            lobby.configPushPending = false;
            finalize_match_locked(lobby, "every game server is in use by another match.");
        }
        return;
    }

    lobby.serverAllocationPending = true;
    const std::string lobbyId = lobby.lobbyId;
    const std::string password = rconPassword_;
    spawn_worker("mm-server-allocation", [this, lobbyId, password, candidates, lentConnect]() {
        bool lentTooOld = false;  // the lent deathmatch server's plugin cannot be lent
        // Probe candidates for a genuinely empty server (no lock held during
        // network I/O). Without an RCON password we cannot probe, so the
        // first unreserved server wins.
        GameServer chosen{};
        bool found = false;
        for (const GameServer& server : candidates) {
            if (!running_.load()) {
                return;  // the host is closing: do not try the rest
            }
            if (password.empty()) {
                chosen = server;
                found = true;
                break;
            }
            std::string status;
            std::string error;
            const std::string rconTarget = server.rcon.empty() ? server.connect : server.rcon;
            bool queried = send_rcon_query(rconTarget, password, "status", status, error);
            if (!queried) {
                // srcds drops/ignores RCON briefly around level changes - retry once.
                pause_unless_stopping(2000);
                queried = send_rcon_query(rconTarget, password, "status", status, error);
            }
            if (!queried && !running_.load()) {
                return;  // cut short, which says nothing about that server
            }
            if (!queried) {
                // Explain WHICH half is broken: RCON is TCP, the game is UDP.
                const bool gameUp = game_server_answers_a2s(server.connect);
                if (gameUp) {
                    log("MM: server " + server.connect + " probe failed (" + error +
                        ") - the game server IS running (answers UDP queries) but its RCON TCP port is closed. "
                        "Fix on that box: launch srcds with -usercon and allow the RCON port over TCP in the "
                        "firewall (RCON uses TCP, not UDP). Skipping.");
                } else {
                    log("MM: server " + server.connect + " probe failed (" + error +
                        ") - no reply on UDP either; the game server looks offline or fully firewalled. Skipping.");
                }
                continue;
            }
            bool known = false;
            const bool empty = server_status_is_empty(status, known);
            if (!known) {
                log("MM: server " + server.connect + " status output not parseable - skipping. First bytes: " +
                    status.substr(0, 200));
                continue;
            }
            // 9 Dec 2026: the lent deathmatch server, still running deathmatch.
            // Players warming up on it do not stop it being used: the plugin
            // tells them a match is coming and switches the server over when
            // the match loads. Its plugin must know csgop_dm_lend.
            if (!lentConnect.empty() && server.connect == lentConnect &&
                server_status_hostname(status).find("| DM") != std::string::npos) {
                std::string reply;
                std::string replyError;
                if (!send_rcon_query(rconTarget, password, "csgop_dm_lend", reply, replyError) ||
                    reply.find("csgop_dm_lend: ready") == std::string::npos) {
                    log("MM: the deathmatch server " + server.connect +
                        " cannot be lent for a match - its plugin is too old (no csgop_dm_lend). "
                        "Not trying again for an hour.");
                    lentTooOld = true;
                    continue;
                }
                chosen = server;
                found = true;
                break;
            }
            if (!empty) {
                log("MM: server " + server.connect + " has players connected - skipping.");
                continue;
            }
            chosen = server;
            found = true;
            break;
        }

        if (!running_.load()) {
            return;
        }
        StateLock lock(*this);
        if (lentTooOld) {
            dmLendBlockedUntil_ = now_epoch_seconds() + 3600;
        }
        const auto it = lobbiesById_.find(lobbyId);
        if (it == lobbiesById_.end()) {
            return;
        }
        Lobby& target = *it->second;
        target.serverAllocationPending = false;
        if (!found) {
            log("MM: lobby " + lobbyId + " - no empty/idle game server available right now" +
                std::string(target.phase == "veto" ? "; retrying when the veto completes." : "."));
            if (target.configPushPending) {
                target.configPushPending = false;
                finalize_match_locked(target,
                                      "no game server in the pool was free -- each one is either offline, "
                                      "still running a match, or not answering RCON.");
            }
            return;
        }
        // Another lobby may have grabbed the same server while we probed.
        for (const auto& [otherId, other] : lobbiesById_) {
            if (other->phase == "complete" || other->phase == "failed") {
                continue;
            }
            if (other->serverConnect == chosen.connect && otherId != lobbyId) {
                log("MM: lobby " + lobbyId + " - server " + chosen.connect +
                    " was taken during allocation; retrying.");
                if (target.configPushPending) {
                    // Veto already finished: re-run allocation (the taken
                    // server is excluded) so the map push is not lost.
                    start_server_allocation_locked(target);
                }
                return;
            }
        }
        target.serverConnect = chosen.connect;
        target.serverRcon = chosen.rcon;
        log("MM: lobby " + lobbyId + " allocated game server " + chosen.connect + ".");
        if (lentDm_.active && chosen.connect == lentDm_.server.connect) {
            lentDm_.used = true;
            log("MM: lobby " + lobbyId + " is on the lent deathmatch server (" + lentDm_.server.label +
                "); it goes back to deathmatch when the match is over.");
        }
        emit_state_nudge(lobbyId, target.phase);
        if (target.configPushPending) {
            target.configPushPending = false;
            push_map_to_game_server_locked(target);
        } else if (!password.empty()) {
            // 8 Nov 2026 (server ready wait): wake the server now, while the
            // players are still on the ready check or the veto. An empty server
            // hibernates and only answers slowly, so waking it here takes that
            // time out of the wait for CONNECT after the veto. Only the
            // hibernation setting is sent: it is safe whenever it lands, unlike
            // csgop_endmatch, which stays with the config push so it can never
            // land after the new match is loaded.
            const std::string wakeAddress = chosen.rcon.empty() ? chosen.connect : chosen.rcon;
            spawn_worker("mm-server-wake", [this, wakeAddress, password, lobbyId]() {
                std::string wakeError;
                if (!send_rcon_command(wakeAddress, password, "sv_hibernate_when_empty 0", wakeError)) {
                    log("MM: lobby " + lobbyId + " - could not wake " + wakeAddress + " early (" + wakeError +
                        "); the config push wakes it instead.");
                }
            });
        }
    });
}

// RCON `csgop_loadmatch_url "<match config URL>"` to the lobby's allocated game
// server when the veto completes: the CS:GO Project SourceMod plugin fetches the
// config, whitelists the roster, kicks everyone else and changes to the decider
// map (detached thread; never blocks requests).
void MatchmakingService::push_map_to_game_server_locked(Lobby& lobby)
{
    const int deciderMap = decider_index(lobby);
    if (deciderMap < 0 || lobby.phase == "complete" || lobby.phase == "failed" || lobby.mapChangeCheckRunning) {
        return;
    }
    if (servers_.empty()) {
        log("MM: lobby " + lobby.lobbyId + " veto complete, but no game servers configured - skipping game server handoff.");
        finalize_match_locked(lobby, "this host has no game servers configured.");
        return;
    }
    if (lobby.serverConnect.empty()) {
        // Allocation still probing, or it found nothing earlier — finish (or
        // retry) and push from the allocation worker once a server is found.
        lobby.configPushPending = true;
        if (lobby.serverAllocationPending) {
            log("MM: lobby " + lobby.lobbyId + " veto complete - waiting for server allocation to finish before the config push.");
        } else {
            log("MM: lobby " + lobby.lobbyId + " veto complete without a server - retrying allocation now.");
            start_server_allocation_locked(lobby);
        }
        return;
    }
    const std::string mapName = engine_map_name(lobby.maps[static_cast<std::size_t>(deciderMap)]);
    if (rconPassword_.empty()) {
        log("MM: lobby " + lobby.lobbyId + " - no rcon_password configured; clients connect to " + lobby.serverConnect +
            " without a match-config push (server must already run " + mapName + " and cannot whitelist the roster).");
        finalize_match_locked(lobby, "map change cannot be pushed or verified without rcon_password.");
        return;
    }

    // The game server fetches the match config from this coordinator over
    // HTTP, so the URL must be reachable from the game server's network.
    const std::string baseUrl = publicBaseUrl_.empty() ? fallbackPublicBaseUrl_ : publicBaseUrl_;
    if (baseUrl.empty()) {
        log("MM: lobby " + lobby.lobbyId + " - cannot push match config: set public_base_url=http://<coordinator ip>:3100 "
            "in csgo_project_matchmaking.cfg (the URL the game server can reach this coordinator on).");
        finalize_match_locked(lobby, "no reachable match-config URL, so no map change was pushed.");
        return;
    }
    if (publicBaseUrl_.empty()) {
        log("MM: lobby " + lobby.lobbyId + " - public_base_url not set; using " + baseUrl +
            " (only reachable for a same-machine game server - set public_base_url for remote servers).");
    }
    const std::string configUrl = baseUrl + "/v1/mm/match_config?lobbyId=" + lobby.lobbyId;
    const std::string command = "csgop_loadmatch_url \"" + configUrl + "\"";
    // The plugin POSTs its event stream (incl. the per-map "map_elo_result"
    // skill-rating payload) to csgop_remote_log_url. The shipped server cfg
    // defaults to 127.0.0.1, which is wrong for a remote game server, so the
    // coordinator points it at itself on every match push.
    const std::string eloUrlCommand = "csgop_remote_log_url \"" + baseUrl + "/v1/elo/event\"";

    const std::string address = lobby.serverRcon.empty() ? lobby.serverConnect : lobby.serverRcon;
    const std::string password = rconPassword_;
    const std::string lobbyId = lobby.lobbyId;
    // 9 Dec 2026: on the lent deathmatch server, csgop_dm_lend 1 first: the
    // plugin then takes the match (it refuses one in deathmatch) and tells the
    // players warming up there. The match load switches it to competitive.
    const std::string lendCommand =
        lentDm_.active && lobby.serverConnect == lentDm_.server.connect ? std::string("csgop_dm_lend 1; ") : std::string();
    lobby.mapChangeCheckRunning = true;
    spawn_worker("mm-map-change", [this, address, password, command, eloUrlCommand, configUrl, mapName, lobbyId, lendCommand]() {
        std::string error;
        // Three set-up commands, sent as one RCON line (8 Nov 2026: was three
        // separate connections, each with its own connect and password check,
        // all of it time the players spent waiting for CONNECT). The server
        // runs the commands of one line in order, before the next line.
        //  - sv_hibernate_when_empty 0: a hibernating empty server stops
        //    running game frames, so the plugin's delayed changelevel timer
        //    never fires and the lobby deadlocks on "changing_map". Changing
        //    the cvar wakes it up (allocation has usually done this already).
        //  - csgop_endmatch: the plugin rejects csgop_loadmatch_url while a match
        //    is loaded, and it restores match state across server restarts.
        //    Allocation only picks servers with 0 humans, so any loaded match
        //    here is stale - clear it before pushing the new one.
        //  - csgop_remote_log_url: see eloUrlCommand above.
        std::string setupError;
        if (!send_rcon_command(address, password, lendCommand + "sv_hibernate_when_empty 0; csgop_endmatch; " + eloUrlCommand,
                               setupError)) {
            log("MM: lobby " + lobbyId + " - the set-up commands (wake, csgop_endmatch, csgop_remote_log_url) on " +
                address + " failed (" + setupError +
                ") - continuing with the config push anyway; Elo/match events may not reach the coordinator.");
        }
        const bool ok = send_rcon_command(address, password, command, error);
        log(ok ? "MM: lobby " + lobbyId + " - pushed match config to game server " + address + " (" + configUrl +
                     ") - plugin will whitelist the roster and change to " + mapName + ". Waiting for the server to confirm the map."
               : "MM: lobby " + lobbyId + " - RCON csgop_loadmatch_url failed: " + error +
                     " Still polling the server in case it already runs " + mapName + ".");
        // CONNECT stays locked until the server reports the decider map.
        verify_map_change(lobbyId, address, password, mapName);
    });
}

void MatchmakingService::verify_map_change(const std::string& lobbyId, const std::string& address,
                                           const std::string& password, const std::string& mapName)
{
    // Fallback only: the plugin's server_ready push normally completes the
    // lobby first. Exits as soon as the lobby leaves "changing_map".
    const auto stillWaiting = [this, &lobbyId]() {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = lobbiesById_.find(lobbyId);
        return it != lobbiesById_.end() && it->second->phase == "changing_map";
    };
    // Give the plugin's own delayed changelevel (half a second after the
    // config push on an empty server since 8 Nov 2026, 3s with people on it)
    // a clear head start: an RCON `status` landing mid level-change is
    // exactly when srcds is most fragile, and each poll also echoes a full
    // status block into the server console.
    for (int i = 0; i < 10 && running_.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        if (!stillWaiting()) {
            return;
        }
    }
    // 6 Nov 2026 (the owner: "servers take long to load anyways"): about 5 minutes, was
    // about 2 (22 polls). A map change on the game servers has been seen to take
    // over 2 minutes from the push; that ran the old budget out and failed the
    // lobby, and the plugin's server_ready that came seconds later was ignored.
    constexpr int kAttempts = 58;  // x 5s poll interval + 10s head start = ~5 minute budget
    for (int attempt = 0; attempt < kAttempts && running_.load(); ++attempt) {
        for (int i = 0; i < 5 && running_.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            if (!stillWaiting()) {
                return;
            }
        }
        std::string status;
        std::string error;
        if (!send_rcon_query(address, password, "status", status, error)) {
            continue;  // changelevel drops RCON briefly — keep polling
        }
        const std::string currentMap = server_status_map(status);
        if (currentMap != mapName) {
            continue;
        }
        StateLock lock(*this);
        const auto it = lobbiesById_.find(lobbyId);
        if (it == lobbiesById_.end()) {
            return;
        }
        it->second->mapChangeCheckRunning = false;
        finalize_match_locked(*it->second, "game server " + address + " confirmed the map change to " + mapName + ".");
        return;
    }
    if (!running_.load()) {
        return;
    }
    StateLock lock(*this);
    const auto it = lobbiesById_.find(lobbyId);
    if (it == lobbiesById_.end()) {
        return;
    }
    it->second->mapChangeCheckRunning = false;
    it->second->endReason = "map_change_failed";
    fail_match_locked(*it->second, "game server " + address + " did not confirm the map change to " + mapName +
                                       " within 5 minutes (server request timed out); CONNECT stays locked.");
}

std::string MatchmakingService::build_match_config_locked(const Lobby& lobby, const std::string& extraCvars) const
{
    // "skip_knife" "0": the knife round on the game server decides starting
    // sides. team1/team2 are simply lobby teams 0/1 so the plugin places every
    // connecting player on the team they vetoed with. Their "name" is the
    // lobby's team name: "Team <captain>" in matchmaking (11 Nov 2026), the
    // real team name in League and the Major, the cup's own name in
    // the Weekly Cup.
    const int deciderMap = decider_index(lobby);
    const std::string mapName =
        deciderMap >= 0 ? engine_map_name(lobby.maps[static_cast<std::size_t>(deciderMap)]) : std::string("de_mirage");
    const std::size_t playersPerTeam =
        std::max(lobby.teams[0].players.size(), lobby.teams[1].players.size());

    // The Weekly Cup's final (25 Oct 2026) is a best of three: the plugin
    // plays every map in the list in order as one series.
    const bool cupSeries = lobby.cup && lobby.maps.size() > 1;
    // A Major best of 3 (10 Nov 2026): the picks, then the map left over.
    const bool majorSeries = lobby.seriesOrder.size() > 1;
    // The mode as the server's name shows it (11 Nov 2026).
    const std::string serverKind = lobby.major                ? "MAJOR"
                                   : !lobby.teamIds[0].empty() ? "LEAGUE"
                                   : lobby.cup                 ? "CUP"
                                   : lobby.mode == "wingman"   ? "WM"
                                   // 6 Dec 2026: a smaller match from the stuck
                                   // queue fallback shows its real size.
                                   : (playersPerTeam > 0 && playersPerTeam < 5)
                                       ? std::to_string(playersPerTeam) + "v" + std::to_string(playersPerTeam)
                                       : "5v5";
    std::ostringstream out;
    out << "\"Match\"\n{\n"
        << "  \"matchid\"          \"" << kv_escape(lobby.lobbyId) << "\"\n"
        << "  \"num_maps\"         \"" << (majorSeries ? lobby.seriesOrder.size() : cupSeries ? lobby.maps.size() : 1) << "\"\n"
        << "  \"players_per_team\" \"" << playersPerTeam << "\"\n"
        << "  \"mode\"             \"" << (lobby.mode == "wingman" ? "wingman" : "competitive") << "\"\n"
        << "  \"team_match\"       \"" << (lobby.teamIds[0].empty() ? 0 : 1) << "\"\n"
        // 11 Nov 2026: what the plugin puts in the server's name
        // (".gg/your-invite | 5v5 - <match id>"). An older
        // plugin ignores it and uses the hostname under "cvars" below.
        << "  \"kind\"             \"" << serverKind << "\"\n"
        << "  \"skip_veto\"        \"1\"\n"
        << "  \"skip_knife\"       \"0\"\n";
    // Instant-ready push: the plugin calls this URL the moment it is set up
    // on the decider map, so CONNECT unlocks without waiting for the slower
    // RCON status poll (which stays as a fallback).
    const std::string readyBaseUrl = publicBaseUrl_.empty() ? fallbackPublicBaseUrl_ : publicBaseUrl_;
    if (!readyBaseUrl.empty()) {
        out << "  \"ready_url\"        \""
            << kv_escape(readyBaseUrl + "/v1/mm/server_ready?lobbyId=" + lobby.lobbyId) << "\"\n";
        // The mirror of ready_url: the plugin GETs this the moment its 5-minute
        // connect countdown expires without every player connecting and readying
        // up. It tells the coordinator to tear the lobby down so the players it
        // is kicking off the game server are also dropped back to idle here,
        // rather than left staring at a CONNECT button for a match that is gone.
        out << "  \"abort_url\"        \""
            << kv_escape(readyBaseUrl + "/v1/mm/match_start_failed?lobbyId=" + lobby.lobbyId) << "\"\n";
        // The other end of the match. A plugin that GETs this when the map
        // ends -- played out or surrendered -- releases the lobby the instant
        // it happens. Optional: the Elo ingest calls the same action for every
        // map_elo_result it receives, and a plugin that ignores this key still
        // gets the lobby released that way. A plugin that does neither falls
        // back to the retention sweep, which is slow by design.
        out << "  \"end_url\"          \""
            << kv_escape(readyBaseUrl + "/v1/mm/match_ended?lobbyId=" + lobby.lobbyId) << "\"\n";
    }
    if (majorSeries) {
        out << "  \"maplist\"\n  {\n";
        for (int index : lobby.seriesOrder) {
            out << "    \"" << engine_map_name(lobby.maps[static_cast<std::size_t>(index)]) << "\" \"\"\n";
        }
        out << "  }\n";
    } else if (cupSeries) {
        out << "  \"maplist\"\n  {\n";
        for (const std::string& map : lobby.maps) {
            out << "    \"" << engine_map_name(map) << "\" \"\"\n";
        }
        out << "  }\n";
    } else {
        out << "  \"maplist\"\n  {\n    \"" << mapName << "\" \"\"\n  }\n";
    }
    for (int slot = 0; slot < 2; ++slot) {
        const Team& team = lobby.teams[static_cast<std::size_t>(slot)];
        out << "  \"team" << (slot + 1) << "\"\n  {\n"
            << "    \"name\"    \"" << kv_escape(team.name) << "\"\n"
            << "    \"captain\" \"" << kv_escape(team.captainId) << "\"\n";
        if (!lobby.teamIds[static_cast<std::size_t>(slot)].empty()) {
            // A League match: "name" above is the team's real name
            // (mp_teamname_*), "tag" becomes every roster player's clan tag,
            // "logo" names the image the launcher installed on every client
            // (mp_teamlogo_*; absent when the team has no logo) and the team
            // id rides along for the log. See docs/TEAM_MODE.md, step 3b.
            out << "    \"tag\"     \"" << kv_escape(lobby.teamTags[static_cast<std::size_t>(slot)]) << "\"\n"
                << "    \"team_id\" \"" << kv_escape(lobby.teamIds[static_cast<std::size_t>(slot)]) << "\"\n";
            if (lobby.teamLogos[static_cast<std::size_t>(slot)]) {
                out << "    \"logo\"    \"cl_" << kv_escape(lobby.teamIds[static_cast<std::size_t>(slot)]) << "\"\n";
            }
        }
        out << "    \"players\"\n    {\n";
        for (const Player& player : team.players) {
            out << "      \"" << kv_escape(player.id) << "\" \"" << kv_escape(player.name) << "\"\n";
        }
        out << "    }\n";
        // Rank tier per player, keyed like "players". The plugin appends it to
        // the forced in-game name ("a player | C1") and colours it in chat. A
        // player still in placements is listed with "" so the plugin knows the
        // roster was tagged and simply has nothing to show for them.
        out << "    \"ranks\"\n    {\n";
        for (const Player& player : team.players) {
            const auto rank = lobby.rankByPlayer.find(player.id);
            out << "      \"" << kv_escape(player.id) << "\" \""
                << kv_escape(rank == lobby.rankByPlayer.end() ? std::string() : rank->second) << "\"\n";
        }
        out << "    }\n  }\n";
    }
    out << "  \"cvars\"\n  {\n    \"hostname\" \""
        << kv_escape(game_server_name(serverKind, lobby.lobbyId)) << "\"\n"
        // What the memberships give at the end of this match, as the host has
        // it set right now (set_match_cvars_provider).
        << extraCvars << "  }\n"
        << "}\n";
    return out.str();
}

// Every ~15s: RCON `status` every pool server on a detached worker and record
// which steam ids are connected — the live "in game" signal behind friend
// presence. No-op without an RCON password.
void MatchmakingService::start_presence_probe_locked()
{
    if (presenceProbeRunning_ || rconPassword_.empty() || (servers_.empty() && casualServers_.empty())) {
        return;
    }
    presenceProbeRunning_ = true;
    const std::string password = rconPassword_;
    std::vector<std::string> targets;
    targets.reserve(servers_.size());
    for (const GameServer& server : servers_) {
        targets.push_back(server.rcon.empty() ? server.connect : server.rcon);
    }
    // The pool as the moderator's view needs to name it. Copied out here, under
    // the lock, so the worker below never touches servers_.
    std::vector<ServerView> shells;
    shells.reserve(servers_.size());
    for (std::size_t index = 0; index < servers_.size(); ++index) {
        ServerView view;
        view.connect = servers_[index].connect;
        view.rcon = targets[index];
        view.label = "Server " + std::to_string(index + 1);
        if (lentDm_.active && view.connect == lentDm_.server.connect) {
            view.label = lentDm_.server.label + " (lent for a match)";  // 9 Dec 2026
        }
        shells.push_back(std::move(view));
    }
    // The casual servers, for the launcher's server list only (22 Oct 2026).
    std::vector<ServerView> casualShells;
    std::vector<std::string> casualPasswords;  // each one's own RCON password, or empty (11 Dec 2026)
    casualShells.reserve(casualServers_.size());
    for (const CasualServer& casual : casualServers_) {
        ServerView view;
        view.connect = casual.connect;
        view.rcon = casual.rcon.empty() ? casual.connect : casual.rcon;
        view.label = casual.label;
        view.mode = casual.mode;
        casualShells.push_back(std::move(view));
        casualPasswords.push_back(casual.rconPassword);
    }
    const long long probeStartedAt = now_epoch_seconds();
    spawn_worker("mm-server-poll", [this, password, targets, shells, casualShells, casualPasswords, probeStartedAt]() {
        // Phase 0 finding: presenceProbeRunning_ was cleared only on the happy
        // path at the very end of this body. Anything that threw on the way --
        // and this does socket I/O and string parsing -- left it true forever,
        // which silently ended presence probing for the life of the process
        // (friends stuck "in game", completed lobbies never collected). Reset
        // it on every exit instead.
        const std::shared_ptr<void> probeFlag(nullptr, [this](void*) {
            std::lock_guard<std::mutex> lock(mutex_);
            presenceProbeRunning_ = false;
        });
        std::unordered_set<std::string> connected;
        std::unordered_set<std::string> inGame;
        std::unordered_set<std::string> polled;
        std::unordered_set<std::string> empty;
        std::vector<ServerView> views = shells;
        for (std::size_t index = 0; index < targets.size(); ++index) {
            const std::string& target = targets[index];
            ServerView& view = views[index];
            std::string status;
            std::string error;
            if (!send_rcon_query(target, password, "status", status, error)) {
                // Unreachable servers still drop out of the matchmaking sets
                // below -- an unanswered probe is not evidence of anything --
                // but the moderator's view keeps the row and says why, because
                // "this server is down" is exactly the thing that page exists
                // to show.
                view.reachable = false;
                view.error = error.empty() ? std::string("No RCON answer.") : error;
                continue;
            }
            polled.insert(target);
            // 9 Dec 2026: a pool server still running deathmatch is the lent
            // deathmatch server before its match loads. Somebody warming up
            // there is not in a game, exactly as on any casual server.
            const bool stillDeathmatch = server_status_hostname(status).find("| DM") != std::string::npos;
            for (const std::string& steamId : server_status_steam_ids(status)) {
                if (!stillDeathmatch) {
                    connected.insert(steamId);
                }
            }
            if (!stillDeathmatch) {
                for (std::string& steamId : server_status_ids_in_game(status)) {
                    inGame.insert(std::move(steamId));
                }
            }
            // The allocator's own emptiness test ("humans : 0"), applied
            // here as well so formation and allocation read one sweep the
            // same way (MM-1). Unparseable status is not empty.
            bool known = false;
            if (server_status_is_empty(status, known) && known) {
                empty.insert(target);
            }

            // Everything from here down is for the admin Servers page only,
            // and nothing above it depends on any of it: a scoreboard command
            // that fails, or a status line this parses badly, cannot change
            // who matchmaking thinks is in a game.
            view.reachable = true;
            view.error.clear();
            view.hostname = server_status_hostname(status);
            view.map = server_status_map(status);
            server_status_counts(status, view.humans, view.bots, view.maxPlayers);
            view.players = server_status_players(status);
            std::string scoreboard;
            std::string scoreboardError;
            if (send_rcon_query(target, password, "sm_cs_scoreboard", scoreboard, scoreboardError)) {
                parse_plugin_scoreboard(scoreboard, view);
            }
            sort_players_by_suspicion(view.players);
        }
        // Casual servers: `status` alone, for the map and the head count. Their
        // players are deliberately left out of `connected` and `empty` -- a
        // casual server is not a match, and nothing in matchmaking may treat
        // somebody warming up on one as being in a game.
        std::vector<ServerView> casualViews = casualShells;
        for (std::size_t slot = 0; slot < casualViews.size(); ++slot) {
            ServerView& view = casualViews[slot];
            const std::string& ownPassword = slot < casualPasswords.size() ? casualPasswords[slot] : std::string();
            std::string status;
            std::string error;
            if (!send_rcon_query(view.rcon, ownPassword.empty() ? password : ownPassword, "status", status, error)) {
                view.reachable = false;
                view.error = error.empty() ? std::string("No RCON answer.") : error;
                continue;
            }
            view.reachable = true;
            view.error.clear();
            view.hostname = server_status_hostname(status);
            view.map = server_status_map(status);
            server_status_counts(status, view.humans, view.bots, view.maxPlayers);
        }
        StateLock lock(*this);
        serverViews_ = std::move(views);
        casualViews_ = std::move(casualViews);
        // 9 Dec 2026: the deathmatch server may have been lent out or put back
        // while this sweep ran. Each list keeps only the servers it holds now.
        {
            const auto inPool = [this](const std::string& connect) {
                return std::any_of(servers_.begin(), servers_.end(),
                                   [&](const GameServer& server) { return server.connect == connect; });
            };
            const auto inCasual = [this](const std::string& connect) {
                return std::any_of(casualServers_.begin(), casualServers_.end(),
                                   [&](const CasualServer& casual) { return casual.connect == connect; });
            };
            serverViews_.erase(std::remove_if(serverViews_.begin(), serverViews_.end(),
                                              [&](const ServerView& view) { return !inPool(view.connect); }),
                               serverViews_.end());
            casualViews_.erase(std::remove_if(casualViews_.begin(), casualViews_.end(),
                                              [&](const ServerView& view) { return !inCasual(view.connect); }),
                               casualViews_.end());
        }
        if (connected != connectedSteamIds_ || empty != presenceEmptyAddresses_) {
            log("MM: presence probe - " + std::to_string(connected.size()) + " player(s) on " +
                std::to_string(polled.size()) + "/" + std::to_string(targets.size()) + " reachable game server(s), " +
                std::to_string(empty.size()) + " of them empty.");
        }
        // A banned player who is on a server anyway: the removal sent at the
        // moment of the ban was lost (a map change drops RCON for a few
        // seconds), or they got back in past an older plugin. Send it again.
        for (const auto& banned : communityBans_) {
            if (connected.count(banned.first) != 0) {
                log("MM: banned player " + banned.first + " is still on a game server - sending the removal again.");
                start_community_ban_worker(banned.first, banned.second);
            }
        }
        connectedSteamIds_ = std::move(connected);
        inGamePreviousSweep_ = std::move(inGameSteamIds_);
        inGameSteamIds_ = std::move(inGame);
        presencePolledAddresses_ = std::move(polled);
        presenceEmptyAddresses_ = std::move(empty);
        presencePollAt_ = now_epoch_seconds();
        presenceSnapshotStartedAt_ = probeStartedAt;
        presenceProbeRunning_ = false;
        // 9 Dec 2026: with a fresh sweep in hand, is the lent deathmatch server
        // ready to go back (or a deathmatch server stuck out of deathmatch)?
        review_lent_deathmatch_locked();
    });
}

}  // namespace cs
