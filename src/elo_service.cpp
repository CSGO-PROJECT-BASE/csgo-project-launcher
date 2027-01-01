// The rating service: takes match results in, saves them, profiles, history,
// rankings, chat, leaving. What other files may use from here is listed in
// elo_service.hpp.

#include "csgo_project/elo_service.hpp"
#include "csgo_project/cheat_refunds.hpp"
#include "csgo_project/report_chat.hpp"

#include "csgo_project/season.hpp"
#include "csgo_project/year_card.hpp"

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <algorithm>
#include <ctime>
#include <iterator>
#include <map>
#include <memory>
#include <sstream>
#include <vector>

namespace cs {
namespace {

// 10 Nov 2026 sweep: the text cut to at most maxBytes, never in the middle of
// a UTF-8 character. A plain byte cut could split a letter (an accented or
// Cyrillic one, say) in a name or note, and the database (strict mode,
// utf8mb4) then refused the whole row, so the row was lost.
std::string cut_utf8_bytes(const std::string& text, std::size_t maxBytes)
{
    if (text.size() <= maxBytes) {
        return text;
    }
    std::size_t end = maxBytes;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) {
        --end;
    }
    return text.substr(0, end);
}

// ---------------------------------------------------------------------------
// Minimal JSON reader — just enough for the plugin's flat event payloads
// (objects, arrays, strings, numbers, booleans, null). The rest of this
// project only *emits* JSON, so this stays private to the Elo service.
// ---------------------------------------------------------------------------
struct JsonValue {
    enum class Type { Null, Bool, Number, String, Object, Array };
    Type type = Type::Null;
    bool boolean = false;
    double number = 0.0;
    std::string text;
    std::map<std::string, JsonValue> object;
    std::vector<JsonValue> array;

    const JsonValue* find(const std::string& key) const
    {
        if (type != Type::Object) {
            return nullptr;
        }
        const auto it = object.find(key);
        return it != object.end() ? &it->second : nullptr;
    }
    std::string get_string(const std::string& key, const std::string& fallback = std::string()) const
    {
        const JsonValue* value = find(key);
        return value && value->type == Type::String ? value->text : fallback;
    }
    long long get_int(const std::string& key, long long fallback = 0) const
    {
        const JsonValue* value = find(key);
        return value && value->type == Type::Number ? static_cast<long long>(value->number) : fallback;
    }
    bool get_bool(const std::string& key, bool fallback = false) const
    {
        const JsonValue* value = find(key);
        return value && value->type == Type::Bool ? value->boolean : fallback;
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& text) : text_(text) {}

    bool parse(JsonValue& out)
    {
        pos_ = 0;
        return parse_value(out) && (skip_whitespace(), pos_ == text_.size());
    }

private:
    void skip_whitespace()
    {
        while (pos_ < text_.size() &&
               std::isspace(static_cast<unsigned char>(text_[pos_]))) {
            pos_++;
        }
    }

    bool parse_value(JsonValue& out)
    {
        skip_whitespace();
        if (pos_ >= text_.size()) {
            return false;
        }
        const char c = text_[pos_];
        if (c == '{') return parse_object(out);
        if (c == '[') return parse_array(out);
        if (c == '"') {
            out.type = JsonValue::Type::String;
            return parse_string(out.text);
        }
        if (text_.compare(pos_, 4, "true") == 0) {
            out.type = JsonValue::Type::Bool;
            out.boolean = true;
            pos_ += 4;
            return true;
        }
        if (text_.compare(pos_, 5, "false") == 0) {
            out.type = JsonValue::Type::Bool;
            out.boolean = false;
            pos_ += 5;
            return true;
        }
        if (text_.compare(pos_, 4, "null") == 0) {
            out.type = JsonValue::Type::Null;
            pos_ += 4;
            return true;
        }
        return parse_number(out);
    }

    bool parse_object(JsonValue& out)
    {
        out.type = JsonValue::Type::Object;
        pos_++;  // '{'
        skip_whitespace();
        if (pos_ < text_.size() && text_[pos_] == '}') {
            pos_++;
            return true;
        }
        while (pos_ < text_.size()) {
            skip_whitespace();
            std::string key;
            if (pos_ >= text_.size() || text_[pos_] != '"' || !parse_string(key)) {
                return false;
            }
            skip_whitespace();
            if (pos_ >= text_.size() || text_[pos_] != ':') {
                return false;
            }
            pos_++;
            JsonValue value;
            if (!parse_value(value)) {
                return false;
            }
            out.object.emplace(std::move(key), std::move(value));
            skip_whitespace();
            if (pos_ < text_.size() && text_[pos_] == ',') {
                pos_++;
                continue;
            }
            if (pos_ < text_.size() && text_[pos_] == '}') {
                pos_++;
                return true;
            }
            return false;
        }
        return false;
    }

    bool parse_array(JsonValue& out)
    {
        out.type = JsonValue::Type::Array;
        pos_++;  // '['
        skip_whitespace();
        if (pos_ < text_.size() && text_[pos_] == ']') {
            pos_++;
            return true;
        }
        while (pos_ < text_.size()) {
            JsonValue value;
            if (!parse_value(value)) {
                return false;
            }
            out.array.push_back(std::move(value));
            skip_whitespace();
            if (pos_ < text_.size() && text_[pos_] == ',') {
                pos_++;
                continue;
            }
            if (pos_ < text_.size() && text_[pos_] == ']') {
                pos_++;
                return true;
            }
            return false;
        }
        return false;
    }

    bool parse_string(std::string& out)
    {
        pos_++;  // opening quote
        out.clear();
        while (pos_ < text_.size()) {
            const char c = text_[pos_++];
            if (c == '"') {
                return true;
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (pos_ >= text_.size()) {
                return false;
            }
            const char escape = text_[pos_++];
            switch (escape) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u':
                    // Player names are never persisted here; a placeholder is
                    // fine for non-ASCII escapes.
                    if (pos_ + 4 > text_.size()) {
                        return false;
                    }
                    pos_ += 4;
                    out.push_back('?');
                    break;
                default:
                    return false;
            }
        }
        return false;
    }

    bool parse_number(JsonValue& out)
    {
        const char* start = text_.c_str() + pos_;
        char* end = nullptr;
        const double value = std::strtod(start, &end);
        if (end == start) {
            return false;
        }
        out.type = JsonValue::Type::Number;
        out.number = value;
        pos_ += static_cast<std::size_t>(end - start);
        return true;
    }

    const std::string& text_;
    std::size_t pos_ = 0;
};

// Characters allowed through into a hand-written JSON string value. Quote
// and backslash would break the string; braces would break the OBJECT, because
// the launcher's reader slices each match at the first '}' rather than running
// a full JSON parser. Map names and match ids are filesystem/id tokens, so
// nothing legitimate is dropped here.
bool json_token_safe(char c)
{
    return c != '"' && c != '\\' && c != '{' && c != '}' &&
           static_cast<unsigned char>(c) >= 0x20;
}

std::string json_error(const std::string& message)
{
    std::ostringstream out;
    out << "{\"ok\":false,\"error\":\"";
    for (const char c : message) {
        if (c == '"' || c == '\\') {
            out << '\\';
        }
        out << c;
    }
    out << "\"}";
    return out.str();
}

// "team1" -> 0, "team2" -> 1, anything else -> -1.
int team_index_from_text(const std::string& text)
{
    if (text == "team1") return 0;
    if (text == "team2") return 1;
    return -1;
}

// Body of the profile GET arrives as "key=value" lines (the coordinator
// rewrites the query string's '&' to '\n', like /v1/mm/server_ready).
std::string body_value(const std::string& body, const std::string& key)
{
    std::istringstream stream(body);
    std::string line;
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.rfind(key + "=", 0) == 0) {
            return line.substr(key.size() + 1);
        }
    }
    return std::string();
}

// The requested season, or 0 for "every season". Anything unparseable is 0:
// a garbled query narrows nothing rather than silently emptying the page.
int season_argument(const std::string& body)
{
    const std::string text = body_value(body, "season");
    if (text.empty()) {
        return 0;
    }
    const long long value = std::strtoll(text.c_str(), nullptr, 10);
    return value > 0 && value < 100000 ? static_cast<int>(value) : 0;
}

// Internal season numbers, as a JSON array. The launcher does the naming
// ("Beta", "1", "2", ...) from cs::season_name, so the label table lives in
// exactly one place instead of being duplicated into every response.
std::string season_array_json(const std::vector<int>& seasons)
{
    std::ostringstream out;
    out << "[";
    for (std::size_t i = 0; i < seasons.size(); i++) {
        if (i > 0) {
            out << ",";
        }
        out << seasons[i];
    }
    out << "]";
    return out.str();
}

// Wingman is the only other ladder; any other mode text (or none, from an
// older plugin or launcher) is competitive.
bool is_wingman(const std::string& mode)
{
    return mode == "wingman";
}

const char* mode_name(bool wingman)
{
    return wingman ? "wingman" : "competitive";
}

// A League map (a 5v5 team match, 29 Sep 2026). It is stored in
// elo_history with mode "league" and moves NOBODY's rating: it only counts
// for the teams' league points (TeamService::on_match_result) plus the
// ordinary match figures (history, K/D, missions). Never a rating table.
bool is_league(const std::string& mode)
{
    // 25 Oct 2026: a Weekly Cup map ("cup") moves nobody's rating either;
    // 24 Dec 2026: nor a Wednesday 2v2 cup map ("cup_wingman").
    return mode == "league" || mode == "cup" || mode == "cup_wingman";
}

// The mode as the launcher is told it, from the stored elo_history.mode.
const char* stored_mode_label(const std::string& stored)
{
    // Both cups show as "cup" (24 Dec 2026): older launchers know only that.
    return stored == "cup" || stored == "cup_wingman" ? "cup" : is_league(stored) ? "league" : is_wingman(stored) ? "wingman" : "competitive";
}

// How long a leaderboard answer (and the ladder's list of seasons) is reused
// before it is worked out again. See leaderboardCache_ in the header.
// With the five seconds the launcher keeps it (bridge_commands.cpp) that is at
// most 30, which the owner chose on 19 Dec 2026 for a new name or rating to show.
constexpr long long kLeaderboardCacheSeconds = 25;
// Never more than this many kept; a request can name any season number.
constexpr std::size_t kLeaderboardCacheEntries = 128;

// The rating table for a mode. Always one of these two fixed names, never
// anything a request supplied, so it is safe to put into the SQL text.
std::string rating_table(bool wingman)
{
    return wingman ? "player_elo_wingman" : "player_elo";
}

}  // namespace

EloService::~EloService()
{
    database_.disconnect();
}

void EloService::configure(const std::filesystem::path& configDirectory)
{
    std::lock_guard<std::mutex> lock(mutex_);
    settings_ = load_database_settings(configDirectory / "csgo_project_db.cfg");
}

void EloService::set_logger(Logger logger)
{
    std::lock_guard<std::mutex> lock(mutex_);
    logger_ = std::move(logger);
}

void EloService::set_match_ended_handler(MatchEnded handler)
{
    std::lock_guard<std::mutex> lock(mutex_);
    matchEnded_ = std::move(handler);
}

void EloService::set_match_result_handler(MatchResultHandler handler)
{
    std::lock_guard<std::mutex> lock(mutex_);
    matchResult_ = std::move(handler);
}

void EloService::set_series_result_handler(SeriesResultHandler handler)
{
    std::lock_guard<std::mutex> lock(mutex_);
    seriesResult_ = std::move(handler);
}

void EloService::set_match_left_handler(MatchLeftHandler handler)
{
    std::lock_guard<std::mutex> lock(mutex_);
    matchLeft_ = std::move(handler);
}

void EloService::log(const std::string& line) const
{
    if (logger_) {
        logger_("[elo] " + line);
    }
}

bool EloService::ensure_connected_locked(std::string& errorOut)
{
    if (database_.is_connected()) {
        return true;
    }
    if (!settings_.enabled) {
        errorOut = "The Elo backend has no database configured.";
        return false;
    }
    if (!database_.connect(settings_)) {
        errorOut = "Elo database connection failed: " + database_.last_error();
        log(errorOut);
        return false;
    }
    return true;
}

// Every rating request comes in here: results, profiles, history, rankings,
// chat.
std::string EloService::handle_request(const std::string& action, const std::string& body,
                                       const std::string& peerAddress)
{
    std::string response;
    std::string finishedMatchId;
    // Empty means a finished map (the caller words it); set only by the
    // cancelled and abandoned events.
    std::string endReason;
    bool endCompleted = true;
    MatchEnded matchEnded;
    MatchResultHandler matchResult;
    EloMatchReport report;
    bool reportValid = false;
    SeriesResultHandler seriesResult;
    EloSeriesResult series;
    MatchLeftHandler matchLeft;
    std::vector<PendingMatchLeft> leaves;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (action == "event") {
            pendingSeriesValid_ = false;
            pendingMatchLeft_.clear();
            response = handle_event_locked(body, peerAddress, finishedMatchId, endReason, endCompleted, report,
                                           reportValid);
            if (!finishedMatchId.empty()) {
                matchEnded = matchEnded_;
            }
            if (reportValid) {
                matchResult = matchResult_;
            }
            if (pendingSeriesValid_) {
                seriesResult = seriesResult_;
                series = pendingSeries_;
                pendingSeriesValid_ = false;
            }
            if (!pendingMatchLeft_.empty()) {
                matchLeft = matchLeft_;
                leaves.swap(pendingMatchLeft_);
            }
        } else if (action == "profile") {
            response = handle_profile_locked(body);
        } else if (action == "matches") {
            response = handle_matches_locked(body);
        } else if (action == "match") {
            response = handle_match_locked(body);
        } else if (action == "leaderboard") {
            response = handle_leaderboard_locked(body);
        } else if (action == "rating_notices") {
            // 6 Dec 2026: the player's rating changes from cheater bans.
            std::string error;
            if (!ensure_connected_locked(error)) {
                response = json_error(error);
            } else {
                response = cheat_refunds_notices_json(
                    database_, std::strtoull(body_value(body, "steamId").c_str(), nullptr, 10));
            }
        } else {
            return std::string();  // 404
        }
    }
    // Outside the lock on purpose: this reaches into the matchmaking service,
    // which takes its own lock and then broadcasts to every connected client.
    // Holding the one database mutex across that would stall every
    // other Elo read for the duration.
    // The team mode scores the map BEFORE matchmaking releases the lobby, so
    // the lobby is still there for anything that wants to look at it.
    if (matchResult && reportValid) {
        if (!matchResult(report)) {
            // THE RESULT IS STORED BUT THE LEAGUE POINTS ARE NOT (26 Oct 2026).
            // The game server used to be told "ok" here anyway, so it never
            // sent the result again and the league points were lost without
            // anyone knowing. Now it is told to try again; the repeat is spotted
            // as a result we already have, nobody's rating moves twice, and the
            // league points are saved then.
            response = "{\"ok\":false,\"retry\":true,\"error\":\"The result was stored but the league "
                       "points could not be saved yet. Send it again.\"}";
        }
    }
    if (seriesResult && !seriesResult(series)) {
        // 23 Dec 2026: the same for the Weekly Cup and the Major. This was
        // answered "ok", so with the database away for a moment the game server
        // threw the result away and the match stayed stuck until an admin set
        // the winner. A series that is already decided takes a repeat quietly.
        response = "{\"ok\":false,\"retry\":true,\"error\":\"The series result could not be saved yet. Send it again.\"}";
    }
    if (matchLeft) {
        for (const PendingMatchLeft& leave : leaves) {
            matchLeft(leave.matchId, leave.steamId, leave.name, leave.undo);
        }
    }
    if (matchEnded) {
        matchEnded(finishedMatchId, endReason, endCompleted);
    }
    return response;
}

