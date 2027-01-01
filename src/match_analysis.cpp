// Turns the numbers read from a match recording into the analysis under a
// match, and saves them. What other files may use from here is listed in
// match_analysis.hpp.

#include "csgo_project/match_analysis.hpp"
#include "csgo_project/coach_session.hpp"

#include "csgo_project/database_manager.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/match_coach.hpp"
#include "csgo_project/player_role.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>

namespace cs {
namespace match_analysis {

namespace {

// How long a map's coach counts are kept.
constexpr long long kCoachCountsKeep = 180LL * 24 * 3600;

// The figures kept as columns: the name the reader uses and the column name.
// Adding one here needs the matching column added to the table below (and an
// ALTER TABLE for hosts that already made the table).
struct Metric {
    const char* json;
    const char* column;
};
constexpr Metric kMetrics[] = {
    {"rating", "rating"},
    {"adr", "adr"},
    {"kast", "kast"},
    {"kd", "kd"},
    {"swing", "swing"},
    {"survivedPct", "survived_pct"},
    {"headshotPct", "headshot_pct"},
    {"accuracy", "accuracy"},
    {"headAccuracy", "head_accuracy"},
    {"spottedAccuracy", "spotted_accuracy"},
    {"sprayAccuracy", "spray_accuracy"},
    {"counterStrafe", "counter_strafe"},
    {"reactionMs", "reaction_ms"},
    {"crosshairDegrees", "crosshair_degrees"},
    {"enemiesPerFlash", "enemies_per_flash"},
    {"teamPerFlash", "team_per_flash"},
    {"blindPerFlash", "blind_per_flash"},
    {"damagePerHe", "damage_per_he"},
    {"utilityAdr", "utility_adr"},
    {"unusedUtility", "unused_utility"},
    {"tradeKillPct", "trade_kill_pct"},
    {"tradedDeathPct", "traded_death_pct"},
    {"openingWinPct", "opening_win_pct"},
    {"openingAttemptPct", "opening_attempt_pct"},
    {"clutchWinPct", "clutch_win_pct"},
    // The same player's rating and damage on each side of the map; read from
    // the player's "t" and "ct" figures rather than the whole-map ones.
    {"tRating", "t_rating"},
    {"ctRating", "ct_rating"},
    {"tAdr", "t_adr"},
    {"ctAdr", "ct_adr"},
};
constexpr std::size_t kMetricCount = sizeof(kMetrics) / sizeof(kMetrics[0]);

constexpr std::size_t kMaxBodyBytes = 3u << 20;
constexpr long long kCommunityDays = 30;
constexpr long long kCommunityCacheSeconds = 600;
constexpr int kRecentMaps = 20;
// The most maps one season's answer is worked out from.
constexpr int kSeasonMaps = 300;
// The community's spread of each figure is taken from at most this many of
// the newest player maps.
constexpr int kSpreadRows = 4000;
// A map with no analysis this long after it ended is not going to get one.
constexpr long long kPendingSeconds = 2 * 3600;

// 14 Nov 2026: 5v5 and Wingman are kept apart. Every average below is worked
// out for one game mode at a time: 0 is every map together (what older
// launchers still ask for), 1 is 5v5 (competitive, the League and
// the cups), 2 is Wingman. The caches are kept per mode.
constexpr int kModeAll = 0;
constexpr int kMode5v5 = 1;
constexpr int kModeWingman = 2;

int clean_mode(int mode)
{
    return mode == kMode5v5 || mode == kModeWingman ? mode : kModeAll;
}

std::map<int, std::pair<long long, std::string>> g_communityCache;  // mode -> when, answer
long long g_communityCachedAt = 0;  // set to 0 to throw every mode's copy away

std::string text_of(const std::optional<std::string>& column)
{
    return column ? *column : std::string();
}

long long to_ll(const std::optional<std::string>& column)
{
    return column && !column->empty() ? std::strtoll(column->c_str(), nullptr, 10) : 0;
}

std::string number_text(double value)
{
    if (!std::isfinite(value)) {
        return "0";
    }
    // Written straight into a small buffer: the same text a stream set to
    // 10 figures gives, without making a stream for every number (a season's
    // answer holds several thousand of them).
    const double rounded = std::round(value * 100.0) / 100.0;
    char buffer[40];
    const std::to_chars_result written = std::to_chars(buffer, buffer + sizeof(buffer),
                                                       rounded == 0.0 ? 0.0 : rounded,  // never "-0"
                                                       std::chars_format::general, 10);
    return std::string(buffer, written.ptr);
}

bool all_digits(const std::string& text)
{
    if (text.empty() || text.size() > 20) {
        return false;
    }
    for (const char c : text) {
        if (!std::isdigit(static_cast<unsigned char>(c))) {
            return false;
        }
    }
    return true;
}

// A recording's file name, reduced the same way EloService::record_demo
// reduces it, so the two always compare equal.
std::string clean_filename(const std::string& raw)
{
    std::string filename;
    for (const char c : raw) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (std::isalnum(u) || c == '_' || c == '-' || c == '.') {
            filename.push_back(c);
        } else if (c == '/' || c == '\\') {
            filename.clear();
        }
        if (filename.size() >= 180) {
            break;
        }
    }
    return filename;
}

std::string metric_columns(const std::string& prefix = std::string())
{
    std::string out;
    for (const Metric& metric : kMetrics) {
        if (!out.empty()) {
            out += ", ";
        }
        out += prefix + metric.column;
    }
    return out;
}

// A rank letter and the skill rating it covers. The letters are the ones
// cs::rank_tier_for_rating gives (A1 to A3 are "A", and so on), 600 points
// each; Star players are measured with the A players, there being too few of
// them to make an average of their own.
struct RankBand {
    std::string tier;
    long long low = 0;   // from this rating
    long long high = 0;  // up to, not including, this one
};

RankBand rank_band_for_rating(long long rating)
{
    if (rating >= 2400) return {"A", 2400, 1000000};
    if (rating >= 1800) return {"B", 1800, 2400};
    if (rating >= 1200) return {"C", 1200, 1800};
    if (rating >= 600) return {"D", 600, 1200};
    return {"E", -1000000, 600};
}

// The player's own rank letter, from the competitive rating. False while
// they are still in placements (their rating is not shown anywhere, so it is
// not given away here either) or when they have no rating at all.
//
// 14 Nov 2026: for Wingman it is the Wingman rating (its own table, its own
// placements), so a Wingman player is measured against Wingman players of
// their own Wingman rank.
const char* rating_table_for(int mode)
{
    return mode == kModeWingman ? "player_elo_wingman" : "player_elo";
}

bool player_rank_band(DatabaseManager& database, unsigned long long steamId, int placementMatches, RankBand& band,
                      int mode = kModeAll)
{
    std::vector<DbRow> rows;
    if (!database.query(std::string("SELECT skill_rating, placement_matches_played FROM ") + rating_table_for(mode) +
                            " WHERE steam_id = ?",
                        {steamId}, rows) ||
        rows.empty() || rows[0].columns.size() != 2) {
        return false;
    }
    if (to_ll(rows[0].columns[1]) < placementMatches) {
        return false;
    }
    band = rank_band_for_rating(to_ll(rows[0].columns[0]));
    return true;
}

// Each rank letter's averages, kept for 10 minutes like the community's.
std::map<std::string, std::pair<long long, std::string>> g_rankCache;

// The community's average of every figure over the last 30 days, as the
// inside of a JSON object. Worked out at most every 10 minutes.
//
// With a rank band it is the same answer for the players of that rank only
// (by the rating they hold now, placements left out), so that a player can be
// measured against their own level instead of against everybody.
//
// `mode` (14 Nov 2026): only the maps of that game mode (see kModeAll), and
// for a rank band the rank of that mode's own rating.
std::string community_json(DatabaseManager& database, long long now, const RankBand* band = nullptr,
                           int placementMatches = 10, int mode = kModeAll)
{
    mode = clean_mode(mode);
    const std::string rankKey = band == nullptr ? std::string() : band->tier + "#" + std::to_string(mode);
    if (band == nullptr) {
        const auto cached = g_communityCache.find(mode);
        if (g_communityCachedAt != 0 && cached != g_communityCache.end() &&
            now - cached->second.first < kCommunityCacheSeconds) {
            return cached->second.second;
        }
    } else {
        const auto cached = g_rankCache.find(rankKey);
        if (cached != g_rankCache.end() && now - cached->second.first < kCommunityCacheSeconds) {
            return cached->second.second;
        }
    }
    const std::string modeClause = mode == kModeAll ? std::string() : std::string(" AND p.mode = ?");
    const std::string source =
        band == nullptr
            ? std::string(" FROM match_analysis_player p WHERE p.created_at > ?") + modeClause
            : std::string(" FROM match_analysis_player p JOIN ") + rating_table_for(mode) +
                  " e ON e.steam_id = p.steam_id"
                  " WHERE p.created_at > ? AND e.skill_rating >= ? AND e.skill_rating < ?"
                  " AND e.placement_matches_played >= ?" + modeClause;
    std::vector<DbValue> params = {now - kCommunityDays * 24 * 3600};
    if (band != nullptr) {
        params.push_back(band->low);
        params.push_back(band->high);
        params.push_back(static_cast<long long>(placementMatches));
    }
    if (mode != kModeAll) {
        params.push_back(static_cast<long long>(mode));
    }
    std::string sql = "SELECT COUNT(*)";
    for (const Metric& metric : kMetrics) {
        sql += std::string(", AVG(p.") + metric.column + ")";
    }
    sql += source;
    std::vector<DbRow> rows;
    std::string out = band == nullptr ? std::string("{\"maps\":0}")
                                      : "{\"tier\":\"" + band->tier + "\",\"maps\":0}";
    if (database.query(sql, params, rows) && !rows.empty() &&
        rows[0].columns.size() == kMetricCount + 1) {
        std::ostringstream json;
        json << "{";
        if (band != nullptr) {
            json << "\"tier\":\"" << band->tier << "\",";
        }
        json << "\"maps\":" << to_ll(rows[0].columns[0]);
        for (std::size_t i = 0; i < kMetricCount; ++i) {
            const auto& column = rows[0].columns[i + 1];
            if (column && !column->empty()) {
                json << ",\"" << kMetrics[i].json << "\":" << number_text(std::strtod(column->c_str(), nullptr));
            }
        }
        // The spread: for each figure, the value 10%, 20% ... 90% of player
        // maps fall below. The launcher uses it to say "better than 7 in 10".
        rows.clear();
        if (database.query("SELECT " + metric_columns("p.") + source +
                               " ORDER BY p.created_at DESC LIMIT " + std::to_string(kSpreadRows),
                           params, rows) &&
            rows.size() >= 20) {
            json << ",\"deciles\":{";
            bool firstMetric = true;
            for (std::size_t i = 0; i < kMetricCount; ++i) {
                std::vector<double> values;
                values.reserve(rows.size());
                for (const DbRow& row : rows) {
                    if (i < row.columns.size() && row.columns[i] && !row.columns[i]->empty()) {
                        values.push_back(std::strtod(row.columns[i]->c_str(), nullptr));
                    }
                }
                if (values.size() < 20) {
                    continue;
                }
                std::sort(values.begin(), values.end());
                json << (firstMetric ? "" : ",") << "\"" << kMetrics[i].json << "\":[";
                firstMetric = false;
                for (int decile = 1; decile <= 9; ++decile) {
                    const std::size_t at = std::min(values.size() - 1, values.size() * decile / 10);
                    json << (decile > 1 ? "," : "") << number_text(values[at]);
                }
                json << "]";
            }
            json << "}";
        }
        json << "}";
        out = json.str();
    }
    if (band != nullptr) {
        g_rankCache[rankKey] = {now, out};
        return out;
    }
    if (g_communityCachedAt == 0) {
        g_communityCache.clear();  // thrown away since last time: start again
    }
    g_communityCache[mode] = {now, out};
    g_communityCachedAt = now;
    return out;
}

// Which played map a recording belongs to. The plugin's demo_finished event
// is the normal answer (match_demos). For recordings made before that event
// existed, the server name in the recording ("CS:GO Project Match <id>")
// and the map are matched against the scored maps.
std::string find_match_key(DatabaseManager& database, const std::string& filename, const std::string& serverName,
                           const std::string& map, long long& createdAtOut, bool& knownOut)
{
    knownOut = false;
    std::vector<DbRow> rows;
    if (database.query("SELECT match_key, created_at FROM match_demos WHERE filename = ?", {filename}, rows) &&
        !rows.empty()) {
        knownOut = true;
        createdAtOut = to_ll(rows[0].columns[1]);
        return text_of(rows[0].columns[0]);
    }
    const std::string marker = "Match ";
    const std::size_t at = serverName.rfind(marker);
    if (at == std::string::npos) {
        return std::string();
    }
    std::string matchId;
    for (std::size_t i = at + marker.size(); i < serverName.size() && matchId.size() < 120; ++i) {
        const char c = serverName[i];
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') {
            matchId.push_back(c);
        } else {
            break;
        }
    }
    if (matchId.empty()) {
        return std::string();
    }
    rows.clear();
    if (!database.query("SELECT match_id, MAX(timestamp) FROM elo_history"
                        " WHERE match_id LIKE CONCAT(?, '#m%') AND map_name = ? GROUP BY match_id",
                        {matchId, map}, rows) ||
        rows.size() != 1) {
        return std::string();
    }
    knownOut = true;
    createdAtOut = to_ll(rows[0].columns[1]);
    return text_of(rows[0].columns[0]);
}


// ---------------------------------------------------------------------------
// The in-game CS:GO Project Stats screen (4 Oct 2026).
//
// The game's own stats screen asks the game coordinator for a player's
// matches. The coordinator asks the player's launcher, and the launcher asks
// here (GET /v1/stats/game_stats). What goes back is plain lines of text, one
// thing per line with tabs between the values, because the coordinator inside
// the game reads it and has no JSON reader:
//
//   P  one step of the community's spread for a game mode (see spread_lines)
//   M  one played map: when, which map, the score and the player's totals
//   H  that map's hits with one weapon, by body area (weapon, then head,
//      chest, stomach, arms, legs)
//   E  one thing that happened on that map: a kill, a death or a grenade,
//      with where the player and the other player stood
//
// Each map's lines are worked out once, when its analysis is stored, and kept
// in match_game_stats. Maps analysed before this existed are filled in the
// first time the player's stats are asked for.
// ---------------------------------------------------------------------------

constexpr int kGameStatsMaps = 60;             // newest maps sent for one player
constexpr std::size_t kGameStatsBytes = 800u * 1024;  // the launcher-to-game link takes 1 MB
constexpr int kGameStatsEventsPerMap = 400;
constexpr int kGameStatsBackfillPerAsk = 12;
constexpr int kGameStatsSpreadRows = 3000;
constexpr int kGameStatsSpreadMinimum = 30;

std::string g_spreadCache;
long long g_spreadCachedAt = 0;

// The game's own number for each map (client.dll's table). A map that is not
// in the game's table gets 0 and shows without a name.
int game_map_id(const std::string& map)
{
    static const char* const kMaps[] = {
        "", "de_dust", "de_dust2", "de_train", "de_aztec", "de_inferno", "de_nuke", "de_vertigo", "cs_office",
        "cs_italy", "ar_baggage", "ar_baloney", "ar_monastery", "ar_shoots", "de_bank", "de_glass", "de_lake",
        "de_safehouse", "de_shorttrain", "de_stmarc", "de_sugarcane", "cs_assault", "cs_militia", "de_mirage",
        "de_cache", "de_gwalior", "de_ali", "de_ruins", "de_chinatown", "de_seaside", "cs_siege", "cs_agency",
        "de_overpass", "de_cbble", "cs_motel", "cs_downtown", "cs_thunder", "de_favela", "cs_rush", "de_mist",
        "de_castle", "de_overgrown", "cs_insertion", "de_blackgold", "de_season", "de_marquis", "de_facade",
        "cs_backalley", "cs_workout", "de_bazaar", "de_shortdust", "de_rails", "de_resort", "de_zoo", "de_log",
        "gd_crashsite", "gd_lake", "gd_bank", "gd_cbble", "cs_cruise", "de_coast", "de_empire", "de_mikla",
        "de_royal", "de_santorini", "de_tulip", "gd_sugarcane", "coop_cementplant", "de_canals", "gd_rialto",
        "de_austria", "de_lite", "de_shipped", "de_thrill", "ar_dizzy", "de_shortnuke", "de_biome", "de_subzero",
        "dz_blacksite", "de_abbey", "dz_sirocco", "de_ruby", "de_breach", "de_mirage_scrimmagemap",
        "de_cache_scrimmagemap", "dz_junglety", "ar_lunacy", "coop_kasbah", "gd_dizzy", "gd_lunacy", "de_studio",
        "de_anubis", "de_chlorine", "de_mutiny", "de_swamp", "lobby_mapveto", "dz_frostbite", "de_guard",
        "de_elysion", "de_engage", "cs_apollo", "de_ancient", "coop_autumn", "coop_fall", "de_grind", "de_mocha",
        "de_calavera", "de_pitstop", "de_basalt", "cs_insertion2", "de_ravine", "de_extraction", "dz_county",
        "de_iris", "cs_climb", "de_crete", "de_hive", "dz_vineyard", "dz_ember", "de_tuscan", "de_prime",
        "de_blagai", "de_boyard", "de_chalice",
    };
    for (std::size_t i = 1; i < sizeof(kMaps) / sizeof(kMaps[0]); ++i) {
        if (map == kMaps[i]) {
            return static_cast<int>(i);
        }
    }
    return 0;
}

// The game's item number for a weapon, from the name the recording reader
// uses. 0 when it is not a weapon the game's stats screen knows.
int game_weapon_id(const std::string& weapon)
{
    struct Entry {
        const char* name;
        int id;
    };
    static const Entry kWeapons[] = {
        {"Desert Eagle", 1}, {"Dual Berettas", 2}, {"Five-SeveN", 3}, {"Glock-18", 4}, {"AK-47", 7}, {"AUG", 8},
        {"AWP", 9}, {"FAMAS", 10}, {"G3SG1", 11}, {"Galil AR", 13}, {"M249", 14}, {"M4A4", 16}, {"MAC-10", 17},
        {"P90", 19}, {"MP5-SD", 23}, {"UMP-45", 24}, {"XM1014", 25}, {"PP-Bizon", 26}, {"MAG-7", 27}, {"Negev", 28},
        {"Sawed-Off", 29}, {"Tec-9", 30}, {"Zeus x27", 31}, {"P2000", 32}, {"MP7", 33}, {"MP9", 34}, {"Nova", 35},
        {"P250", 36}, {"SCAR-20", 38}, {"SG 553", 39}, {"SSG 08", 40}, {"Knife", 42}, {"Flashbang", 43},
        {"HE Grenade", 44}, {"Smoke Grenade", 45}, {"Molotov", 46}, {"Decoy Grenade", 47},
        {"Incendiary Grenade", 48}, {"C4", 49}, {"M4A1", 60}, {"USP-S", 61}, {"CZ75 Auto", 63}, {"R8 Revolver", 64},
    };
    for (const Entry& entry : kWeapons) {
        if (weapon == entry.name) {
            return entry.id;
        }
    }
    return 0;
}

// A number that is the same for a match every time and different between
// matches, to tell two maps that ended in the same second apart. 31 bits.
unsigned long game_match_tag(const std::string& matchKey)
{
    unsigned long hash = 2166136261u;
    for (const char c : matchKey) {
        hash ^= static_cast<unsigned char>(c);
        hash = (hash * 16777619u) & 0xffffffffu;
    }
    hash &= 0x7fffffffu;
    return hash == 0 ? 1 : hash;
}

// What the host's own record of a match (elo_history) says about it: which of
// our game modes it was, and each player's real most-valuable-player stars.
struct GameStatsRecord {
    std::string mode;  // "competitive", "wingman" or "league"; empty when the match was never scored
    std::vector<std::pair<std::string, long long>> mvps;  // Steam number as text, stars
};

// The game's number for each of our modes. The stats screen's mode list is
// built on these: its low four bits say five against five (8) or Wingman
// (10), and 256 on top marks a League match apart from a normal
// competitive one. GC\tools\pbin_stats.py gives the list the matching entries.
int game_mode_number(const std::string& mode, int humans)
{
    if (mode == "wingman") {
        return 10;
    }
    if (mode == "league") {
        return 8 + 256;
    }
    if (mode == "competitive") {
        return 8;
    }
    // Not a scored match, so the host has no mode for it: two against two
    // is Wingman, anything bigger is competitive.
    return humans > 0 && humans <= 4 ? 10 : 8;
}

GameStatsRecord game_stats_record(DatabaseManager& database, const std::string& matchKey)
{
    GameStatsRecord record;
    std::vector<DbRow> rows;
    if (database.query("SELECT steam_id, mode, mvps FROM elo_history WHERE match_id = ?", {matchKey}, rows)) {
        for (const DbRow& row : rows) {
            if (row.columns.size() != 3) {
                continue;
            }
            record.mode = text_of(row.columns[1]);
            record.mvps.emplace_back(text_of(row.columns[0]), to_ll(row.columns[2]));
        }
    }
    return record;
}

struct GameStatsRow {
    unsigned long long steamId = 0;
    int mode = 8;
    std::string summary;  // the M line
    std::string body;     // the H and E lines
};

// Works one map's analysis into a row per human player.
std::vector<GameStatsRow> game_stats_rows(const json::Value& root, const std::string& matchKey, long long createdAt,
                                          const GameStatsRecord& record)
{
    std::vector<GameStatsRow> out;
    const json::Value& teams = root["teams"];
    if (!root["players"].is_array() || !root["rounds"].is_array() || !teams.is_array() || teams.size() != 2) {
        return out;
    }
    struct Extra {
        long long mvps = 0;
        long long flashes = 0;
        long long flashesThatBlinded = 0;
        long long hes = 0;
        long long hesThatHurt = 0;
        int events = 0;
        std::string lines;
    };
    std::vector<std::string> ids;
    std::vector<Extra> extras;
    int humans = 0;
    for (const json::Value& player : root["players"].items()) {
        ids.push_back(player["steamId"].as_string());
        extras.emplace_back();
        if (!player["bot"].as_bool() && all_digits(player["steamId"].as_string())) {
            ++humans;
        }
    }
    const auto index_of = [&ids](const std::string& id) -> int {
        for (std::size_t i = 0; i < ids.size(); ++i) {
            if (ids[i] == id) {
                return static_cast<int>(i);
            }
        }
        return -1;
    };
    const auto add_event = [&extras](int who, int type, bool ct, long long ux, long long uy, long long uz,
                                     int userWeapon, long long ox, long long oy, long long oz, int otherWeapon,
                                     long long data) {
        if (who < 0) {
            return;
        }
        Extra& extra = extras[static_cast<std::size_t>(who)];
        if (extra.events >= kGameStatsEventsPerMap) {
            return;
        }
        ++extra.events;
        // Added to the player's text directly (whole numbers only), not
        // through a new stream for each of a map's few thousand events.
        std::string& lines = extra.lines;
        lines += "E\t";
        lines += std::to_string(type);
        lines += ct ? "\t1" : "\t0";
        for (const long long number : {ux, uy, uz, static_cast<long long>(userWeapon), ox, oy, oz,
                                       static_cast<long long>(otherWeapon), data}) {
            lines += '\t';
            lines += std::to_string(number);
        }
        lines += '\n';
    };

    for (const json::Value& round : root["rounds"].items()) {
        const json::Value& roundPlayers = round["players"];
        // Most valuable player of the round, near enough: on the side that
        // won, the most kills, then the most damage.
        const std::string winner = round["winner"].as_string();
        int best = -1;
        long long bestKills = -1;
        long long bestDamage = -1;
        for (const auto& member : roundPlayers.members()) {
            if (member.second["side"].as_string() != winner) {
                continue;
            }
            const long long kills = member.second["k"].as_integer(0);
            const long long damage = member.second["dmg"].as_integer(0);
            if (kills > bestKills || (kills == bestKills && damage > bestDamage)) {
                bestKills = kills;
                bestDamage = damage;
                best = index_of(member.first);
            }
        }
        if (best >= 0 && (bestKills > 0 || bestDamage > 0)) {
            extras[static_cast<std::size_t>(best)].mvps += 1;
        }
        for (const json::Value& kill : round["kills"].items()) {
            if (kill["teamKill"].as_bool()) {
                continue;
            }
            const int weapon = game_weapon_id(kill["weapon"].as_string());
            const bool killerCt = kill["killerSide"].as_string() == "CT";
            const long long kx = kill["kx"].as_integer(0), ky = kill["ky"].as_integer(0), kz = kill["kz"].as_integer(0);
            const long long vx = kill["vx"].as_integer(0), vy = kill["vy"].as_integer(0), vz = kill["vz"].as_integer(0);
            const std::string killer = kill["killer"].as_string();
            if (!killer.empty()) {
                // type 1: a kill, from where the player stood to where the enemy fell.
                add_event(index_of(killer), 1, killerCt, kx, ky, kz, weapon, vx, vy, vz, 0, 0);
            }
            // type 0: a death, from where the player fell to where the shot
            // came from. The player's own weapon is what they were holding;
            // the game works a weapon's kills per death out from it.
            const std::string victim = kill["victim"].as_string();
            const bool victimCt = roundPlayers[victim]["side"].as_string() == "CT";
            add_event(index_of(victim), 0, victimCt, vx, vy, vz, game_weapon_id(kill["vw"].as_string()), kx, ky, kz,
                      weapon, 0);
        }
        for (const json::Value& nade : round["nades"].items()) {
            const int who = index_of(nade["by"].as_string());
            if (who < 0) {
                continue;
            }
            const std::string type = nade["type"].as_string();
            const bool ct = nade["side"].as_string() == "CT";
            int weapon = 0;
            long long data = 0;
            Extra& extra = extras[static_cast<std::size_t>(who)];
            if (type == "flash") {
                weapon = 43;
                data = nade["enemies"].as_integer(0);
                extra.flashes += 1;
                extra.flashesThatBlinded += data > 0 ? 1 : 0;
            } else if (type == "he") {
                weapon = 44;
                data = nade["damage"].as_integer(0);
                extra.hes += 1;
                extra.hesThatHurt += data > 0 ? 1 : 0;
            } else if (type == "smoke") {
                weapon = 45;
            } else if (type == "fire") {
                weapon = ct ? 48 : 46;
                data = nade["damage"].as_integer(0);
            } else {
                continue;
            }
            // type 2: a grenade, from where it was thrown to where it went off.
            add_event(who, 2, ct, nade["x0"].as_integer(0), nade["y0"].as_integer(0), nade["z0"].as_integer(0), weapon,
                      nade["x"].as_integer(0), nade["y"].as_integer(0), nade["z"].as_integer(0), 0, data);
        }
    }

    const long long scores[2] = {teams[static_cast<std::size_t>(0)]["score"].as_integer(0),
                                 teams[static_cast<std::size_t>(1)]["score"].as_integer(0)};
    const int mapId = game_map_id(root["map"].as_string());
    const int mode = game_mode_number(record.mode, humans);
    const unsigned long tag = game_match_tag(matchKey);
    std::size_t at = 0;
    for (const json::Value& player : root["players"].items()) {
        const std::size_t mine = at++;
        const std::string& steamId = ids[mine];
        const long long team = player["team"].as_integer(-1);
        if (player["bot"].as_bool() || !all_digits(steamId) || (team != 0 && team != 1)) {
            continue;
        }
        const json::Value& m = player["metrics"];
        const auto count = [&m](const char* name) { return m[name].as_integer(0); };
        const long long won = scores[team], lost = scores[1 - team];
        long long oneOnOne = 0, oneOnOneWon = 0, oneOnTwo = 0, oneOnTwoWon = 0;
        for (const json::Value& clutch : player["clutches"].items()) {
            const long long against = clutch["against"].as_integer(0);
            if (against == 1) {
                oneOnOne += 1;
                oneOnOneWon += clutch["won"].as_bool() ? 1 : 0;
            } else if (against == 2) {
                oneOnTwo += 1;
                oneOnTwoWon += clutch["won"].as_bool() ? 1 : 0;
            }
        }
        const Extra& extra = extras[mine];
        // The stars the game server counted, when the match was scored; the
        // near-enough count from the recording otherwise.
        long long mvps = extra.mvps;
        for (const auto& scored : record.mvps) {
            if (scored.first == steamId) {
                mvps = scored.second;
                break;
            }
        }
        std::string mates;
        std::size_t other = 0;
        for (const json::Value& mate : root["players"].items()) {
            const std::string& mateId = ids[other++];
            if (mateId == steamId || mate["bot"].as_bool() || !all_digits(mateId) ||
                mate["team"].as_integer(-1) != team) {
                continue;
            }
            // The game names players by the low half of their Steam number.
            const unsigned long long account = std::strtoull(mateId.c_str(), nullptr, 10) & 0xffffffffull;
            mates += (mates.empty() ? "" : ",") + std::to_string(account);
        }
        // The game's own score: two for a kill, bomb plant or defuse, one for an assist.
        const long long score = 2 * count("kills") + count("assists") + 2 * (count("plants") + count("defuses"));
        std::ostringstream line;
        line << "M\t" << createdAt << '\t' << tag << '\t' << mode << '\t' << mapId << '\t'
             << (teams[static_cast<std::size_t>(team)]["startSide"].as_string() == "CT" ? 1 : 0) << '\t'
             << (won > lost ? 1 : won < lost ? 2 : 0) << '\t' << won << '\t' << lost << '\t' << score << '\t'
             << count("deaths") << '\t' << mvps << '\t' << count("kills") << '\t' << count("headshotKills")
             << '\t' << count("k2") << '\t' << count("k3") << '\t' << (count("k4") + count("k5")) << '\t'
             << count("damage") << '\t' << (count("openingKills") + count("openingDeaths")) << '\t'
             << count("openingKills") << '\t' << oneOnOne << '\t' << oneOnOneWon << '\t' << oneOnTwo << '\t'
             << oneOnTwoWon << '\t' << extra.hes << '\t' << extra.hesThatHurt << '\t' << extra.flashes << '\t'
             << extra.flashesThatBlinded << '\t' << mates;
        GameStatsRow row;
        row.steamId = std::strtoull(steamId.c_str(), nullptr, 10);
        row.mode = mode;
        row.summary = line.str();
        // Hits by body area, one H line per weapon so the screen's weapon
        // filter works: H, the weapon's number, then head, chest, stomach,
        // arms, legs.
        const long long areas[5] = {count("hitHead"), count("hitChest"), count("hitStomach"), count("hitArms"),
                                    count("hitLegs")};
        long long byWeapon = 0;   // hits the reader placed on a body area, weapon by weapon (version 3)
        long long weaponHits = 0; // every weapon's hits
        for (const json::Value& weapon : player["weapons"].items()) {
            byWeapon += weapon["head"].as_integer(0) + weapon["chest"].as_integer(0) +
                        weapon["stomach"].as_integer(0) + weapon["arms"].as_integer(0) + weapon["legs"].as_integer(0);
            weaponHits += game_weapon_id(weapon["weapon"].as_string()) > 0 ? weapon["hits"].as_integer(0) : 0;
        }
        std::ostringstream hits;
        if (byWeapon > 0) {
            for (const json::Value& weapon : player["weapons"].items()) {
                const int id = game_weapon_id(weapon["weapon"].as_string());
                const long long each[5] = {weapon["head"].as_integer(0), weapon["chest"].as_integer(0),
                                           weapon["stomach"].as_integer(0), weapon["arms"].as_integer(0),
                                           weapon["legs"].as_integer(0)};
                if (id > 0 && each[0] + each[1] + each[2] + each[3] + each[4] > 0) {
                    hits << "H\t" << id << '\t' << each[0] << '\t' << each[1] << '\t' << each[2] << '\t' << each[3]
                         << '\t' << each[4] << '\n';
                }
            }
        } else if (weaponHits > 0) {
            // A map read before version 3: the body areas are only known for
            // the player as a whole, so each weapon is given its share of
            // them by how many hits it made. Close, not exact.
            for (const json::Value& weapon : player["weapons"].items()) {
                const int id = game_weapon_id(weapon["weapon"].as_string());
                const long long made = weapon["hits"].as_integer(0);
                if (id <= 0 || made <= 0) {
                    continue;
                }
                hits << "H\t" << id;
                for (const long long area : areas) {
                    hits << '\t' << (area * made + weaponHits / 2) / weaponHits;
                }
                hits << '\n';
            }
        } else {
            hits << "H\t0\t" << areas[0] << '\t' << areas[1] << '\t' << areas[2] << '\t' << areas[3] << '\t'
                 << areas[4] << '\n';
        }
        row.body = hits.str() + extra.lines;
        out.push_back(std::move(row));
    }
    return out;
}

bool store_game_stats(DatabaseManager& database, const std::string& matchKey, long long createdAt,
                      const json::Value& root)
{
    if (!database.execute("DELETE FROM match_game_stats WHERE match_key = ?", {matchKey})) {
        return false;
    }
    const GameStatsRecord record = game_stats_record(database, matchKey);
    for (const GameStatsRow& row : game_stats_rows(root, matchKey, createdAt, record)) {
        if (!database.execute("INSERT INTO match_game_stats (match_key, steam_id, created_at, mode, summary, body)"
                              " VALUES (?,?,?,?,?,?)",
                              {matchKey, row.steamId, createdAt, static_cast<long long>(row.mode), row.summary,
                               row.body})) {
            return false;
        }
    }
    return true;
}

std::vector<std::string> split_tabs(const std::string& line)
{
    std::vector<std::string> parts;
    std::size_t start = 0;
    for (;;) {
        const std::size_t tab = line.find('\t', start);
        if (tab == std::string::npos) {
            parts.push_back(line.substr(start));
            return parts;
        }
        parts.push_back(line.substr(start, tab - start));
        start = tab + 1;
    }
}

// The community's spread, as the game wants it: for each game mode, 21 made-up
// "matches" standing for the 0%, 5% ... 100% player. The game works every
// figure out of a match per round, so each one is written as a 1000-round
// match holding that step's rate of everything. The game then tells a player
// "better than N%" by finding where their own figure falls between the steps.
//
// The figures, in order: score, kills, damage, kills per death, headshot
// share, two-, three- and four-kill rounds, opening duels and how they went,
// one-against-one and one-against-two chances and wins, explosive grenades
// and flashbangs thrown and how many did something.
std::string spread_lines(DatabaseManager& database, long long now)
{
    if (!g_spreadCache.empty() && now - g_spreadCachedAt < kCommunityCacheSeconds) {
        return g_spreadCache;
    }
    enum { Score, Kills, Damage, Kd, Headshots, K2, K3, K4, Openings, OpeningKd, OneOnOnes, OneOnOneWins, OneOnTwos,
           OneOnTwoWins, Hes, HeHits, Flashes, FlashHits, FigureCount };
    // What the spread is when too few maps have been analysed to measure
    // one: the 0% player and the 100% player, with a straight line between.
    static const double kLowest[FigureCount] = {0.9, 0.30, 35, 0.40, 0.15, 0.02, 0.0, 0.0, 0.04, 0.3, 0.005, 0.2,
                                                0.005, 0.05, 0.05, 0.2, 0.05, 0.2};
    static const double kHighest[FigureCount] = {3.6, 1.15, 125, 2.20, 0.75, 0.26, 0.10, 0.04, 0.32, 2.6, 0.08, 0.9,
                                                 0.06, 0.6, 0.6, 0.9, 0.9, 0.9};
    std::vector<double> values[2][FigureCount];
    std::vector<DbRow> rows;
    if (database.query("SELECT mode, summary FROM match_game_stats WHERE summary <> '' ORDER BY created_at DESC LIMIT " +
                           std::to_string(kGameStatsSpreadRows),
                       {}, rows)) {
        for (const DbRow& row : rows) {
            if (row.columns.size() != 2) {
                continue;
            }
            const std::vector<std::string> f = split_tabs(text_of(row.columns[1]));
            if (f.size() < 28) {
                continue;
            }
            const auto n = [&f](std::size_t i) { return std::strtod(f[i].c_str(), nullptr); };
            const double rounds = n(7) + n(8);
            if (rounds < 5) {
                continue;
            }
            // League matches count with competitive here: the game
            // only keeps one spread for five against five and one for Wingman.
            auto& v = values[to_ll(row.columns[0]) == 10 ? 1 : 0];
            v[Score].push_back(n(9) / rounds);
            v[Kills].push_back(n(12) / rounds);
            v[Damage].push_back(n(17) / rounds);
            v[Kd].push_back(n(12) / std::max(n(10), 1.0));
            if (n(12) > 0) v[Headshots].push_back(n(13) / n(12));
            v[K2].push_back(n(14) / rounds);
            v[K3].push_back(n(15) / rounds);
            v[K4].push_back(n(16) / rounds);
            v[Openings].push_back(n(18) / rounds);
            if (n(18) > 0) v[OpeningKd].push_back(n(19) / std::max(n(18) - n(19), 1.0));
            v[OneOnOnes].push_back(n(20) / rounds);
            if (n(20) > 0) v[OneOnOneWins].push_back(n(21) / n(20));
            v[OneOnTwos].push_back(n(22) / rounds);
            if (n(22) > 0) v[OneOnTwoWins].push_back(n(23) / n(22));
            v[Hes].push_back(n(24) / rounds);
            if (n(24) > 0) v[HeHits].push_back(n(25) / n(24));
            v[Flashes].push_back(n(26) / rounds);
            if (n(26) > 0) v[FlashHits].push_back(n(27) / n(26));
        }
    }
    std::ostringstream out;
    for (int which = 0; which < 2; ++which) {
        for (auto& list : values[which]) {
            std::sort(list.begin(), list.end());
        }
        for (int step = 0; step <= 20; ++step) {
            double at[FigureCount];
            for (int figure = 0; figure < FigureCount; ++figure) {
                const std::vector<double>& list = values[which][figure];
                if (static_cast<int>(list.size()) >= kGameStatsSpreadMinimum) {
                    at[figure] = list[std::min(list.size() - 1, list.size() * static_cast<std::size_t>(step) / 20)];
                } else {
                    at[figure] = kLowest[figure] + (kHighest[figure] - kLowest[figure]) * step / 20.0;
                }
            }
            const auto whole = [](double value) { return static_cast<long long>(std::llround(std::max(value, 0.0))); };
            const long long kills = whole(at[Kills] * 1000);
            const long long openings = std::max(whole(at[Openings] * 1000), 1LL);
            const long long oneOnOnes = std::max(whole(at[OneOnOnes] * 1000), 1LL);
            const long long oneOnTwos = std::max(whole(at[OneOnTwos] * 1000), 1LL);
            const long long hes = std::max(whole(at[Hes] * 1000), 1LL);
            const long long flashes = std::max(whole(at[Flashes] * 1000), 1LL);
            out << "P\t" << (which == 1 ? 10 : 8) << '\t' << step * 5 << "\t500\t500\t" << whole(at[Score] * 1000) << '\t'
                << whole(kills / std::max(at[Kd], 0.05)) << '\t' << kills << '\t'
                << whole(kills * std::min(at[Headshots], 1.0)) << '\t' << whole(at[K2] * 1000) << '\t'
                << whole(at[K3] * 1000) << '\t' << whole(at[K4] * 1000) << '\t' << whole(at[Damage] * 1000) << '\t'
                << openings << '\t' << whole(openings * at[OpeningKd] / (1.0 + at[OpeningKd])) << '\t' << oneOnOnes
                << '\t' << whole(oneOnOnes * std::min(at[OneOnOneWins], 1.0)) << '\t' << oneOnTwos << '\t'
                << whole(oneOnTwos * std::min(at[OneOnTwoWins], 1.0)) << '\t' << hes << '\t'
                << whole(hes * std::min(at[HeHits], 1.0)) << '\t' << flashes << '\t'
                << whole(flashes * std::min(at[FlashHits], 1.0)) << '\n';
        }
    }
    g_spreadCache = out.str();
    g_spreadCachedAt = now;
    return g_spreadCache;
}

// 5v5 (1) or Wingman (2), by how many players the bigger team had.
int map_mode_of(const json::Value& root)
{
    std::map<long long, int> teamSize;
    for (const json::Value& player : root["players"].items()) {
        teamSize[player["team"].as_integer(-1)] += 1;
    }
    int biggest = 0;
    for (const auto& entry : teamSize) {
        biggest = std::max(biggest, entry.second);
    }
    return biggest > 0 && biggest <= 2 ? 2 : 1;
}

// ---------------------------------------------------------------------------
// Playstyle and timing counts (4 Oct 2026, late).
//
// The Stats page tells a player what kind of player they are (AWPer, entry,
// lurker, anchor, support) and when in a round they fight. Both come from
// plain counts worked out here from an analysis the reader already sent: who
// killed whom and when, with what, where on the CT side, and who was the last
// of their team alive. No change to the reader is needed, so every map that
// was ever analysed can be counted (maps stored before this existed are
// counted the first time their player asks).
//
// One row per player per map in match_analysis_style, the counts as a small
// JSON object. They are COUNTS and SUMS, never averages, so adding the rows
// of many maps together gives the right answer; the launcher does the
// dividing (ui/src/analysis.ts, styleFigures).
// ---------------------------------------------------------------------------

// Version 2 added the detail counts (style_detail); rows written by version 1
// are counted again the next time their player asks. Version 3 added
// the counts the coach uses.
constexpr long long kStyleVersion = 3;
// Maps counted for a player who asks before their old maps have been done.
constexpr int kStyleBackfillPerAsk = 40;
// Kills and deaths are sorted into 15 second slices of the round; the last
// slice is everything from 1:30 on.
constexpr int kStyleSlices = 7;
constexpr double kStyleSliceSeconds = 15.0;
// A T side kill after this many seconds counts as a late one.
constexpr double kStyleLateSeconds = 60.0;
// The community's counts come from at most this many of the newest rows.
constexpr int kStyleCommunityRows = 4000;

using StyleCounts = std::map<std::string, double>;

std::map<int, std::pair<long long, std::string>> g_styleCommunityCache;  // mode -> when, answer
long long g_styleCommunityCachedAt = 0;  // set to 0 to throw every mode's copy away
// The same counts for each rank letter.
std::map<std::string, std::pair<long long, std::string>> g_styleRankCache;

// Whole-map counts copied from the reader's own figures for the player.
const char* const kStyleWhole[] = {
    "rounds", "kills", "deaths", "assists", "survived", "damage", "openingKills", "openingDeaths",
    "tradeKills", "tradeChances", "tradedDeaths", "tradeableDeaths", "isolatedDeaths", "flashesThrown",
    "enemiesFlashed", "flashAssists", "smokesThrown", "heThrown", "firesThrown", "utilityDamage",
    "clutches", "clutchesWon", "k2", "k3", "k4", "k5",
    // From reader version 5 on (absent, so zero, from an older recording).
    "contactSum", "contactN", "mateDistSum", "mateDistN", "flashesHit", "flashesLedToKill", "ttkSum", "ttkN",
    "firstBulletShots", "firstBulletHits", "ecoRounds", "ecoBroken", "unspentSum", "unspentN",
    "unspentLostSum", "unspentLostN",
    // Counted by every reader version, but only kept here from style version 3.
    "plants", "defuses", "damageTaken", "enemyBlindSeconds", "teamFlashed",
    // From reader version 8 on (absent, so zero, from an older recording).
    "missedTrades", "damageUnfinished", "gunsSaved", "bombLost", "teamBlindDeaths",
};
// The same counts for each side on its own, stored as tRounds, ctRounds ...
const char* const kStyleSide[] = {
    "rounds", "kills", "deaths", "survived", "damage", "openingKills", "openingDeaths",
    "isolatedDeaths", "tradedDeaths", "tradeableDeaths",
    "contactSum", "contactN", "mateDistSum", "mateDistN",
};

std::string style_side_key(const char* side, const char* name)
{
    std::string key = side;
    key.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(name[0]))));
    key += name + 1;
    return key;
}

