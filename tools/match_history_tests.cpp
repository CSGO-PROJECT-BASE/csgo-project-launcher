// ---------------------------------------------------------------------------
// Tests for the /v1/elo/matches reader.
//
// This suite PINS current behaviour rather than describing ideal behaviour. The
// parser is the original hand-rolled scanner, moved verbatim out of gui_app.cpp
// so both front ends read matches identically. It has a real limitation, and
// the last case here demonstrates it rather than leaving it as folklore.
//
// The extraction itself was checked differentially against the pre-extraction
// code over 20,000 generated payloads (including truncated ones); see
// docs/MIGRATION.md section 21.
//
// Build: cmake -DBUILD_BRIDGE_TESTS=ON, then run MatchHistoryTests.
// ---------------------------------------------------------------------------
#include "csgo_project/match_history.hpp"
#include <cstdio>
#include <string>

static int failures = 0;
static void check(bool ok, const char* what)
{
    if (!ok) { std::printf("FAIL: %s\n", what); ++failures; }
}

int main()
{
    using namespace cs;

    // -- json_ll_field ----------------------------------------------------
    {
        check(json_ll_field("{\"a\":12,\"b\":3}", "a", -1) == 12, "reads an integer");
        check(json_ll_field("{\"a\":-4}", "a", -1) == -4, "negatives");
        check(json_ll_field("{\"a\":12}", "missing", -1) == -1, "absent key falls back");
        check(json_ll_field("{\"a\":null}", "a", -1) == -1, "null falls back");
        // It finds the FIRST match anywhere in the text, which is why the
        // caller slices one object out before asking.
        check(json_ll_field("{\"x\":{\"a\":1},\"a\":2}", "a", -1) == 1, "first occurrence wins");
    }

    // -- the mode each map counted for (Wingman rating, 24 Sep 2026) -------
    {
        const std::string body =
            "{\"ok\":true,\"matches\":["
            "{\"matchId\":\"w1#m0\",\"map\":\"de_shortdust\",\"mode\":\"wingman\",\"eloBefore\":1000,"
            "\"eloAfter\":1020,\"eloDelta\":20,\"kills\":9,\"deaths\":4,\"timestamp\":2},"
            "{\"matchId\":\"c1#m0\",\"map\":\"de_mirage\",\"mode\":\"competitive\",\"eloBefore\":1300,"
            "\"eloAfter\":1310,\"eloDelta\":10,\"kills\":20,\"deaths\":14,\"timestamp\":1},"
            "{\"matchId\":\"old#m0\",\"map\":\"de_nuke\",\"eloBefore\":1290,"
            "\"eloAfter\":1300,\"eloDelta\":10,\"kills\":20,\"deaths\":14,\"timestamp\":0}"
            "]}";
        const MatchHistory h = parse_match_history(body);
        check(h.matches.size() == 3, "three rows");
        check(h.matches.size() == 3 && h.matches[0].mode == "wingman", "a Wingman row is marked wingman");
        check(h.matches.size() == 3 && h.matches[1].mode == "competitive", "a competitive row is competitive");
        check(h.matches.size() == 3 && h.matches[2].mode == "competitive",
              "a row from an older host (no mode) is competitive");
    }

    // -- a League map (29 Sep 2026): no rating moved -----------
    {
        const std::string body =
            "{\"ok\":true,\"matches\":["
            "{\"matchId\":\"l1#m0\",\"map\":\"de_mirage\",\"mode\":\"league\",\"eloBefore\":null,"
            "\"eloAfter\":null,\"eloDelta\":null,\"kills\":18,\"deaths\":11,\"timestamp\":3}"
            "]}";
        const MatchHistory h = parse_match_history(body);
        check(h.matches.size() == 1 && h.matches[0].mode == "league", "a league row is marked league");
        check(h.matches.size() == 1 && !h.matches[0].ratingKnown, "a league row carries no rating");
    }

    // -- a normal response ------------------------------------------------
    {
        const std::string body =
            "{\"ok\":true,\"stats\":{\"matches\":42,\"wins\":25,\"losses\":15,\"ties\":2,"
            "\"kills\":700,\"deaths\":650,\"damage\":95000,\"rounds\":900},"
            "\"matches\":["
            "{\"matchId\":\"m9\",\"map\":\"de_mirage\",\"eloBefore\":1200,\"eloAfter\":1218,"
            "\"eloDelta\":18,\"kills\":22,\"deaths\":17,\"damage\":2100,\"roundsWon\":16,"
            "\"roundsLost\":12,\"disconnected\":false,\"placement\":false,\"timestamp\":1700000900},"
            "{\"matchId\":\"m8\",\"map\":\"de_nuke\",\"eloBefore\":null,\"eloAfter\":null,"
            "\"eloDelta\":null,\"kills\":14,\"deaths\":20,\"damage\":1400,\"roundsWon\":7,"
            "\"roundsLost\":16,\"disconnected\":true,\"placement\":true,\"timestamp\":1700000100}"
            "]}";
        const MatchHistory h = parse_match_history(body);
        check(h.known, "a response that parsed is known");
        check(h.stats.matches == 42 && h.stats.wins == 25 && h.stats.rounds == 900, "lifetime stats");
        check(h.matches.size() == 2, "two rows");
        check(h.matches[0].matchId == "m9" && h.matches[0].mapName == "de_mirage", "row identity");
        check(h.matches[0].ratingKnown && h.matches[0].eloDelta == 18, "a scored row carries its delta");
        check(h.matches[0].roundsWon == 16 && h.matches[0].roundsLost == 12, "round score");
        check(h.matches[0].timestamp == 1700000900, "timestamp");
        // Placements: the host sends null and the row must NOT claim a rating.
        // A zero here would render as a real 0 Elo.
        check(!h.matches[1].ratingKnown, "eloDelta:null means the rating is not known");
        check(h.matches[1].eloBefore == 0 && h.matches[1].eloDelta == 0, "and nothing is invented");
        check(h.matches[1].disconnected && h.matches[1].placement, "flags read their VALUE, not presence");
    }

    // -- degenerate responses ---------------------------------------------
    {
        const MatchHistory empty = parse_match_history("{\"stats\":{\"matches\":0},\"matches\":[]}");
        check(empty.known && empty.matches.empty(), "no matches is still a known answer");

        const MatchHistory noStats = parse_match_history("{\"matches\":[]}");
        check(noStats.known && noStats.stats.matches == 0, "a response with no stats block");

        const MatchHistory junk = parse_match_history("not json at all");
        check(junk.known && junk.matches.empty(), "junk yields no rows rather than throwing");

        const MatchHistory cut = parse_match_history("{\"matches\":[{\"matchId\":\"m1\",\"map\":\"de_");
        check(cut.matches.empty(), "a truncated row is dropped, not half-read");

        // A row with no id is dropped: it cannot be keyed, and the host emits
        // one for a match that was voided.
        const MatchHistory anon = parse_match_history("{\"matches\":[{\"matchId\":\"\",\"kills\":9}]}");
        check(anon.matches.empty(), "a row with no matchId is dropped");
    }

    // -- the known limitation ---------------------------------------------
    //
    // The scanner slices each row with find('}'), so a NESTED object truncates
    // it: every field after the nested one silently reads as 0. The Elo host
    // does not send one today. This case exists so that if it ever starts, the
    // failure is a red test rather than a scoreboard of zeroes -- and so that
    // swapping this scanner for cs::json can be judged against a stated
    // baseline instead of a guess.
    {
        const MatchHistory h = parse_match_history(
            "{\"matches\":[{\"matchId\":\"m1\",\"map\":\"de_nuke\",\"scores\":{\"t\":9},"
            "\"kills\":30,\"timestamp\":1700000000}]}");
        check(h.matches.size() == 1, "the row is still produced");
        check(h.matches[0].kills == 0 && h.matches[0].timestamp == 0,
              "KNOWN LIMITATION: fields after a nested object read as 0");
    }

    // -- the host's own words out of a refusal -----------------------------
    //
    // This is the half of the match-history path that had no parser at all,
    // and its absence cost real time. A host whose elo_history was missing one
    // column answered every request with the exact reason -- "Unknown column
    // 'headshots' in 'field list'" -- and the launcher printed "HTTP 404" and
    // a guess about the host being too old to serve match history. The reason
    // was on the wire the whole time.
    {
        check(parse_service_error(
                  "{\"ok\":false,\"error\":\"Match history query failed: Unknown column\"}") ==
              "Match history query failed: Unknown column",
              "the error message is lifted out of a refusal");

        check(parse_service_error("{\"ok\":true,\"matches\":[]}").empty(),
              "a successful body has no error to report");
        check(parse_service_error("").empty(), "an empty body is not an error message");
        check(parse_service_error("{\"ok\":false}").empty(),
              "a refusal with no error field yields nothing, not a truncated guess");

        // A database error naming a quoted table survives. Cutting at the
        // first backslash-quote would report half a sentence.
        check(parse_service_error(
                  "{\"ok\":false,\"error\":\"Table \\\"elo\\\" is missing\"}") ==
              "Table \"elo\" is missing",
              "an escaped quote inside the message is kept, not treated as the end");

        check(parse_service_error("{\"ok\":false,\"error\":\"line one\\nline two\"}") ==
              "line one line two",
              "an escaped newline becomes a space -- this ends up in a one-line notice");
    }

    std::printf(failures ? "FAILURES: %d\n" : "ALL OK\n", failures);
    return failures != 0;
}