// A player's recent form: one letter per stored map, newest first, at most
// `limit` of them -- 'W' (won more rounds), 'L' (fewer), 'D' (equal).
std::string EloService::recent_form(unsigned long long steamId, int limit)
{
    if (steamId == 0 || limit <= 0) {
        return std::string();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::string error;
    if (!ensure_connected_locked(error)) {
        return std::string();
    }
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT rounds_won, rounds_lost FROM elo_history WHERE steam_id = ?"
            " ORDER BY timestamp DESC, match_id DESC LIMIT ?",
            {steamId, static_cast<long long>(limit)}, rows)) {
        return std::string();
    }
    std::string form;
    form.reserve(rows.size());
    for (const DbRow& row : rows) {
        if (row.columns.size() < 2) {
            continue;
        }
        const long long won = std::strtoll(row.columns[0].value_or("0").c_str(), nullptr, 10);
        const long long lost = std::strtoll(row.columns[1].value_or("0").c_str(), nullptr, 10);
        form.push_back(won > lost ? 'W' : won < lost ? 'L' : 'D');
    }
    return form;
}

// A player's display rank tier -- "Star", "A1" ...
std::string EloService::rank_tier(unsigned long long steamId, const std::string& mode)
{
    if (steamId == 0) {
        return std::string();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::string error;
    if (!ensure_connected_locked(error)) {
        return std::string();
    }
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT skill_rating, placement_matches_played FROM " + rating_table(is_wingman(mode)) +
                " WHERE steam_id = ?",
            {steamId}, rows) ||
        rows.empty() || rows.front().columns.size() < 2) {
        return std::string();
    }
    // The same visibility rule as handle_profile_locked: no tier until the
    // placement matches are played.
    const int placementsPlayed =
        rows.front().columns[1] ? std::atoi(rows.front().columns[1]->c_str()) : 0;
    if (placementsPlayed < eloConfig_.placementMatchCount) {
        return std::string();
    }
    const int rating = rows.front().columns[0] ? std::atoi(rows.front().columns[0]->c_str())
                                               : eloConfig_.startingRating;
    return rank_tier_for_rating(rating);
}

// The skill rating matchmaking balances teams with: the stored rating,
// placements included (it is never shown, only used to split the ten players
// fairly), or the starting rating for a player with no row yet. `mode` "wingman"
// reads the Wingman rating; anything else competitive. rank_tier takes the same
// `mode`.
int EloService::matchmaking_rating(unsigned long long steamId, const std::string& mode)
{
    std::lock_guard<std::mutex> lock(mutex_);
    const int fallback = eloConfig_.startingRating;
    if (steamId == 0) {
        return fallback;
    }
    std::string error;
    if (!ensure_connected_locked(error)) {
        return fallback;
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT skill_rating FROM " + rating_table(is_wingman(mode)) + " WHERE steam_id = ?",
                         {steamId}, rows) ||
        rows.empty() || rows.front().columns.empty() || !rows.front().columns[0]) {
        return fallback;
    }
    return std::atoi(rows.front().columns[0]->c_str());
}

// How many placement matches a player has played (it stops counting at the
// placement total). Matchmaking's newcomer rule reads it: fewer than five means
// a new player. 0 for a player with no row yet.
int EloService::placement_matches_played(unsigned long long steamId)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (steamId == 0) {
        return 0;
    }
    std::string error;
    if (!ensure_connected_locked(error)) {
        // Unknown counts as experienced: a database hiccup must not start
        // treating the whole community as newcomers.
        return 1000;
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT placement_matches_played FROM player_elo WHERE steam_id = ?", {steamId}, rows)) {
        return 1000;
    }
    if (rows.empty() || rows.front().columns.empty() || !rows.front().columns[0]) {
        return 0;
    }
    return std::atoi(rows.front().columns[0]->c_str());
}

// 5 Dec 2026: how many matches (any mode) this player has ever finished, counted
// no higher than countUpTo.
int EloService::matches_played_ever(unsigned long long steamId, int countUpTo)
{
    std::lock_guard<std::mutex> lock(mutex_);
    countUpTo = std::max(1, countUpTo);
    if (steamId == 0) {
        return 0;
    }
    std::string error;
    if (!ensure_connected_locked(error)) {
        return countUpTo;  // unknown counts as experienced, like placement_matches_played
    }
    // Along ix_elo_history_player, and never more rows than needed.
    std::vector<DbRow> rows;
    if (!database_.query("SELECT COUNT(*) FROM (SELECT 1 FROM elo_history WHERE steam_id = ? LIMIT " +
                             std::to_string(countUpTo) + ") t",
                         {steamId}, rows) ||
        rows.empty() || rows.front().columns.empty() || !rows.front().columns[0]) {
        return countUpTo;
    }
    return std::atoi(rows.front().columns[0]->c_str());
}

// The name the community knows a player by: their chosen CS:GO Project name, or
// their Steam name while they have none - the same name the profile API gives
// the Discord bot.
std::string EloService::shown_name(unsigned long long steamId)
{
    if (steamId == 0) {
        return std::string();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::string error;
    if (!ensure_connected_locked(error)) {
        return std::string();
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT COALESCE(NULLIF(display_name, ''), persona_name, '') FROM players WHERE steam_id = ?",
                         {steamId}, rows) ||
        rows.empty() || rows.front().columns.empty() || !rows.front().columns[0]) {
        return std::string();
    }
    return *rows.front().columns[0];
}

bool EloService::record_demo_locked(const std::string& rawFilename, const std::string& matchKey,
                                    const std::string& peerAddress)
{
    // The recording's file name as the plugin wrote it, reduced to the
    // characters a demo name is made of (it becomes part of a web address).
    std::string filename;
    for (const char c : rawFilename) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (std::isalnum(u) || c == '_' || c == '-' || c == '.') {
            filename.push_back(c);
        } else if (c == '/' || c == '\\') {
            filename.clear();  // keep only the last path part
        }
        if (filename.size() >= 180) {
            break;
        }
    }
    if (filename.empty()) {
        log("Plugin event 'demo_finished' had no usable file name; not recorded.");
        return true;
    }
    std::string error;
    if (!ensure_connected_locked(error)) {
        log("A finished demo (" + filename + ") could not be recorded: " + error);
        return false;
    }
    if (!database_.execute("INSERT IGNORE INTO match_demos (filename, match_key, server_address, created_at)"
                           " VALUES (?,?,?,?)",
                           {filename, matchKey.size() > 190 ? std::string() : matchKey,
                            peerAddress.size() > 64 ? std::string() : peerAddress,
                            static_cast<long long>(std::time(nullptr))})) {
        log("A finished demo (" + filename + ") could not be recorded: " + database_.last_error());
        return false;
    }
    log("Demo recorded: " + filename + (matchKey.empty() ? std::string() : " for " + matchKey) + ".");
    return true;
}

