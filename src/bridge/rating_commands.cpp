// ---------------------------------------------------------------------------
// Skill ratings and the rankings: "elo/...", "rating/notices".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

namespace cs {
namespace bridge {

namespace {

// A season argument off a bridge command's params: an internal season number,
// or 0 for "every season". Bounded so a crafted value cannot walk the host
// through a hundred thousand window derivations.
int season_param(const json::Value& params)
{
    const long long requested = params["season"].as_integer(0);
    return requested > 0 && requested < 100000 ? static_cast<int>(requested) : 0;
}

// One scored map as the launcher's pages want it (the same fields as
// profile/view's rows).
json::Value stats_match_row_json(const MatchRow& match)
{
    json::Value row = json::Value::object();
    row.set("matchId", match.matchId);
    row.set("map", match.mapName);
    row.set("mode", match.mode);
    row.set("mapLabel", pretty_map_name(match.mapName));
    row.set("art", map_art_file(match.mapName));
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
    row.set("headshots", match.headshots);
    row.set("damage", match.damage);
    row.set("roundsWon", match.roundsWon);
    row.set("roundsLost", match.roundsLost);
    row.set("disconnected", match.disconnected);
    row.set("placement", match.placement);
    row.set("timestamp", static_cast<long long>(match.timestamp));
    return row;
}

}  // namespace

// Registers the commands for rating, stats and rankings.
void register_rating_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    MatchmakingSession& matchmaking = context.matchmaking;
    SessionOps& session = context.session;
    const HostIdentity& identity = context.identity;
    const auto eloProfileCache = context.eloProfileCache;
    const auto matchesCache = context.matchesCache;
    const auto leaderboardCache = context.leaderboardCache;
    const auto ratingsCache = context.ratingsCache;

    // The skill-rating profile, from the Elo service.
    //
    // Thread::Background: this is a blocking HTTP GET and would freeze the
    // window on the caller thread.
    //
    // The service itself enforces the placement gate -- it omits skillRating
    // entirely until placements are done -- so this passes through whatever it
    // is given rather than deciding anything. A client cannot show a rating the
    // server did not send.
    dispatcher.register_command("elo/profile", Thread::Background,
        [&host, eloProfileCache](const json::Value&, Responder responder) {
            const unsigned long long steamId = host.inventory().status().steamId64;
            if (steamId == 0) {
                json::Value unknown = json::Value::object();
                unknown.set("known", false);
                unknown.set("reason", "This account has no Steam id to look up.");
                responder.ok(std::move(unknown));
                return;
            }

            const std::string cacheKey = std::to_string(steamId);
            if (eloProfileCache->serve(responder, cacheKey)) {
                return;
            }
            std::lock_guard<std::mutex> fetchLock(eloProfileCache->fetch_mutex());
            if (eloProfileCache->serve(responder, cacheKey)) {
                return;
            }

            const std::string& serviceUrl = host.inventory().configured_service_url();
            const std::string base = serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
            const std::string url = base + "/v1/elo/profile?steamId=" + std::to_string(steamId);

            const HttpResponse response = http_get_url(url, 4000);
            if (!response.success || response.statusCode != 200) {
                responder.fail(response.errorMessage.empty()
                    ? ("The skill service did not answer (HTTP " + std::to_string(response.statusCode) + ").")
                    : response.errorMessage);
                return;
            }

            std::string parseError;
            const json::Value payload = json::parse(response.body, parseError);
            if (!parseError.empty()) {
                responder.fail("The skill service sent something unreadable: " + parseError);
                return;
            }

            json::Value result = json::Value::object();
            result.set("known", payload["ok"].as_bool());
            result.set("ratingVisible", payload["ratingVisible"].as_bool());
            result.set("placementsPlayed", payload["placementMatchesPlayed"].as_integer());
            result.set("placementsRequired", payload["placementMatchesRequired"].as_integer());
            // Absent during placements, and passed through as null rather than
            // substituted with a zero that would render as a real rating.
            result.set("skillRating", payload["skillRating"]);
            result.set("rankTier", payload["rankTier"]);
            // The Wingman rating: its own placements and the same hiding rule.
            // Absent from an older host, and then absent here too, so the page
            // can tell "not offered" from "still placing".
            const json::Value& wingmanPayload = payload["wingman"];
            if (wingmanPayload.is_object()) {
                json::Value wingman = json::Value::object();
                wingman.set("ratingVisible", wingmanPayload["ratingVisible"].as_bool());
                wingman.set("placementsPlayed", wingmanPayload["placementMatchesPlayed"].as_integer());
                wingman.set("placementsRequired", wingmanPayload["placementMatchesRequired"].as_integer());
                wingman.set("skillRating", wingmanPayload["skillRating"]);
                wingman.set("rankTier", wingmanPayload["rankTier"]);
                result.set("wingman", std::move(wingman));
            }
            // The ranks and where each starts, for the next rank bar. Worked
            // out here from the same rule the host names ranks by.
            set_rank_ladder(result);
            eloProfileCache->store(cacheKey, result);
            responder.ok(std::move(result));
        });

