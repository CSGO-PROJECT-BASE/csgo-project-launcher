// ---------------------------------------------------------------------------
// The partner API (22 Nov 2026). See include/csgo_project/partner_service.hpp
// for what it is, and website/developers for how partners are told to use it.
// ---------------------------------------------------------------------------

#include "csgo_project/partner_service.hpp"

#include "csgo_project/elo_calculator.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/league_season.hpp"
#include "csgo_project/season.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <system_error>

namespace cs {

namespace {

using json::Value;

// Placements before a rating is shown. Always 10 (the owner's rule).
constexpr long long kPlacementMatches = 10;
constexpr unsigned long long kSteamBase = 76561197960265728ULL;
constexpr std::size_t kMaxBatch = 25;
// Recorded rounds before the skill ratings are given (as the launcher).
constexpr double kStyleMinRounds = 40;
// How often the keys file is looked at for changes.
constexpr long long kConfigCheckSeconds = 30;

// ---- small text helpers --------------------------------------------------

std::string trim(const std::string& text)
{
    std::size_t start = 0;
    std::size_t end = text.size();
    while (start < end && std::isspace(static_cast<unsigned char>(text[start]))) {
        ++start;
    }
    while (end > start && std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return text.substr(start, end - start);
}

std::string lower(std::string text)
{
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

bool all_digits(const std::string& text)
{
    return !text.empty() && std::all_of(text.begin(), text.end(), [](unsigned char c) { return std::isdigit(c); });
}

int hex_value(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string url_decode(const std::string& text)
{
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '+') {
            out.push_back(' ');
        } else if (c == '%' && i + 2 < text.size() && hex_value(text[i + 1]) >= 0 && hex_value(text[i + 2]) >= 0) {
            out.push_back(static_cast<char>(hex_value(text[i + 1]) * 16 + hex_value(text[i + 2])));
            i += 2;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string url_encode(const std::string& text)
{
    static const char* const kHex = "0123456789ABCDEF";
    std::string out;
    for (const char c : text) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (std::isalnum(u) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(c);
        } else {
            out.push_back('%');
            out.push_back(kHex[u >> 4]);
            out.push_back(kHex[u & 15]);
        }
    }
    return out;
}

std::string to_hex(const std::string& text)
{
    static const char* const kHex = "0123456789abcdef";
    std::string out;
    for (const char c : text) {
        const unsigned char u = static_cast<unsigned char>(c);
        out.push_back(kHex[u >> 4]);
        out.push_back(kHex[u & 15]);
    }
    return out;
}

bool from_hex(const std::string& text, std::string& out)
{
    if (text.size() % 2 != 0) {
        return false;
    }
    out.clear();
    for (std::size_t i = 0; i < text.size(); i += 2) {
        const int high = hex_value(text[i]);
        const int low = hex_value(text[i + 1]);
        if (high < 0 || low < 0) {
            return false;
        }
        out.push_back(static_cast<char>(high * 16 + low));
    }
    return true;
}

// Reads what comes after the question mark of a web address.
std::map<std::string, std::string> parse_query(const std::string& query)
{
    std::map<std::string, std::string> out;
    std::size_t start = 0;
    while (start <= query.size()) {
        std::size_t end = query.find('&', start);
        if (end == std::string::npos) {
            end = query.size();
        }
        const std::string pair = query.substr(start, end - start);
        if (!pair.empty()) {
            const std::size_t eq = pair.find('=');
            const std::string key = url_decode(eq == std::string::npos ? pair : pair.substr(0, eq));
            const std::string value = eq == std::string::npos ? std::string() : url_decode(pair.substr(eq + 1));
            out[lower(trim(key))] = trim(value);
        }
        start = end + 1;
    }
    return out;
}

std::vector<std::string> split(const std::string& text, char separator)
{
    std::vector<std::string> out;
    std::size_t start = 0;
    while (true) {
        const std::size_t end = text.find(separator, start);
        out.push_back(text.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    return out;
}

// Any of the four ways a Steam account is written, to its Steam64 number.
// 0 when it is none of them.
unsigned long long parse_steam_id(std::string text)
{
    text = trim(text);
    const std::size_t profiles = text.find("/profiles/");
    if (profiles != std::string::npos) {
        std::string digits;
        for (std::size_t i = profiles + 10; i < text.size() && std::isdigit(static_cast<unsigned char>(text[i])); ++i) {
            digits.push_back(text[i]);
        }
        text = digits;
    }
    if (all_digits(text)) {
        if (text.size() != 17) {
            return 0;
        }
        const unsigned long long value = std::strtoull(text.c_str(), nullptr, 10);
        return value > kSteamBase && value < kSteamBase + 0x100000000ULL ? value : 0;
    }
    const std::string upper = [&text] {
        std::string out = text;
        for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return out;
    }();
    if (upper.rfind("STEAM_", 0) == 0) {
        const std::vector<std::string> parts = split(upper.substr(6), ':');
        if (parts.size() == 3 && all_digits(parts[0]) && (parts[1] == "0" || parts[1] == "1") && all_digits(parts[2]) &&
            parts[2].size() <= 10) {
            const unsigned long long z = std::strtoull(parts[2].c_str(), nullptr, 10);
            const unsigned long long account = z * 2 + (parts[1] == "1" ? 1 : 0);
            return account > 0 && account < 0x100000000ULL ? kSteamBase + account : 0;
        }
        return 0;
    }
    std::string inner = upper;
    if (!inner.empty() && inner.front() == '[' && inner.back() == ']') {
        inner = inner.substr(1, inner.size() - 2);
    }
    if (inner.rfind("U:1:", 0) == 0 && all_digits(inner.substr(4)) && inner.size() - 4 <= 10) {
        const unsigned long long account = std::strtoull(inner.c_str() + 4, nullptr, 10);
        return account > 0 && account < 0x100000000ULL ? kSteamBase + account : 0;
    }
    return 0;
}

std::string random_key()
{
    // std::random_device is the operating system's own randomness on every
    // compiler this is built with (see HostWebService::random_hex).
    std::random_device device;
    static const char* const kHex = "0123456789abcdef";
    std::string out = "csp_";
    for (int i = 0; i < 24; ++i) {
        const unsigned int value = device();
        out.push_back(kHex[(value >> 4) & 15]);
        out.push_back(kHex[value & 15]);
    }
    return out;
}

// Compares two keys without stopping at the first difference.
bool same_key(const std::string& a, const std::string& b)
{
    unsigned char diff = a.size() == b.size() ? 0 : 1;
    const std::size_t n = std::max(a.size(), b.size());
    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char x = i < a.size() ? static_cast<unsigned char>(a[i]) : 0;
        const unsigned char y = i < b.size() ? static_cast<unsigned char>(b[i]) : 0;
        diff = static_cast<unsigned char>(diff | (x ^ y));
    }
    return diff == 0;
}

double round_to(double value, int places)
{
    const double scale = std::pow(10.0, places);
    return std::round(value * scale) / scale;
}

// ---- database cell helpers ----------------------------------------------

using Cell = std::optional<std::string>;

bool has(const Cell& cell)
{
    return cell && !cell->empty();
}

std::string text_of(const Cell& cell)
{
    return cell ? *cell : std::string();
}

long long ll_of(const Cell& cell, long long fallback = 0)
{
    return has(cell) ? std::strtoll(cell->c_str(), nullptr, 10) : fallback;
}

double dbl_of(const Cell& cell, double fallback = 0)
{
    return has(cell) ? std::strtod(cell->c_str(), nullptr) : fallback;
}

Value number_or_null(const Cell& cell, int places)
{
    if (!has(cell)) {
        return Value();
    }
    const double value = std::strtod(cell->c_str(), nullptr);
    return std::isfinite(value) ? Value(round_to(value, places)) : Value();
}

std::string placeholders(std::size_t count)
{
    std::string out;
    for (std::size_t i = 0; i < count; ++i) {
        out += i == 0 ? "?" : ",?";
    }
    return out;
}

// The name a player is shown by: the one they chose, else their Steam name.
std::string shown_name(const Cell& chosen, const Cell& persona, unsigned long long steamId)
{
    std::string name = trim(text_of(chosen));
    if (name.empty()) {
        name = trim(text_of(persona));
    }
    if (name.empty()) {
        const std::string id = std::to_string(steamId);
        name = "Player " + id.substr(id.size() > 5 ? id.size() - 5 : 0);
    }
    return name;
}

// ---- replies ------------------------------------------------------------

// Value::serialize writes every fraction with 17 digits (1.9 comes out as
// 1.8999999999999999), which is exact but ugly for partners. This writes the
// shortest form that still reads back as the same number.
void write_number(std::string& out, double value)
{
    if (!std::isfinite(value)) {
        out += "null";
        return;
    }
    char buffer[40];
    for (int digits = 15; digits <= 17; ++digits) {
        std::snprintf(buffer, sizeof(buffer), "%.*g", digits, value);
        if (std::strtod(buffer, nullptr) == value) {
            break;
        }
    }
    out += buffer;
}

// Writes a value as JSON.
void write_value(std::string& out, const Value& value)
{
    switch (value.type()) {
    case Value::Type::Null:
        out += "null";
        return;
    case Value::Type::Bool:
        out += value.as_bool() ? "true" : "false";
        return;
    case Value::Type::Number:
        write_number(out, value.as_number());
        return;
    case Value::Type::String:
        out += '"';
        out += json::escape(value.as_string());
        out += '"';
        return;
    case Value::Type::Array: {
        out += '[';
        bool first = true;
        for (const Value& item : value.items()) {
            if (!first) out += ',';
            first = false;
            write_value(out, item);
        }
        out += ']';
        return;
    }
    case Value::Type::Object: {
        out += '{';
        bool first = true;
        for (const Value::Member& member : value.members()) {
            if (!first) out += ',';
            first = false;
            out += '"';
            out += json::escape(member.first);
            out += "\":";
            write_value(out, member.second);
        }
        out += '}';
        return;
    }
    }
}

PartnerReply json_reply(int status, const Value& body, const std::string& cacheControl = std::string())
{
    PartnerReply reply;
    reply.status = status;
    write_value(reply.body, body);
    reply.cacheControl = cacheControl;
    return reply;
}

PartnerReply error_reply(int status, const std::string& code, const std::string& message)
{
    Value body = Value::object();
    body.set("ok", false);
    body.set("error", code);
    body.set("message", message);
    return json_reply(status, body);
}

PartnerReply busy_reply()
{
    return error_reply(503, "busy", "We are restarting or very busy. Try again in a minute.");
}

// ---- modes and seasons --------------------------------------------------

// The mode a match is shown as, from elo_history.mode.
std::string mode_label(const std::string& stored)
{
    if (stored == "cup" || stored == "cup_wingman") return "cup";  // both cups (24 Dec 2026)
    if (stored == "league") return "league";
    if (stored == "wingman") return "wingman";
    return "competitive";
}

// League and cup maps move nobody's rating.
bool rated_mode(const std::string& stored)
{
    return stored != "league" && stored != "cup" && stored != "cup_wingman";
}

struct Window {
    bool limited = false;  // false = all time
    long long from = 0;
    long long to = 0;
    int number = 0;        // the season number players see; 0 = all time
};

int shown_season_number(int internal)
{
    return is_beta_season(internal) ? 0 : display_season_number(internal);
}

Value season_json(const SeasonWindow& season)
{
    Value out = Value::object();
    const int shown = shown_season_number(season.number);
    out.set("number", shown > 0 ? Value(shown) : Value("beta"));
    out.set("startsAt", static_cast<long long>(season.startsAt));
    out.set("endsAt", static_cast<long long>(season.endsAt));
    return out;
}

// "current", "all" (when allowed) or a season number as players see it.
bool parse_season(const std::string& raw, const std::string& fallback, bool allowAll, long long now, Window& out)
{
    const std::string text = lower(raw.empty() ? fallback : raw);
    const SeasonWindow current = season_for(static_cast<std::time_t>(now));
    if (text == "current") {
        out.limited = true;
        out.from = current.startsAt;
        out.to = current.endsAt;
        out.number = shown_season_number(current.number);
        return true;
    }
    if (text == "all") {
        if (!allowAll) {
            return false;
        }
        out = Window();
        return true;
    }
    if (!all_digits(text) || text.size() > 4) {
        return false;
    }
    const int shown = std::atoi(text.c_str());
    const int internal = shown + kFirstNumberedSeason - 1;
    if (shown < 1 || internal > current.number) {
        return false;
    }
    const SeasonWindow window = season_window_for_number(internal);
    if (window.number <= 0) {
        return false;
    }
    out.limited = true;
    out.from = window.startsAt;
    out.to = window.endsAt;
    out.number = shown;
    return true;
}

Value season_value(const Window& window)
{
    return window.limited ? (window.number > 0 ? Value(window.number) : Value("beta")) : Value("all");
}

// ---- bans ---------------------------------------------------------------

struct BanRow {
    unsigned long long id = 0;
    unsigned long long steamId = 0;
    std::string reason;
    std::string scope;
    unsigned long long bannedBy = 0;
    long long createdAt = 0;
    long long expiresAt = 0;
    long long liftedAt = 0;
};

const char* const kBanColumns = "ban_id, steam_id, reason, scope, banned_by, created_at, expires_at, lifted_at";

BanRow ban_from_row(const DbRow& row)
{
    BanRow ban;
    if (row.columns.size() < 8) {
        return ban;
    }
    ban.id = static_cast<unsigned long long>(ll_of(row.columns[0]));
    ban.steamId = static_cast<unsigned long long>(ll_of(row.columns[1]));
    ban.reason = text_of(row.columns[2]);
    ban.scope = text_of(row.columns[3]);
    ban.bannedBy = static_cast<unsigned long long>(ll_of(row.columns[4]));
    ban.createdAt = ll_of(row.columns[5]);
    ban.expiresAt = ll_of(row.columns[6]);
    ban.liftedAt = ll_of(row.columns[7]);
    return ban;
}

bool contains_any(const std::string& text, std::initializer_list<const char*> words)
{
    for (const char* word : words) {
        if (text.find(word) != std::string::npos) {
            return true;
        }
    }
    return false;
}

// True when the reason starts with "anti-cheat", for a ban your own anti-cheat made.
bool anti_cheat_reason(const std::string& reasonLower)
{
    return reasonLower.rfind("anti-cheat", 0) == 0 || reasonLower.rfind("anticheat", 0) == 0;
}

// What kind of ban it was, read from its reason. The reason itself is staff's
// own words and is never sent.
std::string ban_type(const BanRow& ban)
{
    const std::string reason = lower(ban.reason);
    if (contains_any(reason, {"dodg", "evasion", "evading", "evade"})) {
        return "ban-evasion";
    }
    if (anti_cheat_reason(reason) ||
        contains_any(reason, {"cheat", "hack", "aimbot", "aim bot", "wallhack", "wall hack", "walls", "esp",
                              "trigger", "spinbot", "injector", "macro", "scripting"})) {
        return "cheating";
    }
    if (contains_any(reason, {"smurf", "alt account", "second account"})) {
        return "smurfing";
    }
    if (contains_any(reason, {"grief", "team kill", "teamkill", "team damage", "troll", "sabotag", "throwing"})) {
        return "griefing";
    }
    if (contains_any(reason, {"toxic", "abuse", "racis", "harass", "slur", "threat", "insult", "spam", "hate",
                              "homophob", "offensive"})) {
        return "toxicity";
    }
    if (contains_any(reason, {"abandon", "afk", "leav", "no show", "no-show", "quit"})) {
        return "match-abandon";
    }
    return "other";
}

std::string decided_by(const BanRow& ban)
{
    if (anti_cheat_reason(lower(ban.reason))) {
        return "anti-cheat";
    }
    return ban.bannedBy != 0 ? "staff" : "automatic";
}

bool ban_active(const BanRow& ban, long long now)
{
    return ban.liftedAt == 0 && (ban.expiresAt == 0 || ban.expiresAt > now);
}

Value ban_json(const BanRow& ban, long long now)
{
    Value out = Value::object();
    out.set("banId", std::to_string(ban.id));
    out.set("type", ban_type(ban));
    out.set("decidedBy", decided_by(ban));
    out.set("scope", ban.scope.empty() ? std::string("all") : ban.scope);
    out.set("startedAt", ban.createdAt);
    out.set("endsAt", ban.expiresAt > 0 ? Value(ban.expiresAt) : Value());
    out.set("liftedAt", ban.liftedAt > 0 ? Value(ban.liftedAt) : Value());
    out.set("active", ban_active(ban, now));
    return out;
}

// ---- the skill ratings (a copy of skillRatings in ui/src/analysis.ts) -----

using Counts = std::map<std::string, double>;
using Averages = std::map<std::string, double>;

struct SkillLine {
    double floor;
    double pro;
    double weight;
    std::function<std::optional<double>(const Averages&, const Counts&)> read;
};

double count_of(const Counts& counts, const char* key)
{
    const auto found = counts.find(key);
    return found == counts.end() || !std::isfinite(found->second) ? 0.0 : found->second;
}

SkillLine metric_line(const char* key, double floor, double pro, double weight)
{
    const std::string name = key;
    return {floor, pro, weight, [name](const Averages& you, const Counts&) -> std::optional<double> {
                const auto found = you.find(name);
                if (found == you.end()) return std::nullopt;
                return found->second;
            }};
}

SkillLine share_line(const char* a, const char* b, double least, double floor, double pro, double weight)
{
    const std::string top = a;
    const std::string bottom = b;
    return {floor, pro, weight, [top, bottom, least](const Averages&, const Counts& counts) -> std::optional<double> {
                const double under = count_of(counts, bottom.c_str());
                if (under < least) return std::nullopt;
                return count_of(counts, top.c_str()) * 100.0 / under;
            }};
}

// Turns a number into a score by comparing it with everybody's.
Value rate(const std::vector<SkillLine>& lines, const Averages& you, const Counts& counts, bool enough)
{
    double total = 0;
    double all = 0;
    double had = 0;
    for (const SkillLine& line : lines) {
        all += line.weight;
        const std::optional<double> value = line.read(you, counts);
        if (!value || !std::isfinite(*value)) {
            continue;
        }
        const double score = std::max(0.0, std::min(1.0, (*value - line.floor) / (line.pro - line.floor))) * 100.0;
        total += score * line.weight;
        had += line.weight;
    }
    if (!enough || had < all * 0.5 || had <= 0) {
        return Value();
    }
    return Value(static_cast<long long>(std::llround(total / had)));
}

// The skill scores of a player.
Value skill_ratings(const Averages& you, const Counts& counts)
{
    const bool enough = count_of(counts, "rounds") >= kStyleMinRounds;
    Value out = Value::object();
    out.set("aim", rate({metric_line("spottedAccuracy", 22, 46, 0.2), metric_line("headAccuracy", 6, 21, 0.2),
                         metric_line("crosshairDegrees", 12, 3.8, 0.2), metric_line("counterStrafe", 30, 72, 0.15),
                         metric_line("reactionMs", 420, 155, 0.15), metric_line("sprayAccuracy", 6, 19, 0.1)},
                        you, counts, enough));
    const SkillLine grenades{0.8, 2.4, 0.15, [](const Averages&, const Counts& c) -> std::optional<double> {
                                 const double rounds = count_of(c, "rounds");
                                 if (rounds <= 0) return std::nullopt;
                                 return (count_of(c, "flashesThrown") + count_of(c, "smokesThrown") +
                                         count_of(c, "heThrown") + count_of(c, "firesThrown")) /
                                        rounds;
                             }};
    out.set("utility", rate({metric_line("enemiesPerFlash", 0.15, 0.65, 0.2), metric_line("blindPerFlash", 0.4, 2.1, 0.15),
                             metric_line("damagePerHe", 1, 12, 0.15), metric_line("utilityAdr", 0.5, 6, 0.15), grenades,
                             metric_line("teamPerFlash", 0.6, 0.15, 0.1), metric_line("unusedUtility", 500, 190, 0.1)},
                            you, counts, enough));
    out.set("positioning", rate({share_line("survived", "rounds", 1, 15, 41, 0.45),
                                 share_line("openingDeaths", "rounds", 1, 20, 7, 0.35),
                                 share_line("isolatedDeaths", "deaths", 10, 20, 2.5, 0.2)},
                                you, counts, enough));
    out.set("trading", rate({share_line("tradeKills", "tradeChances", 8, 5, 21, 0.6),
                             share_line("tradedDeaths", "tradeableDeaths", 8, 10, 33, 0.4)},
                            you, counts, enough));
    const SkillLine openingWins{35, 60, 0.7, [](const Averages&, const Counts& c) -> std::optional<double> {
                                    const double duels = count_of(c, "openingKills") + count_of(c, "openingDeaths");
                                    if (duels < 8) return std::nullopt;
                                    return count_of(c, "openingKills") * 100.0 / duels;
                                }};
    const SkillLine openingKills{0.03, 0.13, 0.3, [](const Averages&, const Counts& c) -> std::optional<double> {
                                     const double rounds = count_of(c, "rounds");
                                     if (rounds <= 0) return std::nullopt;
                                     return count_of(c, "openingKills") / rounds;
                                 }};
    out.set("openingDuels", rate({openingWins, openingKills}, you, counts, enough));

    // Clutches: those won, against how many a top player would win from the
    // very same situations.
    static const double kPro[] = {0.7, 0.25, 0.11, 0.04, 0.01};
    static const double kFloor[] = {0.3, 0.05, 0.01, 0, 0};
    double tried = 0;
    double won = 0;
    double expected = 0;
    double least = 0;
    for (int n = 1; n <= 5; ++n) {
        const double tries = count_of(counts, ("c" + std::to_string(n) + "N").c_str());
        const double wins = count_of(counts, ("c" + std::to_string(n) + "W").c_str());
        tried += tries;
        won += wins;
        expected += tries * kPro[n - 1];
        least += tries * kFloor[n - 1];
    }
    if (enough && tried >= 4 && expected > least) {
        out.set("clutches", static_cast<long long>(
                                std::llround(std::max(0.0, std::min(1.0, (won - least) / (expected - least))) * 100.0)));
    } else {
        out.set("clutches", Value());
    }
    return out;
}

}  // namespace

// ---------------------------------------------------------------------------
// Set up
// ---------------------------------------------------------------------------

void PartnerService::set_logger(std::function<void(const std::string&)> logger)
{
    std::lock_guard<std::mutex> lock(mutex_);
    logger_ = std::move(logger);
}

void PartnerService::log(const std::string& line) const
{
    if (logger_) {
        logger_("[partner] " + line);
    }
}

long long PartnerService::now() const
{
    return testNow_ != 0 ? testNow_ : static_cast<long long>(std::time(nullptr));
}

// Reads the settings.
void PartnerService::configure(const std::filesystem::path& configDirectory)
{
    std::lock_guard<std::mutex> lock(mutex_);
    configFile_ = configDirectory / "csgo_project_partners.cfg";
    fromFile_ = true;
    std::error_code ignored;
    if (!std::filesystem::exists(configFile_, ignored)) {
        std::ofstream out(configFile_, std::ios::binary);
        if (out) {
            out << "# The partner API (for sites such as cstracker.gg). Read every 30 seconds,\n"
                   "# so changes here work without restarting the host.\n"
                   "#\n"
                   "# enabled=0 switches the partner API off.\n"
                   "# public_url is the host's HTTPS address, used for the match share links.\n"
                   "# per_minute and per_day are how many requests each key may make.\n"
                   "#\n"
                   "# One line per partner: key.<name>=<their key>. The name is only for you\n"
                   "# (letters, numbers and dashes). To give a new partner a key, add a line\n"
                   "# with new as the key, for example  key.othersite=new  and the host puts a\n"
                   "# fresh key there within a minute. Send that key to the partner privately.\n"
                   "# To cancel a key, delete its line.\n"
                   "enabled=1\n"
                   "public_url=https://api.example.com\n"
                   "per_minute=60\n"
                   "per_day=20000\n"
                   "key.cstracker=new\n"
                   "key.test=new\n";
        }
    }
    databaseSettings_ = load_database_settings(configDirectory / "csgo_project_db.cfg");
    load_file();
}

void PartnerService::configure_for_tests(const Settings& settings, const DatabaseSettings& database)
{
    std::lock_guard<std::mutex> lock(mutex_);
    settings_ = settings;
    databaseSettings_ = database;
    fromFile_ = false;
}

// Reads the keys other websites use to ask us.
void PartnerService::load_file()
{
    std::ifstream in(configFile_, std::ios::binary);
    if (!in) {
        log("could not read " + configFile_.string());
        return;
    }
    Settings settings;
    std::vector<std::string> lines;
    std::string line;
    bool madeKeys = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        std::string clean = trim(line);
        const std::size_t eq = clean.find('=');
        if (!clean.empty() && clean[0] != '#' && eq != std::string::npos) {
            const std::string key = lower(trim(clean.substr(0, eq)));
            std::string value = trim(clean.substr(eq + 1));
            if (key == "enabled") {
                settings.enabled = value != "0" && lower(value) != "false" && lower(value) != "no";
            } else if (key == "public_url" && value.rfind("http", 0) == 0) {
                while (!value.empty() && value.back() == '/') {
                    value.pop_back();
                }
                settings.publicUrl = value;
            } else if (key == "per_minute") {
                const long long n = std::strtoll(value.c_str(), nullptr, 10);
                if (n >= 1 && n <= 100000) settings.perMinute = static_cast<int>(n);
            } else if (key == "per_day") {
                const long long n = std::strtoll(value.c_str(), nullptr, 10);
                if (n >= 1 && n <= 100000000) settings.perDay = static_cast<int>(n);
            } else if (key.rfind("key.", 0) == 0 && key.size() > 4 && key.size() <= 44) {
                const std::string name = key.substr(4);
                const bool cleanName = std::all_of(name.begin(), name.end(), [](unsigned char c) {
                    return std::isalnum(c) || c == '-' || c == '_' || c == '.';
                });
                if (cleanName) {
                    if (lower(value) == "new") {
                        value = random_key();
                        line = "key." + name + "=" + value;
                        madeKeys = true;
                        log("made a new key for partner " + name);
                    }
                    if (value.size() >= 24 && value.size() <= 200) {
                        settings.keys[name] = value;
                    } else {
                        log("the key for partner " + name + " is too short and is not used");
                    }
                }
            }
        }
        lines.push_back(line);
    }
    in.close();
    if (madeKeys) {
        const std::filesystem::path temp = configFile_.string() + ".tmp";
        {
            std::ofstream out(temp, std::ios::binary | std::ios::trunc);
            for (const std::string& kept : lines) {
                out << kept << "\r\n";
            }
        }
        std::error_code ec;
        std::filesystem::rename(temp, configFile_, ec);
        if (ec) {
            log("could not save the new keys: " + ec.message());
        }
    }
    std::error_code ec;
    configWritten_ = std::filesystem::last_write_time(configFile_, ec);
    settings_ = settings;
}

void PartnerService::reload_if_changed()
{
    if (!fromFile_) {
        return;
    }
    const long long t = now();
    if (t - lastConfigCheck_ < kConfigCheckSeconds && t >= lastConfigCheck_) {
        return;
    }
    lastConfigCheck_ = t;
    std::error_code ec;
    const auto written = std::filesystem::last_write_time(configFile_, ec);
    if (!ec && written != configWritten_) {
        load_file();
    }
}

bool PartnerService::ensure_connected(std::string& errorOut)
{
    if (!databaseSettings_.enabled) {
        errorOut = "no database is set up for this host";
        return false;
    }
    if (database_.is_connected()) {
        return true;
    }
    if (!database_.connect(databaseSettings_)) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// The routes
// ---------------------------------------------------------------------------

namespace {

struct Context {
    DatabaseManager& db;
    long long now;
    std::string publicUrl;
    std::function<void(const std::string&)> log;
    bool failed = false;  // a query that should never fail did

    bool query(const std::string& sql, const std::vector<DbValue>& params, std::vector<DbRow>& rows)
    {
        rows.clear();
        if (db.query(sql, params, rows)) {
            return true;
        }
        failed = true;
        log("query failed: " + db.last_error());
        return false;
    }
    // For tables an older host may not have yet: a failure is just "none".
    bool soft_query(const std::string& sql, const std::vector<DbValue>& params, std::vector<DbRow>& rows)
    {
        rows.clear();
        return db.query(sql, params, rows);
    }
};

std::vector<BanRow> load_bans(Context& c, unsigned long long steamId)
{
    std::vector<BanRow> bans;
    std::vector<DbRow> rows;
    if (c.query(std::string("SELECT ") + kBanColumns +
                    " FROM player_bans WHERE steam_id = ? ORDER BY created_at DESC, ban_id DESC",
                {steamId}, rows)) {
        for (const DbRow& row : rows) {
            bans.push_back(ban_from_row(row));
        }
    }
    return bans;
}

// Which of these players are banned now.
std::set<unsigned long long> banned_now(Context& c, const std::vector<unsigned long long>& ids)
{
    std::set<unsigned long long> out;
    if (ids.empty()) {
        return out;
    }
    std::vector<DbValue> params;
    for (const unsigned long long id : ids) {
        params.emplace_back(id);
    }
    params.emplace_back(c.now);
    std::vector<DbRow> rows;
    if (c.query("SELECT DISTINCT steam_id FROM player_bans WHERE steam_id IN (" + placeholders(ids.size()) +
                    ") AND lifted_at = 0 AND (expires_at = 0 OR expires_at > ?)",
                params, rows)) {
        for (const DbRow& row : rows) {
            if (!row.columns.empty()) {
                out.insert(static_cast<unsigned long long>(ll_of(row.columns[0])));
            }
        }
    }
    return out;
}

// A player's rank.
Value rank_block(Context& c, unsigned long long steamId, bool wingman, const SeasonWindow& season)
{
    std::vector<DbRow> rows;
    c.query(std::string("SELECT skill_rating, placement_matches_played FROM ") +
                (wingman ? "player_elo_wingman" : "player_elo") + " WHERE steam_id = ?",
            {steamId}, rows);
    const bool placed = !rows.empty() && rows[0].columns.size() >= 2;
    const long long played = placed ? ll_of(rows[0].columns[1]) : 0;
    const long long rating = placed ? ll_of(rows[0].columns[0]) : 0;
    const bool visible = placed && played >= kPlacementMatches;
    Value out = Value::object();
    out.set("ratingVisible", visible);
    out.set("rating", visible ? Value(rating) : Value());
    out.set("rankTier", visible ? Value(rank_tier_for_rating(static_cast<int>(rating))) : Value());
    if (visible) {
        long long peak = rating;
        std::vector<DbRow> peakRows;
        if (c.query("SELECT MAX(elo_after) FROM elo_history WHERE steam_id = ? AND mode = ? AND was_placement_match = 0"
                    " AND timestamp >= ? AND timestamp < ?",
                    {steamId, std::string(wingman ? "wingman" : "competitive"),
                     static_cast<long long>(season.startsAt), static_cast<long long>(season.endsAt)},
                    peakRows) &&
            !peakRows.empty() && !peakRows[0].columns.empty() && has(peakRows[0].columns[0])) {
            peak = std::max(peak, ll_of(peakRows[0].columns[0]));
        }
        out.set("seasonPeakRating", peak);
        out.set("seasonPeakTier", rank_tier_for_rating(static_cast<int>(peak)));
    } else {
        out.set("seasonPeakRating", Value());
        out.set("seasonPeakTier", Value());
    }
    out.set("placementMatchesPlayed", std::min(played, kPlacementMatches));
    out.set("placementMatchesRequired", kPlacementMatches);
    return out;
}

// 25 Dec 2026: is this team season one of the new league? The same test as the
// host's (TeamService::old_league_season_locked): the season id the admin set
// as the first new one, else its start against the new league's start.
bool new_league_season(Context& c, long long seasonId, long long startsAt)
{
    std::vector<DbRow> first;
    if (c.soft_query("SELECT config_value FROM team_config WHERE config_key = 'new_league_first_season_id'", {}, first) &&
        !first.empty() && !first[0].columns.empty() && has(first[0].columns[0])) {
        const long long firstId = std::atoll(text_of(first[0].columns[0]).c_str());
        if (firstId != 0) {
            return seasonId >= firstId;
        }
    }
    std::map<int, SeasonWindow> stored;
    std::vector<DbRow> windows;
    if (c.soft_query("SELECT season_number, starts_at, ends_at FROM shop_seasons WHERE season_number >= ?",
                     {static_cast<long long>(league_season::kFirstNormalSeason - 1)}, windows)) {
        for (const DbRow& row : windows) {
            if (row.columns.size() < 3) continue;
            SeasonWindow window;
            window.number = static_cast<int>(ll_of(row.columns[0]));
            window.startsAt = static_cast<std::time_t>(ll_of(row.columns[1]));
            window.endsAt = static_cast<std::time_t>(ll_of(row.columns[2]));
            stored[window.number] = window;
        }
    }
    return startsAt >= league_season::new_league_start(stored);
}

// A player's league points.
Value league_block(Context& c, unsigned long long steamId)
{
    std::vector<DbRow> rows;
    if (!c.soft_query("SELECT t.team_id, t.name, t.tag FROM team_members m JOIN teams t ON t.team_id = m.team_id"
                      " WHERE m.steam_id = ? AND t.disbanded_at = 0 LIMIT 1",
                      {steamId}, rows) ||
        rows.empty() || rows[0].columns.size() < 3) {
        return Value();
    }
    const long long teamId = ll_of(rows[0].columns[0]);
    Value out = Value::object();
    out.set("teamId", std::to_string(teamId));
    out.set("teamName", text_of(rows[0].columns[1]));
    out.set("teamTag", text_of(rows[0].columns[2]));
    out.set("seasonPoints", Value());
    std::vector<DbRow> season;
    if (!c.soft_query("SELECT season_id, starts_at FROM team_seasons WHERE status = 'running'"
                      " ORDER BY season_id DESC LIMIT 1",
                      {}, season) ||
        season.empty() || season[0].columns.size() < 2) {
        return out;
    }
    const long long seasonId = ll_of(season[0].columns[0]);
    std::vector<DbRow> points;
    if (new_league_season(c, seasonId, ll_of(season[0].columns[1]))) {
        // A new league season: its points are the league points of the matches
        // that counted. The old table stays as it was and is not read.
        if (c.soft_query("SELECT COALESCE(SUM(points), 0) FROM league_scores"
                         " WHERE team_id = ? AND team_season_id = ? AND scored = 1",
                         {teamId, seasonId}, points) &&
            !points.empty() && !points[0].columns.empty() && has(points[0].columns[0])) {
            out.set("seasonPoints", ll_of(points[0].columns[0]));
        }
        return out;
    }
    if (c.soft_query("SELECT points FROM team_season_points WHERE team_id = ? AND team_season_id = ?",
                     {teamId, seasonId}, points) &&
        !points.empty() && !points[0].columns.empty() && has(points[0].columns[0])) {
        out.set("seasonPoints", ll_of(points[0].columns[0]));
    }
    return out;
}

// One player's profile. False when no such account (out untouched).
bool build_player(Context& c, unsigned long long steamId, Value& out)
{
    std::vector<DbRow> rows;
    if (!c.query("SELECT display_name, persona_name, created_at FROM players WHERE steam_id = ?", {steamId}, rows) ||
        rows.empty() || rows[0].columns.size() < 3) {
        return false;
    }
    const DbRow& player = rows[0];
    out = Value::object();
    out.set("steamId", std::to_string(steamId));
    out.set("displayName", shown_name(player.columns[0], player.columns[1], steamId));
    out.set("nameChosen", !trim(text_of(player.columns[0])).empty());
    out.set("joinedAt", ll_of(player.columns[2]) > 0 ? Value(ll_of(player.columns[2])) : Value());

    std::vector<DbRow> last;
    c.query("SELECT MAX(timestamp) FROM elo_history WHERE steam_id = ?", {steamId}, last);
    out.set("lastMatchAt", !last.empty() && !last[0].columns.empty() && has(last[0].columns[0]) &&
                                   ll_of(last[0].columns[0]) > 0
                               ? Value(ll_of(last[0].columns[0]))
                               : Value());

    std::vector<DbRow> progress;
    if (c.soft_query("SELECT level, prestige FROM player_progress WHERE steam_id = ?", {steamId}, progress) &&
        !progress.empty() && progress[0].columns.size() >= 2) {
        out.set("level", ll_of(progress[0].columns[0], 1));
        out.set("prestige", ll_of(progress[0].columns[1]));
    } else {
        out.set("level", 1);
        out.set("prestige", 0);
    }

    std::vector<DbRow> commends;
    if (c.soft_query("SELECT COUNT(*) FROM player_commends WHERE to_steam_id = ?", {steamId}, commends) &&
        !commends.empty() && !commends[0].columns.empty()) {
        out.set("commends", ll_of(commends[0].columns[0]));
    } else {
        out.set("commends", 0);
    }

    const SeasonWindow season = season_for(static_cast<std::time_t>(c.now));
    Value ranks = Value::object();
    ranks.set("competitive", rank_block(c, steamId, false, season));
    ranks.set("wingman", rank_block(c, steamId, true, season));
    out.set("ranks", ranks);
    out.set("league", league_block(c, steamId));
    out.set("season", season_json(season));

    const std::vector<BanRow> bans = load_bans(c, steamId);
    Value ban = Value::object();
    const BanRow* active = nullptr;
    long long past = 0;
    for (const BanRow& row : bans) {
        if (ban_active(row, c.now)) {
            if (!active) {
                active = &row;
            }
        } else {
            ++past;
        }
    }
    ban.set("banned", active != nullptr);
    ban.set("activeBan", active ? ban_json(*active, c.now) : Value());
    ban.set("pastBans", past);
    out.set("ban", ban);
    return true;
}

PartnerReply route_player(Context& c, const std::string& idText)
{
    const unsigned long long steamId = parse_steam_id(idText);
    if (steamId == 0) {
        return error_reply(400, "bad_steam_id", "That is not a Steam ID we can read. Send a Steam64 ID such as 76561198012345678.");
    }
    Value player;
    const bool found = build_player(c, steamId, player);
    if (c.failed) {
        return busy_reply();
    }
    if (!found) {
        return error_reply(404, "player_not_found", "No CS:GO Project account is linked to that Steam ID.");
    }
    Value body = Value::object();
    body.set("ok", true);
    body.set("player", player);
    return json_reply(200, body, "private, max-age=60");
}

// Answers: several players at once.
PartnerReply route_players(Context& c, const std::map<std::string, std::string>& query)
{
    const auto found = query.find("steamids");
    if (found == query.end() || found->second.empty()) {
        return error_reply(400, "bad_setting", "Send steamIds, a list of up to 25 Steam IDs separated by commas.");
    }
    std::vector<std::string> asked;
    for (const std::string& part : split(found->second, ',')) {
        if (!trim(part).empty()) {
            asked.push_back(trim(part));
        }
    }
    if (asked.empty() || asked.size() > kMaxBatch) {
        return error_reply(400, "bad_setting", "Send between 1 and 25 Steam IDs.");
    }
    Value players = Value::array();
    Value notFound = Value::array();
    std::set<unsigned long long> seen;
    for (const std::string& text : asked) {
        const unsigned long long steamId = parse_steam_id(text);
        if (steamId == 0) {
            return error_reply(400, "bad_steam_id", "\"" + text.substr(0, 40) + "\" is not a Steam ID we can read.");
        }
        if (!seen.insert(steamId).second) {
            continue;
        }
        Value player;
        if (build_player(c, steamId, player)) {
            players.push_back(player);
        } else {
            notFound.push_back(std::to_string(steamId));
        }
        if (c.failed) {
            return busy_reply();
        }
    }
    Value body = Value::object();
    body.set("ok", true);
    body.set("players", players);
    body.set("notFound", notFound);
    return json_reply(200, body, "private, max-age=60");
}

bool player_exists(Context& c, unsigned long long steamId)
{
    std::vector<DbRow> rows;
    return c.query("SELECT 1 FROM players WHERE steam_id = ?", {steamId}, rows) && !rows.empty();
}

// Answers: a player's stats.
PartnerReply route_stats(Context& c, const std::string& idText, const std::map<std::string, std::string>& query)
{
    const unsigned long long steamId = parse_steam_id(idText);
    if (steamId == 0) {
        return error_reply(400, "bad_steam_id", "That is not a Steam ID we can read.");
    }
    const std::string modeText = lower(query.count("mode") ? query.at("mode") : std::string("5v5"));
    if (modeText != "5v5" && modeText != "wingman") {
        return error_reply(400, "bad_setting", "mode must be 5v5 or wingman.");
    }
    const bool wingman = modeText == "wingman";
    Window window;
    if (!parse_season(query.count("season") ? query.at("season") : std::string(), "current", true, c.now, window)) {
        return error_reply(400, "bad_setting", "season must be current, all, or a season number that has started.");
    }
    if (!player_exists(c, steamId)) {
        return c.failed ? busy_reply()
                        : error_reply(404, "player_not_found", "No CS:GO Project account is linked to that Steam ID.");
    }

    const std::string eloMode = wingman ? " AND mode IN ('wingman', 'cup_wingman')" : " AND mode NOT IN ('wingman', 'cup_wingman')";
    const std::string eloWindow = window.limited ? " AND timestamp >= ? AND timestamp < ?" : "";
    std::vector<DbValue> eloParams = {steamId};
    if (window.limited) {
        eloParams.emplace_back(window.from);
        eloParams.emplace_back(window.to);
    }

    // Totals, from every finished map.
    std::vector<DbRow> rows;
    c.query("SELECT COUNT(*), "
            "SUM(CASE WHEN rounds_won > rounds_lost THEN 1 ELSE 0 END), "
            "SUM(CASE WHEN rounds_won < rounds_lost THEN 1 ELSE 0 END), "
            "SUM(CASE WHEN rounds_won = rounds_lost THEN 1 ELSE 0 END), "
            "COALESCE(SUM(rounds_won + rounds_lost), 0), COALESCE(SUM(kills), 0), COALESCE(SUM(deaths), 0), "
            "COALESCE(SUM(headshots), 0), COALESCE(SUM(damage), 0), COALESCE(SUM(mvps), 0), "
            "COALESCE(SUM(disconnected), 0), SUM(CASE WHEN headshots > 0 THEN 1 ELSE 0 END) "
            "FROM elo_history WHERE steam_id = ?" + eloWindow + eloMode,
            eloParams, rows);
    if (c.failed) {
        return busy_reply();
    }
    Value totals = Value::object();
    {
        const DbRow empty;
        const DbRow& r = rows.empty() ? empty : rows[0];
        const auto n = [&r](std::size_t i) { return i < r.columns.size() ? ll_of(r.columns[i]) : 0LL; };
        const long long matches = n(0), wins = n(1), losses = n(2), ties = n(3), rounds = n(4), kills = n(5),
                        deaths = n(6), headshots = n(7), damage = n(8), mvps = n(9), disconnects = n(10),
                        headshotMatches = n(11);
        totals.set("matches", matches);
        totals.set("wins", wins);
        totals.set("losses", losses);
        totals.set("ties", ties);
        totals.set("winRate", matches > 0 ? Value(round_to(wins * 100.0 / matches, 1)) : Value());
        totals.set("roundsPlayed", rounds);
        totals.set("kills", kills);
        totals.set("deaths", deaths);
        totals.set("kd", matches > 0 ? Value(round_to(deaths > 0 ? static_cast<double>(kills) / deaths
                                                                  : static_cast<double>(kills),
                                                      2))
                                     : Value());
        totals.set("headshots", headshots);
        totals.set("headshotPct",
                   headshotMatches > 0 && kills > 0 ? Value(round_to(headshots * 100.0 / kills, 1)) : Value());
        totals.set("damage", damage);
        totals.set("adr", rounds > 0 ? Value(round_to(static_cast<double>(damage) / rounds, 1)) : Value());
        totals.set("mvps", mvps);
        totals.set("disconnects", disconnects);
    }

    // Averages from the match recordings.
    const long long analysisMode = wingman ? 2 : 1;
    const std::string aWindow = window.limited ? " AND created_at >= ? AND created_at < ?" : "";
    std::vector<DbValue> aParams = {steamId, analysisMode};
    if (window.limited) {
        aParams.emplace_back(window.from);
        aParams.emplace_back(window.to);
    }
    static const char* const kAvgNames[] = {
        "rating", "adr", "kast", "swing", "survivedPct", "headshotPct", "accuracy", "spottedAccuracy",
        "headAccuracy", "sprayAccuracy", "counterStrafe", "reactionMs", "crosshairDegrees", "enemiesPerFlash",
        "teamPerFlash", "blindPerFlash", "damagePerHe", "utilityAdr", "unusedUtility", "tradeKillPct",
        "tradedDeathPct", "openingAttemptPct", "openingWinPct", "clutchWinPct", "tRating", "ctRating", "tAdr", "ctAdr"};
    constexpr std::size_t kAvgCount = sizeof(kAvgNames) / sizeof(kAvgNames[0]);
    Averages you;
    long long analysedMaps = 0;
    std::vector<DbRow> avgRows;
    if (c.soft_query("SELECT COUNT(*), AVG(rating), AVG(adr), AVG(kast), AVG(swing), AVG(survived_pct), AVG(headshot_pct),"
                     " AVG(accuracy), AVG(spotted_accuracy), AVG(head_accuracy), AVG(spray_accuracy), AVG(counter_strafe),"
                     " AVG(reaction_ms), AVG(crosshair_degrees), AVG(enemies_per_flash), AVG(team_per_flash),"
                     " AVG(blind_per_flash), AVG(damage_per_he), AVG(utility_adr), AVG(unused_utility),"
                     " AVG(trade_kill_pct), AVG(traded_death_pct), AVG(opening_attempt_pct), AVG(opening_win_pct),"
                     " AVG(clutch_win_pct), AVG(t_rating), AVG(ct_rating), AVG(t_adr), AVG(ct_adr)"
                     " FROM match_analysis_player WHERE steam_id = ? AND mode = ?" + aWindow,
                     aParams, avgRows) &&
        !avgRows.empty() && avgRows[0].columns.size() == kAvgCount + 1) {
        analysedMaps = ll_of(avgRows[0].columns[0]);
        for (std::size_t i = 0; i < kAvgCount; ++i) {
            if (has(avgRows[0].columns[i + 1])) {
                const double value = dbl_of(avgRows[0].columns[i + 1]);
                if (std::isfinite(value)) {
                    you[kAvgNames[i]] = value;
                }
            }
        }
    }
    const auto avg = [&you](const char* name, int places) -> Value {
        const auto found = you.find(name);
        return found == you.end() ? Value() : Value(round_to(found->second, places));
    };
    Value analysed = Value::object();
    analysed.set("maps", analysedMaps);
    analysed.set("rating", avg("rating", 2));
    analysed.set("adr", avg("adr", 1));
    analysed.set("kast", avg("kast", 1));
    analysed.set("roundSwing", avg("swing", 2));
    analysed.set("survivedPct", avg("survivedPct", 1));
    Value aim = Value::object();
    aim.set("headshotPct", avg("headshotPct", 1));
    aim.set("accuracy", avg("accuracy", 1));
    aim.set("spottedAccuracy", avg("spottedAccuracy", 1));
    aim.set("headAccuracy", avg("headAccuracy", 1));
    aim.set("sprayAccuracy", avg("sprayAccuracy", 1));
    aim.set("counterStrafePct", avg("counterStrafe", 1));
    aim.set("reactionMs", avg("reactionMs", 0));
    aim.set("crosshairDegrees", avg("crosshairDegrees", 1));
    analysed.set("aim", aim);
    Value utility = Value::object();
    utility.set("enemiesPerFlash", avg("enemiesPerFlash", 2));
    utility.set("teammatesPerFlash", avg("teamPerFlash", 2));
    utility.set("blindSecondsPerFlash", avg("blindPerFlash", 2));
    utility.set("damagePerHe", avg("damagePerHe", 1));
    utility.set("utilityAdr", avg("utilityAdr", 1));
    utility.set("unusedUtilityOnDeath", avg("unusedUtility", 0));
    analysed.set("utility", utility);
    Value duels = Value::object();
    duels.set("tradeKillPct", avg("tradeKillPct", 1));
    duels.set("tradedDeathPct", avg("tradedDeathPct", 1));
    duels.set("openingAttemptPct", avg("openingAttemptPct", 1));
    duels.set("openingWinPct", avg("openingWinPct", 1));
    duels.set("clutchWinPct", avg("clutchWinPct", 1));
    analysed.set("duels", duels);
    Value sides = Value::object();
    sides.set("tRating", avg("tRating", 2));
    sides.set("ctRating", avg("ctRating", 2));
    sides.set("tAdr", avg("tAdr", 1));
    sides.set("ctAdr", avg("ctAdr", 1));
    analysed.set("sides", sides);

    // The counts behind the skill ratings, added up over the same maps.
    Counts counts;
    std::vector<DbRow> styleRows;
    const std::string sWindow = window.limited ? " AND s.created_at >= ? AND s.created_at < ?" : "";
    if (c.soft_query("SELECT s.figures FROM match_analysis_style s JOIN match_analysis_player mp"
                     " ON mp.match_key = s.match_key AND mp.steam_id = s.steam_id"
                     " WHERE s.steam_id = ? AND mp.mode = ? AND s.version > 0" + sWindow,
                     aParams, styleRows)) {
        for (const DbRow& row : styleRows) {
            if (row.columns.empty() || !has(row.columns[0])) {
                continue;
            }
            std::string parseError;
            const Value figures = json::parse(*row.columns[0], parseError);
            for (const Value::Member& member : figures.members()) {
                if (member.second.is_number() && std::isfinite(member.second.as_number())) {
                    counts[member.first] += member.second.as_number();
                }
            }
        }
    }

    // Map by map.
    Value byMap = Value::array();
    std::vector<DbRow> mapRows;
    c.query("SELECT map_name, COUNT(*), SUM(CASE WHEN rounds_won > rounds_lost THEN 1 ELSE 0 END)"
            " FROM elo_history WHERE steam_id = ?" + eloWindow + eloMode +
                " AND map_name <> '' GROUP BY map_name ORDER BY COUNT(*) DESC, map_name LIMIT 30",
            eloParams, mapRows);
    std::map<std::string, DbRow> mapAnalysis;
    std::vector<DbRow> mapAvg;
    if (c.soft_query("SELECT map, AVG(rating), AVG(t_rating), AVG(ct_rating), AVG(adr) FROM match_analysis_player"
                     " WHERE steam_id = ? AND mode = ?" + aWindow + " GROUP BY map",
                     aParams, mapAvg)) {
        for (const DbRow& row : mapAvg) {
            if (row.columns.size() == 5) {
                mapAnalysis[text_of(row.columns[0])] = row;
            }
        }
    }
    for (const DbRow& row : mapRows) {
        if (row.columns.size() < 3) {
            continue;
        }
        const std::string map = text_of(row.columns[0]);
        Value entry = Value::object();
        entry.set("map", map);
        entry.set("matches", ll_of(row.columns[1]));
        entry.set("wins", ll_of(row.columns[2]));
        const auto found = mapAnalysis.find(map);
        entry.set("rating", found != mapAnalysis.end() ? number_or_null(found->second.columns[1], 2) : Value());
        entry.set("tRating", found != mapAnalysis.end() ? number_or_null(found->second.columns[2], 2) : Value());
        entry.set("ctRating", found != mapAnalysis.end() ? number_or_null(found->second.columns[3], 2) : Value());
        entry.set("adr", found != mapAnalysis.end() ? number_or_null(found->second.columns[4], 1) : Value());
        byMap.push_back(entry);
    }
    if (c.failed) {
        return busy_reply();
    }

    Value body = Value::object();
    body.set("ok", true);
    body.set("steamId", std::to_string(steamId));
    body.set("mode", modeText);
    body.set("season", season_value(window));
    body.set("totals", totals);
    body.set("analysed", analysed);
    body.set("skillRatings", skill_ratings(you, counts));
    body.set("byMap", byMap);
    return json_reply(200, body, "private, max-age=300");
}

// The base of a match id: "<series>#m<map>" -> "<series>".
std::string series_of(const std::string& matchId)
{
    const std::size_t hash = matchId.find('#');
    return hash == std::string::npos ? matchId : matchId.substr(0, hash);
}

std::string share_url(const Context& c, const std::string& matchId)
{
    return c.publicUrl + "/v1/share/match?matchId=" + url_encode(matchId);
}

// Answers: a player's matches.
PartnerReply route_matches(Context& c, const std::string& idText, const std::map<std::string, std::string>& query)
{
    const unsigned long long steamId = parse_steam_id(idText);
    if (steamId == 0) {
        return error_reply(400, "bad_steam_id", "That is not a Steam ID we can read.");
    }
    const std::string modeText = lower(query.count("mode") ? query.at("mode") : std::string("all"));
    if (modeText != "5v5" && modeText != "wingman" && modeText != "all") {
        return error_reply(400, "bad_setting", "mode must be 5v5, wingman or all.");
    }
    Window window;
    if (!parse_season(query.count("season") ? query.at("season") : std::string(), "all", true, c.now, window)) {
        return error_reply(400, "bad_setting", "season must be current, all, or a season number that has started.");
    }
    long long limit = 20;
    if (query.count("limit")) {
        const std::string text = query.at("limit");
        if (!all_digits(text) || text.size() > 3 || std::atoi(text.c_str()) < 1 || std::atoi(text.c_str()) > 50) {
            return error_reply(400, "bad_setting", "limit must be between 1 and 50.");
        }
        limit = std::atoi(text.c_str());
    }
    bool hasCursor = false;
    long long cursorTime = 0;
    std::string cursorMatch;
    if (query.count("before") && !query.at("before").empty()) {
        const std::string text = query.at("before");
        const std::size_t dash = text.find('-');
        if (dash == std::string::npos || !all_digits(text.substr(0, dash)) || dash > 12 ||
            !from_hex(text.substr(dash + 1), cursorMatch)) {
            return error_reply(400, "bad_setting", "before must be the next value from the page before.");
        }
        cursorTime = std::strtoll(text.substr(0, dash).c_str(), nullptr, 10);
        hasCursor = true;
    }
    if (!player_exists(c, steamId)) {
        return c.failed ? busy_reply()
                        : error_reply(404, "player_not_found", "No CS:GO Project account is linked to that Steam ID.");
    }

    std::string sql =
        "SELECT match_id, map_name, mode, timestamp, rounds_won, rounds_lost, was_placement_match, disconnected,"
        " kills, deaths, headshots, damage, mvps, elo_before, elo_after, elo_delta FROM elo_history WHERE steam_id = ?";
    std::vector<DbValue> params = {steamId};
    if (modeText == "5v5") {
        sql += " AND mode NOT IN ('wingman', 'cup_wingman')";
    } else if (modeText == "wingman") {
        sql += " AND mode IN ('wingman', 'cup_wingman')";
    }
    if (window.limited) {
        sql += " AND timestamp >= ? AND timestamp < ?";
        params.emplace_back(window.from);
        params.emplace_back(window.to);
    }
    if (hasCursor) {
        sql += " AND (timestamp < ? OR (timestamp = ? AND match_id < ?))";
        params.emplace_back(cursorTime);
        params.emplace_back(cursorTime);
        params.emplace_back(cursorMatch);
    }
    sql += " ORDER BY timestamp DESC, match_id DESC LIMIT " + std::to_string(limit + 1);
    std::vector<DbRow> rows;
    if (!c.query(sql, params, rows)) {
        return busy_reply();
    }
    const bool more = static_cast<long long>(rows.size()) > limit;
    if (more) {
        rows.resize(static_cast<std::size_t>(limit));
    }

    // The recorded figures for these maps.
    std::map<std::string, DbRow> analysis;
    if (!rows.empty()) {
        std::vector<DbValue> keys = {steamId};
        for (const DbRow& row : rows) {
            keys.emplace_back(text_of(row.columns[0]));
        }
        std::vector<DbRow> aRows;
        if (c.soft_query("SELECT match_key, rating, kast FROM match_analysis_player WHERE steam_id = ? AND match_key IN (" +
                             placeholders(rows.size()) + ")",
                         keys, aRows)) {
            for (const DbRow& row : aRows) {
                if (row.columns.size() == 3) {
                    analysis[text_of(row.columns[0])] = row;
                }
            }
        }
    }

    Value matches = Value::array();
    std::string lastMatch;
    long long lastTime = 0;
    for (const DbRow& row : rows) {
        if (row.columns.size() < 16) {
            continue;
        }
        const std::string matchId = text_of(row.columns[0]);
        const std::string stored = text_of(row.columns[2]);
        const long long won = ll_of(row.columns[4]);
        const long long lost = ll_of(row.columns[5]);
        const bool placement = ll_of(row.columns[6]) != 0;
        const bool showRating = rated_mode(stored) && !placement;
        const long long rounds = won + lost;
        Value m = Value::object();
        m.set("matchId", matchId);
        m.set("seriesId", series_of(matchId));
        m.set("map", text_of(row.columns[1]));
        m.set("mode", mode_label(stored));
        m.set("playedAt", ll_of(row.columns[3]));
        m.set("result", won > lost ? "win" : won < lost ? "loss" : "tie");
        Value score = Value::object();
        score.set("team", won);
        score.set("enemy", lost);
        m.set("score", score);
        m.set("placement", placement);
        m.set("disconnected", ll_of(row.columns[7]) != 0);
        m.set("kills", ll_of(row.columns[8]));
        m.set("deaths", ll_of(row.columns[9]));
        m.set("headshots", ll_of(row.columns[10]));
        m.set("damage", ll_of(row.columns[11]));
        m.set("adr", rounds > 0 ? Value(round_to(static_cast<double>(ll_of(row.columns[11])) / rounds, 1)) : Value());
        m.set("mvps", ll_of(row.columns[12]));
        m.set("ratingBefore", showRating ? Value(ll_of(row.columns[13])) : Value());
        m.set("ratingAfter", showRating ? Value(ll_of(row.columns[14])) : Value());
        m.set("ratingChange", showRating ? Value(ll_of(row.columns[15])) : Value());
        const auto found = analysis.find(matchId);
        m.set("analysed", found != analysis.end());
        m.set("rating", found != analysis.end() ? number_or_null(found->second.columns[1], 2) : Value());
        m.set("kast", found != analysis.end() ? number_or_null(found->second.columns[2], 1) : Value());
        m.set("shareUrl", share_url(c, matchId));
        matches.push_back(m);
        lastMatch = matchId;
        lastTime = ll_of(row.columns[3]);
    }
    Value body = Value::object();
    body.set("ok", true);
    body.set("steamId", std::to_string(steamId));
    body.set("matches", matches);
    body.set("next", more ? Value(std::to_string(lastTime) + "-" + to_hex(lastMatch)) : Value());
    return json_reply(200, body, "private, max-age=60");
}

// Answers: one match.
PartnerReply route_match(Context& c, const std::string& matchId)
{
    if (matchId.empty() || matchId.size() > 190) {
        return error_reply(404, "match_not_found", "No match has that ID.");
    }
    std::vector<DbRow> rows;
    if (!c.query("SELECT h.steam_id, p.display_name, p.persona_name, h.kills, h.deaths, h.headshots, h.damage, h.mvps,"
                 " h.rounds_won, h.rounds_lost, h.disconnected, h.was_placement_match, h.elo_before, h.elo_delta,"
                 " h.map_name, h.mode, h.timestamp FROM elo_history h LEFT JOIN players p ON p.steam_id = h.steam_id"
                 " WHERE h.match_id = ?",
                 {matchId}, rows)) {
        return busy_reply();
    }
    if (rows.empty()) {
        return error_reply(404, "match_not_found", "No match has that ID.");
    }

    // The recorded figures, and the teams as the recording saw them.
    std::map<std::string, DbRow> analysis;
    std::vector<DbRow> aRows;
    if (c.soft_query("SELECT steam_id, rating, kast, opening_win_pct, trade_kill_pct, utility_adr FROM match_analysis_player"
                     " WHERE match_key = ?",
                     {matchId}, aRows)) {
        for (const DbRow& row : aRows) {
            if (row.columns.size() == 6) {
                analysis[text_of(row.columns[0])] = row;
            }
        }
    }
    std::map<std::string, int> teamOf;
    std::vector<long long> recordedScores;
    std::vector<DbRow> bodyRows;
    if (!analysis.empty() &&
        c.soft_query("SELECT body FROM match_analysis WHERE match_key = ?", {matchId}, bodyRows) && !bodyRows.empty() &&
        !bodyRows[0].columns.empty() && has(bodyRows[0].columns[0])) {
        std::string parseError;
        const Value root = json::parse(*bodyRows[0].columns[0], parseError);
        int index = 0;
        for (const Value& team : root["teams"].items()) {
            for (const Value& member : team["players"].items()) {
                teamOf[member.as_string()] = index;
            }
            recordedScores.push_back(team["score"].as_integer(0));
            ++index;
        }
    }

    std::vector<unsigned long long> ids;
    for (const DbRow& row : rows) {
        ids.push_back(static_cast<unsigned long long>(ll_of(row.columns[0])));
    }
    const std::set<unsigned long long> banned = banned_now(c, ids);

    // Every player in a recorded team: use the recording's teams. Otherwise
    // players with the same score line are one team (a draw can't be split).
    bool useRecorded = recordedScores.size() >= 2;
    for (const DbRow& row : rows) {
        if (teamOf.find(text_of(row.columns[0])) == teamOf.end()) {
            useRecorded = false;
        }
    }
    std::map<std::string, std::vector<const DbRow*>> groups;  // key -> players
    std::map<std::string, std::pair<long long, long long>> groupScore;
    for (const DbRow& row : rows) {
        const long long won = ll_of(row.columns[8]);
        const long long lost = ll_of(row.columns[9]);
        std::string key;
        if (useRecorded) {
            key = "t" + std::to_string(teamOf[text_of(row.columns[0])]);
        } else {
            key = std::to_string(won) + ":" + std::to_string(lost);
        }
        groups[key].push_back(&row);
        groupScore[key] = {won, lost};
    }
    const bool teamsKnown = groups.size() >= 2 || (groups.size() == 1 && groupScore.begin()->second.first !=
                                                                             groupScore.begin()->second.second);

    const DbRow& first = rows[0];
    const std::string stored = text_of(first.columns[15]);
    const bool rated = rated_mode(stored);
    Value teams = Value::array();
    std::vector<std::string> order;
    for (const auto& group : groups) {
        order.push_back(group.first);
    }
    std::sort(order.begin(), order.end(), [&groupScore](const std::string& a, const std::string& b) {
        return groupScore[a].first > groupScore[b].first;
    });
    for (const std::string& key : order) {
        const long long won = groupScore[key].first;
        const long long lost = groupScore[key].second;
        Value team = Value::object();
        team.set("score", won);
        team.set("result", won > lost ? "win" : won < lost ? "loss" : "tie");
        std::vector<std::pair<double, Value>> players;
        for (const DbRow* rowPtr : groups[key]) {
            const DbRow& row = *rowPtr;
            const unsigned long long steamId = static_cast<unsigned long long>(ll_of(row.columns[0]));
            const bool placement = ll_of(row.columns[11]) != 0;
            const long long rounds = ll_of(row.columns[8]) + ll_of(row.columns[9]);
            Value p = Value::object();
            p.set("steamId", std::to_string(steamId));
            p.set("displayName", shown_name(row.columns[1], row.columns[2], steamId));
            p.set("rankTier", rated && !placement ? Value(rank_tier_for_rating(static_cast<int>(ll_of(row.columns[12]))))
                                                  : Value());
            p.set("kills", ll_of(row.columns[3]));
            p.set("deaths", ll_of(row.columns[4]));
            p.set("headshots", ll_of(row.columns[5]));
            p.set("damage", ll_of(row.columns[6]));
            p.set("adr", rounds > 0 ? Value(round_to(static_cast<double>(ll_of(row.columns[6])) / rounds, 1)) : Value());
            p.set("mvps", ll_of(row.columns[7]));
            p.set("disconnected", ll_of(row.columns[10]) != 0);
            p.set("ratingChange", rated && !placement ? Value(ll_of(row.columns[13])) : Value());
            const auto found = analysis.find(std::to_string(steamId));
            const bool recorded = found != analysis.end();
            p.set("rating", recorded ? number_or_null(found->second.columns[1], 2) : Value());
            p.set("kast", recorded ? number_or_null(found->second.columns[2], 1) : Value());
            p.set("openingWinPct", recorded ? number_or_null(found->second.columns[3], 1) : Value());
            p.set("tradeKillPct", recorded ? number_or_null(found->second.columns[4], 1) : Value());
            p.set("utilityAdr", recorded ? number_or_null(found->second.columns[5], 1) : Value());
            p.set("banned", banned.count(steamId) > 0);
            const double sortKey = recorded && has(found->second.columns[1]) ? dbl_of(found->second.columns[1]) * 1000.0
                                                                             : static_cast<double>(ll_of(row.columns[3]));
            players.emplace_back(sortKey, p);
        }
        std::stable_sort(players.begin(), players.end(),
                         [](const std::pair<double, Value>& a, const std::pair<double, Value>& b) { return a.first > b.first; });
        Value list = Value::array();
        for (const auto& player : players) {
            list.push_back(player.second);
        }
        team.set("players", list);
        teams.push_back(team);
    }
    if (c.failed) {
        return busy_reply();
    }

    Value match = Value::object();
    match.set("matchId", matchId);
    match.set("seriesId", series_of(matchId));
    match.set("map", text_of(first.columns[14]));
    match.set("mode", mode_label(stored));
    match.set("playedAt", ll_of(first.columns[16]));
    match.set("rounds", ll_of(first.columns[8]) + ll_of(first.columns[9]));
    match.set("analysed", !analysis.empty());
    match.set("teamsKnown", teamsKnown);
    match.set("shareUrl", share_url(c, matchId));
    match.set("teams", teams);
    Value body = Value::object();
    body.set("ok", true);
    body.set("match", match);
    // A finished, recorded match no longer changes.
    return json_reply(200, body, analysis.empty() ? "private, max-age=120" : "private, max-age=86400");
}

// Answers: a player's bans.
PartnerReply route_player_bans(Context& c, const std::string& idText)
{
    const unsigned long long steamId = parse_steam_id(idText);
    if (steamId == 0) {
        return error_reply(400, "bad_steam_id", "That is not a Steam ID we can read.");
    }
    if (!player_exists(c, steamId)) {
        return c.failed ? busy_reply()
                        : error_reply(404, "player_not_found", "No CS:GO Project account is linked to that Steam ID.");
    }
    const std::vector<BanRow> bans = load_bans(c, steamId);
    if (c.failed) {
        return busy_reply();
    }
    Value list = Value::array();
    for (const BanRow& ban : bans) {
        list.push_back(ban_json(ban, c.now));
    }
    Value body = Value::object();
    body.set("ok", true);
    body.set("steamId", std::to_string(steamId));
    body.set("bans", list);
    return json_reply(200, body, "private, max-age=60");
}

struct BanChange {
    long long at = 0;
    unsigned long long banId = 0;
    int kind = 0;  // 1 banned, 2 lifted, 3 ended
    const BanRow* ban = nullptr;
};

bool change_after(const BanChange& change, long long at, unsigned long long banId, int kind)
{
    if (change.at != at) return change.at > at;
    if (change.banId != banId) return change.banId > banId;
    return change.kind > kind;
}

PartnerReply route_ban_feed(Context& c, const std::map<std::string, std::string>& query)
{
    // since: Unix seconds (everything after it), or the next value of the
    // page before ("<at>.<banId>.<kind>", everything after that change).
    long long sinceAt = 0;
    unsigned long long sinceBan = ~0ULL;
    int sinceKind = 9;
    if (query.count("since") && !query.at("since").empty()) {
        const std::vector<std::string> parts = split(query.at("since"), '.');
        if (parts.size() == 1 && all_digits(parts[0]) && parts[0].size() <= 12) {
            sinceAt = std::strtoll(parts[0].c_str(), nullptr, 10);
        } else if (parts.size() == 3 && all_digits(parts[0]) && all_digits(parts[1]) && all_digits(parts[2]) &&
                   parts[0].size() <= 12 && parts[1].size() <= 19 && parts[2].size() == 1) {
            sinceAt = std::strtoll(parts[0].c_str(), nullptr, 10);
            sinceBan = std::strtoull(parts[1].c_str(), nullptr, 10);
            sinceKind = std::atoi(parts[2].c_str());
        } else {
            return error_reply(400, "bad_setting", "since must be Unix seconds, or the next value from the page before.");
        }
    } else {
        sinceBan = 0;
        sinceKind = 0;
    }
    long long limit = 100;
    if (query.count("limit")) {
        const std::string text = query.at("limit");
        if (!all_digits(text) || text.size() > 3 || std::atoi(text.c_str()) < 1 || std::atoi(text.c_str()) > 500) {
            return error_reply(400, "bad_setting", "limit must be between 1 and 500.");
        }
        limit = std::atoi(text.c_str());
    }

    std::vector<DbRow> rows;
    if (!c.query(std::string("SELECT ") + kBanColumns +
                     " FROM player_bans WHERE created_at >= ? OR lifted_at >= ? OR (expires_at >= ? AND expires_at <= ?)"
                     " ORDER BY ban_id LIMIT 20000",
                 {sinceAt, sinceAt, sinceAt, c.now}, rows)) {
        return busy_reply();
    }
    std::vector<BanRow> bans;
    bans.reserve(rows.size());
    for (const DbRow& row : rows) {
        bans.push_back(ban_from_row(row));
    }

    std::vector<BanChange> changes;
    for (const BanRow& ban : bans) {
        changes.push_back({ban.createdAt, ban.id, 1, &ban});
        if (ban.liftedAt > 0) {
            changes.push_back({ban.liftedAt, ban.id, 2, &ban});
        }
        if (ban.expiresAt > 0 && ban.expiresAt <= c.now && (ban.liftedAt == 0 || ban.liftedAt > ban.expiresAt)) {
            changes.push_back({ban.expiresAt, ban.id, 3, &ban});
        }
    }
    std::vector<BanChange> wanted;
    for (const BanChange& change : changes) {
        if (change_after(change, sinceAt, sinceBan, sinceKind)) {
            wanted.push_back(change);
        }
    }
    std::sort(wanted.begin(), wanted.end(), [](const BanChange& a, const BanChange& b) {
        if (a.at != b.at) return a.at < b.at;
        if (a.banId != b.banId) return a.banId < b.banId;
        return a.kind < b.kind;
    });
    const bool more = static_cast<long long>(wanted.size()) > limit;
    if (more) {
        wanted.resize(static_cast<std::size_t>(limit));
    }
    Value list = Value::array();
    std::string next = query.count("since") && !query.at("since").empty() ? query.at("since") : std::string("0");
    for (const BanChange& change : wanted) {
        Value entry = Value::object();
        entry.set("change", change.kind == 1 ? "banned" : change.kind == 2 ? "lifted" : "ended");
        entry.set("at", change.at);
        entry.set("steamId", std::to_string(change.ban->steamId));
        entry.set("ban", ban_json(*change.ban, c.now));
        list.push_back(entry);
        next = std::to_string(change.at) + "." + std::to_string(change.banId) + "." + std::to_string(change.kind);
    }
    Value body = Value::object();
    body.set("ok", true);
    body.set("changes", list);
    body.set("next", next);
    body.set("more", more);
    return json_reply(200, body);
}

// Answers: the leaderboard, also of an old season.
PartnerReply route_leaderboard(Context& c, const std::map<std::string, std::string>& query)
{
    const std::string modeText = lower(query.count("mode") ? query.at("mode") : std::string("competitive"));
    if (modeText != "competitive" && modeText != "wingman") {
        return error_reply(400, "bad_setting", "mode must be competitive or wingman.");
    }
    const bool wingman = modeText == "wingman";
    Window window;
    if (!parse_season(query.count("season") ? query.at("season") : std::string(), "current", false, c.now, window)) {
        return error_reply(400, "bad_setting", "season must be current or a season number that has started.");
    }
    long long limit = 50;
    long long offset = 0;
    if (query.count("limit")) {
        const std::string text = query.at("limit");
        if (!all_digits(text) || text.size() > 3 || std::atoi(text.c_str()) < 1 || std::atoi(text.c_str()) > 100) {
            return error_reply(400, "bad_setting", "limit must be between 1 and 100.");
        }
        limit = std::atoi(text.c_str());
    }
    if (query.count("offset")) {
        const std::string text = query.at("offset");
        if (!all_digits(text) || text.size() > 5) {
            return error_reply(400, "bad_setting", "offset must be a number from 0 to 99999.");
        }
        offset = std::atoi(text.c_str());
    }
    const SeasonWindow current = season_for(static_cast<std::time_t>(c.now));
    const bool live = window.from == static_cast<long long>(current.startsAt);
    const std::string table = wingman ? "player_elo_wingman" : "player_elo";
    const std::string mode = wingman ? "wingman" : "competitive";
    const std::string notBanned = "NOT EXISTS (SELECT 1 FROM player_bans b WHERE b.steam_id = %ID% AND b.lifted_at = 0"
                                  " AND (b.expires_at = 0 OR b.expires_at > ?))";
    const auto with_id = [&notBanned](const std::string& column) {
        std::string out = notBanned;
        out.replace(out.find("%ID%"), 4, column);
        return out;
    };

    long long total = 0;
    std::vector<DbRow> rows;
    std::vector<DbRow> countRows;
    if (live) {
        c.query("SELECT COUNT(*) FROM " + table + " pe WHERE pe.placement_matches_played >= ? AND " +
                    with_id("pe.steam_id"),
                {kPlacementMatches, c.now}, countRows);
        c.query("SELECT pe.steam_id, pe.skill_rating, p.display_name, p.persona_name FROM " + table +
                    " pe LEFT JOIN players p ON p.steam_id = pe.steam_id WHERE pe.placement_matches_played >= ? AND " +
                    with_id("pe.steam_id") + " ORDER BY pe.skill_rating DESC, pe.steam_id ASC LIMIT " +
                    std::to_string(limit) + " OFFSET " + std::to_string(offset),
                {kPlacementMatches, c.now}, rows);
    } else {
        // A past season: where each player finished it, from their last
        // rated map inside it (nothing else keeps a season's final table).
        c.query("SELECT COUNT(DISTINCT h.steam_id) FROM elo_history h WHERE h.timestamp >= ? AND h.timestamp < ?"
                " AND h.mode = ? AND h.was_placement_match = 0 AND " + with_id("h.steam_id"),
                {window.from, window.to, mode, c.now}, countRows);
        c.query("SELECT h.steam_id, CAST(SUBSTRING_INDEX(GROUP_CONCAT(h.elo_after ORDER BY h.timestamp DESC,"
                " h.match_id DESC), ',', 1) AS SIGNED) AS final_rating, p.display_name, p.persona_name"
                " FROM elo_history h LEFT JOIN players p ON p.steam_id = h.steam_id"
                " WHERE h.timestamp >= ? AND h.timestamp < ? AND h.mode = ? AND h.was_placement_match = 0 AND " +
                    with_id("h.steam_id") +
                    " GROUP BY h.steam_id, p.display_name, p.persona_name ORDER BY final_rating DESC, h.steam_id ASC"
                    " LIMIT " + std::to_string(limit) + " OFFSET " + std::to_string(offset),
                {window.from, window.to, mode, c.now}, rows);
    }
    if (c.failed) {
        return busy_reply();
    }
    if (!countRows.empty() && !countRows[0].columns.empty()) {
        total = ll_of(countRows[0].columns[0]);
    }

    // Maps and wins inside the season, for the players on this page.
    std::map<std::string, std::pair<long long, long long>> played;
    if (!rows.empty()) {
        std::vector<DbValue> params = {mode, window.from, window.to};
        for (const DbRow& row : rows) {
            params.emplace_back(static_cast<unsigned long long>(ll_of(row.columns[0])));
        }
        std::vector<DbRow> playedRows;
        c.query("SELECT steam_id, COUNT(*), SUM(CASE WHEN rounds_won > rounds_lost THEN 1 ELSE 0 END) FROM elo_history"
                " WHERE mode = ? AND timestamp >= ? AND timestamp < ? AND steam_id IN (" +
                    placeholders(rows.size()) + ") GROUP BY steam_id",
                params, playedRows);
        for (const DbRow& row : playedRows) {
            if (row.columns.size() == 3) {
                played[text_of(row.columns[0])] = {ll_of(row.columns[1]), ll_of(row.columns[2])};
            }
        }
    }
    if (c.failed) {
        return busy_reply();
    }

    Value players = Value::array();
    long long position = offset;
    for (const DbRow& row : rows) {
        if (row.columns.size() < 4) {
            continue;
        }
        const unsigned long long steamId = static_cast<unsigned long long>(ll_of(row.columns[0]));
        const long long rating = ll_of(row.columns[1]);
        const auto stats = played.find(std::to_string(steamId));
        const long long matches = stats == played.end() ? 0 : stats->second.first;
        const long long wins = stats == played.end() ? 0 : stats->second.second;
        Value p = Value::object();
        p.set("position", ++position);
        p.set("steamId", std::to_string(steamId));
        p.set("displayName", shown_name(row.columns[2], row.columns[3], steamId));
        p.set("rating", rating);
        p.set("rankTier", rank_tier_for_rating(static_cast<int>(rating)));
        p.set("matches", matches);
        p.set("winRate", matches > 0 ? Value(round_to(wins * 100.0 / matches, 1)) : Value());
        players.push_back(p);
    }
    Value body = Value::object();
    body.set("ok", true);
    body.set("mode", modeText);
    body.set("season", season_value(window));
    body.set("total", total);
    body.set("players", players);
    return json_reply(200, body, "private, max-age=300");
}

}  // namespace

// Every question from another website comes in here, after its key was checked.
PartnerReply PartnerService::handle(const PartnerRequest& request)
{
    std::lock_guard<std::mutex> lock(mutex_);
    reload_if_changed();

    if (request.method == "OPTIONS") {
        PartnerReply reply;
        reply.status = 204;
        return reply;
    }
    if (!settings_.enabled) {
        return error_reply(404, "not_found", "The partner API is switched off.");
    }

    // Who is asking.
    std::string authorization = trim(request.authorization);
    if (authorization.empty()) {
        return error_reply(401, "missing_key", "Send your partner key in the Authorization header: Authorization: Bearer YOUR_KEY");
    }
    if (lower(authorization.substr(0, 7)) == "bearer ") {
        authorization = trim(authorization.substr(7));
    }
    std::string partner;
    for (const auto& entry : settings_.keys) {
        if (same_key(entry.second, authorization) && partner.empty()) {
            partner = entry.first;
        }
    }
    if (partner.empty()) {
        return error_reply(401, "bad_key", "That partner key is wrong or has been cancelled.");
    }

    // How much they have asked for.
    const long long t = now();
    Usage& usage = usage_[partner];
    const long long minute = t / 60;
    const long long day = t / 86400;
    if (usage.minute != minute) {
        usage.minute = minute;
        usage.minuteCount = 0;
    }
    if (usage.day != day) {
        usage.day = day;
        usage.dayCount = 0;
    }
    std::vector<std::pair<std::string, std::string>> headers;
    if (usage.minuteCount >= settings_.perMinute || usage.dayCount >= settings_.perDay) {
        const bool dayFull = usage.dayCount >= settings_.perDay;
        const long long resetAt = dayFull ? (day + 1) * 86400 : (minute + 1) * 60;
        PartnerReply reply = error_reply(429, "rate_limited",
                                         dayFull ? "This key has used all of today's requests. They come back at midnight UTC."
                                                 : "Too many requests this minute. Wait and try again.");
        reply.headers = {{"Retry-After", std::to_string(std::max(1LL, resetAt - t))},
                         {"X-RateLimit-Limit", std::to_string(settings_.perMinute)},
                         {"X-RateLimit-Remaining", "0"},
                         {"X-RateLimit-Reset", std::to_string(resetAt)}};
        return reply;
    }
    ++usage.minuteCount;
    ++usage.dayCount;
    const int remaining = std::min(settings_.perMinute - usage.minuteCount, settings_.perDay - usage.dayCount);
    headers = {{"X-RateLimit-Limit", std::to_string(settings_.perMinute)},
               {"X-RateLimit-Remaining", std::to_string(std::max(0, remaining))},
               {"X-RateLimit-Reset", std::to_string((minute + 1) * 60)}};

    const auto finish = [&headers](PartnerReply reply) {
        reply.headers.insert(reply.headers.end(), headers.begin(), headers.end());
        return reply;
    };

    if (request.method != "GET") {
        return finish(error_reply(404, "not_found", "Every partner route is a GET."));
    }

    // Which route.
    std::string rest = request.path;
    static const std::string kPrefix = "/v1/partner";
    rest = rest.size() > kPrefix.size() ? rest.substr(kPrefix.size()) : std::string();
    while (!rest.empty() && rest.front() == '/') rest.erase(rest.begin());
    while (!rest.empty() && rest.back() == '/') rest.pop_back();
    std::vector<std::string> parts = rest.empty() ? std::vector<std::string>() : split(rest, '/');
    for (std::string& part : parts) {
        part = url_decode(part);
    }
    const std::map<std::string, std::string> query = parse_query(request.query);

    if (parts.size() == 1 && parts[0] == "me") {
        Value body = Value::object();
        body.set("ok", true);
        body.set("partner", partner);
        Value limits = Value::object();
        limits.set("perMinute", settings_.perMinute);
        limits.set("perDay", settings_.perDay);
        limits.set("leftThisMinute", settings_.perMinute - usage.minuteCount);
        limits.set("leftToday", settings_.perDay - usage.dayCount);
        body.set("limits", limits);
        body.set("serverTime", t);
        return finish(json_reply(200, body));
    }

    std::string dbError;
    if (!ensure_connected(dbError)) {
        log("database not reachable: " + dbError);
        return finish(busy_reply());
    }
    Context context{database_, t, settings_.publicUrl, [this](const std::string& line) { log(line); }};
    PartnerReply reply;
    if (parts.size() == 1 && parts[0] == "players") {
        reply = route_players(context, query);
    } else if (parts.size() == 2 && parts[0] == "players") {
        reply = route_player(context, parts[1]);
    } else if (parts.size() == 3 && parts[0] == "players" && parts[2] == "stats") {
        reply = route_stats(context, parts[1], query);
    } else if (parts.size() == 3 && parts[0] == "players" && parts[2] == "matches") {
        reply = route_matches(context, parts[1], query);
    } else if (parts.size() == 3 && parts[0] == "players" && parts[2] == "bans") {
        reply = route_player_bans(context, parts[1]);
    } else if (parts.size() == 2 && parts[0] == "matches") {
        reply = route_match(context, parts[1]);
    } else if (parts.size() == 1 && parts[0] == "bans") {
        reply = route_ban_feed(context, query);
    } else if (parts.size() == 1 && parts[0] == "leaderboard") {
        reply = route_leaderboard(context, query);
    } else {
        reply = error_reply(404, "not_found", "There is no partner route at that address. See developers.example.com.");
    }
    if (context.failed) {
        // The connection may have gone; the next request makes a new one.
        database_.disconnect();
    }
    return finish(reply);
}

}  // namespace cs