// Saves that a player left a match.
void EloService::record_leave_locked(unsigned long long steamId, const std::string& kind, const std::string& reason,
                                     const std::string& matchKey, long long round)
{
    std::string error;
    if (!ensure_connected_locked(error)) {
        log("A player leaving a match (" + std::to_string(steamId) + ", " + kind + ") could not be recorded: " + error);
        return;
    }
    if (!leavesTableReady_) {
        // The same statement is in StatsService's schema (stats_service.cpp).
        if (!database_.execute("CREATE TABLE IF NOT EXISTS match_leaves ("
                               " id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT, at BIGINT NOT NULL,"
                               " match_key VARCHAR(190) NOT NULL DEFAULT '', steam_id BIGINT UNSIGNED NOT NULL,"
                               " kind VARCHAR(16) NOT NULL DEFAULT '', reason VARCHAR(128) NOT NULL DEFAULT '',"
                               " round INT NOT NULL DEFAULT 0, PRIMARY KEY (id),"
                               " KEY ix_match_leaves_player (steam_id, at), KEY ix_match_leaves_at (at)"
                               ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci")) {
            log("match_leaves could not be made: " + database_.last_error());
            return;
        }
        leavesTableReady_ = true;
    }
    database_.execute("INSERT INTO match_leaves (at, match_key, steam_id, kind, reason, round) VALUES (?,?,?,?,?,?)",
                      {static_cast<long long>(std::time(nullptr)), matchKey.size() > 190 ? std::string() : matchKey,
                       steamId, kind, cut_utf8_bytes(reason, 128), round});
}

bool EloService::apply_leave_penalty(unsigned long long steamId, int amount, const std::string& key,
                                     const std::string& mode)
{
    std::lock_guard<std::mutex> lock(mutex_);
    // The Wingman rating has its own table, the same shape as player_elo.
    const bool wingman = mode == "wingman";
    const std::string ratingTable = wingman ? "player_elo_wingman" : "player_elo";
    const std::string storedMode = wingman ? "wingman" : "competitive";
    if (steamId == 0 || amount <= 0 || key.empty() || key.size() > 190) {
        return true;
    }
    std::string error;
    if (!ensure_connected_locked(error)) {
        log("The rating loss for leaving (" + key + ") could not be saved yet: " + error);
        return false;
    }
    if (!leavePenaltiesTableReady_) {
        // The same statement is in sql/csgo_project_schema.sql.
        if (!database_.execute("CREATE TABLE IF NOT EXISTS elo_leave_penalties ("
                               " penalty_key VARCHAR(190) NOT NULL, steam_id BIGINT UNSIGNED NOT NULL,"
                               " mode VARCHAR(16) NOT NULL DEFAULT 'competitive',"
                               " amount INT NOT NULL DEFAULT 0, elo_before INT NOT NULL DEFAULT 0,"
                               " elo_after INT NOT NULL DEFAULT 0, created_at BIGINT NOT NULL DEFAULT 0,"
                               " PRIMARY KEY (penalty_key), KEY ix_elo_leave_penalties_player (steam_id, created_at)"
                               ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci")) {
            log("elo_leave_penalties could not be made: " + database_.last_error());
            return false;
        }
        leavePenaltiesTableReady_ = true;
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    if (!database_.execute("INSERT IGNORE INTO " + ratingTable + " (steam_id, skill_rating, placement_matches_played, "
                           "last_updated) VALUES (?,?,0,?)",
                           {steamId, static_cast<long long>(eloConfig_.startingRating), now})) {
        log("The rating loss for leaving (" + key + ") could not be saved yet: " + database_.last_error());
        return false;
    }
    if (!database_.begin_transaction()) {
        log("The rating loss for leaving (" + key + ") could not be saved yet: " + database_.last_error());
        return false;
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT skill_rating FROM " + ratingTable + " WHERE steam_id = ? FOR UPDATE", {steamId}, rows) ||
        rows.empty() || rows.front().columns.empty() || !rows.front().columns[0]) {
        const std::string dbError = database_.last_error();
        database_.rollback();
        log("The rating loss for leaving (" + key + ") could not be saved yet: " + dbError);
        return false;
    }
    const int before = std::atoi(rows.front().columns[0]->c_str());
    const int after = std::max(eloConfig_.minimumRating, before - amount);
    // The key goes in first: a second call for the same leave inserts
    // nothing, and then nothing else happens.
    if (!database_.execute("INSERT IGNORE INTO elo_leave_penalties (penalty_key, steam_id, mode, amount, elo_before, "
                           "elo_after, created_at) VALUES (?,?,?,?,?,?,?)",
                           {key, steamId, storedMode, static_cast<long long>(before - after), static_cast<long long>(before),
                            static_cast<long long>(after), now})) {
        const std::string dbError = database_.last_error();
        database_.rollback();
        log("The rating loss for leaving (" + key + ") could not be saved yet: " + dbError);
        return false;
    }
    if (database_.affected_rows() == 0) {
        database_.rollback();
        log("The rating loss for leaving (" + key + ") was already taken; not taken again.");
        return true;
    }
    if (!database_.execute("UPDATE " + ratingTable + " SET skill_rating = ?, last_updated = ? WHERE steam_id = ?",
                           {static_cast<long long>(after), now, steamId})) {
        const std::string dbError = database_.last_error();
        database_.rollback();
        log("The rating loss for leaving (" + key + ") could not be saved yet: " + dbError);
        return false;
    }
    if (!database_.commit()) {
        log("The rating loss for leaving (" + key + ") could not be saved yet: " + database_.last_error());
        return false;
    }
    log("Player " + std::to_string(steamId) + " lost " + std::to_string(before - after) +
        (wingman ? " Wingman rating" : " rating") + " for breaking up a match (" + std::to_string(before) + " to " + std::to_string(after) + ", " +
        key + ").");
    return true;
}

// 23 Dec 2026: gives back what that same key took, once, when it turns out the
// player's game had crashed. If it was not taken yet, it never will be. Returns
// the same as above. Thread-safe.
bool EloService::return_leave_penalty(unsigned long long steamId, const std::string& key, const std::string& mode)
{
    std::lock_guard<std::mutex> lock(mutex_);
    const bool wingman = mode == "wingman";
    const std::string ratingTable = wingman ? "player_elo_wingman" : "player_elo";
    const std::string backKey = "back#" + key;
    if (steamId == 0 || key.empty() || backKey.size() > 190) {
        return true;
    }
    std::string error;
    if (!ensure_connected_locked(error) || !database_.begin_transaction()) {
        log("The rating for " + key + " could not be given back yet: " + (error.empty() ? database_.last_error() : error));
        return false;
    }
    const auto failed = [&]() {
        const std::string dbError = database_.last_error();
        database_.rollback();
        log("The rating for " + key + " could not be given back yet: " + dbError);
        return false;
    };
    const long long now = static_cast<long long>(std::time(nullptr));
    const std::string insert = "INSERT IGNORE INTO elo_leave_penalties (penalty_key, steam_id, mode, amount, elo_before, "
                               "elo_after, created_at) VALUES (?,?,?,?,?,?,?)";
    const std::string storedMode = wingman ? "wingman" : "competitive";
    // Not taken yet (the taking is still being tried again)? Then its key goes
    // in with nothing taken, and it never will be.
    if (!database_.execute(insert, {key, steamId, storedMode, 0LL, 0LL, 0LL, now})) {
        return failed();
    }
    if (database_.affected_rows() != 0) {
        return database_.commit() ? true : failed();
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT amount FROM elo_leave_penalties WHERE penalty_key = ? AND steam_id = ?", {key, steamId},
                         rows)) {
        return failed();
    }
    const long long taken = rows.empty() || !rows[0].columns[0] ? 0 : std::atoll(rows[0].columns[0]->c_str());
    if (taken <= 0) {
        database_.rollback();
        return true;
    }
    if (!database_.query("SELECT skill_rating FROM " + ratingTable + " WHERE steam_id = ? FOR UPDATE", {steamId}, rows)) {
        return failed();
    }
    if (rows.empty() || !rows[0].columns[0]) {
        database_.rollback();
        return true;
    }
    const long long before = std::atoll(rows[0].columns[0]->c_str());
    // Its own key, so it is never given back twice.
    if (!database_.execute(insert, {backKey, steamId, storedMode, -taken, before, before + taken, now})) {
        return failed();
    }
    if (database_.affected_rows() == 0) {
        database_.rollback();
        return true;
    }
    if (!database_.execute("UPDATE " + ratingTable + " SET skill_rating = ?, last_updated = ? WHERE steam_id = ?",
                           {before + taken, now, steamId}) ||
        !database_.commit()) {
        return failed();
    }
    log("Player " + std::to_string(steamId) + " got " + std::to_string(taken) + " rating back: their game had crashed (" +
        key + ").");
    return true;
}

// Saves a report the server made by itself.
bool EloService::record_auto_report_locked(unsigned long long subjectSteamId, const std::string& reason,
                                           const std::string& matchKey)
{
    std::string error;
    if (!ensure_connected_locked(error)) {
        log("An automatic trolling report on " + std::to_string(subjectSteamId) + " could not be filed: " + error);
        return false;
    }
    const std::string key = matchKey.size() > 190 ? std::string() : matchKey;
    // One automatic report per player per map is plenty; a repeated event
    // (the same removal sent twice) must not stack up in the Reports tab.
    std::vector<DbRow> rows;
    if (!key.empty() &&
        !database_.query("SELECT 1 FROM player_reports WHERE reporter_steam_id=0 AND subject_steam_id=? AND match_id=?",
                         {subjectSteamId, key}, rows)) {
        log("An automatic report on " + std::to_string(subjectSteamId) + " could not be checked: " +
            database_.last_error());
        return false;  // filing it unchecked could file it twice
    }
    if (!rows.empty()) {
        log("Automatic trolling report on " + std::to_string(subjectSteamId) + " for " + key +
            " was already filed; not filed again.");
        return true;
    }
    if (!insert_report_locked(0, subjectSteamId, reason, key)) {
        log("An automatic trolling report on " + std::to_string(subjectSteamId) +
            " could not be filed: " + database_.last_error());
        return false;
    }
    log("Automatic trolling report filed on " + std::to_string(subjectSteamId) +
        (key.empty() ? std::string() : " for " + key) + ".");
    return true;
}

// The one INSERT for reports the game server sends: the automatic trolling
// report (reporter 0) and the in-game !report. Same columns and the same
// length limits as InventoryRepository::create_report, which files the
// launcher's reports into the same table.
bool EloService::insert_report_locked(unsigned long long reporterSteamId, unsigned long long subjectSteamId,
                                      const std::string& reason, const std::string& matchKey, const std::string& ref)
{
    return database_.execute(
        "INSERT INTO player_reports (reporter_steam_id, subject_steam_id, reason, created_at, match_id, ref)"
        " VALUES (?,?,?,?,?,NULLIF(?,''))",
        {reporterSteamId, subjectSteamId, cut_utf8_bytes(reason, 512),
         static_cast<long long>(std::time(nullptr)), matchKey.size() > 190 ? std::string() : matchKey, ref});
}

// The in-game !report command (plugin event player_report), filed in
// player_reports like a report made in the launcher.
bool EloService::record_ingame_report_locked(unsigned long long reporterSteamId, unsigned long long subjectSteamId,
                                             const std::string& reason, const std::string& matchId,
                                             const std::string& ref)
{
    std::string error;
    if (!ensure_connected_locked(error)) {
        log("An in-game report on " + std::to_string(subjectSteamId) + " could not be filed: " + error);
        return false;
    }
    std::vector<DbRow> rows;
    // Sent again because our answer was lost: it is here already, even if staff
    // have closed it since.
    if (!ref.empty()) {
        if (!database_.query("SELECT 1 FROM player_reports WHERE ref=?", {ref}, rows)) {
            log("An in-game report on " + std::to_string(subjectSteamId) + " could not be filed: " + database_.last_error());
            return false;
        }
        if (!rows.empty()) {
            log("In-game report " + ref + " arrived again and is already filed.");
            return true;
        }
    }
    // The launcher's rule: one open report per reporter per player. A second
    // !report on the same person is dropped, not stacked.
    if (!database_.query(
            "SELECT 1 FROM player_reports WHERE reporter_steam_id=? AND subject_steam_id=? AND resolved_at=0 LIMIT 1",
            {reporterSteamId, subjectSteamId}, rows)) {
        log("An in-game report on " + std::to_string(subjectSteamId) + " could not be filed: " + database_.last_error());
        return false;
    }
    if (!rows.empty()) {
        log("In-game report by " + std::to_string(reporterSteamId) + " on " + std::to_string(subjectSteamId) +
            " not filed: they already have an open report on that player.");
        return true;
    }
    // Reports are keyed like everything else per map: "<matchid>#m<map>".
    // The plugin does not send the map number with a report, so it is the
    // number of maps of this match already scored (0 on the first map). A
    // report made after the last map ended points one past it, which only
    // means its recording is not linked.
    std::string matchKey;
    if (!matchId.empty() && matchId.size() < 180) {
        std::string pattern;
        for (const char c : matchId) {
            if (c == '\\' || c == '%' || c == '_') {
                pattern.push_back('\\');
            }
            pattern.push_back(c);
        }
        pattern += "#m%";
        long long mapsScored = 0;
        std::vector<DbRow> mapRows;
        if (database_.query("SELECT COUNT(DISTINCT match_id) FROM elo_history WHERE match_id LIKE ?", {pattern},
                            mapRows) &&
            !mapRows.empty() && !mapRows.front().columns.empty() && mapRows.front().columns[0]) {
            mapsScored = std::atoll(mapRows.front().columns[0]->c_str());
        }
        matchKey = matchId + "#m" + std::to_string(mapsScored);
    }
    if (!insert_report_locked(reporterSteamId, subjectSteamId, reason, matchKey, ref)) {
        log("An in-game report on " + std::to_string(subjectSteamId) + " could not be filed: " + database_.last_error());
        return false;
    }
    // A !report about chat (9 Dec 2026): the player's newest chat messages
    // go with it, as they do for the launcher's "Abusive text chat" reason.
    if (report_chat::reason_wants_chat(reason)) {
        const unsigned long long reportId = database_.last_insert_id();
        std::string chatError;
        if (!report_chat::attach_to_report(database_, reportId, subjectSteamId, chatError)) {
            log("In-game report " + std::to_string(reportId) + ": the reported player's chat could not be attached: " +
                chatError);
        }
    }
    log("In-game report filed by " + std::to_string(reporterSteamId) + " on " + std::to_string(subjectSteamId) +
        (matchKey.empty() ? std::string() : " for " + matchKey) + ".");
    return true;
}

std::string EloService::handle_event_locked(const std::string& body, const std::string& peerAddress,
                                            std::string& finishedMatchIdOut, std::string& endReasonOut,
                                            bool& endCompletedOut,
                                            EloMatchReport& reportOut, bool& reportValidOut)
{
    reportValidOut = false;
    // Every refusal below is logged as well as answered: the plugin's side of
    // this conversation is a SourceMod log nobody reads, so a report the host
    // rejected used to leave no trace at all here -- a match that "did not
    // happen" with nothing in the host log to say why (2026-09-08, when a
    // plugin update changed the payload shape).
    const auto refuse = [this](const std::string& why) {
        log("Refused a report from the game server plugin: " + why);
        return json_error(why);
    };
    // A DATABASE PROBLEM IS NOT A REFUSAL (26 Oct 2026). These used to be
    // answered like a bad report, with "200 OK", so the game server thought
    // the result had arrived and dropped it. Now the answer says "try again"
    // and the host sends it as 503, which the plugin retries.
    const auto retry_later = [this](const std::string& why) {
        log("Could not store a report from the game server plugin yet (it will be sent again): " + why);
        std::string body = json_error(why);
        body.insert(std::string("{\"ok\":false,").size(), "\"retry\":true,");
        return body;
    };

    // A !report we do not take goes out as 403 (23 Dec 2026): the plugin tells
    // the player it "has reached staff" for any 200, and keeps a refused one
    // in results_not_sent.txt.
    const auto refuse_report = [&refuse](const std::string& why) {
        std::string answer = refuse(why);
        answer.insert(std::string("{\"ok\":false,").size(), "\"refused\":true,");
        return answer;
    };

    JsonValue root;
    if (!JsonParser(body).parse(root) || root.type != JsonValue::Type::Object) {
        const std::string why = "Malformed JSON payload (" + std::to_string(body.size()) + " bytes, starts \"" +
                                body.substr(0, 80) + "\").";
        return body.find("\"player_report\"") != std::string::npos ? refuse_report(why) : refuse(why);
    }

    // The plugin POSTs its whole event stream (round_end, map_result, ...)
    // to csgop_remote_log_url; only the dedicated Elo event mutates ratings.
    // Each other event name is logged the first time it is seen, so the host
    // log shows what the plugin build in use actually sends.
    const std::string eventName = root.get_string("event");
    if (eventName == "demo_finished") {
        const std::string demoMatchId = root.get_string("matchid");
        const std::string matchKey =
            demoMatchId.empty() ? std::string()
                                : demoMatchId + "#m" + std::to_string(root.get_int("map_number", 0));
        if (!record_demo_locked(root.get_string("filename"), matchKey, peerAddress)) {
            return retry_later("the recording " + root.get_string("filename").substr(0, 180));
        }
        return "{\"ok\":true}";
    }
    // Plugin 2.10 and later: a player reached the team kill or team damage
    // limit and was removed from the match. Staff see it in the Reports tab;
    // the player was never told why.
    if (eventName == "player_auto_report") {
        const JsonValue* reported = root.find("reported");
        const std::string steamText = reported != nullptr ? reported->get_string("steamid64") : std::string();
        const unsigned long long subject = std::strtoull(steamText.c_str(), nullptr, 10);
        if (steamText.size() != 17 || subject < 76561197960265728ULL) {
            return refuse("Automatic report without a usable steamid64 ('" + steamText.substr(0, 40) + "').");
        }
        const long long kills = root.get_int("team_kills");
        const long long damage = root.get_int("team_damage");
        const long long mapNumber = root.get_int("map_number", 0);
        const std::string reason =
            "Automatic report from the game server: trolling. Removed from the match after " +
            std::to_string(kills) + (kills == 1 ? " team kill" : " team kills") + " and " +
            std::to_string(damage) + " team damage (limit: " + std::to_string(root.get_int("kill_limit")) +
            " team kills or " + std::to_string(root.get_int("damage_limit")) + " team damage). Map " +
            std::to_string(mapNumber + 1) + ", round " + std::to_string(root.get_int("round")) + ".";
        const std::string reportMatchId = root.get_string("matchid");
        const std::string matchKey =
            reportMatchId.empty() ? std::string() : reportMatchId + "#m" + std::to_string(mapNumber);
        if (!record_auto_report_locked(subject, reason, matchKey)) {
            return retry_later("an automatic report on " + steamText);
        }
        return "{\"ok\":true}";
    }
    // Plugin 2.26 and later (25 Oct 2026): a player was marked AFK in too many
    // rounds and removed from the match. Filed like the trolling report, so
    // staff see it in the Reports tab.
    if (eventName == "player_afk_removed") {
        const JsonValue* reported = root.find("reported");
        const std::string steamText = reported != nullptr ? reported->get_string("steamid64") : std::string();
        const unsigned long long subject = std::strtoull(steamText.c_str(), nullptr, 10);
        if (steamText.size() != 17 || subject < 76561197960265728ULL) {
            return refuse("AFK removal without a usable steamid64 ('" + steamText.substr(0, 40) + "').");
        }
        const long long afkCount = root.get_int("afk_count");
        const long long mapNumber = root.get_int("map_number", 0);
        const std::string reason =
            "Automatic report from the game server: AFK. Removed from the match after being marked AFK " +
            std::to_string(afkCount) + (afkCount == 1 ? " time" : " times") + " (no keys or mouse for " +
            std::to_string(root.get_int("afk_seconds")) + " seconds while alive). Map " +
            std::to_string(mapNumber + 1) + ", round " + std::to_string(root.get_int("round")) + ".";
        const std::string reportMatchId = root.get_string("matchid");
        const std::string matchKey =
            reportMatchId.empty() ? std::string() : reportMatchId + "#m" + std::to_string(mapNumber);
        if (!record_auto_report_locked(subject, reason, matchKey)) {
            return retry_later("an automatic report on " + steamText);
        }
        return "{\"ok\":true}";
    }
    if (eventName == "player_left") {
        const std::string steamText = root.get_string("steamid64");
        const unsigned long long steamId = std::strtoull(steamText.c_str(), nullptr, 10);
        if (steamText.size() != 17 || steamId < 76561197960265728ULL) {
            return refuse("player_left without a usable steamid64 ('" + steamText.substr(0, 40) + "').");
        }
        std::string kind = root.get_string("kind");
        static const char* const kKinds[] = {"kicked", "vote_kicked", "timed_out", "left", "banned", "other"};
        if (std::none_of(std::begin(kKinds), std::end(kKinds), [&kind](const char* known) { return kind == known; })) {
            kind = "other";
        }
        std::string reason;
        for (const char c : root.get_string("reason")) {
            if (static_cast<unsigned char>(c) >= 0x20 && reason.size() < 128) {
                reason.push_back(c);
            }
        }
        const std::string leftMatchId = root.get_string("matchid");
        const std::string matchKey =
            leftMatchId.empty() ? std::string() : leftMatchId + "#m" + std::to_string(root.get_int("map_number", 0));
        record_leave_locked(steamId, kind, reason, matchKey, root.get_int("round", 0));
        return "{\"ok\":true}";
    }
    // 16 Dec 2026: a player left a live match and did not come back (the
    // reconnect clock ran out, or they were still gone at the end), or the
    // game server took that back (a moderator's csgop_unban, or the last round
    // rule). Handed to matchmaking after the lock, which gives or lifts the
    // ban for leaving a match.
    if (eventName == "player_abandoned" || eventName == "player_unabandoned") {
        const std::string steamText = root.get_string("steamid64");
        const unsigned long long steamId = std::strtoull(steamText.c_str(), nullptr, 10);
        if (steamText.size() != 17 || steamId < 76561197960265728ULL) {
            return refuse(eventName + " without a usable steamid64 ('" + steamText.substr(0, 40) + "').");
        }
        const std::string leftMatchId = root.get_string("matchid");
        if (leftMatchId.empty()) {
            return "{\"ok\":true,\"ignored\":true}";
        }
        PendingMatchLeft leave;
        leave.matchId = leftMatchId.substr(0, 128);
        leave.steamId = steamText;
        for (const char c : root.get_string("name")) {
            if (static_cast<unsigned char>(c) >= 0x20 && leave.name.size() < 256) {
                leave.name.push_back(c);
            }
        }
        leave.name = cut_utf8_bytes(leave.name, 64);
        leave.undo = eventName == "player_unabandoned";
        log("Plugin event '" + eventName + "' for " + steamText + " in " + leave.matchId +
            (root.get_bool("at_end", false) ? " (still gone at the end)." : "."));
        // 17 Dec 2026: a League match is named "mm-" like a normal
        // one, so after a host restart matchmaking could not tell it apart and
        // gave the leave ban that League never gives. The team service writes
        // every League lobby into team_lobbies (the same check as the map
        // result above), so a League leave stops here. If the lookup itself
        // fails, matchmaking still decides from the lobby it remembers.
        {
            std::string dbError;
            std::vector<DbRow> teamRows;
            if (ensure_connected_locked(dbError) &&
                database_.query("SELECT 1 FROM team_lobbies WHERE lobby_id = ? LIMIT 1", {leave.matchId}, teamRows) &&
                !teamRows.empty()) {
                log(leave.matchId + " is a League match: no matchmaking ban for leaving it.");
                return "{\"ok\":true,\"ignored\":true}";
            }
        }
        pendingMatchLeft_.push_back(std::move(leave));
        return "{\"ok\":true}";
    }
    // The in-game !report command (plugin reporting.sp, SubmitReport). Filed
    // in player_reports beside the reports made from the launcher, so staff
    // see it in the admin Reports tab. The table has no column for where a
    // report came from, so the reason says it was made in game.
    if (eventName == "player_report") {
        const JsonValue* reporter = root.find("reporter");
        const JsonValue* reported = root.find("reported");
        const std::string reporterText = reporter != nullptr ? reporter->get_string("steamid64") : std::string();
        const std::string subjectText = reported != nullptr ? reported->get_string("steamid64") : std::string();
        const unsigned long long reporterId = std::strtoull(reporterText.c_str(), nullptr, 10);
        const unsigned long long subjectId = std::strtoull(subjectText.c_str(), nullptr, 10);
        if (reporterText.size() != 17 || reporterId < 76561197960265728ULL || subjectText.size() != 17 ||
            subjectId < 76561197960265728ULL) {
            return refuse_report("In-game report without usable steamid64s (reporter '" + reporterText.substr(0, 40) +
                                 "', reported '" + subjectText.substr(0, 40) + "').");
        }
        if (reporterId == subjectId) {
            return refuse_report("In-game report by " + reporterText + " on their own account.");
        }
        std::string reason;
        for (const char c : root.get_string("reason")) {
            if (static_cast<unsigned char>(c) >= 0x20) {
                reason.push_back(c);
            }
        }
        reason = cut_utf8_bytes(reason, 400);  // 10 Nov 2026: never through a letter
        // Older plugins send no reference. One of a shape we do not know is not
        // used: the column could refuse it, and it would be sent for 7 days.
        std::string ref = root.get_string("ref");
        if (ref.size() > 64 || !std::all_of(ref.begin(), ref.end(), [](unsigned char c) {
                return c < 0x80 && (std::isalnum(c) != 0 || c == '-' || c == '_');
            })) {
            ref.clear();
        }
        if (!record_ingame_report_locked(
                reporterId, subjectId,
                "In-game report (!report): " + (reason.empty() ? std::string("no reason given") : reason),
                root.get_string("matchid"), ref)) {
            return retry_later("an in-game report on " + subjectText);
        }
        return "{\"ok\":true}";
    }
    // The series ended without a result: an admin force-ended it with no
    // winner (plugin series_cancelled, admincommands.sp) or every match player
    // left mid-match (plugin match_abandoned, csgo_project.sp). No rating
    // changes. The lobby is released through the same match_ended path a
    // finished map uses, so the players' launchers leave the match page now
    // instead of after the presence sweep.
    if (eventName == "series_cancelled" || eventName == "match_abandoned") {
        const std::string endedMatchId = root.get_string("matchid");
        if (endedMatchId.empty()) {
            // A force-end on a server with no match loaded: nothing to release.
            return "{\"ok\":true,\"ignored\":true}";
        }
        finishedMatchIdOut = endedMatchId;
        if (eventName == "series_cancelled") {
            endReasonOut = "an admin cancelled the match";
            endCompletedOut = false;
        } else {
            // Worded and flagged as the host's own presence sweep does for the
            // same situation (matchmaking_service.cpp, "everyone left the match").
            endReasonOut = "everyone left the match";
            endCompletedOut = true;
        }
        log("Plugin event '" + eventName + "' for matchid '" + endedMatchId + "': releasing the lobby (" +
            endReasonOut + ").");
        return "{\"ok\":true}";
    }
    // The Weekly Cup (25 Oct 2026): the end of a cup series is what moves a
    // team on in the bracket, and what releases the lobby (a cup final is a
    // best of three, so its first map's result must not).
    // 10 Nov 2026: the Major ("major-...") the same way: its semi-finals and
    // final are a best of 3.
    if (eventName == "series_result" && (root.get_string("matchid").rfind("cup-", 0) == 0 ||
                                         root.get_string("matchid").rfind("major-", 0) == 0)) {
        const std::string seriesId = root.get_string("matchid");
        EloSeriesResult result;
        result.matchId = seriesId;
        const std::string winner = root.get_string("winner");
        result.winner = winner == "team1" ? 0 : winner == "team2" ? 1 : -1;
        result.forfeit = root.get_bool("forfeit", false);
        if (const JsonValue* team1 = root.find("team1")) {
            result.seriesScore[0] = static_cast<int>(team1->get_int("series_score", 0));
        }
        if (const JsonValue* team2 = root.find("team2")) {
            result.seriesScore[1] = static_cast<int>(team2->get_int("series_score", 0));
        }
        pendingSeries_ = result;
        pendingSeriesValid_ = true;
        finishedMatchIdOut = seriesId;
        log(std::string(seriesId.rfind("major-", 0) == 0 ? "Major" : "Cup") + " series " + seriesId + " ended: winner '" + winner + "' " + std::to_string(result.seriesScore[0]) +
            "-" + std::to_string(result.seriesScore[1]) + (result.forfeit ? " (forfeit)." : "."));
        return "{\"ok\":true}";
    }
    // What real players typed in chat (plugin chatlog.sp, 9 Dec 2026), sent
    // in small batches. Kept 7 days for abusive chat reports.
    if (eventName == "chat_lines") {
        std::vector<ChatLine> lines;
        if (const JsonValue* list = root.find("lines"); list != nullptr && list->type == JsonValue::Type::Array) {
            for (const JsonValue& entry : list->array) {
                if (entry.type != JsonValue::Type::Object) {
                    continue;
                }
                ChatLine line;
                line.steamId = std::strtoull(entry.get_string("steamid64").c_str(), nullptr, 10);
                line.name = entry.get_string("name");
                line.teamOnly = entry.get_int("team", 0) != 0;
                line.at = entry.get_int("at", 0);
                line.text = entry.get_string("text");
                lines.push_back(std::move(line));
            }
        }
        record_chat_locked("game", root.get_string("matchid"), root.get_string("map"), peerAddress, lines);
        return "{\"ok\":true}";
    }
    if (eventName != "map_elo_result") {
        if (ignoredEventNamesSeen_.insert(eventName).second) {
            log("Plugin event '" + eventName + "' received (matchid '" + root.get_string("matchid") +
                "'); ignored - this host does not use it.");
        }
        return "{\"ok\":true,\"ignored\":true}";
    }

    const std::string matchId = root.get_string("matchid");
    // Which ladder this map counts for. Plugin 2.3 and later send "mode" on
    // every event; an older plugin sends nothing and only ever played
    // competitive, which is what an absent mode means here too.
    const bool wingman = is_wingman(root.get_string("mode"));
    const std::string ratingTable = rating_table(wingman);
    // A League map (29 Sep 2026): plugin 2.16 and later send
    // "team_match": 1 on every event of a league match. Worked out again below
    // from the host's own team lobby record, so an older plugin cannot rate a
    // league map by leaving the field out.
    bool league = !wingman && root.get_int("team_match", 0) == 1;
    // A Weekly Cup map (25 Oct 2026, lobby ids "cup-..."): stored as "cup",
    // nobody's rating moves; history, K/D, missions and drops as normal.
    const bool cupMatch = matchId.rfind("cup-", 0) == 0;
    if (cupMatch) {
        league = true;
    }
    {
        std::string keys;
        for (const auto& entry : root.object) {
            keys += (keys.empty() ? "" : ",") + entry.first;
        }
        const JsonValue* playersPeek = root.find("players");
        log("map_elo_result received for matchid '" + matchId + "' (" + mode_name(wingman) + ") map '" +
            root.get_string("map") + "' " +
            std::to_string(root.get_int("team1_score", 0)) + "-" + std::to_string(root.get_int("team2_score", 0)) +
            " winner '" + root.get_string("winner") + "' players=" +
            (playersPeek == nullptr ? std::string("(absent)")
             : playersPeek->type != JsonValue::Type::Array ? std::string("(not an array)")
                                                          : std::to_string(playersPeek->array.size())) +
            " keys=[" + keys + "]");
    }
    if (matchId.empty()) {
        return refuse("map_elo_result is missing matchid.");
    }
    // Said before any of the rating work below, and before anything that can
    // fail: the caller uses this to release the matchmaking lobby, and whether
    // the lobby goes away must not depend on whether the database was up.
    // A Weekly Cup lobby is released by its series_result instead (25 Oct
    // 2026): its final has three maps.
    const bool cupMap = matchId.rfind("cup-", 0) == 0 || matchId.rfind("major-", 0) == 0;
    if (!cupMap) {
        finishedMatchIdOut = matchId;
    }

    const long long mapNumber = root.get_int("map_number", 0);
    // One Elo update per map of a series: the history key is match + map.
    const std::string matchKey = matchId + "#m" + std::to_string(mapNumber);

    // The plugin has always put "map" in the common event fields (see
    // SendRemoteEvent in reporting.sp); it simply was not stored until now.
    // Truncated to the column width and stripped of the characters that would
    // break the hand-rolled JSON on the way back out — a map name is a
    // filesystem-safe token, so nothing legitimate is lost.
    std::string mapName;
    for (const char c : root.get_string("map")) {
        if (json_token_safe(c)) {
            mapName.push_back(c);
        }
        if (mapName.size() >= 64) {
            break;
        }
    }

    EloMatchInput match;
    match.wingman = wingman;
    match.teamRounds[0] = static_cast<int>(root.get_int("team1_score", 0));
    match.teamRounds[1] = static_cast<int>(root.get_int("team2_score", 0));
    match.winnerTeam = team_index_from_text(root.get_string("winner"));

    const JsonValue* players = root.find("players");
    if (players == nullptr || players->type != JsonValue::Type::Array || players->array.empty()) {
        return refuse("map_elo_result for " + matchId + " has no players array (the lobby was still released).");
    }

    std::string error;
    if (!ensure_connected_locked(error)) {
        return retry_later("Elo database unavailable for " + matchKey + ": " + error);
    }

    // The matchmaking lobby id IS the match id, and the team service records
    // every lobby two teams formed in team_lobbies (same database). A lookup
    // that fails (the team tables not made yet) just means "not a team lobby".
    if (!wingman && !league) {
        std::vector<DbRow> lobbyRows;
        if (database_.query("SELECT 1 FROM team_lobbies WHERE lobby_id = ? LIMIT 1", {matchId}, lobbyRows) &&
            !lobbyRows.empty()) {
            league = true;
        }
    }
    // 24 Dec 2026: a 2v2 cup map is played with the Wingman rules: "cup_wingman".
    const char* const storedMode = cupMatch ? (wingman ? "cup_wingman" : "cup") : league ? "league" : mode_name(wingman);
    if (cupMatch) {
        log(matchKey + " is a Weekly Cup map: nobody's rating changes.");
    } else if (league) {
        log(matchKey + " is a League map: nobody's rating changes; it counts for league points only.");
    }

    // Idempotency: elo_history is append-only and keyed by (match_id,
    // steam_id), so a re-POSTed report (plugin retry, duplicate delivery)
    // must never apply twice.
    {
        std::vector<DbRow> rows;
        if (!database_.query("SELECT 1 FROM elo_history WHERE match_id = ? LIMIT 1", {matchKey}, rows)) {
            return retry_later("Elo history lookup failed for " + matchKey + ": " + database_.last_error());
        }
        if (!rows.empty()) {
            log("Duplicate report for " + matchKey + " ignored.");
            // 7 Oct 2026: nothing is stored or rated a second time, but what
            // runs AFTER a stored result (the league points for a team match,
            // friend-code rewards) is told about it again. Both check for
            // themselves whether they have already dealt with this map, so a
            // repeat changes nothing -- but if the host stopped between
            // storing the result and doing those the first time, the game
            // server's retry now finishes the job instead of leaving a league
            // map with no points.
            for (const JsonValue& entry : players->array) {
                const unsigned long long steamId = std::strtoull(entry.get_string("steamid64").c_str(), nullptr, 10);
                if (steamId == 0) {
                    continue;
                }
                EloMatchReport::PlayerLine line;
                line.steamId = steamId;
                line.team = team_index_from_text(entry.get_string("team"));
                line.kills = static_cast<int>(entry.get_int("kills", 0));
                line.deaths = static_cast<int>(entry.get_int("deaths", 0));
                line.headshots = static_cast<int>(entry.get_int("headshots", 0));
                line.damage = static_cast<int>(entry.get_int("damage", 0));
                line.disconnected = entry.get_bool("disconnected", false);
                reportOut.players.push_back(line);
            }
            if (!reportOut.players.empty()) {
                long long repeatTimestamp = root.get_int("timestamp", 0);
                if (repeatTimestamp <= 0) {
                    repeatTimestamp = static_cast<long long>(std::time(nullptr));
                }
                reportOut.matchId = matchId;
                reportOut.mode = storedMode;
                reportOut.mapNumber = static_cast<int>(mapNumber);
                reportOut.map = mapName;
                reportOut.teamRounds[0] = match.teamRounds[0];
                reportOut.teamRounds[1] = match.teamRounds[1];
                reportOut.winnerTeam = match.winnerTeam;
                reportOut.forfeit = root.get_bool("forfeit", false);
                reportOut.timestamp = repeatTimestamp;
                reportValidOut = true;
            }
            return "{\"ok\":true,\"alreadyProcessed\":true}";
        }
    }

    const long long now = static_cast<long long>(std::time(nullptr));
    long long reportTimestamp = root.get_int("timestamp", 0);
    if (reportTimestamp <= 0) {
        reportTimestamp = now;
    }

    // Load (or create at the starting rating) every player's current state.
    for (const JsonValue& entry : players->array) {
        const std::string steamText = entry.get_string("steamid64");
        const unsigned long long steamId = std::strtoull(steamText.c_str(), nullptr, 10);
        if (steamId == 0) {
            log("Skipping player with unusable steamid64 '" + steamText + "' in " + matchKey);
            continue;
        }
        EloPlayerInput player;
        player.steamId = steamId;
        player.team = team_index_from_text(entry.get_string("team"));
        player.kills = static_cast<int>(entry.get_int("kills", 0));
        player.deaths = static_cast<int>(entry.get_int("deaths", 0));
        {
            EloMatchReport::PlayerLine line;
            line.steamId = steamId;
            line.team = player.team;
            line.kills = player.kills;
            line.deaths = player.deaths;
            line.headshots = static_cast<int>(entry.get_int("headshots", 0));
            line.damage = static_cast<int>(entry.get_int("damage", 0));
            line.disconnected = entry.get_bool("disconnected", false);
            reportOut.players.push_back(line);
        }
        // Absent from a plugin that does not send it yet, which is a 0 here
        // and a 0 in the column. The launcher tells "no headshot data" from
        // "no headshots" by looking at whether kills were recorded at all --
        // see the HS% note in Profile.tsx.
        player.headshots = static_cast<int>(entry.get_int("headshots", 0));
        player.mvps = static_cast<int>(entry.get_int("mvps", 0));
        player.damage = static_cast<int>(entry.get_int("damage", 0));
        player.disconnected = entry.get_bool("disconnected", false);

        if (league) {
            // Read only, never written: the history row carries the player's
            // unchanged competitive rating so their rating line stays level.
            std::vector<DbRow> rows;
            if (!database_.query("SELECT skill_rating, placement_matches_played FROM player_elo WHERE steam_id = ?",
                                 {steamId}, rows)) {
                return retry_later("player_elo lookup failed for " + matchKey + ": " + database_.last_error());
            }
            player.ratingBefore = !rows.empty() && rows.front().columns.size() >= 2 && rows.front().columns[0]
                                      ? std::atoi(rows.front().columns[0]->c_str())
                                      : eloConfig_.startingRating;
            player.placementMatchesPlayed = !rows.empty() && rows.front().columns.size() >= 2 &&
                                                    rows.front().columns[1]
                                                ? std::atoi(rows.front().columns[1]->c_str())
                                                : 0;
            match.players.push_back(player);
            continue;
        }
        if (!database_.execute(
                "INSERT IGNORE INTO " + ratingTable +
                    " (steam_id, skill_rating, placement_matches_played, last_updated) VALUES (?,?,0,?)",
                {steamId, static_cast<long long>(eloConfig_.startingRating), now})) {
            return retry_later(ratingTable + " insert failed for " + matchKey + ": " + database_.last_error());
        }
        std::vector<DbRow> rows;
        if (!database_.query(
                "SELECT skill_rating, placement_matches_played FROM " + ratingTable + " WHERE steam_id = ?",
                {steamId}, rows) ||
            rows.empty() || rows.front().columns.size() < 2) {
            return retry_later(ratingTable + " lookup failed for " + matchKey + ": " + database_.last_error());
        }
        player.ratingBefore = rows.front().columns[0] ? std::atoi(rows.front().columns[0]->c_str())
                                                      : eloConfig_.startingRating;
        player.placementMatchesPlayed =
            rows.front().columns[1] ? std::atoi(rows.front().columns[1]->c_str()) : 0;
        match.players.push_back(player);
    }
    if (match.players.empty()) {
        return refuse("map_elo_result for " + matchKey + " contained no valid players (every steamid64 was unusable).");
    }

    std::vector<EloPlayerResult> results;
    if (league) {
        // No rating moves and no placement is used up.
        for (const EloPlayerInput& player : match.players) {
            EloPlayerResult result;
            result.steamId = player.steamId;
            result.ratingBefore = player.ratingBefore;
            result.ratingAfter = player.ratingBefore;
            result.delta = 0;
            result.wasPlacementMatch = false;
            result.disconnected = player.disconnected;
            results.push_back(result);
        }
    } else {
        results = compute_elo_deltas(match, eloConfig_);
    }
    if (!database_.begin_transaction()) {
        return retry_later("Could not open an Elo transaction for " + matchKey + ": " + database_.last_error());
    }
    bool persisted = true;
    for (std::size_t i = 0; i < results.size() && persisted; i++) {
        const EloPlayerInput& player = match.players[i];
        const EloPlayerResult& result = results[i];
        const int placementsPlayed =
            player.placementMatchesPlayed + (result.wasPlacementMatch ? 1 : 0);
        persisted =
            (league ||
             database_.execute(
                 "UPDATE " + ratingTable +
                     " SET skill_rating = ?, placement_matches_played = ?, last_updated = ? WHERE steam_id = ?",
                 {static_cast<long long>(result.ratingAfter), static_cast<long long>(placementsPlayed),
                  now, player.steamId})) &&
            database_.execute(
                "INSERT INTO elo_history (match_id, steam_id, elo_before, elo_after, elo_delta, "
                "kills, deaths, headshots, mvps, damage, rounds_won, rounds_lost, disconnected, "
                "was_placement_match, timestamp, map_name, mode) "
                "VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                {matchKey, player.steamId, static_cast<long long>(result.ratingBefore),
                 static_cast<long long>(result.ratingAfter), static_cast<long long>(result.delta),
                 static_cast<long long>(player.kills), static_cast<long long>(player.deaths),
                 static_cast<long long>(player.headshots), static_cast<long long>(player.mvps),
                 static_cast<long long>(player.damage),
                 static_cast<long long>(player.team >= 0 ? match.teamRounds[player.team] : 0),
                 static_cast<long long>(player.team >= 0 ? match.teamRounds[1 - player.team] : 0),
                 static_cast<long long>(player.disconnected ? 1 : 0),
                 static_cast<long long>(result.wasPlacementMatch ? 1 : 0), reportTimestamp, mapName,
                 std::string(storedMode)});
    }
    if (!persisted) {
        const std::string dbError = database_.last_error();
        database_.rollback();
        return retry_later("Persisting Elo results failed for " + matchKey + ": " + dbError);
    }
    if (!database_.commit()) {
        return retry_later("Elo commit failed for " + matchKey + ": " + database_.last_error());
    }
    // 19 Dec 2026: the kept leaderboard answers are left to run out (see
    // leaderboardCache_). Dropping them at every result meant that on a busy
    // evening nearly every view worked the whole ladder out again.

    std::ostringstream response;
    response << "{\"ok\":true,\"matchId\":\"" << matchKey << "\",\"mode\":\"" << storedMode
             << "\",\"players\":[";
    // A league map: the plugin (reporting.sp, AnnounceEloResults) sees
    // "mode":"league" and says once that nobody's rating changed. No player
    // lines, so no rating of anyone in placements ever leaves the host.
    for (std::size_t i = 0; i < (league ? 0 : results.size()); i++) {
        const EloPlayerResult& result = results[i];
        if (i > 0) {
            response << ",";
        }
        response << "{\"steamId\":\"" << result.steamId << "\",\"delta\":" << result.delta
                 << ",\"ratingAfter\":" << result.ratingAfter;
        // A placement match: the plugin (reporting.sp, AnnounceEloResults)
        // then hides the rating and prints "Placement match N of 10", or
        // "Placements complete" on the last one. Sent ONLY for a placement
        // match, because the plugin reads the field being there as "this
        // was a placement match"; a ranked result leaves both out.
        if (result.wasPlacementMatch) {
            response << ",\"placementsPlayed\":" << (match.players[i].placementMatchesPlayed + 1)
                     << ",\"placementsRequired\":" << eloConfig_.placementMatchCount;
        }
        response << "}";
    }
    response << "]}";
    log("Applied " + matchKey + " (" + std::to_string(results.size()) + " players, " + storedMode +
        (league ? ", no rating change)."
                : " rating)."));
    reportOut.matchId = matchId;
    reportOut.mode = storedMode;
    reportOut.mapNumber = static_cast<int>(mapNumber);
    reportOut.map = mapName;
    reportOut.teamRounds[0] = match.teamRounds[0];
    reportOut.teamRounds[1] = match.teamRounds[1];
    reportOut.winnerTeam = match.winnerTeam;
    reportOut.forfeit = root.get_bool("forfeit", false);
    reportOut.timestamp = reportTimestamp;
    reportValidOut = true;
    return response.str();
}

// A player's rating profile. The rating stays hidden until their placement
// matches are done.
std::string EloService::handle_profile_locked(const std::string& body)
{
    const std::string steamText = body_value(body, "steamId");
    const unsigned long long steamId = std::strtoull(steamText.c_str(), nullptr, 10);
    if (steamId == 0) {
        return json_error("A steamId query parameter is required.");
    }

    std::string error;
    if (!ensure_connected_locked(error)) {
        return json_error(error);
    }

    int rating = eloConfig_.startingRating;
    int placementsPlayed = 0;
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT skill_rating, placement_matches_played FROM player_elo WHERE steam_id = ?",
            {steamId}, rows)) {
        return json_error("player_elo lookup failed: " + database_.last_error());
    }
    if (!rows.empty() && rows.front().columns.size() >= 2) {
        rating = rows.front().columns[0] ? std::atoi(rows.front().columns[0]->c_str()) : rating;
        placementsPlayed = rows.front().columns[1] ? std::atoi(rows.front().columns[1]->c_str()) : 0;
    }

    // Ratings stay hidden from every UI until placements are done; the API
    // enforces that here so no client can leak them.
    const bool visible = placementsPlayed >= eloConfig_.placementMatchCount;
    // The name the community knows them by: their chosen CS:GO Project
    // name, or the Steam persona while they have none. The Discord bot reads
    // this to keep server nicknames in step with the launcher (27 Sep 2026).
    // A failed lookup leaves it out rather than failing the profile.
    std::string displayName;
    bool nameChosen = false;
    {
        std::vector<DbRow> nameRows;
        if (database_.query(
                "SELECT COALESCE(NULLIF(display_name, ''), persona_name, ''), COALESCE(display_name, '')"
                " FROM players WHERE steam_id = ?",
                {steamId}, nameRows) &&
            !nameRows.empty() && nameRows.front().columns.size() >= 2) {
            if (nameRows.front().columns[0]) {
                for (const char c : *nameRows.front().columns[0]) {
                    if (json_token_safe(c)) displayName.push_back(c);
                }
            }
            nameChosen = nameRows.front().columns[1] && !nameRows.front().columns[1]->empty();
        }
    }

    std::ostringstream response;
    response << "{\"ok\":true,\"steamId\":\"" << steamId << "\""
             << ",\"displayName\":\"" << displayName << "\""
             << ",\"nameChosen\":" << (nameChosen ? "true" : "false")
             << ",\"placementMatchesPlayed\":" << placementsPlayed
             << ",\"placementMatchesRequired\":" << eloConfig_.placementMatchCount
             << ",\"ratingVisible\":" << (visible ? "true" : "false");
    if (visible) {
        response << ",\"skillRating\":" << rating
                 << ",\"rankTier\":\"" << rank_tier_for_rating(rating) << "\"";
    } else {
        response << ",\"skillRating\":null,\"rankTier\":null";
    }

    // The Wingman rating, with its own placements and the same hiding rule.
    // A nested object so an older launcher, which reads only the fields above,
    // is unaffected by it.
    int wingmanRating = eloConfig_.startingRating;
    int wingmanPlacements = 0;
    rows.clear();
    if (!database_.query(
            "SELECT skill_rating, placement_matches_played FROM player_elo_wingman WHERE steam_id = ?",
            {steamId}, rows)) {
        return json_error("player_elo_wingman lookup failed: " + database_.last_error());
    }
    if (!rows.empty() && rows.front().columns.size() >= 2) {
        wingmanRating = rows.front().columns[0] ? std::atoi(rows.front().columns[0]->c_str()) : wingmanRating;
        wingmanPlacements = rows.front().columns[1] ? std::atoi(rows.front().columns[1]->c_str()) : 0;
    }
    const bool wingmanVisible = wingmanPlacements >= eloConfig_.placementMatchCount;
    response << ",\"wingman\":{\"placementMatchesPlayed\":" << wingmanPlacements
             << ",\"placementMatchesRequired\":" << eloConfig_.placementMatchCount
             << ",\"ratingVisible\":" << (wingmanVisible ? "true" : "false");
    if (wingmanVisible) {
        response << ",\"skillRating\":" << wingmanRating
                 << ",\"rankTier\":\"" << rank_tier_for_rating(wingmanRating) << "\"";
    } else {
        response << ",\"skillRating\":null,\"rankTier\":null";
    }
    response << "}}";
    return response.str();
}

