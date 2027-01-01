#pragma once

// ---------------------------------------------------------------------------
// The Elo host's per-player match history: GET /v1/elo/matches.
//
// Extracted from gui_app.cpp so both front ends read the same rows. Pure
// parsing -- no HTTP, no Win32, no UI state -- which is what lets it be tested
// against recorded payloads.
//
// NOTE ON THE PARSER. The body scanner below is the ORIGINAL one, moved
// verbatim rather than rewritten on top of cs::json. That is deliberate: this
// path already works against the live host, and swapping the scanner for a real
// parser is a behaviour change that deserves to be made on its own, with the
// suite in tools/match_history_tests.cpp proving the two agree first. Its known
// limitation is recorded there: a match object containing a NESTED object would
// be truncated at the first '}'. The host does not send one today.
// ---------------------------------------------------------------------------

#include <ctime>
#include <string>
#include <vector>

namespace cs {

/** One row of GET /v1/elo/matches: one scored map for one player. */
struct MatchRow {
    std::string matchId;
    std::string mapName;       // raw plugin map token (de_mirage); "" on pre-map rows
    /** "competitive" or "wingman": which rating the map counted for, or
     *  "league" for a League map, which moved no rating. An older
     *  host sends none, and every map it scored was competitive. */
    std::string mode = "competitive";
    bool ratingKnown = false;  // false while the player is in placements
    int eloBefore = 0;
    int eloAfter = 0;
    int eloDelta = 0;
    /** Rating a moderator gave back for this map (6 Dec 2026), for example
     *  after a crash in the final round. 0 when nothing was given back. */
    int givenBack = 0;
    int kills = 0;
    int deaths = 0;
    /** Kills that were headshots. 0 on a row written before elo_history grew
     *  the column, and on a report from a plugin that does not send it. */
    int headshots = 0;
    int mvps = -1;  // round MVP stars; -1 from a host that does not send them
    int damage = 0;
    int roundsWon = 0;
    int roundsLost = 0;
    bool disconnected = false;
    bool placement = false;
    std::time_t timestamp = 0;
};

/** The lifetime aggregate from the same response: ALL of elo_history. */
struct LifetimeStats {
    long long matches = 0;
    long long wins = 0;
    long long losses = 0;
    long long ties = 0;
    long long kills = 0;
    long long deaths = 0;
    long long damage = 0;
    long long rounds = 0;
    long long headshots = 0;
    /**
     * How many stored matches actually reported a headshot.
     *
     * 0 headshots over 200 matches is indistinguishable from "this column was
     * added last week and nothing has written to it yet", and rendering that
     * as "HS% 0" would be the schema lying about the player. This counts the
     * rows that could have contributed, so the UI can show HS% as unavailable
     * rather than as zero. See the migration note in the schema.
     */
    long long headshotMatches = 0;
};

/** One map's totals from the same response (28 Sep 2026): the Home page's map chart. */
struct MapTotals {
    std::string mapName;   // raw token, de_mirage
    long long games = 0;
    long long wins = 0;
    long long losses = 0;
    long long kills = 0;
    long long deaths = 0;
    long long damage = 0;
    long long rounds = 0;
};

struct MatchHistory {
    /**
     * True once a response has been read. It distinguishes "still loading" from
     * "loaded, and this player has played nothing" -- two states that look the
     * same in an empty list and read very differently to a player.
     */
    bool known = false;
    /**
     * Which season `stats` describes: 0 when it is every season, otherwise an
     * internal season number (see season.hpp -- NOT the number players see).
     */
    int season = 0;
    /**
     * Every season this player has scored maps in, oldest first.
     *
     * Sent with every response so the profile's season picker is built from
     * what the player actually played, rather than from a guessed range.
     */
    std::vector<int> seasons;
    LifetimeStats stats;
    std::vector<MatchRow> matches;
    /** Per map, most played first. Empty from a host that predates it. */
    std::vector<MapTotals> maps;
};

/** Reads a /v1/elo/matches body. A malformed body yields `known` with no rows. */
MatchHistory parse_match_history(const std::string& body);

/**
 * The integers of a `"<key>":[1,2,3]` array, in order; empty when absent.
 *
 * Same hand-rolled scanning as the rest of this file. Shared with the ladder
 * parser, which reads the identical season list off its own response.
 */
std::vector<int> json_int_array_field(const std::string& text, const char* key);

/** First integer field named `key`, or `fallback`. Exposed for the tests. */
long long json_ll_field(const std::string& text, const char* key, long long fallback);

/**
 * The host's own words out of an {"ok":false,"error":"..."} refusal, or "".
 *
 * The Elo service already writes a precise reason into every refusal -- the
 * database's error text, the missing column, the malformed argument -- and the
 * launcher used to throw all of it away and print a status code, or worse, a
 * guess ("this community host does not serve match history yet") that was
 * wrong for every cause except the one it named. A host that has gone to the
 * trouble of explaining itself should be quoted, not paraphrased.
 *
 * Same hand-rolled scanning as the rest of this file, for the same reason;
 * it handles \" so an error containing a quote is not cut in half.
 */
std::string parse_service_error(const std::string& body);

}  // namespace cs
