#pragma once

// ---------------------------------------------------------------------------
// THE SEASON PASS, LINKED TO THE GAME (6 Nov 2026).
//
// the owner: "tie in the launcher battlepass to the in game one (link them)". The
// host is the one place the pass lives (Stars, laps, claims; see
// inventory_pass.cpp and the project note PASS_LINK_SPEC.md). The launcher's
// page reads it with pass_state; the GAME reads it from inventory.txt, in the
// "cs_operation" block csgo_gc has read since the operation's first stage
// (csgo_gc/client_operation.h) -- which until now only ever came from the
// test file csgo_gc/operation_test.txt.
//
// This header is the launcher's half of that hand-over, and nothing else: it
// reads a pass_state answer and writes the block. No Windows, no database, so
// it is tested on Linux (tools/season_pass_link_tests.cpp).
//
// The block, as written (beside cs_voucher, inside the part of inventory.txt
// whose change is a change -- see gc_document_body):
//
//     "cs_operation"
//     {
//         "season"   "10"     the game's operation slot; absent block = off
//         "balance"  "<Stars to spend>"
//         "earned"   "<Stars earned this season>"
//         "premium"  "1"
//         "lap"      "<0-based lap>"
//         "claimed"  "<the lap's claimed tiers, a bit mask, decimal>"
//         "cases"    "<def> <def> <def> <def> <def> <def>"   the lap's six case slots
//         "host"     "1"      the host's: wins over csgo_gc/operation_test.txt
//         "track"    "2"      only on the new track (20 Dec 2026, track=2 from the host)
//         "cs2cases" "<def> <def> <def>"   the new track's case slots 6-8 (tiers 2, 8, 15)
//     }
//
// A player the pass is not live for (live=0: not an admin while it is
// admins-only) gets NO block, which csgo_gc reads as "off": no Armory button,
// no pass button, and nothing to spend.
// ---------------------------------------------------------------------------

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace cs {
namespace season_pass {

// The in-game operation slot the pass and the Armory live in (items_game
// "seasonaloperations" index 10, which our season replaces whole). Not the
// launcher's season number: that one counts the Stars, this one only tells
// the game which pages to open.
constexpr int kGameOperationSeason = 10;

struct LinkState {
    bool parsed = false;    // the answer was a pass_state answer at all
    bool live = false;      // the pass is on for this player
    long long earned = 0;   // Stars earned this season
    long long balance = 0;  // Stars to spend
    int lap = 0;            // 0-based
    std::uint32_t claimed = 0;  // the current lap's claimed tiers, bit (tier - 1)
    int caseDefs[6] = {0, 0, 0, 0, 0, 0};  // def index per case slot, 0 = unknown
    int track = 1;                         // 2 = the new track (20 Dec 2026)
    int cs2CaseDefs[3] = {0, 0, 0};        // the new track's slots 6-8, 0 = unknown
};

namespace link_detail {

inline bool starts_with(const std::string& text, const char* prefix, std::size_t& valueAt)
{
    std::size_t i = 0;
    for (; prefix[i] != '\0'; ++i) {
        if (i >= text.size() || text[i] != prefix[i]) {
            return false;
        }
    }
    valueAt = i;
    return true;
}

inline long long number(const std::string& text, std::size_t from)
{
    return std::strtoll(text.c_str() + from, nullptr, 10);
}

}  // namespace link_detail

/**
 * Reads a pass_state answer (key=value lines, as the host sends them).
 * `live` is true only when the host said live=1; an older host that sends
 * the numbers without a live line is read as live (it would not have sent
 * them otherwise). Returns false when the lines are not a pass_state answer.
 */
inline bool parse_link_state(const std::vector<std::string>& lines, LinkState& out)
{
    out = LinkState{};
    bool sawOk = false;
    bool sawLive = false;
    bool sawEarned = false;
    for (std::string line : lines) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        std::size_t at = 0;
        if (link_detail::starts_with(line, "ok=", at)) {
            sawOk = line.compare(at, std::string::npos, "1") == 0;
        } else if (link_detail::starts_with(line, "live=", at)) {
            sawLive = true;
            out.live = line.compare(at, std::string::npos, "1") == 0;
        } else if (link_detail::starts_with(line, "earned=", at)) {
            sawEarned = true;
            out.earned = link_detail::number(line, at);
        } else if (link_detail::starts_with(line, "balance=", at)) {
            out.balance = link_detail::number(line, at);
        } else if (link_detail::starts_with(line, "lap=", at)) {
            out.lap = static_cast<int>(link_detail::number(line, at));
        } else if (link_detail::starts_with(line, "claimed=", at)) {
            out.claimed = static_cast<std::uint32_t>(std::strtoull(line.c_str() + at, nullptr, 10));
        } else if (link_detail::starts_with(line, "caseDef=", at)) {
            // caseDef=<slot>\t<def index>
            char* end = nullptr;
            const long slot = std::strtol(line.c_str() + at, &end, 10);
            if (end != nullptr && *end == '\t' && slot >= 0 && slot < 9) {
                const long def = std::strtol(end + 1, nullptr, 10);
                const int value = def > 0 && def < 100000 ? static_cast<int>(def) : 0;
                if (slot < 6) {
                    out.caseDefs[slot] = value;
                } else {
                    out.cs2CaseDefs[slot - 6] = value;
                }
            }
        } else if (link_detail::starts_with(line, "track=", at)) {
            out.track = link_detail::number(line, at) == 2 ? 2 : 1;
        }
    }
    if (!sawOk) {
        return false;
    }
    if (!sawLive) {
        out.live = sawEarned;
    }
    if (out.earned < 0) out.earned = 0;
    if (out.balance < 0) out.balance = 0;
    if (out.lap < 0) out.lap = 0;
    out.claimed &= 0xFFFFFu;  // twenty tiers
    out.parsed = true;
    return true;
}

/** The inventory.txt block for this state, or "" when the pass is not live (no block = off). */
inline std::string gc_operation_block(const LinkState& state)
{
    if (!state.parsed || !state.live) {
        return std::string();
    }
    std::string cases;
    for (int slot = 0; slot < 6; ++slot) {
        if (slot > 0) {
            cases += ' ';
        }
        cases += std::to_string(state.caseDefs[slot]);
    }
    std::string block = "\"cs_operation\"\n{\n";
    const auto field = [&block](const char* key, const std::string& value) {
        block += "\t\"";
        block += key;
        block += "\"\t\t\"";
        block += value;
        block += "\"\n";
    };
    field("season", std::to_string(kGameOperationSeason));
    field("balance", std::to_string(state.balance));
    field("earned", std::to_string(state.earned));
    field("premium", "1");
    field("lap", std::to_string(state.lap));
    field("claimed", std::to_string(state.claimed));
    field("cases", cases);
    field("host", "1");
    if (state.track == 2) {
        // 20 Dec 2026: csgo_gc packs these for the game's pass page. An older
        // csgo_gc skips keys it does not know.
        field("track", "2");
        field("cs2cases", std::to_string(state.cs2CaseDefs[0]) + ' ' + std::to_string(state.cs2CaseDefs[1]) + ' ' +
                              std::to_string(state.cs2CaseDefs[2]));
    }
    block += "}\n";
    return block;
}

}  // namespace season_pass
}  // namespace cs