// Which seasons this player -- or, with steamId 0, the ladder as a whole --
// actually has scored maps in, oldest first.
//
// Derived rather than stored: a row's season is the one containing its
// timestamp (cs::season_for), which is the same rule the profile chart draws
// its season dividers with. The span between the first and last stored row
// bounds the search, so the per-season COUNT below runs a handful of times on
// a live database rather than once per season since 2026 -- and a ladder that
// has run for years is capped to the newest kMaxSeasons, because a dropdown
// with sixty entries is not a dropdown anybody uses.
//
// A season with no rows is left out on purpose: an option that leads to an
// empty page is worse than an option that is not offered.
std::vector<int> EloService::seasons_with_history_locked(unsigned long long steamId, const std::string& mode)
{
    constexpr int kMaxSeasons = 36;
    std::vector<int> seasons;
    // 7 Oct 2026: the ladder-wide list (steamId 0) is kept for a few seconds.
    const long long cacheNow = static_cast<long long>(std::time(nullptr));
    if (steamId == 0) {
        const auto cached = ladderSeasonsCache_.find(mode);
        if (cached != ladderSeasonsCache_.end() && cacheNow - cached->second.first < kLeaderboardCacheSeconds &&
            cacheNow >= cached->second.first) {
            return cached->second.second;
        }
    }

    // Narrowed to one mode's maps when asked: the Wingman ladder offers the
    // seasons Wingman was played in, not every season since the beta.
    const bool modeScoped = !mode.empty();
    const std::string modeName = mode_name(is_wingman(mode));
    std::string range = "SELECT MIN(timestamp), MAX(timestamp) FROM elo_history WHERE 1 = 1";
    std::vector<DbValue> rangeParams;
    if (steamId != 0) {
        range += " AND steam_id = ?";
        rangeParams.push_back(steamId);
    }
    if (modeScoped) {
        range += " AND mode = ?";
        rangeParams.push_back(modeName);
    }
    std::vector<DbRow> rangeRows;
    if (!database_.query(range, rangeParams, rangeRows) || rangeRows.empty() ||
        rangeRows.front().columns.size() < 2 || !rangeRows.front().columns[0] ||
        !rangeRows.front().columns[1]) {
        return seasons;
    }
    const long long first = std::strtoll(rangeRows.front().columns[0]->c_str(), nullptr, 10);
    const long long last = std::strtoll(rangeRows.front().columns[1]->c_str(), nullptr, 10);
    if (first <= 0 || last < first) {
        return seasons;
    }

    const int newest = season_for(static_cast<std::time_t>(last)).number;
    int oldest = season_for(static_cast<std::time_t>(first)).number;
    if (newest - oldest >= kMaxSeasons) {
        oldest = newest - kMaxSeasons + 1;
    }

    for (int number = oldest; number <= newest; number++) {
        const SeasonWindow window = season_window_for_number(number);
        if (window.number <= 0) {
            continue;
        }
        // Speed (28 Sep 2026): only whether the season has ANY match matters,
        // so the first one found answers it (LIMIT 1) instead of counting all
        // of that season's matches. One of these runs per season on every
        // leaderboard and profile read.
        std::string sql = "SELECT 1 FROM elo_history WHERE ";
        std::vector<DbValue> params;
        if (steamId != 0) {
            sql += "steam_id = ? AND ";
            params.push_back(steamId);
        }
        if (modeScoped) {
            sql += "mode = ? AND ";
            params.push_back(modeName);
        }
        sql += "timestamp >= ? AND timestamp < ? LIMIT 1";
        params.push_back(static_cast<long long>(window.startsAt));
        params.push_back(static_cast<long long>(window.endsAt));

        std::vector<DbRow> countRows;
        if (database_.query(sql, params, countRows) && !countRows.empty()) {
            seasons.push_back(number);
        }
    }
    if (steamId == 0) {
        if (ladderSeasonsCache_.size() >= kLeaderboardCacheEntries) {
            ladderSeasonsCache_.clear();
        }
        ladderSeasonsCache_[mode] = {cacheNow, seasons};
    }
    return seasons;
}

