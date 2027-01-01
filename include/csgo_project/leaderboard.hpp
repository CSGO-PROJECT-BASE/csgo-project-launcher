#pragma once

// ---------------------------------------------------------------------------
// The community ladder: GET /v1/elo/leaderboard.
//
// Extracted from gui_app.cpp so both front ends read the same rows. Pure
// parsing -- no HTTP, no Win32, no UI state.
//
// Same note as match_history.hpp: the scanner is the ORIGINAL, moved verbatim
// rather than rewritten on cs::json. The service emits fields in a fixed order
// and strips quotes, backslashes and control characters from names server-side,
// which is what the scan relies on. Swapping it for a real parser is a
// behaviour change and belongs in its own step, against the suite in
// tools/leaderboard_tests.cpp.
// ---------------------------------------------------------------------------

#include <string>
#include <vector>

namespace cs {

/** One ladder entry, ordered by rating by the service. */
struct LeaderboardRow {
    /** A 64-bit Steam id as text; the service sends it as a string. */
    std::string steamId;
    std::string name;
    int rating = 0;
    int wins = 0;
    int losses = 0;
};

struct Leaderboard {
    /**
     * False when the body is not an `{"ok":true` response.
     *
     * The original checked that prefix at the call site and simply dropped the
     * response otherwise -- so a host answering with an error rendered as
     * "still loading", forever. Carrying the flag lets a caller tell the two
     * apart; the GDI path still drops it, unchanged.
     */
    bool ok = false;
    /**
     * Which season the rows describe: 0 for the live ladder, otherwise an
     * internal season number (see season.hpp -- NOT the number players see).
     */
    int season = 0;
    /**
     * Every season the ladder has scored maps in, oldest first.
     *
     * Sent with every response, including a season-scoped one, so the page can
     * offer the other seasons without a second round trip.
     */
    std::vector<int> seasons;
    std::vector<LeaderboardRow> rows;
};

Leaderboard parse_leaderboard(const std::string& body);

}  // namespace cs