// Which kind of weapon a kill was made with, as the count it is added to.
const char* style_weapon_count(const std::string& weapon)
{
    std::string name;
    for (const char c : weapon) {
        if (std::isalnum(static_cast<unsigned char>(c))) {
            name.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
    }
    static const char* const kRifles[] = {"ak47", "m4a4", "m4a1", "m4a1s", "galilar", "famas", "sg553", "aug"};
    static const char* const kSnipers[] = {"ssg08", "g3sg1", "scar20"};
    static const char* const kSmgs[] = {"mp9", "mac10", "mp7", "mp5sd", "ump45", "p90", "ppbizon"};
    static const char* const kPistols[] = {"glock18", "usps", "p2000", "p250", "deserteagle", "fiveseven", "tec9",
                                           "cz75auto", "dualberettas", "r8revolver"};
    if (name == "awp") {
        return "awpKills";
    }
    for (const char* rifle : kRifles) {
        if (name == rifle) return "rifleKills";
    }
    for (const char* sniper : kSnipers) {
        if (name == sniper) return "sniperKills";
    }
    for (const char* smg : kSmgs) {
        if (name == smg) return "smgKills";
    }
    for (const char* pistol : kPistols) {
        if (name == pistol) return "pistolKills";
    }
    return "otherKills";
}

// ---------------------------------------------------------------------------
// The detail counts (4 Oct 2026, late: style version 2).
//
// More plain counts for the Stats page, worked out from the same stored
// analysis: how rounds went by what the team bought, clutches by how many
// were left, rounds after the first kill or the first death, rounds once the
// bomb was down, kills and deaths in each named place, each weapon, and who
// the player played with and against.
//
// Counts that are about one named thing carry a bar in their key:
//   pk|<map>|<place>  pd|<map>|<place>   kills made in, deaths in, a place
//   g|<weapon>|k  hs  s  h  d            kills, headshot kills, shots, hits, damage
//   wm|<steam id>  ww|<steam id>         maps played with a teammate, and won
//   om|<steam id>  ow|<steam id>         maps played against somebody, and won
//   vk|<steam id>  vd|<steam id>         kills on, deaths to, that player
// They are kept for the player's own answer and left out of the community's
// totals (style_drop_detail), where they would mean nothing.
// ---------------------------------------------------------------------------

std::string style_buy_key(const std::string& buy, const char* what)
{
    const char* name = buy == "pistol" ? "buyPistol" : buy == "eco" ? "buyEco" : buy == "force" ? "buyForce" : "buyFull";
    return std::string(name) + what;
}

// Counts what the playstyle needs for each player of a match.
void style_detail(const json::Value& root, std::map<std::string, StyleCounts>& out)
{
    const std::string map = root["map"].as_string();
    int winningTeam = -1;
    if (root["teams"].is_array() && root["teams"].size() == 2) {
        const long long first = root["teams"][static_cast<std::size_t>(0)]["score"].as_integer(0);
        const long long second = root["teams"][static_cast<std::size_t>(1)]["score"].as_integer(0);
        winningTeam = first > second ? 0 : second > first ? 1 : -1;
    }

    // Each player's own lists: clutches and weapons; and who was on which team.
    std::map<std::string, long long> teamOf;
    for (const json::Value& player : root["players"].items()) {
        const std::string steamId = player["steamId"].as_string();
        if (out.find(steamId) == out.end()) {
            continue;
        }
        teamOf[steamId] = player["team"].as_integer(-1);
        StyleCounts& counts = out[steamId];
        for (const json::Value& clutch : player["clutches"].items()) {
            const long long against = std::max(1LL, std::min(5LL, clutch["against"].as_integer(1)));
            counts["c" + std::to_string(against) + "N"] += 1;
            if (clutch["won"].as_bool()) {
                counts["c" + std::to_string(against) + "W"] += 1;
            }
        }
        for (const json::Value& weapon : player["weapons"].items()) {
            const std::string name = weapon["weapon"].as_string();
            if (name.empty() || name.size() > 40 || name.find('|') != std::string::npos) {
                continue;
            }
            counts["g|" + name + "|k"] += weapon["kills"].as_number(0.0);
            counts["g|" + name + "|hs"] += weapon["headshots"].as_number(0.0);
            counts["g|" + name + "|s"] += weapon["shots"].as_number(0.0);
            counts["g|" + name + "|h"] += weapon["hits"].as_number(0.0);
            counts["g|" + name + "|d"] += weapon["damage"].as_number(0.0);
        }
    }
    // Who each player played this map with and against.
    for (const auto& mine : teamOf) {
        const bool won = winningTeam >= 0 && mine.second == winningTeam;
        for (const auto& other : teamOf) {
            if (other.first == mine.first || mine.second < 0 || other.second < 0) {
                continue;
            }
            const bool mate = other.second == mine.second;
            out[mine.first][(mate ? "wm|" : "om|") + other.first] += 1;
            if (won) {
                out[mine.first][(mate ? "ww|" : "ow|") + other.first] += 1;
            }
        }
    }

    const auto place_ok = [](const std::string& place) {
        return !place.empty() && place.size() <= 48 && place.find('|') == std::string::npos;
    };
    for (const json::Value& round : root["rounds"].items()) {
        const std::string winner = round["winner"].as_string();
        const bool planted = round["planted"].as_bool();
        for (const json::Value::Member& member : round["players"].members()) {
            if (out.find(member.first) == out.end()) {
                continue;
            }
            StyleCounts& counts = out[member.first];
            const std::string side = member.second["side"].as_string();
            const bool t = side == "T";
            const bool won = side == winner;
            // What the player's team bought, and how the round went.
            const std::string buy = round[t ? "tBuy" : "ctBuy"].as_string();
            if (!buy.empty()) {
                counts[style_buy_key(buy, "R")] += 1;
                counts[style_buy_key(buy, "W")] += won ? 1 : 0;
                counts[style_buy_key(buy, "K")] += member.second["k"].as_number(0.0);
                counts[style_buy_key(buy, "D")] += member.second["d"].as_number(0.0);
                counts[style_buy_key(buy, "Dmg")] += member.second["dmg"].as_number(0.0);
            }
            // Once the bomb is down: holding it as T, taking it back as CT.
            if (planted) {
                counts[t ? "tPlantR" : "ctRetakeR"] += 1;
                counts[t ? "tPlantW" : "ctRetakeW"] += won ? 1 : 0;
            }
        }
        for (const json::Value& kill : round["kills"].items()) {
            const std::string victim = kill["victim"].as_string();
            const std::string killer = kill["killer"].as_string();
            if (killer.empty() || victim.empty() || killer == victim || kill["teamKill"].as_bool()) {
                continue;
            }
            const bool killerKnown = out.find(killer) != out.end();
            const bool victimKnown = out.find(victim) != out.end();
            const std::string killerSide = kill["killerSide"].as_string();
            if (killerKnown) {
                StyleCounts& counts = out[killer];
                if (place_ok(kill["kp"].as_string()) && !map.empty()) {
                    counts["pk|" + map + "|" + kill["kp"].as_string()] += 1;
                }
                if (victimKnown) {
                    counts["vk|" + victim] += 1;
                }
                // The round after this player got the first kill.
                if (kill["opening"].as_bool()) {
                    counts["okR"] += 1;
                    counts["okW"] += killerSide == winner ? 1 : 0;
                }
            }
            if (victimKnown) {
                StyleCounts& counts = out[victim];
                if (place_ok(kill["vp"].as_string()) && !map.empty()) {
                    counts["pd|" + map + "|" + kill["vp"].as_string()] += 1;
                }
                if (killerKnown) {
                    counts["vd|" + killer] += 1;
                }
                // The round after this player was the first to die.
                if (kill["opening"].as_bool()) {
                    counts["odR"] += 1;
                    counts["odW"] += (!killerSide.empty() && killerSide != winner) ? 1 : 0;
                }
            }
        }
    }

    // A recording read by reader version 5 or later says when each player
    // first dealt or took damage. That is the true first contact, so it takes
    // the place of the first kill or death for that map.
    for (auto& player : out) {
        StyleCounts& counts = player.second;
        if (counts["contactN"] <= 0) {
            continue;
        }
        counts["firstSum"] = counts["contactSum"];
        counts["firstN"] = counts["contactN"];
        counts["tFirstSum"] = counts["tContactSum"];
        counts["tFirstN"] = counts["tContactN"];
        counts["ctFirstSum"] = counts["ctContactSum"];
        counts["ctFirstN"] = counts["ctContactN"];
        counts["exactMaps"] = 1;
    }
}

// Takes the counts about one named thing out of a total (see above).
void style_drop_detail(StyleCounts& total)
{
    for (auto entry = total.begin(); entry != total.end();) {
        if (entry->first.find('|') != std::string::npos) {
            entry = total.erase(entry);
        } else {
            ++entry;
        }
    }
}

// The names of the people a player's counts mention most: the dozen
// teammates played with most and the dozen opponents fought most.
// ,"people":{"<steam id>":"<name>",...}
std::string style_people_json(DatabaseManager& database, const StyleCounts& total)
{
    std::vector<std::pair<double, std::string>> mates;
    std::vector<std::pair<double, std::string>> rivals;
    std::map<std::string, double> fights;
    for (const auto& entry : total) {
        if (entry.first.compare(0, 3, "wm|") == 0) {
            mates.emplace_back(entry.second, entry.first.substr(3));
        } else if (entry.first.compare(0, 3, "vk|") == 0 || entry.first.compare(0, 3, "vd|") == 0) {
            fights[entry.first.substr(3)] += entry.second;
        }
    }
    for (const auto& entry : fights) {
        rivals.emplace_back(entry.second, entry.first);
    }
    std::string out = ",\"people\":{";
    bool first = true;
    std::map<std::string, bool> done;
    for (std::vector<std::pair<double, std::string>>* list : {&mates, &rivals}) {
        std::sort(list->begin(), list->end(), [](const std::pair<double, std::string>& a,
                                                 const std::pair<double, std::string>& b) {
            return a.first != b.first ? a.first > b.first : a.second < b.second;
        });
        for (std::size_t i = 0; i < list->size() && i < 12; ++i) {
            const std::string& id = (*list)[i].second;
            if (!all_digits(id) || done[id]) {
                continue;
            }
            done[id] = true;
            std::vector<DbRow> rows;
            std::string name;
            if (database.query("SELECT COALESCE(NULLIF(display_name, ''), persona_name, '') FROM players WHERE steam_id = ?",
                               {static_cast<unsigned long long>(std::strtoull(id.c_str(), nullptr, 10))}, rows) &&
                !rows.empty() && !rows[0].columns.empty()) {
                name = text_of(rows[0].columns[0]);
            }
            out += std::string(first ? "" : ",") + "\"" + id + "\":\"" + json::escape(name) + "\"";
            first = false;
        }
    }
    out += "}";
    return out;
}

// Every real player's counts for one analysed map.
std::map<std::string, StyleCounts> style_counts(const json::Value& root)
{
    std::map<std::string, StyleCounts> out;
    for (const json::Value& player : root["players"].items()) {
        const std::string steamId = player["steamId"].as_string();
        if (player["bot"].as_bool() || !all_digits(steamId)) {
            continue;
        }
        StyleCounts& counts = out[steamId];
        const json::Value& metrics = player["metrics"];
        for (const char* name : kStyleWhole) {
            counts[name] = metrics[name].as_number(0.0);
        }
        for (const char* name : kStyleSide) {
            counts[style_side_key("t", name)] = player["t"][name].as_number(0.0);
            counts[style_side_key("ct", name)] = player["ct"][name].as_number(0.0);
        }
    }

    // Where on the map each player's CT side kills and deaths happened, by
    // the map's own place names: an anchor's are mostly in one place.
    std::map<std::string, std::map<std::string, int>> ctPlaces;

    for (const json::Value& round : root["rounds"].items()) {
        std::map<std::string, std::string> sides;
        for (const json::Value::Member& member : round["players"].members()) {
            sides[member.first] = member.second["side"].as_string();
        }
        std::map<std::string, double> diedAt;
        std::map<std::string, bool> fought;
        // The first kill or death of the round a player is part of is their
        // first fight.
        const auto first_fight = [&](const std::string& who, double seconds) {
            if (fought[who]) {
                return;
            }
            fought[who] = true;
            StyleCounts& counts = out[who];
            counts["firstN"] += 1;
            counts["firstSum"] += seconds;
            const bool t = sides[who] == "T";
            counts[t ? "tFirstN" : "ctFirstN"] += 1;
            counts[t ? "tFirstSum" : "ctFirstSum"] += seconds;
        };
        for (const json::Value& kill : round["kills"].items()) {
            const double seconds = std::max(0.0, kill["t"].as_number(0.0));
            const std::string victim = kill["victim"].as_string();
            const std::string killer = kill["killer"].as_string();
            if (!victim.empty() && diedAt.find(victim) == diedAt.end()) {
                diedAt[victim] = seconds;
            }
            // The bomb, a fall or a teammate is not a fight.
            if (killer.empty() || victim.empty() || killer == victim || kill["teamKill"].as_bool()) {
                continue;
            }
            const int slice = std::min(kStyleSlices - 1, static_cast<int>(seconds / kStyleSliceSeconds));
            if (out.find(killer) != out.end()) {
                StyleCounts& counts = out[killer];
                const bool t = sides[killer] == "T";
                counts["killsTimed"] += 1;
                counts["killTimeSum"] += seconds;
                counts[t ? "tKillsTimed" : "ctKillsTimed"] += 1;
                counts[t ? "tKillTimeSum" : "ctKillTimeSum"] += seconds;
                counts["kb" + std::to_string(slice)] += 1;
                counts[style_weapon_count(kill["weapon"].as_string())] += 1;
                if (t && seconds >= kStyleLateSeconds) {
                    counts["tLateKills"] += 1;
                }
                if (!t && !kill["kp"].as_string().empty()) {
                    ctPlaces[killer][kill["kp"].as_string()] += 1;
                }
                first_fight(killer, seconds);
            }
            if (out.find(victim) != out.end()) {
                StyleCounts& counts = out[victim];
                const bool t = sides[victim] == "T";
                counts["deathsTimed"] += 1;
                counts["deathTimeSum"] += seconds;
                counts[t ? "tDeathsTimed" : "ctDeathsTimed"] += 1;
                counts[t ? "tDeathTimeSum" : "ctDeathTimeSum"] += seconds;
                counts["db" + std::to_string(slice)] += 1;
                if (!t && !kill["vp"].as_string().empty()) {
                    ctPlaces[victim][kill["vp"].as_string()] += 1;
                }
                first_fight(victim, seconds);
            }
        }
        // The last of their team alive: every teammate (at least two of
        // them) died, and died before this player did.
        for (const auto& entry : sides) {
            if (out.find(entry.first) == out.end()) {
                continue;
            }
            const auto mine = diedAt.find(entry.first);
            int mates = 0;
            bool last = true;
            for (const auto& other : sides) {
                if (other.first == entry.first || other.second != entry.second) {
                    continue;
                }
                ++mates;
                const auto theirs = diedAt.find(other.first);
                if (theirs == diedAt.end() || (mine != diedAt.end() && theirs->second >= mine->second)) {
                    last = false;
                }
            }
            if (last && mates >= 2) {
                out[entry.first][entry.second == "T" ? "tLastAlive" : "ctLastAlive"] += 1;
            }
        }
    }
    for (const auto& player : ctPlaces) {
        int events = 0;
        int top = 0;
        for (const auto& place : player.second) {
            events += place.second;
            top = std::max(top, place.second);
        }
        out[player.first]["ctPlaceEvents"] = events;
        out[player.first]["ctPlaceTop"] = top;
    }
    style_detail(root, out);
    return out;
}

std::string style_text(const StyleCounts& counts)
{
    std::string out = "{";
    for (const auto& entry : counts) {
        if (entry.second == 0.0 || !std::isfinite(entry.second)) {
            continue;  // nothing counted reads the same as zero
        }
        if (out.size() > 1) {
            out += ",";
        }
        out += "\"" + json::escape(entry.first) + "\":" + number_text(entry.second);
    }
    out += "}";
    return out;
}

// Saves the playstyle numbers of a match.
bool store_style(DatabaseManager& database, const std::string& matchKey, long long createdAt,
                 const json::Value& root)
{
    if (!database.execute("DELETE FROM match_analysis_style WHERE match_key = ?", {matchKey})) {
        return false;
    }
    for (auto& player : style_counts(root)) {
        if (!all_digits(player.first)) {
            continue;
        }
        if (!database.execute("INSERT INTO match_analysis_style (match_key, steam_id, created_at, version, figures)"
                              " VALUES (?,?,?,?,?)",
                              {matchKey,
                               static_cast<unsigned long long>(std::strtoull(player.first.c_str(), nullptr, 10)),
                               createdAt, kStyleVersion, style_text(player.second)})) {
            return false;
        }
    }
    g_styleCommunityCachedAt = 0;
    g_styleRankCache.clear();
    return true;
}

// Adds one stored row's counts to a running total.
void style_add(StyleCounts& total, const std::string& figures)
{
    std::string parseError;
    const json::Value row = json::parse(figures, parseError);
    for (const json::Value::Member& member : row.members()) {
        if (member.second.is_number() && std::isfinite(member.second.as_number())) {
            total[member.first] += member.second.as_number();
        }
    }
}

std::string style_total_json(const StyleCounts& total, std::size_t maps)
{
    std::string out = "{\"maps\":" + std::to_string(maps);
    for (const auto& entry : total) {
        out += ",\"" + json::escape(entry.first) + "\":" + number_text(entry.second);
    }
    out += "}";
    return out;
}

// Which rows of match_analysis_style belong to one game mode (14 Nov 2026):
// the style table has no mode of its own, so it is joined to the player's
// row in match_analysis_player, which does.
std::string style_source(int mode)
{
    return mode == kModeAll ? std::string(" FROM match_analysis_style s")
                            : std::string(" FROM match_analysis_style s JOIN match_analysis_player mp"
                                          " ON mp.match_key = s.match_key AND mp.steam_id = s.steam_id");
}
std::string style_mode_clause(int mode)
{
    return mode == kModeAll ? std::string() : std::string(" AND mp.mode = ?");
}

// Everybody's counts over the last 30 days, added together. Worked out at
// most every 10 minutes, like the community's averages. `mode` as for
// community_json.
std::string style_community_json(DatabaseManager& database, long long now, int mode = kModeAll)
{
    mode = clean_mode(mode);
    {
        const auto cached = g_styleCommunityCache.find(mode);
        if (g_styleCommunityCachedAt != 0 && cached != g_styleCommunityCache.end() &&
            now - cached->second.first < kCommunityCacheSeconds) {
            return cached->second.second;
        }
    }
    std::vector<DbRow> rows;
    StyleCounts total;
    std::size_t maps = 0;
    std::vector<DbValue> params = {now - kCommunityDays * 24 * 3600};
    if (mode != kModeAll) {
        params.push_back(static_cast<long long>(mode));
    }
    if (database.query("SELECT s.figures" + style_source(mode) + " WHERE s.created_at > ? AND s.version > 0" +
                           style_mode_clause(mode) + " ORDER BY s.created_at DESC LIMIT " +
                           std::to_string(kStyleCommunityRows),
                       params, rows)) {
        for (const DbRow& row : rows) {
            if (!row.columns.empty() && row.columns[0] && !row.columns[0]->empty()) {
                style_add(total, *row.columns[0]);
                ++maps;
            }
        }
    }
    style_drop_detail(total);
    if (g_styleCommunityCachedAt == 0) {
        g_styleCommunityCache.clear();  // thrown away since last time: start again
    }
    const std::string out = style_total_json(total, maps);
    g_styleCommunityCache[mode] = {now, out};
    g_styleCommunityCachedAt = now;
    return out;
}

// The players of one rank letter's counts over the last 30 days.
std::string style_rank_json(DatabaseManager& database, long long now, const RankBand& band, int placementMatches,
                            int mode = kModeAll)
{
    mode = clean_mode(mode);
    const std::string key = band.tier + "#" + std::to_string(mode);
    const auto cached = g_styleRankCache.find(key);
    if (cached != g_styleRankCache.end() && now - cached->second.first < kCommunityCacheSeconds) {
        return cached->second.second;
    }
    std::vector<DbRow> rows;
    StyleCounts total;
    std::size_t maps = 0;
    std::vector<DbValue> params = {now - kCommunityDays * 24 * 3600, band.low, band.high,
                                   static_cast<long long>(placementMatches)};
    if (mode != kModeAll) {
        params.push_back(static_cast<long long>(mode));
    }
    if (database.query("SELECT s.figures" + style_source(mode) + " JOIN " + rating_table_for(mode) +
                           " e ON e.steam_id = s.steam_id"
                           " WHERE s.created_at > ? AND s.version > 0 AND e.skill_rating >= ? AND e.skill_rating < ?"
                           " AND e.placement_matches_played >= ?" + style_mode_clause(mode) +
                           " ORDER BY s.created_at DESC LIMIT " + std::to_string(kStyleCommunityRows),
                       params, rows)) {
        for (const DbRow& row : rows) {
            if (!row.columns.empty() && row.columns[0] && !row.columns[0]->empty()) {
                style_add(total, *row.columns[0]);
                ++maps;
            }
        }
    }
    style_drop_detail(total);
    const std::string out = style_total_json(total, maps);
    g_styleRankCache[key] = {now, out};
    return out;
}

// One player's counts added together over the same maps read_player answers
// for: ,"style":{...},"communityStyle":{...}
std::string style_player_json(DatabaseManager& database, unsigned long long steamId, long long now, bool window,
                              long long from, long long to, int mode = kModeAll)
{
    mode = clean_mode(mode);
    // Maps analysed before this table existed: count some now.
    std::vector<DbRow> missing;
    if (database.query("SELECT p.match_key FROM match_analysis_player p"
                       " LEFT JOIN match_analysis_style s ON s.match_key = p.match_key AND s.steam_id = p.steam_id"
                       " WHERE p.steam_id = ? AND (s.match_key IS NULL OR (s.version > 0 AND s.version < ?))"
                       " ORDER BY p.created_at DESC LIMIT " +
                           std::to_string(kStyleBackfillPerAsk),
                       {steamId, kStyleVersion}, missing)) {
        for (const DbRow& row : missing) {
            const std::string matchKey = text_of(row.columns[0]);
            std::vector<DbRow> analysis;
            if (!database.query("SELECT body, created_at FROM match_analysis WHERE match_key = ?", {matchKey},
                                analysis) ||
                analysis.empty() || analysis[0].columns.size() != 2) {
                continue;
            }
            std::string parseError;
            const json::Value root = json::parse(text_of(analysis[0].columns[0]), parseError);
            const long long createdAt = to_ll(analysis[0].columns[1]);
            if (root.is_object()) {
                store_style(database, matchKey, createdAt, root);
            }
            // Whatever happened, leave a row for this player (version 0 is
            // "nothing to count") so the map is not gone through again.
            database.execute("INSERT IGNORE INTO match_analysis_style (match_key, steam_id, created_at, version, figures)"
                             " VALUES (?,?,?,?,?)",
                             {matchKey, steamId, createdAt, 0LL, std::string("{}")});
        }
    }

    const std::string sql = "SELECT s.figures" + style_source(mode) + " WHERE s.steam_id = ? AND s.version > 0" +
                            (window ? " AND s.created_at >= ? AND s.created_at < ?" : "") + style_mode_clause(mode) +
                            " ORDER BY s.created_at DESC LIMIT " + std::to_string(window ? kSeasonMaps : kRecentMaps);
    std::vector<DbValue> params = {steamId};
    if (window) {
        params.push_back(from);
        params.push_back(to);
    }
    if (mode != kModeAll) {
        params.push_back(static_cast<long long>(mode));
    }
    std::vector<DbRow> rows;
    StyleCounts total;
    std::size_t maps = 0;
    if (database.query(sql, params, rows)) {
        for (const DbRow& row : rows) {
            if (!row.columns.empty() && row.columns[0] && !row.columns[0]->empty()) {
                style_add(total, *row.columns[0]);
                ++maps;
            }
        }
    }
    return ",\"style\":" + style_total_json(total, maps) + style_people_json(database, total) +
           ",\"communityStyle\":" + style_community_json(database, now, mode);
}

}  // namespace

