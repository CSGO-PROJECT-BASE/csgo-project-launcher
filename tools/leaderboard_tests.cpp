// ---------------------------------------------------------------------------
// Tests for the /v1/elo/leaderboard reader.
//
// Pins current behaviour. The parser is the original scanner, moved verbatim
// out of gui_app.cpp so both front ends read the ladder identically; the
// extraction was checked differentially against the pre-extraction code over
// 20,000 generated payloads (see docs/MIGRATION.md section 26).
//
// Build: cmake -DBUILD_BRIDGE_TESTS=ON, then run LeaderboardTests.
// ---------------------------------------------------------------------------
#include "csgo_project/leaderboard.hpp"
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

    // -- a normal ladder --------------------------------------------------
    {
        const std::string body =
            "{\"ok\":true,\"players\":["
            "{\"steamId\":\"76561198000000002\",\"name\":\"a player\",\"rating\":1840,\"wins\":52,\"losses\":31},"
            "{\"steamId\":\"76561198000000003\",\"name\":\"niru\",\"rating\":1610,\"wins\":40,\"losses\":38}"
            "]}";
        const Leaderboard ladder = parse_leaderboard(body);
        check(ladder.ok, "an ok response is ok");
        check(ladder.rows.size() == 2, "two rows");
        check(ladder.rows[0].steamId == "76561198000000002", "id survives as text");
        check(ladder.rows[0].name == "a player" && ladder.rows[0].rating == 1840, "name and rating");
        check(ladder.rows[0].wins == 52 && ladder.rows[0].losses == 31, "record");
        // Service order is the ladder order; nothing re-sorts it.
        check(ladder.rows[1].name == "niru", "order is preserved");
    }

    // -- the host said no -------------------------------------------------
    {
        const Leaderboard refused = parse_leaderboard("{\"ok\":false,\"error\":\"no ladder\"}");
        check(!refused.ok && refused.rows.empty(), "a refusal is not an empty ladder");

        // This distinction is the reason `ok` exists. The original checked the
        // prefix at the call site and dropped the response, so a host answering
        // with an error rendered as "still loading" forever.
        const Leaderboard empty = parse_leaderboard("{\"ok\":true,\"players\":[]}");
        check(empty.ok && empty.rows.empty(), "nobody ranked is still an answer");
    }

    // -- degenerate --------------------------------------------------------
    {
        check(!parse_leaderboard("").ok, "an empty body is not ok");
        check(!parse_leaderboard("garbage").ok, "junk is not ok");

        const Leaderboard cut = parse_leaderboard(
            "{\"ok\":true,\"players\":[{\"steamId\":\"765611980000000");
        check(cut.ok && cut.rows.empty(), "a truncated row is dropped, not half-read");

        // A row with no id is dropped: the service emits one for a player it
        // could not resolve, and it cannot be keyed or opened.
        const Leaderboard anon = parse_leaderboard(
            "{\"ok\":true,\"players\":[{\"steamId\":\"\",\"name\":\"ghost\",\"rating\":900}]}");
        check(anon.rows.empty(), "a row with no steamId is dropped");

        // Fields the service omits read as zero rather than throwing.
        const Leaderboard partial = parse_leaderboard(
            "{\"ok\":true,\"players\":[{\"steamId\":\"7\",\"name\":\"x\"}]}");
        check(partial.rows.size() == 1 && partial.rows[0].rating == 0 &&
              partial.rows[0].wins == 0 && partial.rows[0].losses == 0,
              "omitted numbers are zero, not a crash");
    }

    std::printf(failures ? "FAILURES: %d\n" : "ALL OK\n", failures);
    return failures != 0;
}
