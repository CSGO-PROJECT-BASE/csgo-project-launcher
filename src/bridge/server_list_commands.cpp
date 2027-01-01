// ---------------------------------------------------------------------------
// The Servers tab on the Play page: "servers/...".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

#include "csgo_project/fps_share.hpp"

namespace cs {
namespace bridge {

namespace {

// -- The server list on the Play page (22 Oct 2026) ---------------------------
//
// One row of the host's public "servers" answer:
//   id \t label \t kind \t state \t map \t humans \t maxPlayers \t scoreKnown
//      \t scoreA \t scoreB \t connect \t mode \t teamsNamed \t nameA \t nameB
// nameA / nameB (11 Nov 2026): the two teams' names when teamsNamed is 1
// ("Team <captain>" in matchmaking); a host older than that sends none.
// teamsNamed (25 Oct 2026) says whether the two scores are Team A's and
// Team B's (0: the higher is first). A host older than that sends none, and
// its two scores are CT then T, which is why they are only called Team A and
// B when teamsNamed is 1.
// kind is "casual" or "match"; state is "casual", "free", "match" or
// "offline". mode (25 Oct 2026) is "casual" or "deathmatch" on a casual row;
// a host older than that sends none, and the label decides. connect is sent for casual servers only -- a match server's
// address never leaves the host, so nobody can walk into a ranked game from
// the list. Read by index, and a short row reads its missing tail as empty
// (mmproto::split drops a trailing empty field; see admin/servers).
struct PublicServer {
    std::string id;
    std::string label;
    std::string kind;
    std::string state;
    std::string mapRaw;
    long long humans = 0;
    long long maxPlayers = 0;
    bool scoreKnown = false;
    long long scoreA = 0;
    long long scoreB = 0;
    std::string connect;
    std::string mode;  // casual rows: "casual" or "deathmatch"
    bool teamsNamed = false;
    std::string nameA;  // match rows with teamsNamed: the teams' names (11 Nov 2026)
    std::string nameB;

    bool full() const { return maxPlayers > 0 && humans >= maxPlayers; }
    bool joinable() const
    {
        return kind == "casual" && state != "offline" && !connect.empty() && !full();
    }
};

// Reads the server list from the host's answer.
std::vector<PublicServer> parse_public_servers(const mmproto::Fields& values)
{
    const auto field = [](const std::vector<std::string>& parts, std::size_t index) -> std::string {
        return index < parts.size() ? parts[index] : std::string();
    };
    std::vector<PublicServer> servers;
    const auto countIt = values.find("serverCount");
    const int count = countIt == values.end() ? 0 : std::atoi(countIt->second.c_str());
    for (int index = 0; index < count; ++index) {
        const auto entry = values.find("server" + std::to_string(index));
        if (entry == values.end()) {
            continue;
        }
        const std::vector<std::string> parts = mmproto::split(entry->second, '\t');
        PublicServer server;
        server.id = field(parts, 0);
        if (server.id.empty()) {
            continue;
        }
        server.label = field(parts, 1);
        server.kind = field(parts, 2) == "casual" ? "casual" : "match";
        server.state = field(parts, 3);
        if (server.state != "casual" && server.state != "free" && server.state != "match") {
            server.state = "offline";
        }
        server.mapRaw = field(parts, 4);
        server.humans = std::strtoll(field(parts, 5).c_str(), nullptr, 10);
        server.maxPlayers = std::strtoll(field(parts, 6).c_str(), nullptr, 10);
        server.scoreKnown = field(parts, 7) == "1";
        server.scoreA = std::strtoll(field(parts, 8).c_str(), nullptr, 10);
        server.scoreB = std::strtoll(field(parts, 9).c_str(), nullptr, 10);
        server.connect = server.kind == "casual" ? trim_copy(field(parts, 10)) : std::string();
        if (server.kind == "match") {
            server.teamsNamed = field(parts, 12) == "1";
            if (server.teamsNamed) {
                server.nameA = trim_copy(field(parts, 13));
                server.nameB = trim_copy(field(parts, 14));
            }
        }
        if (server.kind == "casual") {
            std::string said = trim_copy(field(parts, 11));
            if (said != "deathmatch" && said != "casual" && said != "fun") {
                std::string name = server.label;
                for (char& c : name) {
                    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                }
                said = (name.find("deathmatch") != std::string::npos || name.rfind("dm", 0) == 0 ||
                        name.find(" dm") != std::string::npos)
                           ? "deathmatch"
                           : "casual";
            }
            server.mode = said;
        }
        servers.push_back(std::move(server));
    }
    return servers;
}

// "Unknown matchmaking action" is the host saying it is older than this
// launcher; anything else is passed on as the host's own words.
std::string public_servers_error(const std::string& error)
{
    if (error.find("Unknown matchmaking action") != std::string::npos) {
        return "The server list needs a newer matchmaking host. It appears here once the host "
               "has been updated.";
    }
    return error.empty() ? std::string("The matchmaking host did not answer.") : error;
}

}  // namespace

// Registers the commands for the server list on the Play page.
void register_server_list_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    GameProcess& game = context.game;
    MatchmakingSession& matchmaking = context.matchmaking;