// What a player usually does: entry, support, lurk, anchor or AWP.
std::string player_role(DatabaseManager& database, const std::string& steamIdText, long long now)
{
    if (!all_digits(steamIdText)) {
        return std::string();
    }
    const unsigned long long steamId = std::strtoull(steamIdText.c_str(), nullptr, 10);
    std::vector<DbRow> rows;
    StyleCounts total;
    std::size_t maps = 0;
    if (database.query("SELECT figures FROM match_analysis_style WHERE steam_id = ? AND version > 0"
                       " ORDER BY created_at DESC LIMIT " + std::to_string(kRecentMaps),
                       {steamId}, rows)) {
        for (const DbRow& row : rows) {
            if (!row.columns.empty() && row.columns[0] && !row.columns[0]->empty()) {
                style_add(total, *row.columns[0]);
                ++maps;
            }
        }
    }
    total["maps"] = static_cast<double>(maps);
    // Everybody's counts, for how far from the team a lurker plays. The
    // launcher only uses them once there are ten maps or more behind them.
    StyleCounts community;
    bool haveCommunity = false;
    {
        std::string parseError;
        const json::Value root = json::parse(style_community_json(database, now), parseError);
        if (root.is_object() && root["maps"].as_number(0.0) >= 10.0) {
            for (const json::Value::Member& member : root.members()) {
                if (member.second.is_number()) {
                    community[member.first] = member.second.as_number();
                }
            }
            haveCommunity = true;
        }
    }
    return cs::player_role::main_role(total, haveCommunity ? &community : nullptr);
}

