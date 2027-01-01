// ---------------------------------------------------------------------------
// Finished matches: "matches/recent", "matches/detail", "matches/analysis", "matches/replay".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

namespace cs {
namespace bridge {

// Registers the commands for old matches.
void register_match_history_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    const auto matchesCache = context.matchesCache;

    // -- match history ------------------------------------------------------

    // The account last read and the match at the top of its list (19 Dec 2026).
    const auto newestMatch = std::make_shared<std::pair<unsigned long long, std::string>>();

    // Recent scored maps, from the Elo host. Thread::Background: blocking GET.
    dispatcher.register_command("matches/recent", Thread::Background,
        [&host, &dispatcher, matchesCache, newestMatch](const json::Value& params, Responder responder) {
            json::Value result = json::Value::object();
            const unsigned long long steamId = host.inventory().status().steamId64;
            if (steamId == 0) {
                result.set("signedIn", false);
                result.set("matches", json::Value::array());
                responder.ok(std::move(result));
                return;
            }

            const std::string cacheKey = std::to_string(steamId);
            // `fresh` skips the cache (28 Sep 2026). The after-match screen
            // asks again every few seconds after a match ends, waiting for
            // the host to score it; a cached "not yet" would hold it back
            // for the cache's whole lifetime. The answer is still stored, so
            // every other page benefits from the read.
            const bool fresh = params["fresh"].as_bool(false);
            if (!fresh && matchesCache->serve(responder, cacheKey)) {
                return;
            }
            std::lock_guard<std::mutex> fetchLock(matchesCache->fetch_mutex());
            if (!fresh && matchesCache->serve(responder, cacheKey)) {
                return;
            }

            const std::string& serviceUrl = host.inventory().configured_service_url();
            const std::string base = serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
            const std::string url = base + "/v1/elo/matches?steamId=" + std::to_string(steamId) +
                                    "&limit=24";

            const HttpResponse response = http_get_url(url, 4000);
            if (!response.success || response.statusCode != 200) {
                // The host's own words first, if it sent any. A refusal from
                // the Elo service carries the real reason -- a missing column,
                // a query that failed -- and reporting "HTTP 503" instead of
                // quoting it is how a one-line schema gap turned into an
                // afternoon of guessing. See parse_service_error.
                //
                // A host with no /v1/elo/matches route at all is still a real
                // deployment, so the fallback says the history is unavailable
                // rather than claiming the player has never played.
                const std::string hostError = parse_service_error(response.body);
                if (!hostError.empty()) {
                    responder.fail(response.statusCode == 404
                        ? hostError
                        : ("Match history is unavailable: " + hostError));
                    return;
                }
                responder.fail(response.errorMessage.empty()
                    ? ("Match history is unavailable (HTTP " + std::to_string(response.statusCode) + ").")
                    : response.errorMessage);
                return;
            }

            const MatchHistory history = parse_match_history(response.body);
            const std::string newestId = history.matches.empty() ? std::string() : history.matches.front().matchId;
            result.set("signedIn", true);

            json::Value stats = json::Value::object();
            stats.set("matches", history.stats.matches);
            stats.set("wins", history.stats.wins);
            stats.set("losses", history.stats.losses);
            stats.set("ties", history.stats.ties);
            // The whole of the totals (28 Sep 2026), so the Home page can
            // draw the profile's playstyle chart from this one cached read
            // instead of the profile's much heavier one.
            stats.set("kills", history.stats.kills);
            stats.set("deaths", history.stats.deaths);
            stats.set("damage", history.stats.damage);
            stats.set("rounds", history.stats.rounds);
            stats.set("headshots", history.stats.headshots);
            stats.set("headshotMatches", history.stats.headshotMatches);
            result.set("stats", std::move(stats));

            // Per map, most played first, with the same friendly names and
            // art the rows below carry. Empty from a host that predates it.
            json::Value mapList = json::Value::array();
            for (const MapTotals& totals : history.maps) {
                json::Value entry = json::Value::object();
                entry.set("map", totals.mapName);
                entry.set("mapLabel", pretty_map_name(totals.mapName));
                entry.set("art", map_art_file(totals.mapName));
                entry.set("games", totals.games);
                entry.set("wins", totals.wins);
                entry.set("losses", totals.losses);
                entry.set("kills", totals.kills);
                entry.set("deaths", totals.deaths);
                entry.set("damage", totals.damage);
                entry.set("rounds", totals.rounds);
                mapList.push_back(std::move(entry));
            }
            result.set("maps", std::move(mapList));
            // Every season this player has scored maps in, for the season
            // picker on the playstyle chart.
            json::Value seasonList = json::Value::array();
            for (const int season : history.seasons) {
                seasonList.push_back(json::Value(static_cast<long long>(season)));
            }
            result.set("seasons", std::move(seasonList));

            json::Value rows = json::Value::array();
            for (const MatchRow& match : history.matches) {
                json::Value row = json::Value::object();
                row.set("matchId", match.matchId);
                row.set("map", match.mapName);
                row.set("mode", match.mode);
                // The friendly name comes from the SAME function the classic
                // launcher prints, so "de_dust2" reads as "Dust 2" on both and
                // a workshop path resolves to its leaf. Deriving it in
                // TypeScript was how "Dust2" got onto the web page.
                row.set("mapLabel", pretty_map_name(match.mapName));
                row.set("art", map_art_file(match.mapName));
                // null, not 0, while the player is in placements -- the Elo
                // host withholds the rating and this passes that through
                // rather than substituting a number that would render as real.
                if (match.ratingKnown) {
                    row.set("eloDelta", match.eloDelta);
                    row.set("eloAfter", match.eloAfter);
                    // Rating a moderator gave back for this map (6 Dec 2026).
                    row.set("givenBack", match.givenBack);
                } else {
                    row.set("eloDelta", json::Value());
                    row.set("eloAfter", json::Value());
                }
                row.set("kills", match.kills);
                row.set("deaths", match.deaths);
                // Per-match damage and headshots: what the profile page's
                // Performance radar is computed from. `damage` was already
                // stored and simply was not on the wire; `headshots` is new
                // (see the elo_history migration in sql/).
                row.set("headshots", match.headshots);
                if (match.mvps >= 0) row.set("mvps", match.mvps);
                row.set("damage", match.damage);
                row.set("roundsWon", match.roundsWon);
                row.set("roundsLost", match.roundsLost);
                row.set("disconnected", match.disconnected);
                row.set("placement", match.placement);
                row.set("timestamp", static_cast<long long>(match.timestamp));
                rows.push_back(std::move(row));
            }
            result.set("matches", std::move(rows));
            matchesCache->store(cacheKey, result);
            // Tell the page when a new match tops the list, before it has the
            // answer, so anything it reads next is worked out afresh. Not for
            // the first read of an account: nothing has changed then.
            // Under the fetch lock above.
            if (newestMatch->first == steamId && newestMatch->second != newestId) {
                dispatcher.emit("matches.changed");
            }
            *newestMatch = {steamId, newestId};
            responder.ok(std::move(result));
        });