    // -- The server list on the Play page (22 Oct 2026) -----------------------
    dispatcher.register_command("servers/list", Thread::Background,
        [&matchmaking](const json::Value&, Responder responder) {
            mmproto::Fields values;
            std::string error;
            if (!matchmaking.raw_post("servers", std::string(), values, error)) {
                responder.fail(public_servers_error(error));
                return;
            }
            const auto number = [&values](const std::string& key) -> long long {
                const auto found = values.find(key);
                return found == values.end() ? 0 : std::strtoll(found->second.c_str(), nullptr, 10);
            };
            json::Value result = json::Value::object();
            result.set("polledAt", number("polledAt"));
            result.set("sweepSeconds", number("sweepSeconds"));
            json::Value rows = json::Value::array();
            for (const PublicServer& server : parse_public_servers(values)) {
                json::Value row = json::Value::object();
                row.set("id", server.id);
                row.set("label", server.label);
                row.set("kind", server.kind);
                row.set("mode", server.mode);
                row.set("state", server.state);
                row.set("mapRaw", server.mapRaw);
                row.set("map", pretty_map_name(server.mapRaw));
                row.set("art", map_art_file(server.mapRaw));
                row.set("humans", server.humans);
                row.set("maxPlayers", server.maxPlayers);
                row.set("scoreKnown", server.scoreKnown);
                row.set("scoreA", server.scoreA);
                row.set("scoreB", server.scoreB);
                row.set("teamsNamed", server.teamsNamed);
                row.set("teamAName", server.nameA);
                row.set("teamBName", server.nameB);
                row.set("joinable", server.joinable());
                rows.push_back(std::move(row));
            }
            result.set("servers", std::move(rows));
            responder.ok(std::move(result));
        });

    // Joins a casual server from the list. The address is looked up again on
    // the host by id, so the page can only ever send a player to a server the
    // host itself lists as casual. Joining while queueing is allowed -- the
    // ready check still comes up in the launcher -- but not while a match
    // needs this player: a ready check, a map ban, or the map changing.
    dispatcher.register_command("servers/join", Thread::Background,
        [&host, &game, &matchmaking](const json::Value& params, Responder responder) {
            const std::string id = trim_copy(params["id"].as_string());
            if (id.empty()) {
                responder.fail("No server was named.");
                return;
            }
            const mmproto::MatchmakingSnapshot snapshot = matchmaking.matchmaking();
            if (snapshot.ready_check()) {
                responder.fail("A match is waiting for you to accept it.");
                return;
            }
            if (snapshot.phase == "veto" || snapshot.phase == "changing_map") {
                responder.fail("Your match is about to start. Finish the map ban first.");
                return;
            }

            mmproto::Fields values;
            std::string error;
            if (!matchmaking.raw_post("servers", std::string(), values, error)) {
                responder.fail(public_servers_error(error));
                return;
            }
            const std::vector<PublicServer> servers = parse_public_servers(values);
            const auto found = std::find_if(servers.begin(), servers.end(),
                                            [&id](const PublicServer& server) { return server.id == id; });
            if (found == servers.end()) {
                responder.fail("That server is no longer on the list.");
                return;
            }
            if (found->kind != "casual") {
                responder.fail("Match servers can only be joined through matchmaking.");
                return;
            }
            if (found->state == "offline" || found->connect.empty()) {
                responder.fail("That server is not answering right now.");
                return;
            }
            if (found->full()) {
                responder.fail("That server is full.");
                return;
            }
            const std::string& connect = found->connect;
            const std::string name = found->label.empty() ? connect : found->label;
            join_server_in_game(host, game, connect, name, std::move(responder));
        });
}

}  // namespace bridge
}  // namespace cs
