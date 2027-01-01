#pragma once

// The public page for one played map: GET /v1/share/match?matchId=<id>.
//
// Players press Share on a match's scoreboard in the launcher and get a link
// to this page. It shows the score and both teams' lines, carries the tags
// Discord, X and other sites read to show a preview card, and has a "Save
// picture" button that draws a 1200 x 630 image made for posting.
//
// Built from the Elo service's own "match" answer (the same data the launcher
// scoreboard shows), with Steam ids and ratings left out: a public page shows
// names and the scoreboard, nothing else.

#include <string>

namespace cs {

std::string build_match_share_page(const std::string& matchJson);

}  // namespace cs