bool fill_in_modes(DatabaseManager& database, std::string& noteOut)
{
    // Nothing left to do on every start after the first: one look along the
    // (mode, created_at) index.
    std::vector<DbRow> rows;
    if (!database.query("SELECT 1 FROM match_analysis_player WHERE mode = 0 LIMIT 1", {}, rows)) {
        noteOut = "The 5v5 and Wingman marks could not be checked: " + database.last_error();
        return false;
    }
    if (rows.empty()) {
        return true;
    }
    bool ok = true;
    // 1. The scored match says which rating it counted for.
    ok = database.execute("UPDATE match_analysis_player p JOIN elo_history h"
                          " ON h.match_id = p.match_key AND h.steam_id = p.steam_id"
                          " SET p.mode = IF(h.mode IN ('wingman', 'cup_wingman'), 2, 1) WHERE p.mode = 0") &&
         ok;
    // 2. Anything left (never scored): four players or fewer is Wingman.
    rows.clear();
    if (database.query("SELECT match_key, COUNT(*) FROM match_analysis_player WHERE match_key IN"
                       " (SELECT match_key FROM match_analysis_player WHERE mode = 0)"
                       " GROUP BY match_key LIMIT 20000",
                       {}, rows)) {
        for (const DbRow& row : rows) {
            if (row.columns.size() != 2) {
                continue;
            }
            const long long mode = to_ll(row.columns[1]) <= 4 ? kModeWingman : kMode5v5;
            ok = database.execute("UPDATE match_analysis_player SET mode = ? WHERE match_key = ? AND mode = 0",
                                  {mode, text_of(row.columns[0])}) &&
                 ok;
        }
    } else {
        ok = false;
    }
    g_communityCachedAt = 0;
    g_rankCache.clear();
    g_styleCommunityCachedAt = 0;
    g_styleRankCache.clear();
    noteOut = ok ? "Old match analysis rows marked as 5v5 or Wingman."
                 : "Some old match analysis rows could not be marked as 5v5 or Wingman: " + database.last_error();
    return ok;
}