    // -- rating changes from cheater bans (6 Dec 2026) -----------------------

    // The player's own rating given back or taken back after a cheater's ban,
    // for the bell (cheat_refunds.cpp on the host). Thread::Background:
    // blocking GET. A host without the route answers with an empty list.
    dispatcher.register_command("rating/notices", Thread::Background,
        [&host](const json::Value&, Responder responder) {
            json::Value result = json::Value::object();
            result.set("notices", json::Value::array());
            const unsigned long long steamId = host.inventory().status().steamId64;
            if (steamId == 0) {
                responder.ok(std::move(result));
                return;
            }
            const std::string& serviceUrl = host.inventory().configured_service_url();
            const std::string base = serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
            const HttpResponse response =
                http_get_url(base + "/v1/elo/rating_notices?steamId=" + std::to_string(steamId), 4000);
            if (!response.success || response.statusCode != 200) {
                responder.ok(std::move(result));
                return;
            }
            std::string parseError;
            const json::Value payload = json::parse(response.body, parseError);
            if (parseError.empty() && payload["notices"].is_array()) {
                result.set("notices", payload["notices"]);
            }
            responder.ok(std::move(result));
        });

    // -- rankings -----------------------------------------------------------

    // The community ladder. Thread::Background: blocking GET.
    //
    // `season` (an internal season number; 0 or absent means the live ladder)
    // asks the host for a past season's final standing. It is part of the CACHE
    // KEY as well as the query: keying every answer under "" was fine while
    // there was only one ladder, and would hand season 3 to somebody who asked
    // for season 5 the moment there was more than one.
    dispatcher.register_command("elo/leaderboard", Thread::Background,
        [&host, &matchmaking, leaderboardCache](const json::Value& params, Responder responder) {
            const int season = season_param(params);
            // `mode` "wingman" asks for the Wingman ladder (its own rating);
            // anything else is the competitive one. Part of the cache key for
            // the same reason the season is.
            const bool wingman = params["mode"].is_string() && params["mode"].as_string() == "wingman";
            const std::string cacheKey = std::to_string(season) + (wingman ? "/wingman" : "/competitive");
            if (leaderboardCache->serve(responder, cacheKey)) {
                return;
            }
            std::lock_guard<std::mutex> fetchLock(leaderboardCache->fetch_mutex());
            if (leaderboardCache->serve(responder, cacheKey)) {
                return;
            }

            const std::string& serviceUrl = host.inventory().configured_service_url();
            const std::string base = serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;

            const std::string query = "?mode=" + std::string(wingman ? "wingman" : "competitive") +
                                      (season > 0 ? "&season=" + std::to_string(season) : std::string());
            const HttpResponse response = http_get_url(base + "/v1/elo/leaderboard" + query, 4000);
            if (!response.success || response.statusCode != 200) {
                responder.fail(response.errorMessage.empty()
                    ? ("The ladder is unavailable (HTTP " + std::to_string(response.statusCode) + ").")
                    : response.errorMessage);
                return;
            }

            const Leaderboard ladder = parse_leaderboard(response.body);
            if (!ladder.ok) {
                // A host that answered with an error is not a host with an
                // empty ladder, and the page must be able to say which.
                responder.fail("The ladder host refused the request.");
                return;
            }

            const std::string identity = matchmaking.identity();
            json::Value rows = json::Value::array();
            for (const LeaderboardRow& entry : ladder.rows) {
                json::Value row = json::Value::object();
                row.set("steamId", entry.steamId);
                row.set("name", entry.name);
                row.set("rating", entry.rating);
                row.set("wins", entry.wins);
                row.set("losses", entry.losses);
                // The tier comes from rank_tier_for_rating -- the same function
                // the classic ladder prints -- rather than from a threshold
                // table copied into TypeScript.
                row.set("rank", rank_tier_for_rating(entry.rating));
                row.set("you", !identity.empty() && entry.steamId == identity);
                rows.push_back(std::move(row));
            }
            json::Value result = json::Value::object();
            result.set("season", ladder.season);
            result.set("mode", wingman ? "wingman" : "competitive");
            result.set("seasons", season_numbers_json(ladder.seasons));
            result.set("players", std::move(rows));
            leaderboardCache->store(cacheKey, result);
            responder.ok(std::move(result));
        });