// Recent per-map history for one player, newest first, plus an aggregate over
// aggregate over the same rows. Read-only: elo_history is append-only and is
// never touched here.
//
// Placement hiding mirrors handle_profile_locked(): while the player has
// fewer than placementMatchCount matches the rating columns are emitted as
// null so no UI can reconstruct a hidden rating from the deltas. Everything
// that is not a rating (score line, K/D, damage, timestamp) is still sent —
// a player in placements should be able to see the matches they just played.
//
// `season=<n>` narrows the rows AND the aggregate to that season's window. It
// does not narrow the placement state: placements are a lifetime fact about
// the account, and re-deriving them per season would hand a player their own
// hidden rating by asking for a season they had already finished.
/**
 * GET /v1/elo/match?matchId=<lobby>#m<n>&steamId=<viewer>
 *
 * One map's full scoreboard: every player's line from elo_history, split
 * into the two sides. The rows carry no side of their own, so the split is
 * by (rounds_won, rounds_lost): both fives of a decided map have opposite
 * pairs, and the viewer's own pair is side one. A tied map (15-15) leaves
 * the pairs identical and `sidesKnown` false -- the page then shows one
 * table. Rating figures follow the same placement rule as everywhere: a
 * player still in placements gets null, not a number.
 */
std::string EloService::handle_match_locked(const std::string& body)
{
    // The id carries a '#' ("<lobby>#m<n>"), which no URL can carry raw, so
    // the launcher sends it percent-encoded and it is decoded here.
    std::string matchId;
    {
        const std::string raw = body_value(body, "matchId");
        for (std::size_t i = 0; i < raw.size(); ++i) {
            if (raw[i] == '%' && i + 2 < raw.size() && std::isxdigit(static_cast<unsigned char>(raw[i + 1])) &&
                std::isxdigit(static_cast<unsigned char>(raw[i + 2]))) {
                matchId.push_back(static_cast<char>(std::strtol(raw.substr(i + 1, 2).c_str(), nullptr, 16)));
                i += 2;
            } else {
                matchId.push_back(raw[i]);
            }
        }
    }
    if (matchId.empty() || matchId.size() > 190) {
        return json_error("A matchId query parameter is required.");
    }
    const unsigned long long viewer = std::strtoull(body_value(body, "steamId").c_str(), nullptr, 10);

    std::string error;
    if (!ensure_connected_locked(error)) {
        return json_error(error);
    }
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT h.steam_id, h.elo_before, h.elo_after, h.elo_delta, h.kills, h.deaths, h.headshots, h.damage,"
            " h.rounds_won, h.rounds_lost, h.disconnected, h.was_placement_match, h.timestamp, h.map_name,"
            " COALESCE(NULLIF(p.display_name, ''), p.persona_name, ''),"
            " COALESCE(pe.placement_matches_played, 0),"
            // A Wingman map shows ratings by the Wingman placements instead.
            " h.mode, COALESCE(pw.placement_matches_played, 0)"
            " FROM elo_history h"
            " LEFT JOIN players p ON p.steam_id = h.steam_id"
            " LEFT JOIN player_elo pe ON pe.steam_id = h.steam_id"
            " LEFT JOIN player_elo_wingman pw ON pw.steam_id = h.steam_id"
            " WHERE h.match_id = ?"
            " ORDER BY h.rounds_won DESC, h.kills DESC, h.steam_id ASC",
            {matchId}, rows)) {
        return json_error("Match query failed: " + database_.last_error());
    }
    if (rows.empty()) {
        return json_error("That match is not on record.");
    }

    // The viewer's side, when they played: everyone with the same
    // (won, lost) pair. Otherwise the side that won goes first.
    int sideOneWon = -1, sideOneLost = -1;
    for (const DbRow& row : rows) {
        if (row.columns.size() < 18 || !row.columns[0]) continue;
        if (std::strtoull(row.columns[0]->c_str(), nullptr, 10) == viewer) {
            sideOneWon = row.columns[8] ? std::atoi(row.columns[8]->c_str()) : 0;
            sideOneLost = row.columns[9] ? std::atoi(row.columns[9]->c_str()) : 0;
            break;
        }
    }
    if (sideOneWon < 0) {
        const DbRow& top = rows.front();
        sideOneWon = top.columns[8] ? std::atoi(top.columns[8]->c_str()) : 0;
        sideOneLost = top.columns[9] ? std::atoi(top.columns[9]->c_str()) : 0;
    }
    const bool sidesKnown = sideOneWon != sideOneLost;

    std::ostringstream out;
    out << "{\"ok\":true,\"matchId\":\"";
    for (const char c : matchId) {
        if (json_token_safe(c)) out << c;
    }
    out << "\"";
    long long playedAt = 0;
    std::string mapName;
    const DbRow& first = rows.front();
    if (first.columns.size() >= 14) {
        playedAt = first.columns[12] ? std::strtoll(first.columns[12]->c_str(), nullptr, 10) : 0;
        if (first.columns[13]) {
            for (const char c : *first.columns[13]) {
                if (json_token_safe(c)) mapName.push_back(c);
            }
        }
    }
    const char* const matchMode =
        first.columns.size() >= 18 && first.columns[16] ? stored_mode_label(*first.columns[16]) : "competitive";
    out << ",\"map\":\"" << mapName << "\",\"mode\":\"" << matchMode << "\",\"timestamp\":" << playedAt
        << ",\"sidesKnown\":" << (sidesKnown ? "true" : "false")
        << ",\"sides\":[";
    for (int side = 0; side < 2; ++side) {
        if (side == 1) out << ",";
        int roundsWon = 0, roundsLost = 0;
        bool anyRow = false;
        std::ostringstream players;
        bool firstPlayer = true;
        for (const DbRow& row : rows) {
            if (row.columns.size() < 18 || !row.columns[0]) continue;
            const auto number = [&row](std::size_t index) -> long long {
                return row.columns[index] ? std::strtoll(row.columns[index]->c_str(), nullptr, 10) : 0;
            };
            const bool onSideOne = number(8) == sideOneWon && number(9) == sideOneLost;
            // A tie cannot be split: everyone goes on side one.
            if ((side == 0) != (onSideOne || !sidesKnown)) continue;
            anyRow = true;
            roundsWon = static_cast<int>(number(8));
            roundsLost = static_cast<int>(number(9));
            std::string name;
            if (row.columns[14]) {
                for (const char c : *row.columns[14]) {
                    if (json_token_safe(c)) name.push_back(c);
                }
            }
            const std::string steamId = *row.columns[0];
            if (name.empty()) {
                name = "Player " + (steamId.size() > 5 ? steamId.substr(steamId.size() - 5) : steamId);
            }
            const bool placementRow = number(11) != 0;
            const bool wingmanRow = row.columns[16] && is_wingman(*row.columns[16]);
            // A league map moved no rating, so it shows none (29 Sep 2026).
            const bool leagueRow = row.columns[16] && is_league(*row.columns[16]);
            // 4 Oct 2026: only the placement match itself hides the rating.
            // It used to be hidden for every match of a player who is in
            // placements now, which blanked whole earlier seasons.
            const bool ratingVisible = !leagueRow && !placementRow;
            players << (firstPlayer ? "" : ",")
                    << "{\"steamId\":\"" << steamId << "\""
                    << ",\"name\":\"" << name << "\""
                    << ",\"you\":" << (std::strtoull(steamId.c_str(), nullptr, 10) == viewer ? "true" : "false")
                    << ",\"kills\":" << number(4) << ",\"deaths\":" << number(5)
                    << ",\"headshots\":" << number(6) << ",\"damage\":" << number(7)
                    << ",\"rounds\":" << (number(8) + number(9))
                    << ",\"disconnected\":" << (number(10) != 0 ? "true" : "false")
                    << ",\"placement\":" << (placementRow ? "true" : "false");
            if (ratingVisible) {
                players << ",\"eloBefore\":" << number(1) << ",\"eloAfter\":" << number(2)
                        << ",\"eloDelta\":" << number(3);
            } else {
                players << ",\"eloBefore\":null,\"eloAfter\":null,\"eloDelta\":null";
            }
            players << "}";
            firstPlayer = false;
        }
        out << "{\"roundsWon\":" << (anyRow ? roundsWon : 0) << ",\"roundsLost\":" << (anyRow ? roundsLost : 0)
            << ",\"won\":" << (anyRow && roundsWon > roundsLost ? "true" : "false")
            << ",\"players\":[" << players.str() << "]}";
    }
    out << "]}";
    return out.str();
}