const std::vector<const char*>& schema()
{
    static const std::vector<const char*> statements = {
        "CREATE TABLE IF NOT EXISTS match_analysis ("
        " match_key VARCHAR(190) NOT NULL,"
        " filename VARCHAR(190) NOT NULL DEFAULT '',"
        " map VARCHAR(64) NOT NULL DEFAULT '',"
        " version INT NOT NULL DEFAULT 0,"
        " rounds INT NOT NULL DEFAULT 0,"
        " partial TINYINT NOT NULL DEFAULT 0,"
        " created_at BIGINT NOT NULL DEFAULT 0,"
        " stored_at BIGINT NOT NULL DEFAULT 0,"
        " body MEDIUMTEXT NOT NULL,"
        " PRIMARY KEY (match_key),"
        " KEY ix_match_analysis_time (created_at)"
        ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
        "CREATE TABLE IF NOT EXISTS match_analysis_player ("
        " match_key VARCHAR(190) NOT NULL,"
        " steam_id BIGINT UNSIGNED NOT NULL,"
        " created_at BIGINT NOT NULL DEFAULT 0,"
        " map VARCHAR(64) NOT NULL DEFAULT '',"
        " rounds INT NOT NULL DEFAULT 0,"
        " kills INT NOT NULL DEFAULT 0,"
        " deaths INT NOT NULL DEFAULT 0,"
        " won TINYINT NOT NULL DEFAULT 0,"
        " rating DOUBLE NULL, adr DOUBLE NULL, kast DOUBLE NULL, kd DOUBLE NULL, swing DOUBLE NULL,"
        " survived_pct DOUBLE NULL, headshot_pct DOUBLE NULL, accuracy DOUBLE NULL, head_accuracy DOUBLE NULL,"
        " spotted_accuracy DOUBLE NULL, spray_accuracy DOUBLE NULL, counter_strafe DOUBLE NULL,"
        " reaction_ms DOUBLE NULL, crosshair_degrees DOUBLE NULL, enemies_per_flash DOUBLE NULL,"
        " team_per_flash DOUBLE NULL, blind_per_flash DOUBLE NULL, damage_per_he DOUBLE NULL,"
        " utility_adr DOUBLE NULL, unused_utility DOUBLE NULL, trade_kill_pct DOUBLE NULL,"
        " traded_death_pct DOUBLE NULL, opening_win_pct DOUBLE NULL, opening_attempt_pct DOUBLE NULL,"
        " clutch_win_pct DOUBLE NULL,"
        " t_rating DOUBLE NULL, ct_rating DOUBLE NULL, t_adr DOUBLE NULL, ct_adr DOUBLE NULL,"
        " mode TINYINT NOT NULL DEFAULT 0,"
        " PRIMARY KEY (match_key, steam_id),"
        " KEY ix_match_analysis_player_recent (steam_id, created_at),"
        " KEY ix_match_analysis_player_time (created_at),"
        " KEY ix_match_analysis_player_mode (steam_id, mode, created_at),"
        " KEY ix_match_analysis_player_mode_time (mode, created_at)"
        ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
        // 14 Nov 2026: 5v5 or Wingman for each row (0 = not worked out yet,
        // 1 = 5v5, 2 = Wingman), for hosts that made the table before then.
        // fill_in_modes() sets the old rows.
        "ALTER TABLE match_analysis_player ADD COLUMN IF NOT EXISTS mode TINYINT NOT NULL DEFAULT 0",
        "ALTER TABLE match_analysis_player ADD INDEX IF NOT EXISTS ix_match_analysis_player_mode"
        " (steam_id, mode, created_at)",
        "ALTER TABLE match_analysis_player ADD INDEX IF NOT EXISTS ix_match_analysis_player_mode_time"
        " (mode, created_at)",
        "CREATE TABLE IF NOT EXISTS match_coach ("
        " coach_id BIGINT NOT NULL AUTO_INCREMENT,"
        " match_key VARCHAR(190) NOT NULL,"
        " steam_id BIGINT UNSIGNED NOT NULL,"
        " created_at BIGINT NOT NULL DEFAULT 0,"
        " stored_at BIGINT NOT NULL DEFAULT 0,"
        " map VARCHAR(64) NOT NULL DEFAULT '',"
        " summary VARCHAR(400) NOT NULL DEFAULT '',"
        " body TEXT NOT NULL,"
        " PRIMARY KEY (coach_id),"
        " UNIQUE KEY ux_match_coach (match_key, steam_id),"
        " KEY ix_match_coach_player (steam_id, created_at)"
        ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
        "CREATE TABLE IF NOT EXISTS match_baselines ("
        " match_key VARCHAR(190) NOT NULL,"
        " stored_at BIGINT NOT NULL DEFAULT 0,"
        " body MEDIUMTEXT NOT NULL,"
        " PRIMARY KEY (match_key)"
        ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
        "CREATE TABLE IF NOT EXISTS match_replay ("
        " match_key VARCHAR(190) NOT NULL,"
        " stored_at BIGINT NOT NULL DEFAULT 0,"
        " body MEDIUMTEXT NOT NULL,"
        " PRIMARY KEY (match_key)"
        ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
        // What the game's own stats screen is sent: one row per player per
        // map, as the lines of text the game coordinator reads.
        "CREATE TABLE IF NOT EXISTS match_game_stats ("
        " match_key VARCHAR(190) NOT NULL,"
        " steam_id BIGINT UNSIGNED NOT NULL,"
        " created_at BIGINT NOT NULL DEFAULT 0,"
        " mode INT NOT NULL DEFAULT 0,"
        " summary VARCHAR(700) NOT NULL DEFAULT '',"
        " body MEDIUMTEXT NOT NULL,"
        " PRIMARY KEY (match_key, steam_id),"
        " KEY ix_match_game_stats_recent (steam_id, created_at),"
        " KEY ix_match_game_stats_time (created_at)"
        ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
        // Playstyle and timing counts: one row per player per map, the counts
        // as a small JSON object (see style_counts above). Version 0 marks a
        // map that had nothing to count.
        // The personal coach (22 Dec 2026, match_coach_personal.cpp): each
        // player's counts for each side of each map, for the 15-map habit
        // window and the role groups. Filled as maps are stored, and for
        // older maps the first time a player's coach needs them.
        "CREATE TABLE IF NOT EXISTS match_coach_facts ("
        " match_key VARCHAR(190) NOT NULL,"
        " steam_id BIGINT UNSIGNED NOT NULL,"
        " created_at BIGINT NOT NULL DEFAULT 0,"
        " mode TINYINT NOT NULL DEFAULT 0,"
        " figures TEXT NOT NULL,"
        " PRIMARY KEY (match_key, steam_id),"
        " KEY ix_match_coach_facts_player (steam_id, mode, created_at),"
        " KEY ix_match_coach_facts_time (mode, created_at)"
        ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
        // The Sunday session (22 Dec 2026, coach_session.hpp): a small note for
        // each player of each map, saved for everyone as the map is stored, so
        // Sunday only adds up these rows and never opens a full match again.
        // session_week is the week of the session that used it (NULL until then).
        "CREATE TABLE IF NOT EXISTS coach_week_note ("
        " match_key VARCHAR(190) NOT NULL,"
        " steam_id BIGINT UNSIGNED NOT NULL,"
        " created_at BIGINT NOT NULL DEFAULT 0,"
        " noted_at BIGINT NOT NULL DEFAULT 0,"
        " mode TINYINT NOT NULL DEFAULT 0,"
        " note MEDIUMTEXT NOT NULL,"
        " session_week BIGINT NULL,"
        " PRIMARY KEY (match_key, steam_id),"
        " KEY ix_coach_week_note_player (steam_id, noted_at),"
        " KEY ix_coach_week_note_time (mode, noted_at)"
        ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
        // The role a player set for the coach on each side ('' = let the coach
        // work it out) and whether they lead the team. Used by the coach and the
        // Stats page only: team balancing and the lobby never read it.
        "CREATE TABLE IF NOT EXISTS player_coach_role ("
        " steam_id BIGINT UNSIGNED NOT NULL,"
        " t_role VARCHAR(16) NOT NULL DEFAULT '',"
        " ct_role VARCHAR(16) NOT NULL DEFAULT '',"
        " igl TINYINT NOT NULL DEFAULT 0,"
        " updated_at BIGINT NOT NULL DEFAULT 0,"
        " PRIMARY KEY (steam_id)"
        ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
        "CREATE TABLE IF NOT EXISTS match_analysis_style ("
        " match_key VARCHAR(190) NOT NULL,"
        " steam_id BIGINT UNSIGNED NOT NULL,"
        " created_at BIGINT NOT NULL DEFAULT 0,"
        " version INT NOT NULL DEFAULT 0,"
        " figures TEXT NOT NULL,"
        " PRIMARY KEY (match_key, steam_id),"
        " KEY ix_match_analysis_style_recent (steam_id, created_at),"
        " KEY ix_match_analysis_style_time (created_at)"
        ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
    };
    return statements;
}

// "%23" -> "#" and friends; the match id travels in a query string.
std::string url_decode(const std::string& text)
{
    const auto hex = [](char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size() && hex(text[i + 1]) >= 0 && hex(text[i + 2]) >= 0) {
            out.push_back(static_cast<char>(hex(text[i + 1]) * 16 + hex(text[i + 2])));
            i += 2;
        } else if (text[i] == '+') {
            out.push_back(' ');
        } else {
            out.push_back(text[i]);
        }
    }
    return out;
}

namespace {

// Stores one analysis whose match is known: the players' figures, the
// game's stats screen rows and the style counts. store() calls it for a new
// analysis.
// ---------------------------------------------------------------------------
// The after-match coach (2 Nov 2026). match_coach.cpp decides what to say;
// this works out who each player is measured against (their own rank letter,
// or everybody while they are in placements) and keeps the answer.
// ---------------------------------------------------------------------------

// The rating a player's map is judged by: the reader's.
double coach_rating(const json::Value& player)
{
    return player["metrics"]["rating"].as_number();
}

// ---------------------------------------------------------------------------
// The personal coach's memory (22 Dec 2026).
// ---------------------------------------------------------------------------

constexpr long long kCoachSpreadDays = 90;
constexpr int kCoachSpreadRows = 4000;
std::map<int, std::pair<long long, match_coach::HabitSpread>> g_coachSpread;  // mode -> when, spread

// Every real player's side counts for one map, as one statement (review,
// 23 Dec 2026: the rows used to be saved one by one). sql stays empty when
// the map has no real players.
CoachCountRows coach_facts_rows(const json::Value& root, const std::string& matchKey, long long createdAt)
{
    CoachCountRows out;
    out.matchKey = matchKey;
    const long long mode = map_mode_of(root);
    std::string values;
    for (const json::Value& player : root["players"].items()) {
        const std::string steamId = player["steamId"].as_string();
        if (player["bot"].as_bool() || steamId.empty() || !all_digits(steamId)) continue;
        const std::string figures = match_coach::facts_to_json(match_coach::side_counts(player, root)).serialize();
        values += values.empty() ? "(?,?,?,?,?)" : ",(?,?,?,?,?)";
        out.params.push_back(matchKey);
        out.params.push_back(static_cast<unsigned long long>(std::strtoull(steamId.c_str(), nullptr, 10)));
        out.params.push_back(createdAt);
        out.params.push_back(mode);
        out.params.push_back(figures);
    }
    if (!values.empty()) {
        out.sql = "INSERT INTO match_coach_facts (match_key, steam_id, created_at, mode, figures) VALUES " + values +
                  " ON DUPLICATE KEY UPDATE figures = VALUES(figures), mode = VALUES(mode)";
    }
    return out;
}

bool coach_counts_kept(long long createdAt);  // below, with the counting queue

void store_coach_facts(DatabaseManager& database, const json::Value& root, const std::string& matchKey,
                       long long createdAt)
{
    if (!coach_counts_kept(createdAt)) return;  // past 180 days: the clean-up would only clear it again
    const CoachCountRows rows = coach_facts_rows(root, matchKey, createdAt);
    if (!rows.sql.empty()) database.execute(rows.sql, rows.params);
}

// Maps whose coach counts are still to be made (review, 23 Dec 2026). Asked
// for by coach_history, or found by the worker's sweep of old maps; counted
// a few at a time by the stats worker (coach_count_take and friends).
std::mutex g_countMutex;
std::vector<std::string> g_countQueue;     // oldest asked first
std::set<std::string> g_countPending;      // in the queue now
std::set<std::string> g_countKnown;        // queued or already tried since the host started
std::map<std::string, int> g_countFailed;  // saves that failed, tried again up to 3 times
bool g_countSweepDone = false;             // the start-up search has filled the queue
constexpr std::size_t kCountKnownMax = 200000;
// A coach answer made while some of the player's old maps were still waiting
// to be counted (review round 2, 23 Dec 2026): set by coach_history, read by
// store_coach on the same thread, so the answer is made again once they are.
thread_local bool t_historyShort = false;

// Counts are kept 180 days. A map with no date is
// counted as before; one past the limit is not counted again.
bool coach_counts_kept(long long createdAt)
{
    return createdAt <= 0 ||
           static_cast<long long>(std::time(nullptr)) - createdAt < kCoachCountsKeep;
}

// True while the map still waits to be counted (asked for now, or queued).
bool queue_coach_count(const std::string& matchKey)
{
    std::lock_guard<std::mutex> lock(g_countMutex);
    if (g_countPending.count(matchKey) != 0) return true;
    if (g_countKnown.size() >= kCountKnownMax) return false;
    if (!g_countKnown.insert(matchKey).second) return false;  // tried already: nothing to count
    g_countQueue.push_back(matchKey);
    g_countPending.insert(matchKey);
    return true;
}

// Every old map is counted, or was tried: answers made before can be made again.
bool coach_counts_caught_up()
{
    std::lock_guard<std::mutex> lock(g_countMutex);
    return g_countSweepDone && g_countQueue.empty();
}

// The player's earlier maps of the same mode, newest first (up to 15). Maps
// stored before the facts table existed are left out and asked for: the stats
// worker counts them in the background (review, 23 Dec 2026: counting them
// here, with the stats lock held, could hold Find Match up for seconds).
std::vector<match_coach::SideFacts> coach_history(DatabaseManager& database, unsigned long long steamId,
                                                  long long before, const std::string& matchKey, int mode,
                                                  std::vector<std::string>* keysOut = nullptr)
{
    std::vector<match_coach::SideFacts> out;
    const bool oneMode = mode == kMode5v5 || mode == kModeWingman;
    std::vector<DbValue> params = {steamId, before, matchKey};
    if (oneMode) params.push_back(static_cast<long long>(mode));
    std::vector<DbRow> rows;
    if (!database.query("SELECT p.match_key, f.figures, p.created_at FROM match_analysis_player p"
                        " LEFT JOIN match_coach_facts f ON f.match_key = p.match_key AND f.steam_id = p.steam_id"
                        " WHERE p.steam_id = ? AND p.created_at < ? AND p.match_key <> ?" +
                            std::string(oneMode ? " AND p.mode = ?" : "") +
                            " ORDER BY p.created_at DESC LIMIT " + std::to_string(cs::player_role::kWindowMaps),
                        params, rows)) {
        return out;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() != 3) continue;
        const std::string key = text_of(row.columns[0]);
        const std::string figures = text_of(row.columns[1]);
        if (figures.empty()) {
            // Counts older than 180 days are cleared on purpose (data_retention):
            // such a map is left out, never counted again.
            if (coach_counts_kept(to_ll(row.columns[2])) && queue_coach_count(key)) t_historyShort = true;
            continue;
        }
        std::string parseError;
        out.push_back(match_coach::facts_from_json(json::parse(figures, parseError)));
        if (keysOut) keysOut->push_back(key);
    }
    return out;
}

