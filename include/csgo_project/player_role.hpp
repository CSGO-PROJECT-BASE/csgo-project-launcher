#pragma once

// A player's usual role (AWPer, entry, lurker, anchor or support) worked out
// from the playstyle counts the host keeps for each analysed map
// (match_analysis_style). It is the same rule the launcher's Playstyle panel
// uses (ui/src/analysis.ts, styleFigures and roleFits), written again here so
// the host can use it when it splits a match into two teams and so the lobby
// screen can show each player's role.
//
// 2 Nov 2026.

#include <map>
#include <string>
#include <vector>

namespace cs::player_role {

using Counts = std::map<std::string, double>;

// Rounds needed before a role is named (STYLE_MIN_ROUNDS in the launcher).
constexpr double kMinRounds = 40.0;

struct Fit {
    std::string id;  // "awper", "entry", "lurker", "anchor" or "support"
    int score = 0;   // 0 to 100
};

// How well the counts fit each role, best first. `community` is everybody's
// counts added together; pass nullptr when there are too few of them.
std::map<std::string, int> fits(const Counts& counts, const Counts* community);

// The role to show and balance on:
//   ""          not enough rounds yet, so nothing is said
//   "allround"  enough rounds, but no role fits clearly
//   otherwise   the best fitting role, when it scores 50 or more
std::string main_role(const Counts& counts, const Counts* community);

// ---------------------------------------------------------------------------
// ROLES BY SIDE, for the personal coach only (22 Dec 2026). Team balancing and
// the lobby keep main_role above, unchanged (the owner to decide).
//
// T side:  entry, second, lurker, support, awper.
// CT side: anchor, rotator, aggressor, awper.
// "allround" when nothing fits. The counts are one side's counts from
// match_coach::side_counts (one map, or several maps added together).
// ---------------------------------------------------------------------------

constexpr int kWindowMaps = 15;   // the player's last maps of the same mode
constexpr int kLeaningMaps = 5;   // 5 to 9 maps: "leaning"
constexpr int kMainMaps = 10;     // 10 or more: the main role
constexpr int kNameFit = 55;      // a window role is named from this fit ...
constexpr int kNameGap = 10;      // ... and this far ahead of the next role
constexpr int kFlexFit = 50;      // two roles this good and close: "flex"
constexpr int kMapFit = 60;       // this map's role is clear from this fit
constexpr int kSideRoundsMin = 5; // fewer rounds on a side: no role for it
constexpr int kClearlyDifferent = 15;  // this map's role beats the usual one only when this far ahead

// The roles of one side, in tie order.
const std::vector<std::string>& side_roles(const std::string& side);
bool is_side_role(const std::string& side, const std::string& role);

// How well one side's counts fit each of that side's roles, 0 to 100.
std::map<std::string, int> side_fits(const Counts& counts, const std::string& side);

struct SideRole {
    std::string role;   // "entry" ... ; "allround"; "" when not known
    std::string kind;   // "set", "map", "main", "leaning", "flex", "allround" or "" (not known)
    std::string other;  // flex: the second role
    int fit = 0;
    int maps = 0;       // maps behind a window role
};

// This map's role on one side: named when the best fit is kMapFit or more.
SideRole map_role(const Counts& oneMap, const std::string& side);

// The role over the player's recent maps (newest first; the first
// kWindowMaps are used). Fewer than kLeaningMaps: nothing.
SideRole window_role(const std::vector<Counts>& maps, const std::string& side);

// The role the coach speaks to: the one the player set, else this map's when
// it is clear, else the window's (for flex, whichever of the two fit this map
// better), else all-round.
SideRole coach_role(const std::string& setRole, const SideRole& thisMap, const SideRole& window,
                    const Counts& oneMap, const std::string& side);

}  // namespace cs::player_role