// A player's old matches.
std::string EloService::handle_matches_locked(const std::string& body)
{
    const std::string steamText = body_value(body, "steamId");
    const unsigned long long steamId = std::strtoull(steamText.c_str(), nullptr, 10);
    if (steamId == 0) {
        return json_error("A steamId query parameter is required.");
    }

    // Bounded so a crafted query cannot ask the host to serialise a whole
    // season of matches into one response.
    long long limit = 10;
    const std::string limitText = body_value(body, "limit");
    if (!limitText.empty()) {
        limit = std::strtoll(limitText.c_str(), nullptr, 10);
    }
    if (limit < 1) {
        limit = 1;
    }
    if (limit > 50) {
        limit = 50;
    }

    std::string error;
    if (!ensure_connected_locked(error)) {
        return json_error(error);
    }

    // Placement state decides whether rating figures may leave the host.
    int placementsPlayed = 0;
    std::vector<DbRow> eloRows;
    if (!database_.query(
            "SELECT placement_matches_played FROM player_elo WHERE steam_id = ?",
            {steamId}, eloRows)) {
        return json_error("player_elo lookup failed: " + database_.last_error());
    }
    if (!eloRows.empty() && !eloRows.front().columns.empty() && eloRows.front().columns[0]) {
        placementsPlayed = std::atoi(eloRows.front().columns[0]->c_str());
    }
    const bool ratingVisible = placementsPlayed >= eloConfig_.placementMatchCount;

    // The same for the Wingman rating, which has placements of its own: a
    // Wingman row shows its rating figures only once THOSE are done.
    int wingmanPlacements = 0;
    eloRows.clear();
    if (!database_.query(
            "SELECT placement_matches_played FROM player_elo_wingman WHERE steam_id = ?",
            {steamId}, eloRows)) {
        return json_error("player_elo_wingman lookup failed: " + database_.last_error());
    }
    if (!eloRows.empty() && !eloRows.front().columns.empty() && eloRows.front().columns[0]) {
        wingmanPlacements = std::atoi(eloRows.front().columns[0]->c_str());
    }
    const bool wingmanRatingVisible = wingmanPlacements >= eloConfig_.placementMatchCount;

    // One clause, appended to both queries below, so the page and the totals
    // under it can never disagree about which rows they are describing.
    const int season = season_argument(body);
    const SeasonWindow window = season > 0 ? season_window_for_number(season) : SeasonWindow();
    // 23 Dec 2026, Your 2026: year=2026 is the calendar year, UK time, the
    // same window as the year card (year_card.hpp), for the Stats page's
    // "2026" choice. A season asked for at the same time wins.
    const bool yearScoped = window.number <= 0 && body_value(body, "year") == std::to_string(year_card::kYear);
    const bool seasonScoped = window.number > 0 || yearScoped;
    const long long scopeFrom = yearScoped ? year_card::kYearStart : static_cast<long long>(window.startsAt);
    const long long scopeTo = yearScoped ? year_card::kYearEnd : static_cast<long long>(window.endsAt);
    const std::string seasonClause =
        seasonScoped ? " AND timestamp >= ? AND timestamp < ?" : std::string();
    // 14 Nov 2026: mode=5v5 or mode=wingman narrows the list and the totals
    // to one of the two, for the Stats page's 5v5 / Wingman switch. 5v5 is
    // everything that is not Wingman (competitive, League, cups).
    // No mode is every map, as before. Fixed text only, never the request's.
    const std::string modeArgument = body_value(body, "mode");
    const std::string modeClause = modeArgument == "wingman" ? std::string(" AND mode IN ('wingman', 'cup_wingman')")
                                   : modeArgument == "5v5"   ? std::string(" AND COALESCE(mode, '') NOT IN ('wingman', 'cup_wingman')")
                                                             : std::string();
    const auto withSeason = [&](std::vector<DbValue> params) {
        if (seasonScoped) {
            params.push_back(scopeFrom);
            params.push_back(scopeTo);
        }
        return params;
    };

    std::vector<DbRow> rows;
    {
        std::vector<DbValue> params = withSeason({steamId});
        params.push_back(limit);
        if (!database_.query(
                "SELECT match_id, elo_before, elo_after, elo_delta, kills, deaths, damage, "
                "rounds_won, rounds_lost, disconnected, was_placement_match, timestamp, map_name, "
                "headshots, mode, mvps "
                "FROM elo_history WHERE steam_id = ?" + seasonClause + modeClause + " "
                "ORDER BY timestamp DESC, match_id DESC LIMIT ?",
                params, rows)) {
            return json_error("Match history query failed: " + database_.last_error());
        }
    }

    // Rating a moderator gave back for a map (6 Dec 2026), so the row can say
    // so instead of showing a loss the player's rating no longer has. Best
    // effort: on a host that has not made the table yet this read fails and
    // every row simply has nothing given back.
    std::map<std::string, long long> givenBack;
    {
        std::vector<DbRow> refundRows;
        if (database_.query("SELECT match_id, amount FROM elo_refunds WHERE steam_id = ? "
                            "ORDER BY created_at DESC LIMIT 500",
                            {steamId}, refundRows)) {
            for (const DbRow& refund : refundRows) {
                if (refund.columns.size() >= 2 && refund.columns[0] && refund.columns[1]) {
                    givenBack[*refund.columns[0]] = std::strtoll(refund.columns[1]->c_str(), nullptr, 10);
                }
            }
        }
    }

    // Totals over every stored map in scope -- the whole account, or the one
    // season asked for -- not just the page above.
    long long totalMatches = 0;
    long long totalWins = 0;
    long long totalLosses = 0;
    long long totalTies = 0;
    long long totalKills = 0;
    long long totalDeaths = 0;
    long long totalDamage = 0;
    long long totalRounds = 0;
    long long totalHeadshots = 0;
    // How many matches actually carry headshot data. A player whose whole
    // history predates the column has 0 headshots over N matches, which is
    // indistinguishable from never hitting a head -- and showing "HS% 0" to
    // somebody because of a schema migration would be a lie. This counts the
    // rows that could have contributed, so the page can say "unavailable"
    // instead of "zero".
    long long headshotMatches = 0;
    std::vector<DbRow> aggregateRows;
    if (database_.query(
            "SELECT COUNT(*), "
            "SUM(CASE WHEN rounds_won > rounds_lost THEN 1 ELSE 0 END), "
            "SUM(CASE WHEN rounds_won < rounds_lost THEN 1 ELSE 0 END), "
            "SUM(CASE WHEN rounds_won = rounds_lost THEN 1 ELSE 0 END), "
            "COALESCE(SUM(kills), 0), COALESCE(SUM(deaths), 0), "
            "COALESCE(SUM(damage), 0), COALESCE(SUM(rounds_won + rounds_lost), 0), "
            "COALESCE(SUM(headshots), 0), "
            "SUM(CASE WHEN headshots > 0 THEN 1 ELSE 0 END) "
            "FROM elo_history WHERE steam_id = ?" + seasonClause + modeClause,
            withSeason({steamId}), aggregateRows) &&
        !aggregateRows.empty() && aggregateRows.front().columns.size() >= 10) {
        const std::vector<std::optional<std::string>>& columns = aggregateRows.front().columns;
        const auto number = [&columns](std::size_t index) -> long long {
            return columns[index] ? std::strtoll(columns[index]->c_str(), nullptr, 10) : 0;
        };
        totalMatches = number(0);
        totalWins = number(1);
        totalLosses = number(2);
        totalTies = number(3);
        totalKills = number(4);
        totalDeaths = number(5);
        totalDamage = number(6);
        totalRounds = number(7);
        totalHeadshots = number(8);
        headshotMatches = number(9);
    }

    std::ostringstream response;
    response << "{\"ok\":true,\"steamId\":\"" << steamId << "\""
             << ",\"ratingVisible\":" << (ratingVisible ? "true" : "false")
             << ",\"placementMatchesPlayed\":" << placementsPlayed
             << ",\"placementMatchesRequired\":" << eloConfig_.placementMatchCount
             << ",\"wingmanRatingVisible\":" << (wingmanRatingVisible ? "true" : "false")
             << ",\"wingmanPlacementMatchesPlayed\":" << wingmanPlacements
             // Which season these figures describe (0 = all of them), and every
             // season this player has anything in, so the page's dropdown is
             // built from what exists rather than from a guessed range.
             << ",\"season\":" << (seasonScoped ? window.number : 0)
             << ",\"seasons\":" << season_array_json(seasons_with_history_locked(steamId))
             << ",\"stats\":{\"matches\":" << totalMatches
             << ",\"wins\":" << totalWins
             << ",\"losses\":" << totalLosses
             << ",\"ties\":" << totalTies
             << ",\"kills\":" << totalKills
             << ",\"deaths\":" << totalDeaths
             << ",\"damage\":" << totalDamage
             << ",\"rounds\":" << totalRounds
             << ",\"headshots\":" << totalHeadshots
             // See the declaration above: 0 here means no row has ever
             // reported a headshot, which the page reads as "no data" rather
             // than as "no headshots".
             << ",\"headshotMatches\":" << headshotMatches << "}";

    // One map row, the same for the list and for the best match below.
    const auto writeRow = [&](std::ostringstream& to, const DbRow& row) {
        const bool wingmanRow = row.columns[14] && is_wingman(*row.columns[14]);
        const bool leagueRow = row.columns[14] && is_league(*row.columns[14]);
        const auto number = [&row](std::size_t index) -> long long {
            return row.columns[index] ? std::strtoll(row.columns[index]->c_str(), nullptr, 10) : 0;
        };
        // Same treatment display names get on the leaderboard: strip the
        // characters that would break the hand-rolled JSON rather than escape
        // them. match_id is generated host-side ("<matchid>#m<n>") so this is
        // belt-and-braces against a malformed plugin report.
        std::string matchId;
        for (const char c : *row.columns[0]) {
            if (json_token_safe(c)) {
                matchId.push_back(c);
            }
        }
        // Sanitised on the way in as well; done again here so rows written by
        // an older build (or edited by hand) cannot break the response.
        std::string mapName;
        if (row.columns[12]) {
            for (const char c : *row.columns[12]) {
                if (json_token_safe(c)) {
                    mapName.push_back(c);
                }
            }
        }
        to << "{\"matchId\":\"" << matchId << "\""
                 << ",\"map\":\"" << mapName << "\""
                 << ",\"mode\":\"" << (row.columns[14] ? stored_mode_label(*row.columns[14]) : "competitive") << "\"";
        // A league map moved no rating, so its row carries none (29 Sep 2026).
        //
        // 4 Oct 2026: a row that was NOT a placement match keeps its rating
        // change even while the player is in placements again. Placements
        // start over each season, and that used to hide the rating on every
        // match of the seasons before, as if they had all been placement
        // games. Only the placement matches themselves are held back now.
        const bool placementRowHidden = number(10) != 0;
        if (!leagueRow && ((wingmanRow ? wingmanRatingVisible : ratingVisible) || !placementRowHidden)) {
            to << ",\"eloBefore\":" << number(1)
                     << ",\"eloAfter\":" << number(2)
                     << ",\"eloDelta\":" << number(3);
            const auto refund = givenBack.find(*row.columns[0]);
            // 6 Dec 2026: a negative amount is rating taken back (a party
            // that queued with a banned cheater).
            if (refund != givenBack.end() && refund->second != 0) {
                to << ",\"givenBack\":" << refund->second;
            }
        } else {
            to << ",\"eloBefore\":null,\"eloAfter\":null,\"eloDelta\":null";
        }
        to << ",\"kills\":" << number(4)
                 << ",\"deaths\":" << number(5)
                 << ",\"damage\":" << number(6)
                 << ",\"roundsWon\":" << number(7)
                 << ",\"roundsLost\":" << number(8)
                 << ",\"disconnected\":" << (number(9) != 0 ? "true" : "false")
                 << ",\"placement\":" << (number(10) != 0 ? "true" : "false")
                 << ",\"headshots\":" << number(13)
                 // Round MVP stars (22 Dec 2026): the screen after a new
                 // player's first matches praises them.
                 << ",\"mvps\":" << number(15)
                 << ",\"timestamp\":" << number(11) << "}";
    };
    std::ostringstream list;
    bool first = true;
    for (const DbRow& row : rows) {
        if (row.columns.size() < 15 || !row.columns[0]) {
            continue;
        }
        if (!first) {
            list << ",";
        }
        first = false;
        writeRow(list, row);
    }
    // 23 Dec 2026: the best match over the whole scope (Most kills on the
    // Stats page), not only the newest 50. Most kills, then most damage, then
    // the most recent, the same rule as the year card. Matches left early count.
    {
        std::vector<DbRow> bestRows;
        if (database_.query(
                "SELECT match_id, elo_before, elo_after, elo_delta, kills, deaths, damage, "
                "rounds_won, rounds_lost, disconnected, was_placement_match, timestamp, map_name, "
                "headshots, mode, mvps "
                "FROM elo_history WHERE steam_id = ?" + seasonClause + modeClause + " "
                "ORDER BY kills DESC, damage DESC, timestamp DESC, match_id ASC LIMIT 1",
                withSeason({steamId}), bestRows) &&
            !bestRows.empty() && bestRows.front().columns.size() >= 15 && bestRows.front().columns[0]) {
            // BEFORE "matches" on purpose (review r2): the launcher's match-row
            // scanner reads every {"matchId": object from "matches":[ on, so a
            // best row after the list was shown as one more match, by old
            // launchers too. Before it, only the new launcher reads it.
            response << ",\"best\":";
            writeRow(response, bestRows.front());
        }
    }
    response << ",\"matches\":[" << list.str() << "]";
    if (yearScoped) {
        response << ",\"year\":" << year_card::kYear;
    }

    // Per map, over the same scope as the totals (28 Sep 2026): the Home
    // page's map chart, which is the 5v5 pool, so Wingman maps and Wingman
    // results on shared maps (Inferno, Overpass) are left out. A win is rounds won over rounds lost, as everywhere
    // else. Best effort: a failed read leaves the list out rather than
    // failing the history it rides on. After "matches" on purpose, and keyed
    // "mapName" rather than "map", so the launcher's match-row scanner (which
    // looks for {"matchId": objects) can never mistake one for a match.
    std::vector<DbRow> mapRows;
    if (database_.query(
            "SELECT map_name, COUNT(*), "
            "SUM(CASE WHEN rounds_won > rounds_lost THEN 1 ELSE 0 END), "
            "SUM(CASE WHEN rounds_won < rounds_lost THEN 1 ELSE 0 END), "
            "COALESCE(SUM(kills), 0), COALESCE(SUM(deaths), 0), "
            "COALESCE(SUM(damage), 0), COALESCE(SUM(rounds_won + rounds_lost), 0) "
            "FROM elo_history WHERE steam_id = ? AND map_name IS NOT NULL AND map_name <> '' "
            "AND COALESCE(mode, '') NOT IN ('wingman', 'cup_wingman')" + seasonClause +
            " GROUP BY map_name ORDER BY COUNT(*) DESC LIMIT 24",
            withSeason({steamId}), mapRows)) {
        response << ",\"maps\":[";
        bool firstMap = true;
        for (const DbRow& row : mapRows) {
            if (row.columns.size() < 8 || !row.columns[0]) {
                continue;
            }
            std::string mapName;
            for (const char c : *row.columns[0]) {
                if (json_token_safe(c)) {
                    mapName.push_back(c);
                }
            }
            if (mapName.empty()) {
                continue;
            }
            const auto number = [&row](std::size_t index) -> long long {
                return row.columns[index] ? std::strtoll(row.columns[index]->c_str(), nullptr, 10) : 0;
            };
            response << (firstMap ? "" : ",")
                     << "{\"mapName\":\"" << mapName << "\""
                     << ",\"games\":" << number(1)
                     << ",\"wins\":" << number(2)
                     << ",\"losses\":" << number(3)
                     << ",\"kills\":" << number(4)
                     << ",\"deaths\":" << number(5)
                     << ",\"damage\":" << number(6)
                     << ",\"rounds\":" << number(7) << "}";
            firstMap = false;
        }
        response << "]";
    }
    response << "}";
    return response.str();
}