// The role a player set ("" = let the coach work it out).
void coach_role_of(DatabaseManager& database, unsigned long long steamId, std::string& t, std::string& ct, bool& igl)
{
    std::vector<DbRow> rows;
    if (database.query("SELECT t_role, ct_role, igl FROM player_coach_role WHERE steam_id = ?", {steamId}, rows) &&
        !rows.empty() && rows[0].columns.size() == 3) {
        t = text_of(rows[0].columns[0]);
        ct = text_of(rows[0].columns[1]);
        igl = to_ll(rows[0].columns[2]) != 0;
    }
}

// The habit spreads by role and rank (design 4.3), from the last 90 days of
// facts. Worked out at most every 10 minutes for each mode.
const match_coach::HabitSpread& coach_spread(DatabaseManager& database, long long now, int mode)
{
    mode = clean_mode(mode);
    auto& cached = g_coachSpread[mode];
    if (cached.first != 0 && now - cached.first < kCommunityCacheSeconds) {
        return cached.second;
    }
    std::vector<std::pair<std::string, match_coach::SideFacts>> list;
    std::vector<DbValue> params = {now - kCoachSpreadDays * 24 * 3600};
    if (mode != kModeAll) params.push_back(static_cast<long long>(mode));
    std::vector<DbRow> rows;
    if (database.query(std::string("SELECT f.figures, e.skill_rating, e.placement_matches_played FROM match_coach_facts f"
                                   " LEFT JOIN ") + rating_table_for(mode) +
                           " e ON e.steam_id = f.steam_id WHERE f.created_at > ?" +
                           (mode != kModeAll ? " AND f.mode = ?" : "") + " ORDER BY f.created_at DESC LIMIT " +
                           std::to_string(kCoachSpreadRows),
                       params, rows)) {
        for (const DbRow& row : rows) {
            if (row.columns.size() != 3 || !row.columns[0]) continue;
            std::string tier;
            if (row.columns[1] && to_ll(row.columns[2]) >= 10) {
                tier = rank_band_for_rating(to_ll(row.columns[1])).tier;
            }
            std::string parseError;
            list.emplace_back(tier, match_coach::facts_from_json(json::parse(*row.columns[0], parseError)));
        }
    }
    cached = {now, match_coach::habit_spread(list)};
    return cached.second;
}

}  // namespace

// Your 2026 (23 Dec 2026): count one map's play-style rows again from its saved
// analysis, the same way a Stats page does a few at a time.
bool fill_style_for(DatabaseManager& database, const std::string& matchKey, unsigned long long steamId)
{
    std::vector<DbRow> analysis;
    if (!database.query("SELECT body, created_at FROM match_analysis WHERE match_key = ?", {matchKey}, analysis) ||
        analysis.empty() || analysis[0].columns.size() != 2) {
        return false;
    }
    std::string parseError;
    const json::Value root = json::parse(text_of(analysis[0].columns[0]), parseError);
    const long long createdAt = to_ll(analysis[0].columns[1]);
    if (root.is_object()) {
        store_style(database, matchKey, createdAt, root);
    }
    database.execute("INSERT IGNORE INTO match_analysis_style (match_key, steam_id, created_at, version, figures)"
                     " VALUES (?,?,?,?,?)",
                     {matchKey, steamId, createdAt, 0LL, std::string("{}")});
    return true;
}

// What the coach thinks a player plays on each side over their last 15 maps,
// and what they set: {...} for the Stats page, through the signed-in coach route only.
std::string coach_role_for(DatabaseManager& database, unsigned long long steamId, long long now, int mode)
{
    std::string t, ct;
    bool igl = false;
    coach_role_of(database, steamId, t, ct, igl);
    const std::vector<match_coach::SideFacts> history = coach_history(database, steamId, now + 1, std::string(), mode);
    std::string out = "{\"t\":\"" + json::escape(t) + "\",\"ct\":\"" + json::escape(ct) +
                      "\",\"igl\":" + (igl ? "true" : "false") + ",\"maps\":" + std::to_string(history.size());
    for (const char* side : {"T", "CT"}) {
        std::vector<match_coach::Counts> maps;
        for (const match_coach::SideFacts& facts : history) maps.push_back(facts.side(side));
        const cs::player_role::SideRole seen = cs::player_role::window_role(maps, side);
        out += std::string(",\"") + (std::string(side) == "T" ? "seenT" : "seenCT") + "\":{\"role\":\"" +
               json::escape(seen.role) + "\",\"kind\":\"" + json::escape(seen.kind) + "\",\"other\":\"" +
               json::escape(seen.other) + "\"}";
    }
    return out + "}";
}

// The Sunday session's group bars (second read, 23 Dec 2026): each player's
// last 15 maps of the mode added up, then the worst 3 in 10 of those. A
// figure over a whole week is judged against figures over many maps, not
// against single maps, so normal play is not called a habit.
match_coach::HabitSpread coach_window_spread(DatabaseManager& database, long long now, int mode)
{
    mode = clean_mode(mode);
    std::vector<DbValue> params = {now - kCoachSpreadDays * 24 * 3600};
    if (mode != kModeAll) params.push_back(static_cast<long long>(mode));
    std::vector<DbRow> rows;
    std::map<std::string, std::pair<std::string, std::vector<match_coach::SideFacts>>> byPlayer;
    if (database.query(std::string("SELECT f.steam_id, f.figures, e.skill_rating, e.placement_matches_played"
                                   " FROM match_coach_facts f LEFT JOIN ") + rating_table_for(mode) +
                           " e ON e.steam_id = f.steam_id WHERE f.created_at > ?" +
                           (mode != kModeAll ? " AND f.mode = ?" : "") + " ORDER BY f.created_at DESC LIMIT " +
                           std::to_string(kCoachSpreadRows),
                       params, rows)) {
        for (const DbRow& row : rows) {
            if (row.columns.size() != 4 || !row.columns[0] || !row.columns[1]) continue;
            auto& player = byPlayer[*row.columns[0]];
            if (player.second.size() >= static_cast<std::size_t>(cs::player_role::kWindowMaps)) continue;
            if (player.second.empty() && row.columns[2] && to_ll(row.columns[3]) >= 10) {
                player.first = rank_band_for_rating(to_ll(row.columns[2])).tier;
            }
            std::string parseError;
            player.second.push_back(match_coach::facts_from_json(json::parse(*row.columns[1], parseError)));
        }
    }
    std::vector<std::pair<std::string, std::vector<match_coach::SideFacts>>> players;
    for (auto& [id, player] : byPlayer) players.push_back(std::move(player));
    return match_coach::window_spread(players);
}