    // One player's aggregate for ONE season. Thread::Background: blocking GET.
    //
    // Split out of profile/view rather than folded into it. profile/view is the
    // most expensive read in the launcher (up to five serial round trips for the
    // inventory, the friends list, the persona and the Elo host), and it clears
    // the page while it runs -- so putting the season on it would blank a
    // player's whole profile, and refetch their backpack, every time they moved
    // the picker. This asks the Elo host for the one thing that changed.
    //
    // `season` 0 is not asked for by the page (it already holds the all-seasons
    // totals from profile/view) but is answered anyway, so the command means the
    // same thing as the route beneath it.
    dispatcher.register_command("elo/season-stats", Thread::Background,
        [&host, matchesCache](const json::Value& params, Responder responder) {
            const unsigned long long own = host.inventory().status().steamId64;
            const std::string requested = trim_copy(params["steamId"].as_string());
            const unsigned long long steamId = requested.empty() ? own : parse_steam_id(requested);
            if (steamId == 0) {
                responder.fail("That player could not be identified.");
                return;
            }
            const int season = season_param(params);
            // 14 Nov 2026: with a mode ("5v5" or "wingman") the totals cover
            // that mode only and the answer also carries that mode's newest
            // 50 maps as "rows", for the Stats page's 5v5 / Wingman switch.
            const std::string mode = stats_mode_param(params);
            // 23 Dec 2026, Your 2026: year 2026 is the calendar year (the Stats
            // page's "2026" choice). Only that year is passed on.
            const bool year2026 = season <= 0 && params["year"].as_integer(0) == 2026;

            const std::string cacheKey = std::to_string(steamId) + ":s" + std::to_string(season) +
                                         (year2026 ? ":y2026" : "") + (mode.empty() ? "" : ":m" + mode);
            if (matchesCache->serve(responder, cacheKey)) {
                return;
            }
            std::lock_guard<std::mutex> fetchLock(matchesCache->fetch_mutex());
            if (matchesCache->serve(responder, cacheKey)) {
                return;
            }

            const std::string& serviceUrl = host.inventory().configured_service_url();
            const std::string base = serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
            if (base.empty()) {
                responder.fail("No community host is configured.");
                return;
            }

            // limit=1 because only the aggregate is wanted here; the match list
            // on the page came from profile/view and does not change with the
            // picker.
            const std::string url = base + "/v1/elo/matches?steamId=" + std::to_string(steamId) +
                                    (mode.empty() ? "&limit=1" : "&limit=50&mode=" + mode) +
                                    (season > 0 ? "&season=" + std::to_string(season) : std::string()) +
                                    (year2026 ? std::string("&year=2026") : std::string());
            const HttpResponse response = http_get_url(url, 5000);
            if (!response.success || response.statusCode != 200) {
                // The host writes the reason into the body; quote it rather
                // than paraphrasing a status code.
                const std::string quoted = parse_service_error(response.body);
                responder.fail(!quoted.empty()
                    ? quoted
                    : (response.errorMessage.empty()
                        ? ("Season statistics are unavailable (HTTP " +
                           std::to_string(response.statusCode) + ").")
                        : response.errorMessage));
                return;
            }

            // 23 Dec 2026: a host older than the 2026 choice ignores year=2026 and
            // answers for every season. Never show those figures as 2026.
            if (year2026) {
                std::string yearError;
                const json::Value answer = json::parse(response.body, yearError);
                if (!yearError.empty() || answer["year"].as_integer(0) != 2026) {
                    responder.fail("The 2026 figures are not ready yet. Try again later.");
                    return;
                }
            }
            const MatchHistory history = parse_match_history(response.body);
            json::Value stats = json::Value::object();
            stats.set("matches", history.stats.matches);
            stats.set("wins", history.stats.wins);
            stats.set("losses", history.stats.losses);
            stats.set("ties", history.stats.ties);
            stats.set("kills", history.stats.kills);
            stats.set("deaths", history.stats.deaths);
            stats.set("damage", history.stats.damage);
            stats.set("rounds", history.stats.rounds);
            stats.set("headshots", history.stats.headshots);
            // 0 means no row in scope reported a headshot, which the page reads
            // as "no data" rather than as "no headshots". A single season is far
            // likelier to hit that than a lifetime is.
            stats.set("headshotMatches", history.stats.headshotMatches);

            json::Value result = json::Value::object();
            result.set("steamId", std::to_string(steamId));
            result.set("season", history.season);
            result.set("seasons", season_numbers_json(history.seasons));
            result.set("stats", std::move(stats));
            if (!mode.empty()) {
                result.set("mode", mode);
                json::Value rows = json::Value::array();
                for (const MatchRow& match : history.matches) {
                    rows.push_back(stats_match_row_json(match));
                }
                result.set("rows", std::move(rows));
            }
            // 23 Dec 2026: the best match over the whole scope (Most kills), from
            // a host that sends it; read through the same row parser.
            {
                std::string bestError;
                const json::Value whole = json::parse(response.body, bestError);
                if (bestError.empty() && whole["best"].is_object()) {
                    const MatchHistory one =
                        parse_match_history("{\"ok\":true,\"matches\":[" + whole["best"].serialize() + "]}");
                    if (!one.matches.empty()) result.set("best", stats_match_row_json(one.matches.front()));
                }
                if (year2026) result.set("year", 2026);
            }
            matchesCache->store(cacheKey, result);
            responder.ok(std::move(result));
        });