// The ladder, live or historical.
//
// WITHOUT `season` this is the live standing: player_elo holds one current
// rating per account, which is the only thing that can answer "where does
// everyone stand right now".
//
// WITH `season=<n>` the standing is RECONSTRUCTED from elo_history, because
// nothing snapshots a season's final table -- player_elo is overwritten by the
// next map anybody plays. A player's rating for a season is the elo_after of
// their LAST scored map inside that season's window, which is by definition
// where they finished it; wins and losses are counted over the same window.
// That makes every season ever played queryable, including the ones that
// predate this feature, without a migration or a scheduled job to write one.
//
// The placement gate stays server-side either way: a hidden rating must not
// become visible just because it is asked for by season. For a past season
// the gate is that season's own placements (16 Dec 2026), so a player who is
// back in placements now still shows where they finished earlier seasons.
std::string EloService::handle_leaderboard_locked(const std::string& body)
{
    std::string error;
    if (!ensure_connected_locked(error)) {
        return json_error(error);
    }

    const int season = season_argument(body);
    const SeasonWindow window = season > 0 ? season_window_for_number(season) : SeasonWindow();
    const bool seasonScoped = window.number > 0;
    // `mode=wingman` is the Wingman ladder: its own ratings, its own
    // placements, and only Wingman maps in the wins and losses. Anything
    // else is the competitive ladder, which is all an older launcher asks for.
    const bool wingman = is_wingman(body_value(body, "mode"));
    const std::string ratingTable = rating_table(wingman);
    const std::string modeName = mode_name(wingman);

    // 7 Oct 2026: an answer worked out in the last few seconds is given again
    // rather than worked out afresh (see leaderboardCache_ in the header).
    const long long cacheNow = static_cast<long long>(std::time(nullptr));
    const std::string cacheKey = std::to_string(seasonScoped ? window.number : 0) + "|" + modeName;
    {
        const auto cached = leaderboardCache_.find(cacheKey);
        if (cached != leaderboardCache_.end() && cacheNow - cached->second.first < kLeaderboardCacheSeconds &&
            cacheNow >= cached->second.first) {
            return cached->second.second;
        }
    }

    // Players still in placements are excluded (the ladder must never leak a
    // hidden rating): from the live ladder by their placements now, from a
    // past season by that season's maps. Wins/losses are per-map results
    // from elo_history.
    std::vector<DbRow> rows;
    bool queried = false;
    if (seasonScoped) {
        // GROUP_CONCAT is capped by group_concat_max_len, but the ORDER BY
        // inside it puts the newest map FIRST, so truncation can only ever
        // drop maps this expression was going to discard anyway.
        // 16 Dec 2026: who shows on a past season's ladder is decided by
        // that season's own maps, not by today's placements. It used to also
        // ask player_elo whether the player had finished placements NOW, and
        // placements restart every season, so anyone still unranked in the
        // current season vanished from every season they had been ranked in.
        //
        // A player was ranked at the end of the season when they played a
        // ranked (non-placement) map in it, or finished all their placements
        // inside it. Their final rating is the rating after their last ranked
        // map, or after the placement that finished their placements. A
        // rating in the middle of placements is never shown.
        //
        // GROUP_CONCAT leaves NULLs out, so the first one only sees ranked
        // maps. It is capped by group_concat_max_len, but the ORDER BY inside
        // it puts the newest map FIRST, so truncation can only ever drop maps
        // this expression was going to discard anyway.
        queried = database_.query(
            "SELECT steam_id, final_rating, shown_name, wins, losses FROM ("
            "SELECT h.steam_id AS steam_id, "
            "COALESCE("
            "CAST(SUBSTRING_INDEX(GROUP_CONCAT(CASE WHEN h.was_placement_match = 0 THEN h.elo_after END "
            "ORDER BY h.timestamp DESC, h.match_id DESC), ',', 1) AS SIGNED), "
            "CASE WHEN SUM(h.was_placement_match) >= ? THEN "
            "CAST(SUBSTRING_INDEX(GROUP_CONCAT(h.elo_after ORDER BY h.timestamp DESC, h.match_id DESC), ',', 1) "
            "AS SIGNED) END"
            ") AS final_rating, "
            // The chosen name when there is one, the Steam persona otherwise --
            // the same rule the community host's own queries apply.
            "COALESCE(NULLIF(p.display_name, ''), p.persona_name, '') AS shown_name, "
            "SUM(CASE WHEN h.rounds_won > h.rounds_lost THEN 1 ELSE 0 END) AS wins, "
            "SUM(CASE WHEN h.rounds_won < h.rounds_lost THEN 1 ELSE 0 END) AS losses "
            "FROM elo_history h "
            "LEFT JOIN players p ON p.steam_id = h.steam_id "
            "WHERE h.timestamp >= ? AND h.timestamp < ? AND h.mode = ? "
            "GROUP BY h.steam_id, p.persona_name, p.display_name"
            ") season_rows WHERE final_rating IS NOT NULL "
            "ORDER BY final_rating DESC, steam_id ASC LIMIT 200",
            {static_cast<long long>(eloConfig_.placementMatchCount), static_cast<long long>(window.startsAt),
             static_cast<long long>(window.endsAt), modeName},
            rows);
    } else {
        // Speed (28 Sep 2026): the 200 players shown are picked FIRST, and
        // wins and losses are then added up for those 200 only. This used to
        // add up every match of every player (the whole match history) on
        // every leaderboard view, under the Elo lock that matchmaking also
        // waits on -- about 0.65 s with 300,000 match rows, now about 10 ms.
        // Same rows, same order, same numbers.
        queried = database_.query(
            "SELECT pe.steam_id, pe.skill_rating, COALESCE(NULLIF(p.display_name, ''), p.persona_name, ''), "
            "COALESCE(h.wins, 0), COALESCE(h.losses, 0) "
            "FROM (SELECT steam_id, skill_rating FROM " + ratingTable + " "
            "WHERE placement_matches_played >= ? "
            "ORDER BY skill_rating DESC, steam_id ASC LIMIT 200) pe "
            "LEFT JOIN players p ON p.steam_id = pe.steam_id "
            "LEFT JOIN (SELECT steam_id, "
            "SUM(CASE WHEN rounds_won > rounds_lost THEN 1 ELSE 0 END) AS wins, "
            "SUM(CASE WHEN rounds_won < rounds_lost THEN 1 ELSE 0 END) AS losses "
            "FROM elo_history WHERE mode = ? GROUP BY steam_id) h ON h.steam_id = pe.steam_id "
            "ORDER BY pe.skill_rating DESC, pe.steam_id ASC",
            {static_cast<long long>(eloConfig_.placementMatchCount), modeName}, rows);
    }
    if (!queried) {
        return json_error("Leaderboard query failed: " + database_.last_error());
    }

    std::ostringstream response;
    // Emitted before the rows so a reader that stops at the first player
    // object still sees them. The launcher names them; see season_array_json.
    response << "{\"ok\":true,\"season\":" << (seasonScoped ? window.number : 0)
             << ",\"mode\":\"" << modeName << "\""
             << ",\"seasons\":" << season_array_json(seasons_with_history_locked(0, modeName))
             << ",\"players\":[";
    bool first = true;
    for (const DbRow& row : rows) {
        if (row.columns.size() < 5 || !row.columns[0]) {
            continue;
        }
        const std::string steamId = *row.columns[0];
        // Strip JSON-breaking characters instead of escaping: display names
        // never legitimately need quotes/backslashes/control bytes.
        std::string name;
        if (row.columns[2]) {
            // 7 Oct 2026: braces are dropped too (json_token_safe), as they
            // are everywhere else a name is sent. The launcher's leaderboard
            // reader cuts each player's entry at the first '}', so a name
            // with one in it lost its rating, wins and losses on the page.
            for (const char c : *row.columns[2]) {
                if (json_token_safe(c)) {
                    name.push_back(c);
                }
            }
        }
        if (name.empty()) {
            name = "Player " + (steamId.size() > 5 ? steamId.substr(steamId.size() - 5) : steamId);
        }
        if (!first) {
            response << ",";
        }
        first = false;
        response << "{\"steamId\":\"" << steamId << "\""
                 << ",\"name\":\"" << name << "\""
                 << ",\"rating\":" << (row.columns[1] ? std::atoi(row.columns[1]->c_str()) : 0)
                 << ",\"wins\":" << (row.columns[3] ? std::atoi(row.columns[3]->c_str()) : 0)
                 << ",\"losses\":" << (row.columns[4] ? std::atoi(row.columns[4]->c_str()) : 0) << "}";
    }
    response << "]}";
    const std::string answer = response.str();
    if (leaderboardCache_.size() >= kLeaderboardCacheEntries) {
        leaderboardCache_.clear();
    }
    leaderboardCache_[cacheKey] = {cacheNow, answer};
    return answer;
}