std::string coach_tier_for(DatabaseManager& database, unsigned long long steamId, int mode)
{
    RankBand band;
    return player_rank_band(database, steamId, 10, band, mode) ? band.tier : std::string();
}
namespace {


// What the coach knows beyond the map (18 Nov 2026): the player's own last
// 10 maps of the same mode before this one ("your usual"), the focus the
// coach gave them on their previous map, and where they finished on their
// team by rating.
match_coach::Context coach_context(DatabaseManager& database, const json::Value& root, const json::Value& player, const std::string& matchKey,
                                   long long createdAt, int mode)
{
    match_coach::Context context;
    // The match the last coach report was for, so "better than last time"
    // compares the same map (code review 23 Dec 2026).
    std::string lastCoachKey;
    const unsigned long long steamId = std::strtoull(player["steamId"].as_string().c_str(), nullptr, 10);
    const bool oneMode = mode == kMode5v5 || mode == kModeWingman;
    if (steamId != 0) {
        std::string sql = "SELECT COUNT(*), MAX(h.rating)";
        for (const Metric& metric : kMetrics) {
            sql += std::string(", AVG(h.") + metric.column + ")";
        }
        sql += " FROM (SELECT " + metric_columns() +
               " FROM match_analysis_player WHERE steam_id = ? AND created_at < ? AND match_key <> ?" +
               std::string(oneMode ? " AND mode = ?" : "") + " ORDER BY created_at DESC LIMIT 10) h";
        std::vector<DbValue> params = {steamId, createdAt, matchKey};
        if (oneMode) {
            params.push_back(static_cast<long long>(mode));
        }
        std::vector<DbRow> rows;
        if (database.query(sql, params, rows) && !rows.empty() && rows[0].columns.size() == kMetricCount + 2) {
            context.historyMaps = static_cast<int>(to_ll(rows[0].columns[0]));
            const auto& best = rows[0].columns[1];
            context.bestRating = best && !best->empty() ? std::strtod(best->c_str(), nullptr) : 0.0;
            for (std::size_t i = 0; i < kMetricCount; ++i) {
                const auto& column = rows[0].columns[i + 2];
                if (column && !column->empty()) {
                    context.usual[kMetrics[i].json] = std::strtod(column->c_str(), nullptr);
                }
            }
        }
        // The focus the coach gave on the previous map of the same mode.
        rows.clear();
        const std::string lastSql =
            std::string("SELECT c.body, c.match_key FROM match_coach c") +
            (oneMode ? " JOIN match_analysis_player p ON p.match_key = c.match_key AND p.steam_id = c.steam_id" : "") +
            " WHERE c.steam_id = ? AND c.created_at < ? AND c.match_key <> ?" + (oneMode ? " AND p.mode = ?" : "") +
            " ORDER BY c.created_at DESC LIMIT 3";
        if (database.query(lastSql, params, rows) && !rows.empty() && !rows[0].columns.empty() && rows[0].columns[0]) {
            // The points of the last three maps, newest first, so the coach can say a
            // repeated point in one line instead of the same words again (coach check).
            for (const DbRow& row : rows) {
                std::vector<std::string> ids;
                if (!row.columns.empty() && row.columns[0]) {
                    std::string oneError;
                    const match_coach::Result one = match_coach::from_json(json::parse(*row.columns[0], oneError));
                    for (const match_coach::CoachPoint& point : one.points) {
                        // Good points (23 Dec 2026): each kind rests for 3 maps.
                        if (point.kind == "praise") ids.push_back("praise:" + point.id + "|" + point.side);
                        if (point.kind != "fix") continue;
                        ids.push_back(point.id + "|" + point.side + (point.still ? "|still" : ""));
                    }
                }
                context.recent.push_back(std::move(ids));
            }
            std::string parseError;
            const match_coach::Result last = match_coach::from_json(json::parse(*rows[0].columns[0], parseError));
            if (rows[0].columns.size() > 1) lastCoachKey = text_of(rows[0].columns[1]);
            // Good points, "better than last time": the last map's first fix.
            for (const match_coach::CoachPoint& point : last.points) {
                if (point.kind != "fix" && point.kind != "teamKill") continue;
                context.lastFirst = point.id;
                context.lastFirstSide = point.side;
                break;
            }
            // Version 3: the focus is one of the personal points, followed up
            // by its habit figure on the same side.
            for (const match_coach::CoachPoint& point : last.points) {
                if (!last.ok || point.id != last.focus || point.figure < 0) continue;
                context.hasLast = true;
                context.lastFocus = point.id;
                context.lastValue = point.figure;
                context.lastSide = point.side;
                context.lastRole = point.role;
                break;
            }
            if (last.ok && !last.focus.empty() && !context.hasLast) {
                for (const match_coach::Point& point : last.work) {
                    if (point.id != last.focus) continue;
                    context.hasLast = true;
                    context.lastFocus = point.id;
                    context.lastValue = point.value;
                    context.lastHasTarget = point.hasTarget;
                    context.lastTarget = point.target;
                    // The weak side's figure is that side's rating, kept as value already.
                    break;
                }
            }
        }
    }
    // The personal coach: the last 15 maps' counts, the role they set.
    if (steamId != 0) {
        std::vector<std::string> historyKeys;
        context.history = coach_history(database, steamId, createdAt, matchKey, mode, &historyKeys);
        // The last map's counts, for "better than last time" (newest first).
        // Only when they come from the same map as the last coach report;
        // otherwise "better" is skipped rather than mixing two maps.
        if (!context.history.empty() && !historyKeys.empty() && !lastCoachKey.empty() &&
            historyKeys.front() == lastCoachKey) {
            context.hasLastMap = true;
            context.lastMap = context.history.front();
        }
        coach_role_of(database, steamId, context.setT, context.setCT, context.igl);
    }
    // Where the player finished on their own team.
    const long long team = player["team"].as_integer(-1);
    const double mine = coach_rating(player);
    for (const json::Value& other : root["players"].items()) {
        if (other["team"].as_integer(-2) != team) continue;
        context.teamSize += 1;
        if (other["steamId"].as_string() != player["steamId"].as_string() && coach_rating(other) > mine) {
            context.teamPlace += 1;
        }
    }
    context.teamPlace += 1;
    return context;
}

// Makes the coach's words for one player.
match_coach::Result coach_for(DatabaseManager& database, const json::Value& root, const json::Value& player, const std::string& matchKey,
                              long long createdAt, long long now)
{
    const double rating = coach_rating(player);
    const unsigned long long steamId = std::strtoull(player["steamId"].as_string().c_str(), nullptr, 10);
    // 14 Nov 2026: a Wingman map is measured against Wingman maps (and the
    // Wingman rank), a 5v5 map against 5v5 maps.
    const int mode = map_mode_of(root);
    RankBand band;
    const bool ranked = steamId != 0 && player_rank_band(database, steamId, 10, band, mode);
    std::string parseError;
    const json::Value community = json::parse(
        ranked ? community_json(database, now, &band, 10, mode) : community_json(database, now, nullptr, 10, mode),
        parseError);
    match_coach::Deciles deciles = match_coach::deciles_from(community);
    // Too few maps at their rank for a spread: measure against everybody
    // in the same mode.
    if (ranked && deciles.empty()) {
        deciles = match_coach::deciles_from(json::parse(community_json(database, now, nullptr, 10, mode), parseError));
    }
    const std::string against = ranked && !match_coach::deciles_from(community).empty() ? band.tier : std::string();
    match_coach::Context context = coach_context(database, root, player, matchKey, createdAt, mode);
    context.tier = ranked ? band.tier : std::string();
    context.spread = &coach_spread(database, now, mode);
    return match_coach::build_full(player, root, deciles, rating, against, context);
}

void store_coach(DatabaseManager& database, const json::Value& root, const std::string& matchKey,
                 const std::string& map, long long createdAt,
                 long long now, bool weekNotes = false)
{
    // This map's counts for the habit window, before any coach reads them.
    store_coach_facts(database, root, matchKey, createdAt);
    for (const json::Value& player : root["players"].items()) {
        const std::string steamId = player["steamId"].as_string();
        if (player["bot"].as_bool() || !all_digits(steamId)) {
            continue;
        }
        t_historyShort = false;
        const match_coach::Result coach = coach_for(database, root, player, matchKey, createdAt, now);
        if (!coach.ok) {
            continue;
        }
        json::Value made = match_coach::to_json(coach);
        // Some old maps were still waiting to be counted: marked, so the
        // answer is made again with them once they are (coach_match_json).
        if (t_historyShort) made.set("countsLater", true);
        const std::string body = made.serialize();
        std::string summary = match_coach::summary_en(coach);
        if (summary.size() > 400) {
            summary.resize(400);
        }
        database.execute("INSERT INTO match_coach (match_key, steam_id, created_at, stored_at, map, summary, body)"
                         " VALUES (?,?,?,?,?,?,?)"
                         " ON DUPLICATE KEY UPDATE summary = VALUES(summary), body = VALUES(body), map = VALUES(map)",
                         {matchKey, static_cast<unsigned long long>(std::strtoull(steamId.c_str(), nullptr, 10)),
                          createdAt, now, map, summary, body});
        // The week note for the Sunday session, for everyone (design 6.6). Only
        // for a map stored now: an old map worked out again is not a new match.
        if (!weekNotes) continue;
        const std::string note = coach_session::week_note(coach, player, root).serialize();
        database.execute("INSERT INTO coach_week_note (match_key, steam_id, created_at, noted_at, mode, note)"
                         " VALUES (?,?,?,?,?,?) ON DUPLICATE KEY UPDATE note = VALUES(note)",
                         {matchKey, static_cast<unsigned long long>(std::strtoull(steamId.c_str(), nullptr, 10)),
                          createdAt, now, static_cast<long long>(map_mode_of(root)), note});
    }
}

// "coach":{"<steam id>":{...},...} for one map, worked out now for a map
// stored before the coach existed.
std::string coach_match_json(DatabaseManager& database, const std::string& matchKey, const std::string& body,
                             long long now)
{
    std::vector<DbRow> rows;
    std::map<std::string, std::string> bodies;
    if (database.query("SELECT steam_id, body FROM match_coach WHERE match_key = ?", {matchKey}, rows)) {
        for (const DbRow& row : rows) {
            if (row.columns.size() == 2 && row.columns[0] && row.columns[1] && !row.columns[1]->empty()) {
                bodies[*row.columns[0]] = *row.columns[1];
            }
        }
    }
    // 18 Nov 2026: answers from the first coach are worked out again with the
    // rebuilt one (kept as they were if that cannot be done).
    std::map<std::string, std::string> older;
    const bool caughtUp = coach_counts_caught_up();
    for (const auto& [steamId, text] : bodies) {
        std::string error;
        const json::Value stored = json::parse(text, error);
        // Review round 2, 23 Dec 2026: an answer made before the player's old
        // maps were counted is made again once they all are.
        if (stored["version"].as_integer(1) < match_coach::kVersion || (caughtUp && stored["countsLater"].as_bool())) {
            older = bodies;
            bodies.clear();
            break;
        }
    }
    std::string parseError;
    const json::Value root = bodies.empty() ? json::parse(body, parseError) : json::Value();
    if (bodies.empty() && root.is_object()) {
        std::vector<DbRow> when;
        long long createdAt = now;
        if (database.query("SELECT created_at, map FROM match_analysis WHERE match_key = ?", {matchKey}, when) &&
            !when.empty()) {
            createdAt = to_ll(when[0].columns[0]);
        }
        store_coach(database, root, matchKey, root["map"].as_string(), createdAt, now);
        rows.clear();
        if (database.query("SELECT steam_id, body FROM match_coach WHERE match_key = ?", {matchKey}, rows)) {
            for (const DbRow& row : rows) {
                if (row.columns.size() == 2 && row.columns[0] && row.columns[1] && !row.columns[1]->empty()) {
                    bodies[*row.columns[0]] = *row.columns[1];
                }
            }
        }
    }
    if (bodies.empty()) {
        bodies = older;
    }
    std::string out = ",\"coach\":{";
    bool first = true;
    for (const auto& [steamId, coach] : bodies) {
        out += (first ? "\"" : ",\"") + steamId + "\":" + coach;
        first = false;
    }
    out += "}";
    return out;
}

// Reads a saved analysis back.
std::string store_read(DatabaseManager& database, const json::Value& root, const std::string& body,
                       const std::string& matchKey, const std::string& filename, const std::string& map,
                       long long createdAt, bool rewriteBody, const std::function<void(const std::string&)>& note)
{
    if (matchKey.size() > 190) {
        return "{\"ok\":false,\"error\":\"The match id is too long.\"}";
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    if (createdAt <= 0) {
        createdAt = now;
    }
    const long long rounds = static_cast<long long>(root["rounds"].size());
    const long long version = root["version"].as_integer(0);

    // Which team won, for each player's "won" flag.
    int winningTeam = -1;
    if (root["teams"].is_array() && root["teams"].size() == 2) {
        const long long first = root["teams"][static_cast<std::size_t>(0)]["score"].as_integer(0);
        const long long second = root["teams"][static_cast<std::size_t>(1)]["score"].as_integer(0);
        winningTeam = first > second ? 0 : second > first ? 1 : -1;
    }


    if (!database.begin_transaction()) {
        return "{\"ok\":false,\"retry\":true,\"error\":\"The database is busy.\"}";
    }
    bool stored = !rewriteBody || database.execute(
        "REPLACE INTO match_analysis (match_key, filename, map, version, rounds, partial, created_at, stored_at, body)"
        " VALUES (?,?,?,?,?,?,?,?,?)",
        {matchKey, filename, map, version, rounds, static_cast<long long>(root["partial"].as_bool() ? 1 : 0),
         createdAt, now, body});
    stored = stored && database.execute("DELETE FROM match_analysis_player WHERE match_key = ?", {matchKey});

    // 14 Nov 2026: each player's row says whether the map was 5v5 or Wingman,
    // so the Stats page can keep the two apart.
    std::string insert = "INSERT INTO match_analysis_player (match_key, steam_id, created_at, map, rounds, kills,"
                         " deaths, won, mode, " + metric_columns() + ") VALUES (?,?,?,?,?,?,?,?,?";
    for (std::size_t i = 0; i < kMetricCount; ++i) {
        insert += ",?";
    }
    insert += ")";
    const long long mapMode = map_mode_of(root);
    int players = 0;
    for (const json::Value& player : root["players"].items()) {
        if (!stored) {
            break;
        }
        const std::string steamId = player["steamId"].as_string();
        if (player["bot"].as_bool() || !all_digits(steamId)) {
            continue;
        }
        const json::Value& metrics = player["metrics"];
        std::vector<DbValue> params = {
            matchKey,
            static_cast<unsigned long long>(std::strtoull(steamId.c_str(), nullptr, 10)),
            createdAt,
            map,
            metrics["rounds"].as_integer(0),
            metrics["kills"].as_integer(0),
            metrics["deaths"].as_integer(0),
            static_cast<long long>(winningTeam >= 0 && player["team"].as_integer(-1) == winningTeam ? 1 : 0),
            mapMode,
        };
        for (const Metric& metric : kMetrics) {
            // tRating and friends come from the player's side figures.
            const std::string name = metric.json;
            const json::Value* source = &metrics;
            std::string field = name;
            if (name == "tRating" || name == "tAdr") {
                source = &player["t"];
                field = name == "tRating" ? "rating" : "adr";
            } else if (name == "ctRating" || name == "ctAdr") {
                source = &player["ct"];
                field = name == "ctRating" ? "rating" : "adr";
            }
            const bool played = source == &metrics || (*source)["rounds"].as_number() > 0;
            if (played && source->has(field) && (*source)[field].is_number() &&
                std::isfinite((*source)[field].as_number())) {
                params.emplace_back((*source)[field].as_number());
            } else {
                params.emplace_back(nullptr);
            }
        }
        stored = database.execute(insert, params);
        ++players;
    }
    // The same map as the game's own stats screen wants it.
    stored = stored && store_game_stats(database, matchKey, createdAt, root);
    // And the counts behind the Stats page's playstyle and timings.
    stored = stored && store_style(database, matchKey, createdAt, root);
    if (!stored) {
        const std::string why = database.last_error();
        database.rollback();
        note("Match analysis for " + matchKey + " could not be stored: " + why);
        return "{\"ok\":false,\"retry\":true,\"error\":\"The analysis could not be stored.\"}";
    }
    if (!database.commit()) {
        note("Match analysis for " + matchKey + " could not be stored: " + database.last_error());
        return "{\"ok\":false,\"retry\":true,\"error\":\"The analysis could not be stored.\"}";
    }
    store_coach(database, root, matchKey, map, createdAt, now, true);
    g_communityCachedAt = 0;
    g_rankCache.clear();
    g_spreadCachedAt = 0;
    if (rewriteBody) {
        note("Match analysis stored for " + matchKey + " (" + map + ", " + std::to_string(rounds) + " rounds, " +
         std::to_string(players) + " players) from " + filename + ".");
    }
    return "{\"ok\":true}";
}

}  // namespace

std::size_t coach_count_sweep(DatabaseManager& database)
{
    // Once per host start (review round 2, 23 Dec 2026): the search goes
    // over every player row, so the stats worker runs it on a link of its
    // own with its lock let go, and the whole list goes in the queue.
    std::vector<DbRow> rows;
    if (!database.query("SELECT p.match_key, MAX(p.created_at) AS at FROM match_analysis_player p"
                        " LEFT JOIN match_coach_facts f ON f.match_key = p.match_key AND f.steam_id = p.steam_id"
                        " WHERE f.match_key IS NULL AND p.created_at >= ? GROUP BY p.match_key ORDER BY at DESC",
                        {static_cast<long long>(std::time(nullptr)) - kCoachCountsKeep}, rows)) {
        return 0;  // not done: tried again on the next pass
    }
    std::size_t added = 0;
    std::lock_guard<std::mutex> lock(g_countMutex);
    for (const DbRow& row : rows) {
        if (row.columns.empty() || g_countKnown.size() >= kCountKnownMax) break;
        const std::string key = text_of(row.columns[0]);
        if (!g_countKnown.insert(key).second) continue;
        g_countQueue.push_back(key);
        g_countPending.insert(key);
        ++added;
    }
    g_countSweepDone = true;
    return added;
}

bool coach_count_sweep_done()
{
    std::lock_guard<std::mutex> lock(g_countMutex);
    return g_countSweepDone;
}

// Counts the matches for the weekly coaching, a few at a time.
std::vector<CoachCountJob> coach_count_take(DatabaseManager& database, std::size_t maxMaps)
{
    std::vector<std::string> keys;
    {
        std::lock_guard<std::mutex> lock(g_countMutex);
        const std::size_t n = std::min(maxMaps, g_countQueue.size());
        keys.assign(g_countQueue.begin(), g_countQueue.begin() + static_cast<std::ptrdiff_t>(n));
        g_countQueue.erase(g_countQueue.begin(), g_countQueue.begin() + static_cast<std::ptrdiff_t>(n));
        for (const std::string& key : keys) g_countPending.erase(key);
    }
    std::vector<CoachCountJob> jobs;
    if (keys.empty()) return jobs;
    std::string marks;
    std::vector<DbValue> params;
    for (const std::string& key : keys) {
        marks += marks.empty() ? "?" : ",?";
        params.push_back(key);
    }
    std::vector<DbRow> rows;
    if (!database.query("SELECT match_key, created_at, body FROM match_analysis WHERE match_key IN (" + marks + ")", params,
                        rows)) {
        // Asked again later, not lost.
        std::lock_guard<std::mutex> lock(g_countMutex);
        for (const std::string& key : keys) {
            g_countQueue.push_back(key);
            g_countPending.insert(key);
        }
        return jobs;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() != 3) continue;
        CoachCountJob job;
        job.matchKey = text_of(row.columns[0]);
        job.createdAt = to_ll(row.columns[1]);
        job.body = text_of(row.columns[2]);
        jobs.push_back(std::move(job));
    }
    return jobs;
}

std::vector<CoachCountRows> coach_count_work(const std::vector<CoachCountJob>& jobs)
{
    std::vector<CoachCountRows> out;
    for (const CoachCountJob& job : jobs) {
        std::string parseError;
        const json::Value root = json::parse(job.body, parseError);
        if (!root.is_object()) continue;
        out.push_back(coach_facts_rows(root, job.matchKey, job.createdAt));
    }
    return out;
}