    // One map's full scoreboard (GET /v1/elo/match), opened from a row of
    // the history. Passed through as the host answered it -- both sides,
    // every player's line, ratings already placement-hidden per player --
    // with the map's friendly name and art added, as the row has them.
    // The public page for one map (GET /v1/share/match on the host): the
    // link the scoreboard's Share button copies and opens.
    dispatcher.register_command("matches/share-link", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            const std::string matchId = trim_copy(params["matchId"].as_string());
            if (matchId.empty() || matchId.size() > 190) {
                responder.fail("Which match?");
                return;
            }
            const std::string& serviceUrl = host.inventory().configured_service_url();
            const std::string base = serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
            if (base.empty()) {
                responder.fail("This launcher is not connected to a community.");
                return;
            }
            std::string encoded;
            for (const unsigned char c : matchId) {
                if (std::isalnum(c) || c == '-' || c == '_' || c == '.') {
                    encoded.push_back(static_cast<char>(c));
                } else {
                    static const char* const kHex = "0123456789ABCDEF";
                    encoded.push_back('%');
                    encoded.push_back(kHex[c >> 4]);
                    encoded.push_back(kHex[c & 15]);
                }
            }
            json::Value result = json::Value::object();
            result.set("url", base + "/v1/share/match?matchId=" + encoded);
            responder.ok(std::move(result));
        });