    // -- skill ratings, in bulk -----------------------------------------------

    /**
     * Rank tier and rating for a handful of players at once.
     *
     * Shaped like players/avatars, and for the same reason: a party rail, a
     * friends list and a trade all want a rank beside a name, and the
     * alternative is every one of them asking elo/profile per row on every
     * render.
     *
     * ONE HTTP CALL PER ID, for now, which is why `steamIds` is capped at the
     * party size. The Elo host has no batch route -- /v1/elo/profile takes a
     * single steamId -- so this loop is honest about what it costs rather than
     * pretending to be a bulk read. The page-side cache (useRanks) is what
     * keeps that cost paid once per player per session rather than once per
     * party poll.
     *
     * COULD BE BETTER (it works as it is): a /v1/elo/profiles?steamIds=a,b,c
     * route on the host would turn this loop into one request. Nothing else
     * here would have to change.
     *
     * A player the service does not know is OMITTED from the answer rather
     * than returned with a zero rating -- absent means "no rank to show", and
     * a rating of 0 would render as a real, terrible rank. Same rule as an
     * avatar that does not resolve.
     */
    dispatcher.register_command("elo/ratings", Thread::Background,
        [&host, ratingsCache](const json::Value& params, Responder responder) {
            json::Value ratings = json::Value::object();
            json::Value result = json::Value::object();

            const json::Value& requested = params["steamIds"];
            if (!requested.is_array() || requested.size() == 0) {
                result.set("ratings", std::move(ratings));
                responder.ok(std::move(result));
                return;
            }

            const std::string& serviceUrl = host.inventory().configured_service_url();
            const std::string base = serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
            if (base.empty()) {
                result.set("ratings", std::move(ratings));
                responder.ok(std::move(result));
                return;
            }

            // Five is the party cap and therefore the largest roster that
            // legitimately needs this. A caller asking for more has a list, and
            // a list wants the leaderboard.
            constexpr std::size_t kMaxIds = 5;
            std::unordered_set<std::string> seen;

            // The ids first, the requests second, so the roster can be the
            // cache key: this command costs one 3s-timeout HTTP call PER
            // PLAYER, and the same five ids are asked for on every scoreboard
            // and party redraw.
            std::vector<std::string> roster;
            for (const json::Value& entry : requested.items()) {
                if (roster.size() >= kMaxIds) {
                    break;
                }
                const std::string steamText = trim_copy(entry.as_string());
                if (parse_steam_id(steamText) == 0 || !seen.insert(steamText).second) {
                    continue;
                }
                roster.push_back(steamText);
            }

            std::string cacheKey;
            for (const std::string& steamText : roster) {
                cacheKey += steamText;
                cacheKey += ',';
            }
            if (ratingsCache->serve(responder, cacheKey)) {
                return;
            }
            std::lock_guard<std::mutex> fetchLock(ratingsCache->fetch_mutex());
            if (ratingsCache->serve(responder, cacheKey)) {
                return;
            }

            for (const std::string& steamText : roster) {
                const HttpResponse response =
                    http_get_url(base + "/v1/elo/profile?steamId=" + steamText, 3000);
                if (!response.success || response.statusCode != 200) {
                    continue;
                }
                std::string parseError;
                const json::Value payload = json::parse(response.body, parseError);
                if (!parseError.empty() || !payload["ok"].as_bool()) {
                    continue;
                }
                // During placements the SERVICE withholds the rating, and
                // nothing here substitutes one. The row simply has no rank
                // yet, which is the truth about a player in placements.
                if (!payload["ratingVisible"].as_bool()) {
                    continue;
                }
                json::Value row = json::Value::object();
                row.set("skillRating", payload["skillRating"]);
                row.set("rankTier", payload["rankTier"]);
                ratings.set(steamText, std::move(row));
            }

            result.set("ratings", std::move(ratings));
            ratingsCache->store(cacheKey, result);
            responder.ok(std::move(result));
        });
}

}  // namespace bridge
}  // namespace cs
