#pragma once
// ---------------------------------------------------------------------------
// Team mode configuration: every dial the 5v5 team mode reads, with its
// default, its bounds and the one-line description the admin panel shows.
//
// The values live in the `team_config` table (key/value, host-authoritative,
// edited from the admin panel's Team Mode section). THIS FILE IS THE LIST OF
// KEYS AND THEIR DEFAULTS; a key missing from the table reads as its default,
// so a fresh database and a database that predates a key behave identically.
//
// Two keys are the release gate (see docs/TEAM_MODE.md, "Release gating"):
//
//   team_mode_enabled        default false  -- the public switch
//   team_mode_admin_preview  default true   -- admins may use it while gated
//
// Everything else is game tuning. Nothing here is compiled into behaviour:
// TeamService reads the table through TeamRepository::config() on every
// request that needs a value, so a change in the panel is live immediately.
//
// Header-only and dependency-free so tools/ can include it too.
// ---------------------------------------------------------------------------

#include <cstdlib>
#include <string>
#include <vector>

namespace cs {
namespace team_config {

enum class Kind { Bool, Int, Text };

struct KeyDef {
    const char* key;
    Kind kind;
    const char* defaultValue;  // as stored: "0"/"1" for Bool, decimal for Int
    long long minValue;        // Int only
    long long maxValue;        // Int only
    const char* group;         // the admin panel's card
    const char* description;
};

// clang-format off
inline const KeyDef kKeys[] = {
    // ---- release gate ----------------------------------------------------
    {"team_mode_enabled",          Kind::Bool, "0", 0, 1, "Release gate",
     "Public switch. Off: only admins can see or use team mode (see admin preview)."},
    {"team_mode_admin_preview",    Kind::Bool, "1", 0, 1, "Release gate",
     "While the public switch is off, admin accounts may still use everything. Off + off = nobody."},

    // ---- teams -----------------------------------------------------------
    // 20 Dec 2026 (the owner): making a team is free and needs 10 matches.
    {"team_create_fee_cents",      Kind::Int, "0", 0, 100000000, "Teams",
     "Wallet fee to create a team, in cents (15000 = $150). 0 = free."},
    {"team_min_games",             Kind::Int, "10", 0, 10000, "Teams",
     "Completed matches (present to the end) a player needs before creating a team."},
    {"team_max_members",           Kind::Int, "8", 5, 20, "Teams",
     "Roster size including the owner."},
    {"team_max_managers",          Kind::Int, "2", 0, 10, "Teams",
     "How many managers an owner may promote."},
    {"team_rename_fee_cents",      Kind::Int, "2500", 0, 100000000, "Teams",
     "Wallet fee to rename a team after creation, in cents."},
    {"team_rename_cooldown_days",  Kind::Int, "7", 0, 365, "Teams",
     "Days between renames."},
    {"team_owner_inactive_days",   Kind::Int, "30", 1, 365, "Teams",
     "Days without a login before the longest-serving manager may claim ownership."},
    {"team_logo_max_bytes",        Kind::Int, "2097152", 65536, 10485760, "Teams",
     "Largest logo upload accepted, in bytes."},

    // ---- joining ---------------------------------------------------------
    {"team_leave_cooldown_ladder", Kind::Text, "1,3,7", 0, 0, "Joining",
     "Leave cooldowns in days for the 1st, 2nd, 3rd+ leave inside the rolling window. Kicked players get the first rung."},
    {"team_leave_ladder_window_days", Kind::Int, "7", 1, 90, "Joining",
     "Rolling window for the cooldown ladder; it resets after this many clean days."},
    {"team_invite_expiry_days",    Kind::Int, "7", 1, 90, "Joining",
     "Days an invite stays open."},
    {"team_max_pending_requests",  Kind::Int, "5", 1, 50, "Joining",
     "Join requests a player may have open at once."},
    {"team_lft_expiry_days",       Kind::Int, "14", 1, 365, "Joining",
     "'Looking for a team' switches itself off after this many days without a login."},

    // ---- seasons and scoring --------------------------------------------
    // 20 Dec 2026 (the owner): the old league stays open until its season ends.
    {"old_league_open",            Kind::Bool, "1", 0, 1, "Seasons & scoring",
     "The OLD League queue and challenges. On: open until the running old season ends (at the latest four hours before the new league starts). Off: closed now, players are told when the new league starts."},
    {"team_season_length_days",    Kind::Int, "90", 7, 366, "Seasons & scoring",
     "Only the suggested length when an admin makes a team season by hand. Seasons that start by themselves cover three normal seasons."},
    {"team_points_win",            Kind::Int, "3", 0, 100, "Seasons & scoring",
     "Points for a queue win."},
    {"team_points_win_bonus",      Kind::Int, "1", 0, 100, "Seasons & scoring",
     "Extra points for winning by the margin below."},
    {"team_points_loss",           Kind::Int, "2", 0, 100, "Seasons & scoring",
     "Points taken for a queue loss."},
    {"team_points_loss_extra",     Kind::Int, "1", 0, 100, "Seasons & scoring",
     "Extra points taken for losing by the margin below."},
    {"team_points_margin",         Kind::Int, "10", 1, 30, "Seasons & scoring",
     "Round difference that triggers the bonus / extra."},
    {"team_points_floor_zero",     Kind::Bool, "1", 0, 1, "Seasons & scoring",
     "Shown points never go below 0 (the raw total is kept for admins)."},
    {"team_reward_min_matches",    Kind::Int, "5", 1, 100, "Seasons & scoring",
     "Team matches this season a team needs before its placement pays a season reward. Every team is ranked; this gates the prize only (8 Oct 2026, was team_ranked_min_matches)."},
    {"team_farm_cap_per_week",     Kind::Int, "3", 0, 100, "Seasons & scoring",
     "Times a pair of teams can score points against each other per rolling 7 days (0 = unlimited)."},

    // ---- the new League's points (24 Dec 2026) ------------------
    // Each match is scored once, with the numbers set at that moment: a
    // change counts for matches scored after it, never for earlier ones.
    {"league_points_on",           Kind::Bool, "1", 0, 1, "League points",
     "Score the normal 5v5 matches of fives for the new League. Off: nothing new is scored (the matches are still saved, and are scored when it is switched back on)."},
    {"league_points_win",          Kind::Int, "3", 0, 100, "League points",
     "Points for a win against a mixed side."},
    {"league_points_loss",         Kind::Int, "0", 0, 100, "League points",
     "Points for a loss against a mixed side."},
    {"league_points_win_five",     Kind::Int, "4", 0, 100, "League points",
     "Points for a win against a five."},
    {"league_points_loss_five",    Kind::Int, "1", 0, 100, "League points",
     "Points for a loss against a five. Giving up always gives 0."},
    {"league_points_draw",         Kind::Int, "1", 0, 100, "League points",
     "Points for a draw against a mixed side."},
    {"league_points_draw_five",    Kind::Int, "2", 0, 100, "League points",
     "Points for a draw against a five."},
    {"league_min_rounds",          Kind::Int, "10", 1, 30, "League points",
     "Rounds a match needs to count, unless a side gave up."},
    {"team_same_five_per_season",  Kind::Int, "2", 0, 100, "League points",
     "Home and away: matches a season that count against the same five (three or more of the same players). 0 = no limit."},
    {"team_same_five_per_week",    Kind::Int, "0", 0, 100, "League points",
     "Matches a week (Monday to Sunday, UK clock) that count against the same five. 0 = no limit, as the owner decided."},
    {"league_start_matches",       Kind::Int, "5", 0, 50, "League points",
     "Starting matches every team has in its score: score = (points + start matches x start average) / (matches + start matches)."},
    {"league_start_average",       Kind::Int, "2", 0, 10, "League points",
     "Points each starting match is worth."},

    // ---- queue -----------------------------------------------------------
    {"team_queue_window_start",    Kind::Int, "10", 0, 10000, "Queue",
     "Initial points window for team matchmaking."},
    {"team_queue_window_step",     Kind::Int, "10", 0, 10000, "Queue",
     "Points added to the window every widening interval."},
    {"team_queue_window_interval_s", Kind::Int, "30", 5, 3600, "Queue",
     "Seconds between window widenings."},

    // ---- major -----------------------------------------------------------
    // 10 Nov 2026: the Major is made when a season ends and played over
    // about two weeks (it replaced major_gap_days / major_round_gap_days, a
    // round a week). Days are counted from the season's end.
    {"major_times_days",           Kind::Int, "3", 1, 14, "Major",
     "Days the qualified teams' captains get to tick the times they can play. Matches start after this."},
    {"major_quarter_by_day",       Kind::Int, "7", 2, 60, "Major",
     "Last day for the quarter-finals, counted from the season's end."},
    {"major_semi_by_day",          Kind::Int, "10", 3, 60, "Major",
     "Last day for the semi-finals, counted from the season's end."},
    {"major_final_by_day",         Kind::Int, "14", 4, 60, "Major",
     "Last day for the final, counted from the season's end. The calendar the captains tick runs up to here."},
    {"major_min_notice_hours",     Kind::Int, "12", 0, 168, "Major",
     "A match is never set for sooner than this after its time is decided."},
    {"major_rest_hours",           Kind::Int, "12", 0, 168, "Major",
     "A team's next Major match starts at least this long after its last one ended."},
    {"major_fallback_slot",        Kind::Text, "19:00", 0, 0, "Major",
     "UK time (HH:MM) used when two teams' ticked times never overlap: the first day that fits. An admin can move it."},
    {"major_min_slot_hours",       Kind::Int, "2", 1, 12, "Major",
     "Hours both teams must be free for a best of 1."},
    {"major_slot_hours_bo3",       Kind::Int, "3", 1, 12, "Major",
     "Hours both teams must be free for a best of 3 (the semi-finals and the final)."},
    {"major_min_teams",            Kind::Int, "2", 2, 8, "Major",
     "Fewer qualified teams than this and no Major is created."},
    {"major_readyup_minutes",      Kind::Int, "20", 5, 120, "Major",
     "The match opens this many minutes before its time: the teams can press LEAGUE from then."},
    {"major_noshow_grace_minutes", Kind::Int, "10", 0, 120, "Major",
     "Minutes after the scheduled time before the forfeit countdown starts."},
    {"major_noshow_forfeit_minutes", Kind::Int, "20", 1, 240, "Major",
     "Minutes after the match time at which a team that never queued loses. Neither queued: an admin decides."},
    {"major_veto_timer_seconds",   Kind::Int, "60", 10, 600, "Major",
     "Seconds per veto action before the host picks for the team."},
    {"major_chat_retention_days",  Kind::Int, "7", 1, 90, "Major",
     "Waiting-room chat kept this long after the match."},
    {"major_reschedule_auto_approve", Kind::Bool, "1", 0, 1, "Major",
     "A time both teams agreed on is applied without an admin if it is still before the current slot."},
    {"major_map_pool",             Kind::Text, "", 0, 0, "Major",
     "Comma-separated map pool for Majors. Empty = the active matchmaking pool."},
    {"major_servers",              Kind::Text, "", 0, 0, "Major",
     "Comma-separated game-server ids reserved for Major matches. Empty = any matchmaking server."},

    // ---- discord ---------------------------------------------------------
    {"team_discord_webhook",       Kind::Text, "", 0, 0, "Discord",
     "Webhook URL for bracket updates and results (the bot reads the outbox instead when it is present). Empty = off."},
};
// clang-format on

inline const KeyDef* find(const std::string& key)
{
    for (const KeyDef& def : kKeys) {
        if (key == def.key) {
            return &def;
        }
    }
    return nullptr;
}

/**
 * Validates a value the admin panel sent for `def`, normalising it into the
 * stored form. False with `errorOut` set when it is out of bounds or the
 * wrong shape.
 */
inline bool normalise(const KeyDef& def, const std::string& raw, std::string& storedOut,
                      std::string& errorOut)
{
    errorOut.clear();
    std::string value = raw;
    while (!value.empty() && (value.back() == ' ' || value.back() == '\n' || value.back() == '\r' ||
                              value.back() == '\t')) {
        value.pop_back();
    }
    std::size_t lead = 0;
    while (lead < value.size() && (value[lead] == ' ' || value[lead] == '\t')) {
        ++lead;
    }
    value.erase(0, lead);

    switch (def.kind) {
    case Kind::Bool:
        if (value == "1" || value == "true" || value == "on" || value == "yes") {
            storedOut = "1";
            return true;
        }
        if (value == "0" || value == "false" || value == "off" || value == "no") {
            storedOut = "0";
            return true;
        }
        errorOut = std::string(def.key) + " must be on or off.";
        return false;
    case Kind::Int: {
        if (value.empty()) {
            errorOut = std::string(def.key) + " needs a whole number.";
            return false;
        }
        char* end = nullptr;
        const long long parsed = std::strtoll(value.c_str(), &end, 10);
        if (end == nullptr || *end != '\0') {
            errorOut = std::string(def.key) + " needs a whole number.";
            return false;
        }
        if (parsed < def.minValue || parsed > def.maxValue) {
            errorOut = std::string(def.key) + " must be between " + std::to_string(def.minValue) +
                       " and " + std::to_string(def.maxValue) + ".";
            return false;
        }
        storedOut = std::to_string(parsed);
        return true;
    }
    case Kind::Text:
        if (value.size() > 255) {
            errorOut = std::string(def.key) + " is too long (255 characters at most).";
            return false;
        }
        storedOut = value;
        return true;
    }
    errorOut = "Unknown setting kind.";
    return false;
}

/** "1,3,7" -> {1,3,7}; malformed entries are skipped, an empty list is {0}. */
inline std::vector<long long> parse_int_list(const std::string& text)
{
    std::vector<long long> out;
    std::string current;
    const auto flush = [&] {
        if (!current.empty()) {
            char* end = nullptr;
            const long long parsed = std::strtoll(current.c_str(), &end, 10);
            if (end != nullptr && *end == '\0') {
                out.push_back(parsed);
            }
            current.clear();
        }
    };
    for (char c : text) {
        if (c == ',' || c == ';' || c == ' ') {
            flush();
        } else {
            current.push_back(c);
        }
    }
    flush();
    if (out.empty()) {
        out.push_back(0);
    }
    return out;
}

/** "a,b,c" -> {"a","b","c"}, trimmed, empties dropped. */
// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
inline std::vector<std::string> parse_text_list(const std::string& text)
{
    std::vector<std::string> out;
    std::string current;
    const auto flush = [&] {
        std::size_t start = 0;
        while (start < current.size() && current[start] == ' ') ++start;
        std::size_t stop = current.size();
        while (stop > start && current[stop - 1] == ' ') --stop;
        if (stop > start) {
            out.push_back(current.substr(start, stop - start));
        }
        current.clear();
    };
    for (char c : text) {
        if (c == ',' || c == ';') {
            flush();
        } else {
            current.push_back(c);
        }
    }
    flush();
    return out;
}

}  // namespace team_config
}  // namespace cs