    // 4 Oct 2026: match analysis. The figures read out of the match
    // recording (rating, aim, utility, trades, round by round), stored by the
    // host (match_analysis.cpp) and passed through as it answers them. When
    // there is no analysis the answer is {"ok":false,"state":...}, never an
    // error: an old match simply has none, and the page shows nothing.
    dispatcher.register_command("matches/analysis", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            json::Value none = json::Value::object();
            none.set("ok", false);
            none.set("state", "none");
            const std::string matchId = trim_copy(params["matchId"].as_string());
            if (matchId.empty() || matchId.size() > 190) {
                responder.fail("Which match?");
                return;
            }
            const std::string& serviceUrl = host.inventory().configured_service_url();
            const std::string base = serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
            if (base.empty()) {
                responder.ok(std::move(none));
                return;
            }
            std::string encoded;
            for (const unsigned char c : matchId) {
                if (std::isalnum(c) || c == '-' || c == '_' || c == '.') {
                    encoded.push_back(static_cast<char>(c));
                } else {
                    static const char* const kHex = "0123456789ABCDEF";
                    encoded.push_back('%');
                    encoded.push_back(kHex[c >> 4]);
                    encoded.push_back(kHex[c & 15]);
                }
            }
            const HttpResponse response = http_get_url(base + "/v1/stats/analysis?matchId=" + encoded, 8000);
            if (!response.success || response.statusCode != 200) {
                responder.ok(std::move(none));  // an older host has no such route
                return;
            }
            std::string parseError;
            json::Value payload = json::parse(response.body, parseError);
            if (!parseError.empty() || !payload.is_object()) {
                responder.ok(std::move(none));
                return;
            }
            responder.ok(std::move(payload));
        });

    // The 2D replay of one map: where everybody was, four times a second.
    // Several hundred KB, so it is only asked for when the Replay tab opens.
    dispatcher.register_command("matches/replay", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            json::Value none = json::Value::object();
            none.set("ok", false);
            const std::string matchId = trim_copy(params["matchId"].as_string());
            const std::string& serviceUrl = host.inventory().configured_service_url();
            const std::string base = serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
            if (matchId.empty() || matchId.size() > 190 || base.empty()) {
                responder.ok(std::move(none));
                return;
            }
            std::string encoded;
            for (const unsigned char c : matchId) {
                if (std::isalnum(c) || c == '-' || c == '_' || c == '.') {
                    encoded.push_back(static_cast<char>(c));
                } else {
                    static const char* const kHex = "0123456789ABCDEF";
                    encoded.push_back('%');
                    encoded.push_back(kHex[c >> 4]);
                    encoded.push_back(kHex[c & 15]);
                }
            }
            const HttpResponse response = http_get_url(base + "/v1/stats/analysis_replay?matchId=" + encoded, 12000);
            std::string parseError;
            json::Value payload = response.success && response.statusCode == 200
                                      ? json::parse(response.body, parseError)
                                      : json::Value();
            if (!parseError.empty() || !payload.is_object()) {
                responder.ok(std::move(none));
                return;
            }
            responder.ok(std::move(payload));
        });

    dispatcher.register_command("matches/detail", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            const std::string matchId = trim_copy(params["matchId"].as_string());
            // 7 Oct 2026: the same length limit the other match commands have.
            if (matchId.empty() || matchId.size() > 190) {
                responder.fail("Which match?");
                return;
            }
            const unsigned long long steamId = host.inventory().status().steamId64;
            const std::string& serviceUrl = host.inventory().configured_service_url();
            const std::string base = serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
            // '#' cannot travel raw in a URL; the Elo service decodes %XX.
            std::string encoded;
            for (const unsigned char c : matchId) {
                if (std::isalnum(c) || c == '-' || c == '_' || c == '.') {
                    encoded.push_back(static_cast<char>(c));
                } else {
                    static const char* const kHex = "0123456789ABCDEF";
                    encoded.push_back('%');
                    encoded.push_back(kHex[c >> 4]);
                    encoded.push_back(kHex[c & 15]);
                }
            }
            const std::string url = base + "/v1/elo/match?matchId=" + encoded + "&steamId=" + std::to_string(steamId);
            const HttpResponse response = http_get_url(url, 4000);
            if (!response.success || response.statusCode != 200) {
                const std::string hostError = parse_service_error(response.body);
                responder.fail(!hostError.empty() ? hostError
                    : response.errorMessage.empty()
                        ? ("The match could not be read (HTTP " + std::to_string(response.statusCode) + ").")
                        : response.errorMessage);
                return;
            }
            std::string parseError;
            json::Value payload = json::parse(response.body, parseError);
            if (!parseError.empty() || !payload.is_object()) {
                responder.fail("The host sent an unreadable match.");
                return;
            }
            const std::string mapName = payload["map"].as_string();
            payload.set("mapLabel", pretty_map_name(mapName));
            payload.set("art", map_art_file(mapName));

            // Commends in this match: how many each player received, and
            // whether you already commended them (so the button says so on
            // every visit, not only straight after the click). Optional: an
            // older host without it leaves the scoreboard as it was.
            std::vector<std::pair<unsigned long long, long long>> commendCounts;
            std::vector<unsigned long long> commendedByYou;
            std::string commendError;
            if (host.inventory().match_commends(matchId, commendCounts, commendedByYou, commendError)) {
                json::Value sides = json::Value::array();
                for (const json::Value& side : payload["sides"].items()) {
                    json::Value players = json::Value::array();
                    for (const json::Value& player : side["players"].items()) {
                        json::Value line = player;
                        const unsigned long long id =
                            std::strtoull(player["steamId"].as_string().c_str(), nullptr, 10);
                        long long received = 0;
                        for (const auto& [to, count] : commendCounts) {
                            if (to == id) {
                                received = count;
                            }
                        }
                        line.set("commends", received);
                        line.set("commendedByYou", std::find(commendedByYou.begin(), commendedByYou.end(), id) !=
                                                       commendedByYou.end());
                        players.push_back(std::move(line));
                    }
                    json::Value copy = side;
                    copy.set("players", std::move(players));
                    sides.push_back(std::move(copy));
                }
                payload.set("sides", std::move(sides));
            }

            // Who on this scoreboard is already a friend, or has a friend
            // request waiting either way, so the row does not offer
            // "Add friend" to somebody who already is one. "none" when the
            // friends list cannot be read: the host refuses a duplicate
            // request anyway and says so.
            std::vector<FriendLinkRow> links;
            std::string linkError;
            if (host.inventory().ready() && host.inventory().list_friends(links, linkError)) {
                json::Value sides = json::Value::array();
                for (const json::Value& side : payload["sides"].items()) {
                    json::Value players = json::Value::array();
                    for (const json::Value& player : side["players"].items()) {
                        json::Value line = player;
                        const unsigned long long id =
                            std::strtoull(player["steamId"].as_string().c_str(), nullptr, 10);
                        std::string friendState = "none";
                        for (const FriendLinkRow& link : links) {
                            if (link.steamId == id) {
                                friendState = link.state == 1   ? "friend"
                                              : link.state == 2 ? "incoming"
                                              : link.state == 3 ? "outgoing"
                                                                : "none";
                                break;
                            }
                        }
                        line.set("friendState", friendState);
                        players.push_back(std::move(line));
                    }
                    json::Value copy = side;
                    copy.set("players", std::move(players));
                    sides.push_back(std::move(copy));
                }
                payload.set("sides", std::move(sides));
            }
            responder.ok(std::move(payload));
        });
}

}  // namespace bridge
}  // namespace cs