void coach_count_save(DatabaseManager& database, const std::vector<CoachCountRows>& rows)
{
    for (const CoachCountRows& one : rows) {
        if (one.sql.empty() || database.execute(one.sql, one.params)) continue;
        // A save that failed goes back in the queue, up to 3 times (review
        // round 2: it used to wait for the next restart).
        std::lock_guard<std::mutex> lock(g_countMutex);
        if (++g_countFailed[one.matchKey] <= 3 && g_countPending.insert(one.matchKey).second) {
            g_countQueue.push_back(one.matchKey);
        }
    }
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::size_t coach_count_waiting()
{
    std::lock_guard<std::mutex> lock(g_countMutex);
    return g_countQueue.size();
}

// One player's own coach for one map (or, with no match id, their newest
// map), for the signed-in coach route only. Worked out again first when it
// was stored by an older coach. Never anyone else's: the caller passes the
// Steam ID its sign-in token was checked for.
std::string coach_for_player(DatabaseManager& database, unsigned long long steamId, const std::string& rawMatchId,
                             long long now, std::string& mapOut)
{
    mapOut.clear();
    std::string matchKey = url_decode(rawMatchId);
    if (steamId == 0 || matchKey.size() > 190) return std::string();
    std::vector<DbRow> rows;
    if (matchKey.empty()) {
        if (!database.query("SELECT match_key FROM match_coach WHERE steam_id = ? ORDER BY created_at DESC LIMIT 1",
                            {steamId}, rows) ||
            rows.empty() || rows[0].columns.empty()) {
            return std::string();
        }
        matchKey = text_of(rows[0].columns[0]);
        rows.clear();
    }
    if (database.query("SELECT body FROM match_analysis WHERE match_key = ?", {matchKey}, rows) && !rows.empty() &&
        rows[0].columns[0] && !rows[0].columns[0]->empty()) {
        coach_match_json(database, matchKey, *rows[0].columns[0], now);  // stores or refreshes every player's
    }
    rows.clear();
    if (!database.query("SELECT body, map FROM match_coach WHERE match_key = ? AND steam_id = ?", {matchKey, steamId},
                        rows) ||
        rows.empty() || rows[0].columns.size() != 2 || !rows[0].columns[0]) {
        return std::string();
    }
    mapOut = text_of(rows[0].columns[1]);
    return *rows[0].columns[0];
}

// Stores one analysis. Returns the JSON answer for the reader: {"ok":true} when
// stored, {"ok":false,"retry":true,...} when the host does not know the
// recording's match yet, {"ok":false,...} when it never will.
std::string store(DatabaseManager& database, const std::string& body, const Logger& log)
{
    const auto note = [&log](const std::string& line) {
        if (log) {
            log(line);
        }
    };
    if (body.empty() || body.size() > kMaxBodyBytes) {
        return "{\"ok\":false,\"error\":\"The analysis is empty or too large.\"}";
    }
    std::string parseError;
    const json::Value root = json::parse(body, parseError);
    if (!root.is_object() || !root["ok"].as_bool() || !root["rounds"].is_array() || root["rounds"].size() == 0 ||
        !root["players"].is_array()) {
        return "{\"ok\":false,\"error\":\"That is not a finished analysis.\"}";
    }
    const std::string filename = clean_filename(root["file"].as_string());
    if (filename.empty()) {
        return "{\"ok\":false,\"error\":\"The analysis does not name its recording.\"}";
    }
    std::string map = root["map"].as_string();
    if (map.size() > 64) {
        map.resize(64);
    }
    long long createdAt = 0;
    bool known = false;
    std::string matchKey = find_match_key(database, filename, root["serverName"].as_string(), map, createdAt, known);
    if (!known) {
        // The plugin's "recording finished" message has not arrived (or the
        // match was never scored). The reader asks again for two days.
        return "{\"ok\":false,\"retry\":true,\"error\":\"The host does not know which match this recording is.\"}";
    }
    if (matchKey.empty()) {
        matchKey = "demo:" + filename;  // recorded outside a launcher match
    }
    return store_read(database, root, body, matchKey, filename, map, createdAt, true, note);
}

// {"ok":true,"analysis":{...},"community":{...}} or
// {"ok":false,"state":"pending"|"none"}.
std::string read_match(DatabaseManager& database, const std::string& rawMatchId, long long now)
{
    const std::string matchId = url_decode(rawMatchId);
    if (matchId.empty() || matchId.size() > 190) {
        return "{\"ok\":false,\"state\":\"none\"}";
    }
    std::vector<DbRow> rows;
    if (database.query("SELECT body FROM match_analysis WHERE match_key = ?", {matchId}, rows) && !rows.empty() &&
        rows[0].columns[0] && !rows[0].columns[0]->empty()) {
        std::string out = "{\"ok\":true,\"matchId\":\"" + json::escape(matchId) + "\",\"community\":";
        // 14 Nov 2026: measured against the community of the map's own mode.
        int matchMode = kModeAll;
        std::vector<DbRow> modeRows;
        if (database.query("SELECT MAX(mode) FROM match_analysis_player WHERE match_key = ?", {matchId}, modeRows) &&
            !modeRows.empty() && !modeRows[0].columns.empty()) {
            matchMode = clean_mode(static_cast<int>(to_ll(modeRows[0].columns[0])));
        }
        const std::string community = community_json(database, now, nullptr, 10, matchMode);
        out.reserve(out.size() + community.size() + rows[0].columns[0]->size() + 64);  // the body is copied once
        out += community;
        std::vector<DbRow> replayRows;
        const bool hasReplay =
            database.query("SELECT 1 FROM match_replay WHERE match_key = ?", {matchId}, replayRows) &&
            !replayRows.empty();
        out += hasReplay ? ",\"hasReplay\":true" : ",\"hasReplay\":false";
        out += ",\"analysis\":";
        out += *rows[0].columns[0];
        // 22 Dec 2026: no coaching in this public answer. The personal coach
        // is Supporter and above only, and each player's goes to that player
        // alone, through the signed-in coach route (coach_for_player). Older
        // launchers simply find no "coach" and say there is none.
        out += "}";
        return out;
    }
    // Not there. Still on its way (the map ended in the last two hours), or
    // never coming (an old map, or one that was not recorded)?
    rows.clear();
    long long endedAt = 0;
    if (database.query("SELECT MAX(timestamp) FROM elo_history WHERE match_id = ?", {matchId}, rows) && !rows.empty()) {
        endedAt = to_ll(rows[0].columns[0]);
    }
    const bool pending = endedAt > 0 && now - endedAt < kPendingSeconds;
    return pending ? "{\"ok\":false,\"state\":\"pending\"}" : "{\"ok\":false,\"state\":\"none\"}";
}

// {"ok":true,"maps":n,"you":{...},"community":{...},"recent":[...]}.
std::string read_player(DatabaseManager& database, const std::string& steamIdText, long long now, long long from,
                        long long to, int placementMatches, int mode)
{
    if (!all_digits(steamIdText)) {
        return "{\"ok\":false,\"error\":\"Which player?\"}";
    }
    const unsigned long long steamId = std::strtoull(steamIdText.c_str(), nullptr, 10);
    // 14 Nov 2026: 5v5 and Wingman apart. 0 is both together, as before.
    mode = clean_mode(mode);
    const std::string modeClause = mode == kModeAll ? std::string() : std::string(" AND mode = ?");
    std::vector<DbRow> rows;
    // One season (the Stats page) is every map inside its window, up to
    // kSeasonMaps; otherwise the last kRecentMaps.
    const bool window = from > 0 && to > from;
    const std::string sql = "SELECT match_key, map, created_at, rounds, kills, deaths, won, " + metric_columns() +
                            " FROM match_analysis_player WHERE steam_id = ?" +
                            (window ? std::string(" AND created_at >= ? AND created_at < ?") : std::string()) +
                            modeClause +
                            " ORDER BY created_at DESC LIMIT " + std::to_string(window ? kSeasonMaps : kRecentMaps);
    std::vector<DbValue> params = {steamId};
    if (window) {
        params.push_back(from);
        params.push_back(to);
    }
    if (mode != kModeAll) {
        params.push_back(static_cast<long long>(mode));
    }
    if (!database.query(sql, params, rows)) {
        return "{\"ok\":false,\"error\":\"The analysis could not be read.\"}";
    }
    double sums[kMetricCount] = {};
    int counts[kMetricCount] = {};
    std::ostringstream recent;
    recent << "[";
    bool first = true;
    for (const DbRow& row : rows) {
        if (row.columns.size() != kMetricCount + 7) {
            continue;
        }
        recent << (first ? "" : ",") << "{\"matchId\":\"" << json::escape(text_of(row.columns[0])) << "\",\"map\":\""
               << json::escape(text_of(row.columns[1])) << "\",\"at\":" << to_ll(row.columns[2])
               << ",\"rounds\":" << to_ll(row.columns[3]) << ",\"kills\":" << to_ll(row.columns[4])
               << ",\"deaths\":" << to_ll(row.columns[5]) << ",\"won\":" << (to_ll(row.columns[6]) != 0 ? "true" : "false");
        first = false;
        for (std::size_t i = 0; i < kMetricCount; ++i) {
            const auto& column = row.columns[i + 7];
            if (column && !column->empty()) {
                const double value = std::strtod(column->c_str(), nullptr);
                sums[i] += value;
                counts[i] += 1;
                recent << ",\"" << kMetrics[i].json << "\":" << number_text(value);
            }
        }
        recent << "}";
    }
    recent << "]";
    std::ostringstream out;
    out << "{\"ok\":true,\"steamId\":\"" << steamIdText << "\",\"mode\":"
        << (mode == kModeWingman ? "\"wingman\"" : mode == kMode5v5 ? "\"5v5\"" : "\"all\"")
        << ",\"maps\":" << rows.size() << ",\"you\":{";
    bool firstMetric = true;
    for (std::size_t i = 0; i < kMetricCount; ++i) {
        if (counts[i] > 0) {
            out << (firstMetric ? "" : ",") << "\"" << kMetrics[i].json << "\":" << number_text(sums[i] / counts[i]);
            firstMetric = false;
        }
    }
    out << "},\"community\":" << community_json(database, now, nullptr, placementMatches, mode)
        << style_player_json(database, steamId, now, window, from, to, mode);
    // The same two blocks for the players of this player's own rank letter,
    // so the launcher can measure them against their own level. Left out
    // while they are in placements. For Wingman it is the Wingman rank.
    RankBand band;
    if (player_rank_band(database, steamId, placementMatches, band, mode)) {
        out << ",\"rank\":" << community_json(database, now, &band, placementMatches, mode)
            << ",\"rankStyle\":" << style_rank_json(database, now, band, placementMatches, mode);
    }
    out << ",\"recent\":" << recent.str();
    // (22 Dec 2026: the coach's role read is not in this public answer; the
    // player's own comes only through the signed-in coach route.)

    // Map by map, over the last 90 days: how often played and won, and the
    // rating and damage there.
    std::vector<DbRow> mapRows;
    out << ",\"byMap\":[";
    std::vector<DbValue> mapParams = {steamId, window ? from : now - 90LL * 24 * 3600, window ? to : now + 1};
    if (mode != kModeAll) {
        mapParams.push_back(static_cast<long long>(mode));
    }
    if (database.query("SELECT map, COUNT(*), SUM(won), AVG(rating), AVG(adr), AVG(kast), AVG(t_rating), AVG(ct_rating)"
                       " FROM match_analysis_player WHERE steam_id = ? AND created_at >= ? AND created_at < ?" +
                           modeClause + " GROUP BY map ORDER BY COUNT(*) DESC, map LIMIT 20",
                       mapParams, mapRows)) {
        bool firstMap = true;
        for (const DbRow& row : mapRows) {
            if (row.columns.size() != 8) {
                continue;
            }
            out << (firstMap ? "" : ",") << "{\"map\":\"" << json::escape(text_of(row.columns[0])) << "\",\"played\":"
                << to_ll(row.columns[1]) << ",\"won\":" << to_ll(row.columns[2]);
            firstMap = false;
            static const char* const kNames[] = {"rating", "adr", "kast", "tRating", "ctRating"};
            for (int i = 0; i < 5; ++i) {
                const auto& column = row.columns[static_cast<std::size_t>(i) + 3];
                if (column && !column->empty()) {
                    out << ",\"" << kNames[i] << "\":" << number_text(std::strtod(column->c_str(), nullptr));
                }
            }
            out << "}";
        }
    }
    out << "]}";
    return out.str();
}

// The player's maps as the game's own stats screen wants them (the in-game CS:GO
// Project Stats screen).
std::string read_game_stats(DatabaseManager& database, const std::string& steamIdText, long long now)
{
    if (!all_digits(steamIdText)) {
        return "ok=0\nerror=Which player?\n";
    }
    const unsigned long long steamId = std::strtoull(steamIdText.c_str(), nullptr, 10);

    // Maps analysed before this table existed: work a few out now.
    std::vector<DbRow> missing;
    if (database.query("SELECT p.match_key FROM match_analysis_player p"
                       " LEFT JOIN match_game_stats g ON g.match_key = p.match_key AND g.steam_id = p.steam_id"
                       " WHERE p.steam_id = ? AND g.match_key IS NULL ORDER BY p.created_at DESC LIMIT " +
                           std::to_string(kGameStatsBackfillPerAsk),
                       {steamId}, missing)) {
        for (const DbRow& row : missing) {
            const std::string matchKey = text_of(row.columns[0]);
            std::vector<DbRow> analysis;
            if (!database.query("SELECT body, created_at FROM match_analysis WHERE match_key = ?", {matchKey},
                                analysis) ||
                analysis.empty() || analysis[0].columns.size() != 2) {
                continue;
            }
            std::string parseError;
            const json::Value root = json::parse(text_of(analysis[0].columns[0]), parseError);
            const long long createdAt = to_ll(analysis[0].columns[1]);
            if (root.is_object()) {
                store_game_stats(database, matchKey, createdAt, root);
            }
            // Whatever happened, leave a row for this player so the same map
            // is not worked out again on every ask.
            database.execute("INSERT IGNORE INTO match_game_stats (match_key, steam_id, created_at, mode, summary, body)"
                             " VALUES (?,?,?,?,?,?)",
                             {matchKey, steamId, createdAt, 0LL, std::string(), std::string()});
            g_spreadCachedAt = 0;
        }
    }

    std::vector<DbRow> rows;
    if (!database.query("SELECT summary, body FROM match_game_stats WHERE steam_id = ? AND summary <> ''"
                        " ORDER BY created_at DESC LIMIT " + std::to_string(kGameStatsMaps),
                        {steamId}, rows)) {
        return "ok=0\nerror=The stats could not be read.\n";
    }
    std::string out = "ok=1\nmaps=" + std::to_string(rows.size()) + "\n";
    out += spread_lines(database, now);
    // Room for the whole answer up front, and each map's text is added from
    // where the database put it rather than from a copy.
    {
        std::size_t wanted = out.size();
        for (const DbRow& row : rows) {
            if (row.columns.size() == 2) {
                wanted += (row.columns[0] ? row.columns[0]->size() : 0) + 1 +
                          (row.columns[1] ? row.columns[1]->size() : 0);
            }
        }
        out.reserve(std::min(wanted, kGameStatsBytes + 64 * 1024));
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() != 2) {
            continue;
        }
        if (row.columns[0]) {
            out += *row.columns[0];
        }
        out += '\n';
        // Newest first, so when the answer is getting too big for the link
        // into the game it is the oldest maps that lose their heat map dots.
        const std::size_t bodySize = row.columns[1] ? row.columns[1]->size() : 0;
        if (out.size() + bodySize <= kGameStatsBytes) {
            if (row.columns[1]) {
                out += *row.columns[1];
            }
        }
    }
    // 22 Dec 2026: the newest map's coach is no longer added here. This
    // answer is not signed in (any Steam ID can be asked for), so the
    // launcher now asks the signed-in coach route for it (latest map) and
    // adds the game's coach lines itself, for Supporters and above.
    return out;
}

// The 2D replay of one map (match_replay). The reader sends it straight after
// the analysis; the launcher reads it when somebody opens the replay.
std::string store_replay(DatabaseManager& database, const std::string& body, const Logger& log)
{
    if (body.empty() || body.size() > kMaxBodyBytes) {
        return "{\"ok\":false,\"error\":\"The replay is empty or too large.\"}";
    }
    std::string parseError;
    const json::Value root = json::parse(body, parseError);
    if (!root.is_object() || !root["rounds"].is_array() || root["rounds"].size() == 0) {
        return "{\"ok\":false,\"error\":\"That is not a replay.\"}";
    }
    const std::string filename = clean_filename(root["file"].as_string());
    std::vector<DbRow> rows;
    if (filename.empty() ||
        !database.query("SELECT match_key FROM match_analysis WHERE filename = ?", {filename}, rows) || rows.empty()) {
        // The analysis is always sent first; without it the match is unknown.
        return "{\"ok\":false,\"retry\":true,\"error\":\"The host has no analysis for this recording yet.\"}";
    }
    const std::string matchKey = text_of(rows[0].columns[0]);
    if (!database.execute("REPLACE INTO match_replay (match_key, stored_at, body) VALUES (?,?,?)",
                          {matchKey, static_cast<long long>(std::time(nullptr)), body})) {
        if (log) {
            log("The replay for " + matchKey + " could not be stored: " + database.last_error());
        }
        return "{\"ok\":false,\"retry\":true,\"error\":\"The replay could not be stored.\"}";
    }
    if (log) {
        log("Replay stored for " + matchKey + " (" + std::to_string(body.size() / 1024) + " KB).");
    }
    return "{\"ok\":true}";
}

std::string read_replay(DatabaseManager& database, const std::string& rawMatchId)
{
    const std::string matchId = url_decode(rawMatchId);
    std::vector<DbRow> rows;
    if (matchId.empty() || matchId.size() > 190 ||
        !database.query("SELECT body FROM match_replay WHERE match_key = ?", {matchId}, rows) || rows.empty() ||
        !rows[0].columns[0] || rows[0].columns[0]->empty()) {
        return "{\"ok\":false}";
    }
    std::string out;
    out.reserve(rows[0].columns[0]->size() + 32);  // a replay is big: copy it once
    out += "{\"ok\":true,\"replay\":";
    out += *rows[0].columns[0];
    out += "}";
    return out;
}

// The starting values from the game server's own recording of one map (11 Oct
// 2026, match_baselines; see clips::fill_missing_baselines in the launcher).
std::string store_baselines(DatabaseManager& database, const std::string& body, const Logger& log)
{
    if (body.empty() || body.size() > kMaxBodyBytes) {
        return "{\"ok\":false,\"error\":\"The starting values are empty or too large.\"}";
    }
    std::string parseError;
    const json::Value root = json::parse(body, parseError);
    if (!root.is_object() || !root["baselines"].is_array() || root["baselines"].size() == 0) {
        return "{\"ok\":false,\"error\":\"That is not a list of starting values.\"}";
    }
    // Only what is expected: a class number and its details in base64.
    json::Value kept = json::Value::array();
    for (const json::Value& entry : root["baselines"].items()) {
        const std::string name = entry["name"].as_string();
        const std::string data = entry["data"].as_string();
        if (name.empty() || name.size() > 8 || !all_digits(name) || data.empty() || data.size() > 64 * 1024) {
            return "{\"ok\":false,\"error\":\"A starting value in the list is not one.\"}";
        }
        json::Value one = json::Value::object();
        one.set("name", name);
        one.set("data", data);
        kept.push_back(std::move(one));
    }
    // 26 Oct 2026: each slot's first player list entry ("userinfo") from the
    // server's recording, for a player's recording the game saved without
    // the names of the players who joined while it was connecting. Kept in
    // the same list, named "u" and the slot number ("u3"), so the launcher's
    // request and the table stay as they were. A launcher from before then
    // never looks for those names. One odd entry is skipped, not the list.
    int players = 0;
    if (root["players"].is_array()) {
        for (const json::Value& entry : root["players"].items()) {
            const std::string slot = entry["name"].as_string();
            const std::string data = entry["data"].as_string();
            if (slot.empty() || slot.size() > 3 || !all_digits(slot) || data.empty() || data.size() > 4096 ||
                players >= 128) {
                continue;
            }
            json::Value one = json::Value::object();
            one.set("name", "u" + slot);
            one.set("data", data);
            kept.push_back(std::move(one));
            ++players;
        }
    }
    const std::string filename = clean_filename(root["file"].as_string());
    std::vector<DbRow> rows;
    if (filename.empty() ||
        !database.query("SELECT match_key FROM match_analysis WHERE filename = ?", {filename}, rows) || rows.empty()) {
        // The analysis is always sent first; without it the match is unknown.
        return "{\"ok\":false,\"retry\":true,\"error\":\"The host has no analysis for this recording yet.\"}";
    }
    const std::string matchKey = text_of(rows[0].columns[0]);
    const std::string stored = kept.serialize();
    if (!database.execute("REPLACE INTO match_baselines (match_key, stored_at, body) VALUES (?,?,?)",
                          {matchKey, static_cast<long long>(std::time(nullptr)), stored})) {
        if (log) {
            log("The starting values for " + matchKey + " could not be stored: " + database.last_error());
        }
        return "{\"ok\":false,\"retry\":true,\"error\":\"The starting values could not be stored.\"}";
    }
    if (log) {
        log("Starting values stored for " + matchKey + " (" + std::to_string(static_cast<int>(kept.size()) - players) + ", and " +
            std::to_string(players) + " player list entries).");
    }
    // "players" tells the reader this host keeps the player list (a host from
    // before 26 Oct 2026 answers {"ok":true} alone, and the reader tries again later).
    return "{\"ok\":true,\"players\":" + std::to_string(players) + "}";
}

// What players of the same rank usually do, to compare with.
std::string read_baselines(DatabaseManager& database, const std::string& steamIdText, const std::string& rawMap,
                           long long endedAt)
{
    const std::string map = url_decode(rawMap);
    if (!all_digits(steamIdText) || steamIdText.empty() || map.empty() || map.size() > 64 || endedAt <= 0) {
        return "{\"ok\":false}";
    }
    // The player's maps on that map nearest that time, up to three (a player
    // can play the same map twice in a night). The launcher checks each
    // against its own recording byte for byte and uses the one that matches,
    // so a wrong pick is refused there, never filmed.
    std::vector<DbRow> rows;
    const unsigned long long steamId = std::strtoull(steamIdText.c_str(), nullptr, 10);
    if (!database.query("SELECT b.match_key, b.body FROM match_analysis_player p"
                        " JOIN match_baselines b ON b.match_key = p.match_key"
                        " WHERE p.steam_id = ? AND p.map = ? AND p.created_at BETWEEN ? AND ?"
                        " ORDER BY ABS(p.created_at - ?) LIMIT 3",
                        {steamId, map, endedAt - 4 * 3600, endedAt + 4 * 3600, endedAt}, rows) ||
        rows.empty()) {
        return "{\"ok\":false}";
    }
    std::string out = "{\"ok\":true,\"matches\":[";
    bool first = true;
    for (const DbRow& row : rows) {
        if (!row.columns[1] || row.columns[1]->empty()) {
            continue;
        }
        json::Value id = json::Value(text_of(row.columns[0]));
        out += std::string(first ? "" : ",") + "{\"matchId\":" + id.serialize() + ",\"baselines\":" + *row.columns[1] + "}";
        first = false;
    }
    out += "]}";
    return out;
}

}  // namespace match_analysis
}  // namespace cs