void EloService::record_chat(const std::string& source, const std::string& matchId, const std::string& map,
                             const std::string& server, const std::vector<ChatLine>& lines)
{
    if (lines.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    record_chat_locked(source, matchId, map, server, lines);
}

// Saves a chat line of a match.
void EloService::record_chat_locked(const std::string& source, const std::string& matchId, const std::string& map,
                                    const std::string& server, const std::vector<ChatLine>& lines)
{
    if (lines.empty()) {
        return;
    }
    std::string error;
    if (!ensure_connected_locked(error)) {
        log("Chat messages (" + source + ") were not saved: " + error);
        return;
    }
    if (!chatTableReady_) {
        if (!database_.execute(report_chat::kChatTableSql)) {
            log("chat_messages could not be made: " + database_.last_error());
            return;
        }
        chatTableReady_ = true;
    }
    const long long now = static_cast<long long>(std::time(nullptr));
    const std::string cleanMatch = report_chat::clean_text(matchId, 190);
    const std::string cleanMap = report_chat::clean_text(map, 64);
    const std::string cleanServer = report_chat::clean_text(server, 64);
    std::string sql =
        "INSERT INTO chat_messages (at, steam_id, name, source, team_only, match_id, map, server, text) VALUES ";
    std::vector<DbValue> params;
    int count = 0;
    for (const ChatLine& line : lines) {
        if (count >= 60) {
            break;
        }
        if (line.steamId < 76561197960265728ULL || line.steamId > 76561202255233023ULL) {
            continue;  // not a real player's Steam id (a bot, or nothing)
        }
        const std::string text = report_chat::clean_text(line.text);
        if (text.empty()) {
            continue;
        }
        // A game server whose clock is off (or a line with no time) gets the
        // host's time, so the order and the 7 day clear-out stay right.
        long long at = line.at;
        if (at <= 0 || at > now + 300 || at < now - 86400) {
            at = now;
        }
        sql += count == 0 ? "(?,?,?,?,?,?,?,?,?)" : ",(?,?,?,?,?,?,?,?,?)";
        params.emplace_back(at);
        params.emplace_back(line.steamId);
        params.emplace_back(report_chat::clean_text(line.name, 64));
        params.emplace_back(source);
        params.emplace_back(static_cast<long long>(line.teamOnly ? 1 : 0));
        params.emplace_back(cleanMatch);
        params.emplace_back(cleanMap);
        params.emplace_back(cleanServer);
        params.emplace_back(text);
        ++count;
    }
    if (count == 0) {
        return;
    }
    if (!database_.execute(sql, params)) {
        log("Chat messages (" + source + ", " + std::to_string(count) + ") were not saved: " + database_.last_error());
    }
}

// 6 Dec 2026: who queued in a party in a lobby that just formed, so a cheater's
// ban can take back what their party won (cheat_refunds.hpp). Players who queued
// alone are left out. Called from a worker thread.
void EloService::record_parties(const std::string& lobbyId,
                                const std::vector<std::pair<unsigned long long, std::string>>& players)
{
    if (players.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::string error;
    if (!ensure_connected_locked(error) || !cheat_refunds_record_parties(database_, lobbyId, players, error)) {
        log("Parties for lobby " + lobbyId + " were not saved: " + error);
    }
}

}  // namespace cs
