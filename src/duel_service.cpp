// winsock2.h pulls in windows.h, whose min and max macros break std::min and std::max.
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "csgo_project/duel_service.hpp"
#include "csgo_project/secret_compare.hpp"

#include "csgo_project/database_settings.hpp"
#include "csgo_project/match_due.hpp"
#include "csgo_project/matchmaking_service.hpp"
#include "csgo_project/missions.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <optional>
#include <random>
#include <sstream>

namespace cs {
namespace {

// How long things may take before the host gives up on them.
constexpr long long kChallengeSeconds = 120;     // to accept a challenge
constexpr long long kSetupSeconds = 30;          // for the plugin to answer hd_pair
constexpr int kSetupTries = 2;
constexpr long long kJoinSeconds = 5 * 60;       // for both players to join
constexpr long long kWarmupEndRetrySeconds = 20; // warmup end asked again if the match has not started
constexpr long long kForfeitSeconds = 90;        // a player who left during the duel, to come back
constexpr long long kLongestDuelSeconds = 40 * 60;
constexpr long long kQueuedSeconds = 10 * 60;    // waiting for a free duel server
constexpr long long kKeepFinishedSeconds = 10 * 60;  // a finished duel stays on show this long

// 6 Dec 2026: every Thursday (UK time, all day) the duel server runs one of
// the fun modes instead (plugin/tools/funday-remote.sh on the game server
// box), so no duels can be challenged, accepted or set up that day.
constexpr const char* kFunDayRefusal =
    "Honour duels are off on Thursdays: the duel server is running fun modes all day. They are back on Friday.";

bool is_fun_day(long long now)
{
    const long long local = now + mission_uk_offset(now);
    // 1 January 1970 was a Thursday, so a UK day number that divides by 7 is one.
    return ((local / 86400) % 7) == 0;
}
constexpr long long kPrepareEverySeconds = 10 * 60;  // each server's log setting is put back this often
constexpr int kChallengesPerTenMinutes = 10;
constexpr int kRecentDuels = 10;
// 22 Dec 2026: while a server has duels on it, it is asked this often whether it
// still knows them. A crashed or restarted one never says how a duel ended, and
// both players would be kept from searching for 40 minutes.
constexpr long long kServerCheckEverySeconds = 30;
constexpr int kServerSilentChecks = 3;
constexpr int kDuelMissingChecks = 2;            // full answers in a row without this duel in them
constexpr long long kEndLineSeconds = 10;        // the last round is won: how long the "end" line may take

const char* const kDuelSchema[] = {
    // One row per finished honour duel (2 Nov 2026).
    "CREATE TABLE IF NOT EXISTS honour_duels ("
    " duel_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
    " player_a BIGINT UNSIGNED NOT NULL,"
    " player_b BIGINT UNSIGNED NOT NULL,"
    " winner BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT '0 = a draw',"
    " rounds_a INT NOT NULL DEFAULT 0,"
    " rounds_b INT NOT NULL DEFAULT 0,"
    " kills_a INT NOT NULL DEFAULT 0,"
    " kills_b INT NOT NULL DEFAULT 0,"
    " headshots_a INT NOT NULL DEFAULT 0,"
    " headshots_b INT NOT NULL DEFAULT 0,"
    " map VARCHAR(64) NOT NULL DEFAULT '',"
    " weapon VARCHAR(32) NOT NULL DEFAULT '',"
    " first_to INT NOT NULL DEFAULT 0,"
    " ended_how VARCHAR(16) NOT NULL DEFAULT 'played',"
    " started_at BIGINT NOT NULL DEFAULT 0,"
    " ended_at BIGINT NOT NULL DEFAULT 0,"
    " PRIMARY KEY (duel_id),"
    " KEY ix_honour_duels_a (player_a, ended_at),"
    " KEY ix_honour_duels_b (player_b, ended_at)"
    ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci",
};

std::string cell(const std::optional<std::string>& value)
{
    return value ? *value : std::string();
}

long long cell_ll(const std::optional<std::string>& value)
{
    return value ? std::strtoll(value->c_str(), nullptr, 10) : 0;
}

unsigned long long cell_ull(const std::optional<std::string>& value)
{
    return value ? std::strtoull(value->c_str(), nullptr, 10) : 0;
}

unsigned long long id_of(const json::Value& value)
{
    if (value.is_string()) {
        const std::string text = value.as_string();
        if (text.empty() || text.size() > 20 ||
            !std::all_of(text.begin(), text.end(), [](unsigned char c) { return std::isdigit(c) != 0; })) {
            return 0;
        }
        return std::strtoull(text.c_str(), nullptr, 10);
    }
    if (value.is_number()) {
        return static_cast<unsigned long long>(value.as_integer(0));
    }
    return 0;
}

std::string trim(const std::string& text)
{
    std::size_t start = 0;
    std::size_t end = text.size();
    while (start < end && std::isspace(static_cast<unsigned char>(text[start]))) ++start;
    while (end > start && std::isspace(static_cast<unsigned char>(text[end - 1]))) --end;
    return text.substr(start, end - start);
}

std::vector<std::string> split_list(const std::string& text)
{
    std::vector<std::string> out;
    std::string item;
    std::istringstream stream(text);
    while (std::getline(stream, item, ',')) {
        item = trim(item);
        if (!item.empty()) {
            out.push_back(item);
        }
    }
    return out;
}

std::string host_of(const std::string& address)
{
    const std::size_t colon = address.rfind(':');
    return colon == std::string::npos ? address : address.substr(0, colon);
}

// Only letters, digits and a few signs: anything that reaches an RCON line.
bool plain_word(const std::string& text)
{
    if (text.empty() || text.size() > 64) {
        return false;
    }
    return std::all_of(text.begin(), text.end(), [](unsigned char c) {
        return std::isalnum(c) != 0 || c == '_' || c == '-';
    });
}

bool plain_address(const std::string& text)
{
    if (text.empty() || text.size() > 80) {
        return false;
    }
    return std::all_of(text.begin(), text.end(), [](unsigned char c) {
        return std::isalnum(c) != 0 || c == '.' || c == ':' || c == '-';
    });
}

// The weapons a duel can be fought with: the same for both players.
const std::vector<DuelService::Weapon>& all_weapons()
{
    static const std::vector<DuelService::Weapon> weapons = {
        {"ak47", "weapon_ak47", "weapon_p250"},
        {"m4a4", "weapon_m4a1", "weapon_p250"},
        {"m4a1s", "weapon_m4a1_silencer", "weapon_p250"},
        {"awp", "weapon_awp", "weapon_p250"},
        {"ssg08", "weapon_ssg08", "weapon_p250"},
        {"deagle", "", "weapon_deagle"},
        {"usp", "", "weapon_usp_silencer"},
    };
    return weapons;
}

std::string weapon_label(const std::string& id)
{
    if (id == "ak47") return "AK-47";
    if (id == "m4a4") return "M4A4";
    if (id == "m4a1s") return "M4A1-S";
    if (id == "awp") return "AWP";
    if (id == "ssg08") return "SSG 08";
    if (id == "deagle") return "Desert Eagle";
    if (id == "usp") return "USP-S";
    return id;
}

std::string map_label(const std::string& map)
{
    std::string name = map;
    const std::size_t underscore = name.find('_');
    if (underscore != std::string::npos && underscore <= 4) {
        name = name.substr(underscore + 1);
    }
    if (!name.empty()) {
        name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
    }
    return name;
}

long long now_seconds()
{
    return static_cast<long long>(std::time(nullptr));
}

std::string random_digits(int count)
{
    static std::mt19937_64 generator(std::random_device{}());
    std::uniform_int_distribution<int> digit(0, 9);
    std::string out;
    out.push_back(static_cast<char>('1' + digit(generator) % 9));
    for (int i = 1; i < count; ++i) {
        out.push_back(static_cast<char>('0' + digit(generator)));
    }
    return out;
}

TeamHttpReply reply_json(const json::Value& value)
{
    TeamHttpReply reply;
    reply.status = 200;
    reply.body = value.serialize();
    return reply;
}

TeamHttpReply fail(int status, const std::string& message)
{
    json::Value value = json::Value::object();
    value.set("ok", false);
    value.set("error", message);
    TeamHttpReply reply;
    reply.status = status == 404 ? 404 : 200;
    reply.body = value.serialize();
    return reply;
}

// A refusal the launcher can ask about: `ask` is who stops searching if they
// say yes. An older launcher just shows the words.
TeamHttpReply refuse(const std::string& message, const std::string& ask)
{
    json::Value value = json::Value::object();
    value.set("ok", false);
    value.set("error", message);
    if (!ask.empty()) {
        value.set("ask", ask);
    }
    return reply_json(value);
}

bool open_status(const std::string& status)
{
    return status == "challenge" || status == "queued" || status == "setup" || status == "warmup" ||
           status == "live";
}

bool playing_status(const std::string& status)
{
    return status == "queued" || status == "setup" || status == "warmup" || status == "live";
}

}  // namespace

// The duels hd_status names. False when the answer cannot be trusted to name
// every one: it says how many there are, so a cut-off answer has too few rows.
bool duels_in_status(const std::string& reply, std::set<std::string>& idsOut)
{
    idsOut.clear();
    const std::size_t at = reply.find("Honour duels ");
    const std::size_t comma = at == std::string::npos ? std::string::npos : reply.find(" arenas, ", at);
    if (comma == std::string::npos) {
        return false;
    }
    int count = -1;
    char word[8] = {0};
    if (std::sscanf(reply.c_str() + comma, " arenas, %d %5s", &count, word) != 2 || std::string(word) != "duels") {
        return false;
    }
    std::istringstream lines(reply.substr(comma));
    std::string line;
    while (std::getline(lines, line)) {
        // "  duel <id>: <steam> 1 - 0 <steam>, state 3, arena 1"
        line = trim(line);
        const std::size_t colon = line.find(':');
        if (line.rfind("duel ", 0) == 0 && colon != std::string::npos && line.find(", arena ", colon) != std::string::npos) {
            idsOut.insert(line.substr(5, colon - 5));
        }
    }
    return count >= 0 && static_cast<int>(idsOut.size()) == count;
}

// Who has won enough rounds, or 0. The server says the score of the last round
// just before it says the duel has ended, so this is known for certain even
// when that last message is lost.
unsigned long long won_on_score(const DuelService::Duel& duel)
{
    if (duel.status != "live" || duel.roundsA == duel.roundsB || std::max(duel.roundsA, duel.roundsB) < duel.firstTo) {
        return 0;
    }
    return duel.roundsA > duel.roundsB ? duel.a : duel.b;
}

// ---------------------------------------------------------------------------
// The table
// ---------------------------------------------------------------------------

bool DuelRepository::ensure_duel_schema(std::string& errorOut)
{
    errorOut.clear();
    if (duelSchemaReady_) {
        return true;
    }
    for (const char* statement : kDuelSchema) {
        if (!database().execute(statement)) {
            errorOut = "duel schema: " + database().last_error();
            return false;
        }
    }
    duelSchemaReady_ = true;
    return true;
}

bool DuelRepository::insert_duel(DuelRow& row)
{
    if (!database().execute(
            "INSERT INTO honour_duels (player_a, player_b, winner, rounds_a, rounds_b, kills_a, kills_b,"
            " headshots_a, headshots_b, map, weapon, first_to, ended_how, started_at, ended_at)"
            " VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
            {row.playerA, row.playerB, row.winner, static_cast<long long>(row.roundsA),
             static_cast<long long>(row.roundsB), static_cast<long long>(row.killsA),
             static_cast<long long>(row.killsB), static_cast<long long>(row.headshotsA),
             static_cast<long long>(row.headshotsB), row.map, row.weapon, static_cast<long long>(row.firstTo),
             row.endedHow, row.startedAt, row.endedAt})) {
        return false;
    }
    row.duelId = database().last_insert_id();
    return true;
}

// The player's newest duels, newest first.
bool DuelRepository::recent_duels(unsigned long long steamId, int limit, std::vector<DuelRow>& rowsOut)
{
    rowsOut.clear();
    std::vector<DbRow> rows;
    if (!database().query("SELECT duel_id, player_a, player_b, winner, rounds_a, rounds_b, kills_a, kills_b,"
                          " headshots_a, headshots_b, map, weapon, first_to, ended_how, started_at, ended_at"
                          " FROM honour_duels WHERE player_a = ? OR player_b = ?"
                          " ORDER BY ended_at DESC, duel_id DESC LIMIT " +
                              std::to_string(std::max(1, std::min(50, limit))),
                          {steamId, steamId}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() < 16) {
            continue;
        }
        DuelRow out;
        out.duelId = cell_ull(row.columns[0]);
        out.playerA = cell_ull(row.columns[1]);
        out.playerB = cell_ull(row.columns[2]);
        out.winner = cell_ull(row.columns[3]);
        out.roundsA = static_cast<int>(cell_ll(row.columns[4]));
        out.roundsB = static_cast<int>(cell_ll(row.columns[5]));
        out.killsA = static_cast<int>(cell_ll(row.columns[6]));
        out.killsB = static_cast<int>(cell_ll(row.columns[7]));
        out.headshotsA = static_cast<int>(cell_ll(row.columns[8]));
        out.headshotsB = static_cast<int>(cell_ll(row.columns[9]));
        out.map = cell(row.columns[10]);
        out.weapon = cell(row.columns[11]);
        out.firstTo = static_cast<int>(cell_ll(row.columns[12]));
        out.endedHow = cell(row.columns[13]);
        out.startedAt = cell_ll(row.columns[14]);
        out.endedAt = cell_ll(row.columns[15]);
        rowsOut.push_back(std::move(out));
    }
    return true;
}

// Won, lost and drawn, over every duel the player has played.
bool DuelRepository::duel_record(unsigned long long steamId, int& wonOut, int& lostOut, int& drawnOut)
{
    wonOut = lostOut = drawnOut = 0;
    std::vector<DbRow> rows;
    if (!database().query("SELECT COALESCE(SUM(winner = ?), 0), COALESCE(SUM(winner <> ? AND winner <> 0), 0),"
                          " COALESCE(SUM(winner = 0), 0) FROM honour_duels WHERE player_a = ? OR player_b = ?",
                          {steamId, steamId, steamId, steamId}, rows)) {
        return false;
    }
    if (!rows.empty() && rows.front().columns.size() >= 3) {
        wonOut = static_cast<int>(cell_ll(rows.front().columns[0]));
        lostOut = static_cast<int>(cell_ll(rows.front().columns[1]));
        drawnOut = static_cast<int>(cell_ll(rows.front().columns[2]));
    }
    return true;
}

// The same, but only duels between these two players (from `steamId`'s side).
bool DuelRepository::head_to_head(unsigned long long steamId, unsigned long long otherId, int& wonOut, int& lostOut,
                                  int& drawnOut)
{
    wonOut = lostOut = drawnOut = 0;
    std::vector<DbRow> rows;
    if (!database().query("SELECT COALESCE(SUM(winner = ?), 0), COALESCE(SUM(winner = ?), 0),"
                          " COALESCE(SUM(winner = 0), 0) FROM honour_duels"
                          " WHERE (player_a = ? AND player_b = ?) OR (player_a = ? AND player_b = ?)",
                          {steamId, otherId, steamId, otherId, otherId, steamId}, rows)) {
        return false;
    }
    if (!rows.empty() && rows.front().columns.size() >= 3) {
        wonOut = static_cast<int>(cell_ll(rows.front().columns[0]));
        lostOut = static_cast<int>(cell_ll(rows.front().columns[1]));
        drawnOut = static_cast<int>(cell_ll(rows.front().columns[2]));
    }
    return true;
}

// ---------------------------------------------------------------------------
// Settings and lifetime
// ---------------------------------------------------------------------------

// Reads the settings file.
DuelService::Settings DuelService::parse_settings(const std::string& text)
{
    Settings settings;
    std::istringstream stream(text);
    std::string line;
    std::vector<std::string> weaponIds;
    while (std::getline(stream, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') {
            continue;
        }
        const std::size_t equals = line.find('=');
        if (equals == std::string::npos) {
            continue;
        }
        const std::string key = trim(line.substr(0, equals));
        const std::string value = trim(line.substr(equals + 1));
        if (key == "duel_server") {
            const std::size_t comma = value.find(',');
            const std::string connect = trim(value.substr(0, comma));
            const std::string rcon = comma == std::string::npos ? std::string() : trim(value.substr(comma + 1));
            if (plain_address(connect) && (rcon.empty() || plain_address(rcon))) {
                settings.servers.push_back(connect);
                settings.rconTargets.push_back(rcon);
            }
        } else if (key == "rcon_password") {
            settings.rconPassword = value;
        } else if (key == "log_address") {
            if (plain_address(value)) {
                settings.logAddress = value;
            }
        } else if (key == "log_port") {
            settings.logPort = std::atoi(value.c_str());
        } else if (key == "duels_per_server") {
            settings.perServer = std::max(1, std::min(5, std::atoi(value.c_str())));
        } else if (key == "match_due_minutes") {
            settings.matchDueMinutes = std::max(0, std::min(240, std::atoi(value.c_str())));
        } else if (key == "first_to") {
            settings.firstTo = std::max(1, std::min(16, std::atoi(value.c_str())));
        } else if (key == "maps") {
            for (const std::string& map : split_list(value)) {
                if (plain_word(map)) {
                    settings.maps.push_back(map);
                }
            }
        } else if (key == "weapons") {
            weaponIds = split_list(value);
        }
    }
    if (settings.maps.empty()) {
        settings.maps = {"ar_shoots", "ar_baggage", "ar_monastery", "ar_lunacy"};
    }
    for (const Weapon& weapon : all_weapons()) {
        if (weaponIds.empty() || std::find(weaponIds.begin(), weaponIds.end(), weapon.id) != weaponIds.end()) {
            settings.weapons.push_back(weapon);
        }
    }
    if (settings.logPort <= 0 && !settings.logAddress.empty()) {
        const std::size_t colon = settings.logAddress.rfind(':');
        if (colon != std::string::npos) {
            settings.logPort = std::atoi(settings.logAddress.c_str() + colon + 1);
        }
    }
    return settings;
}

DuelService::~DuelService()
{
    stop();
}

// Reads the settings and starts the service.
void DuelService::configure(const std::filesystem::path& configDirectory)
{
    std::string text;
    {
        std::ifstream file(configDirectory / "csgo_project_duels.cfg", std::ios::binary);
        if (file) {
            std::ostringstream buffer;
            buffer << file.rdbuf();
            text = buffer.str();
        }
    }
    DatabaseSettings database = load_database_settings(configDirectory / "csgo_project_db.cfg");
    std::lock_guard<std::mutex> lock(mutex_);
    apiToken_ = database.apiToken;
    repository_.configure(std::move(database));
    settings_ = parse_settings(text);
    servers_.clear();
    for (std::size_t i = 0; i < settings_.servers.size(); ++i) {
        Server server;
        server.connect = settings_.servers[i];
        server.rcon = settings_.rconTargets[i].empty() ? server.connect : settings_.rconTargets[i];
        server.host = host_of(server.rcon);
        server.secret = random_digits(9);
        servers_.push_back(std::move(server));
    }
}

void DuelService::configure_for_tests(const Settings& settings)
{
    std::lock_guard<std::mutex> lock(mutex_);
    testMode_ = true;
    settings_ = settings;
    servers_.clear();
    for (std::size_t i = 0; i < settings_.servers.size(); ++i) {
        Server server;
        server.connect = settings_.servers[i];
        server.rcon = server.connect;
        server.host = host_of(server.connect);
        server.secret = "123456789";
        server.preparedAt = 1;  // the tests do not want the start-up commands
        servers_.push_back(std::move(server));
    }
}

void DuelService::set_logger(Logger logger)
{
    std::lock_guard<std::mutex> lock(mutex_);
    logger_ = std::move(logger);
}

void DuelService::set_broadcaster(Broadcaster broadcaster)
{
    std::lock_guard<std::mutex> lock(mutex_);
    broadcaster_ = std::move(broadcaster);
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void DuelService::set_rcon_runner(RconRunner runner)
{
    std::lock_guard<std::mutex> lock(mutex_);
    rcon_ = std::move(runner);
}

void DuelService::set_gate(duel_gate::Gate gate)
{
    std::lock_guard<std::mutex> lock(mutex_);
    gate_ = std::move(gate);
}

// Tells matchmaking who is in a duel: whoever sent an open challenge, and both
// players of one that was accepted. Called after everything that can change it,
// and every second, so nobody is held longer than their duel.
void DuelService::sync_gate_locked()
{
    if (!gate_.sync) {
        return;
    }
    std::vector<duel_gate::Player> players;
    for (const Duel& duel : duels_) {
        if (!open_status(duel.status)) {
            continue;
        }
        const bool live = duel.status == "live";
        const int minutes = live ? match_due::duel_minutes_left(duel.firstTo, duel.roundsA, duel.roundsB,
                                                                now_seconds() - duel.liveAt)
                                 : 0;
        if (playing_status(duel.status)) {
            players.push_back({std::to_string(duel.b), duel.nameB, duel.id, live, minutes});
        }
        players.push_back({std::to_string(duel.a), duel.nameA, duel.id, live, minutes, duel.status == "challenge"});
    }
    // Accepted somebody's challenge while their own is still open: the accepted
    // one is what they are in, so it goes last.
    std::stable_sort(players.begin(), players.end(), [this](const duel_gate::Player& l, const duel_gate::Player& r) {
        const auto playing = [this](const duel_gate::Player& player) {
            return std::any_of(duels_.begin(), duels_.end(), [&](const Duel& duel) {
                return duel.id == player.duelId && playing_status(duel.status);
            });
        };
        return !playing(l) && playing(r);
    });
    std::map<std::string, duel_gate::Player> each;
    for (const duel_gate::Player& player : players) {
        each[player.id] = player;
    }
    players.clear();
    for (auto& entry : each) {
        players.push_back(std::move(entry.second));
    }
    gate_.sync(players);
}

// Keeps both players out of matchmaking while they duel.
bool DuelService::hold_locked(const std::vector<duel_gate::Player>& players, unsigned long long asker, bool agreed,
                              std::string& errorOut, std::string& askOut)
{
    askOut.clear();
    if (!gate_.hold) {
        return true;
    }
    std::string inMatch;
    switch (gate_.hold(players, std::to_string(asker), agreed, inMatch)) {
        case duel_gate::Answer::Held:
            return true;
        case duel_gate::Answer::Searching:
            askOut = "you";
            errorOut = "You are searching for a match. Cancel the search first.";
            return false;
        case duel_gate::Answer::PartySearching:
            askOut = "party";
            errorOut = "Your party is searching for a match. Cancel the search first.";
            return false;
        case duel_gate::Answer::InMatch:
            break;
    }
    errorOut = inMatch == std::to_string(asker) ? "Finish your match first." : "That player is in a match right now.";
    return false;
}

std::string DuelService::match_due_locked(unsigned long long steamId, long long now) const
{
    return gate_.matchDue && settings_.matchDueMinutes > 0
               ? gate_.matchDue(std::to_string(steamId), now, settings_.matchDueMinutes * 60LL)
               : std::string();
}

// Asks each duel server how full it is.
void DuelService::check_servers(long long now)
{
    std::vector<std::pair<int, std::string>> targets;
    std::string password;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (testMode_ || now - serversCheckedAt_ < kServerCheckEverySeconds) {
            return;
        }
        serversCheckedAt_ = now;
        password = settings_.rconPassword;
        for (std::size_t i = 0; i < servers_.size(); ++i) {
            if (!servers_[i].duelIds.empty()) {
                targets.emplace_back(static_cast<int>(i), servers_[i].rcon);
            }
        }
    }
    for (const auto& target : targets) {
        std::string reply;
        std::string error;
        const bool answered = MatchmakingService::rcon_reply(target.second, password, "hd_status", reply, error);
        on_status_reply(target.first, answered, reply, now_seconds());
    }
}

// What duel server `serverIndex` said to hd_status, or that it did not answer.
void DuelService::on_status_reply(int serverIndex, bool answered, const std::string& reply, long long now)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (serverIndex < 0 || serverIndex >= static_cast<int>(servers_.size())) {
        return;
    }
    Server& server = servers_[static_cast<std::size_t>(serverIndex)];
    std::set<std::string> there;
    const bool full = answered && duels_in_status(reply, there);
    server.silent = answered ? 0 : server.silent + 1;
    const bool gone = server.silent >= kServerSilentChecks;
    if (!gone && !full) {
        return;  // no answer yet, or one that was cut off: it says nothing
    }
    if (gone) {
        server.silent = 0;
    }
    for (Duel& duel : duels_) {
        if (duel.server != serverIndex || !playing_status(duel.status) || now - duel.setupAt < 60) {
            continue;
        }
        // By its own id (23 Dec 2026): another pair playing on the same server
        // must not keep a duel that is gone.
        duel.missing = gone || there.count(duel.id) != 0 ? 0 : duel.missing + 1;
        if (!gone && duel.missing < kDuelMissingChecks) {
            continue;
        }
        if (won_on_score(duel) != 0) {
            duel.winner = won_on_score(duel);
            finish_locked(duel, "played", now);
            continue;
        }
        cancel_locked(duel, gone ? "The duel server stopped answering, so this duel counts for nobody."
                                 : "The duel server no longer has this duel, so it counts for nobody.",
                      now);
    }
    sync_gate_locked();
}

void DuelService::log(const std::string& line) const
{
    if (logger_) {
        logger_("[duel] " + line);
    }
}

void DuelService::start()
{
    if (running_.exchange(true)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (servers_.empty()) {
            log("Honour duels are off: no duel_server= line in csgo_project_duels.cfg.");
        } else {
            log("Honour duels: " + std::to_string(servers_.size()) + " duel server(s), logs to " +
                (settings_.logAddress.empty() ? std::string("NOWHERE (no log_address=)") : settings_.logAddress) +
                ", listening on UDP " + std::to_string(settings_.logPort) + ".");
        }
    }
    thread_ = std::thread([this] { loop(); });
    listener_ = std::thread([this] { listen_loop(); });
}

void DuelService::stop()
{
    if (!running_.exchange(false)) {
        return;
    }
    wake_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
    if (listener_.joinable()) {
        listener_.join();
    }
}

void DuelService::loop()
{
    while (running_.load()) {
        // 25 Nov 2026: one unexpected error used to end this thread, and an
        // error leaving a host thread closes the whole host (matchmaking and
        // all). The other host loops already carry on; this one does now too.
        try {
            tick(now_seconds());
            check_servers(now_seconds());
            std::vector<Job> jobs;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                jobs.swap(pendingJobs_);
            }
            run_jobs(std::move(jobs));
            announce();
        } catch (const std::exception& error) {
            log(std::string("tick failed: ") + error.what());
        } catch (...) {
            log("tick failed.");
        }
        std::unique_lock<std::mutex> lock(wakeMutex_);
        wake_.wait_for(lock, std::chrono::seconds(1), [this] { return !running_.load(); });
    }
}

// The duel servers' log packets. One socket, every server; a packet counts
// only from a duel server's own address and with that server's secret.
void DuelService::listen_loop()
{
    int port = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        port = servers_.empty() ? 0 : settings_.logPort;
    }
    if (port <= 0 || port > 65535) {
        return;
    }
    WSADATA wsaData{};
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        std::lock_guard<std::mutex> lock(mutex_);
        log("Could not start Windows networking for the duel log listener.");
        return;
    }
    const SOCKET socketHandle = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socketHandle == INVALID_SOCKET) {
        WSACleanup();
        std::lock_guard<std::mutex> lock(mutex_);
        log("Could not open the duel log socket.");
        return;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(static_cast<unsigned short>(port));
    if (bind(socketHandle, reinterpret_cast<const sockaddr*>(&address), static_cast<int>(sizeof(address))) ==
        SOCKET_ERROR) {
        closesocket(socketHandle);
        WSACleanup();
        std::lock_guard<std::mutex> lock(mutex_);
        log("Could not listen on UDP port " + std::to_string(port) +
            " for the duel servers' logs (is something else using it?).");
        return;
    }
    char buffer[4096];
    while (running_.load()) {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(socketHandle, &readable);
        timeval wait{};
        wait.tv_sec = 1;
        const int ready = select(static_cast<int>(socketHandle) + 1, &readable, nullptr, nullptr, &wait);
        if (ready <= 0) {
            continue;
        }
        sockaddr_in from{};
        socklen_t fromLength = static_cast<socklen_t>(sizeof(from));
        const int received = recvfrom(socketHandle, buffer, static_cast<int>(sizeof(buffer)), 0,
                                      reinterpret_cast<sockaddr*>(&from), &fromLength);
        if (received <= 0) {
            continue;
        }
        char fromText[64] = {0};
        inet_ntop(AF_INET, &from.sin_addr, fromText, sizeof(fromText));
        const std::string sender = fromText;
        int serverIndex = -1;
        std::string secret;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (std::size_t i = 0; i < servers_.size(); ++i) {
                if (servers_[i].host == sender) {
                    serverIndex = static_cast<int>(i);
                    secret = servers_[i].secret;
                    break;
                }
            }
        }
        if (serverIndex < 0) {
            continue;
        }
        // Several servers can share one address (different ports): try each
        // one's secret.
        std::string line;
        bool accepted = duel_log::unwrap_packet(buffer, static_cast<std::size_t>(received), secret, line);
        if (!accepted) {
            std::lock_guard<std::mutex> lock(mutex_);
            for (std::size_t i = 0; i < servers_.size() && !accepted; ++i) {
                if (servers_[i].host == sender &&
                    duel_log::unwrap_packet(buffer, static_cast<std::size_t>(received), servers_[i].secret, line)) {
                    serverIndex = static_cast<int>(i);
                    accepted = true;
                }
            }
        }
        if (accepted) {
            on_log_line(serverIndex, line, now_seconds());
        }
    }
    closesocket(socketHandle);
    WSACleanup();
}

// Sends the waiting commands to the duel servers.
void DuelService::run_jobs(std::vector<Job> jobs)
{
    if (jobs.empty()) {
        return;
    }
    RconRunner runner;
    std::string password;
    std::vector<std::string> targets;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        runner = rcon_;
        password = settings_.rconPassword;
        for (const Server& server : servers_) {
            targets.push_back(server.rcon);
        }
        if (testMode_) {
            for (const Job& job : jobs) {
                rconLog_.push_back(std::to_string(job.server) + ": " + job.command);
            }
        }
    }
    if (!runner) {
        runner = &MatchmakingService::rcon;
    }
    for (const Job& job : jobs) {
        if (job.server < 0 || job.server >= static_cast<int>(targets.size())) {
            continue;
        }
        std::string error;
        if (!runner(targets[static_cast<std::size_t>(job.server)], password, job.command, error)) {
            std::lock_guard<std::mutex> lock(mutex_);
            log("RCON to duel server " + targets[static_cast<std::size_t>(job.server)] + " failed: " + error);
        }
    }
}

void DuelService::announce()
{
    Broadcaster broadcaster;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!announceOwed_) {
            return;
        }
        announceOwed_ = false;
        broadcaster = broadcaster_;
    }
    if (broadcaster) {
        try {
            broadcaster("duel.update", "{}");
        } catch (...) {
        }
    }
}

// ---------------------------------------------------------------------------
// The routes
// ---------------------------------------------------------------------------

// Every duel request comes in here and goes to the right function below.
TeamHttpReply DuelService::handle(const std::string& action, const std::string& body)
{
    std::string parseError;
    const json::Value root = json::parse(body, parseError);
    if (!parseError.empty() || !root.is_object()) {
        return fail(400, "Malformed request.");
    }
    TeamHttpReply reply;
    std::vector<Job> jobs;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        Caller caller;
        if (!authorise(root, caller, reply)) {
            return reply;
        }
        if (action == "state") reply = act_state(caller);
        else if (action == "challenge") reply = act_challenge(caller);
        else if (action == "accept") reply = act_accept(caller);
        else if (action == "decline") reply = act_decline(caller);
        else if (action == "cancel") reply = act_cancel(caller);
        else if (action == "record") reply = act_record(caller);
        else return fail(404, "Unknown duel action.");
        if (action != "state" && action != "record") {
            sync_gate_locked();
        }
        jobs.swap(pendingJobs_);
    }
    run_jobs(std::move(jobs));
    announce();
    return reply;
}

// Checks who is asking.
bool DuelService::authorise(const json::Value& root, Caller& callerOut, TeamHttpReply& replyOut)
{
    callerOut = Caller{};
    callerOut.now = now_seconds();
    if (apiToken_.empty()) {
        replyOut = fail(503, "Honour duels are not set up on this host (no api_token).");
        return false;
    }
    if (!secret_matches(root["token"].as_string(), apiToken_)) {
        replyOut = fail(401, "Invalid access token.");
        return false;
    }
    std::string error;
    if (!repository_.ensure_connected(error) || !repository_.ensure_duel_schema(error)) {
        replyOut = fail(503, error);
        return false;
    }
    callerOut.steamId = id_of(root["steam"]);
    if (callerOut.steamId == 0) {
        replyOut = fail(401, "No player identity on the request.");
        return false;
    }
    std::string token;
    if (!repository_.get_player_auth_token(callerOut.steamId, token)) {
        replyOut = fail(503, "Identity lookup failed: " + repository_.last_error());
        return false;
    }
    const std::string presented = root["ptoken"].as_string();
    if (token.empty() || presented.empty() || presented != token) {
        replyOut = fail(401, "Identity token mismatch - load the inventory first to register this launcher.");
        return false;
    }
    if (!repository_.is_player_banned(callerOut.steamId, callerOut.now, callerOut.banned)) {
        replyOut = fail(503, "Ban lookup failed: " + repository_.last_error());
        return false;
    }
    callerOut.params = root["p"].is_object() ? root["p"] : json::Value::object();
    return true;
}

// A duel as the page gets it.
json::Value DuelService::duel_json_locked(const Duel& duel, unsigned long long viewer) const
{
    const bool viewerIsA = viewer == duel.a;
    json::Value value = json::Value::object();
    value.set("id", duel.id);
    value.set("status", duel.status);
    value.set("map", duel.map);
    value.set("mapName", duel.map.empty() ? std::string("the aim arenas") : map_label(duel.map));
    value.set("weapon", duel.weapon);
    value.set("weaponName", weapon_label(duel.weapon));
    value.set("firstTo", duel.firstTo);
    value.set("challenger", viewerIsA);
    value.set("opponentId", std::to_string(viewerIsA ? duel.b : duel.a));
    value.set("opponentName", viewerIsA ? duel.nameB : duel.nameA);
    value.set("createdAt", duel.createdAt);
    value.set("expiresAt", duel.status == "challenge" ? duel.createdAt + kChallengeSeconds : 0LL);
    value.set("reason", duel.reason);
    // The server only once it is being got ready for this duel: the address
    // is what the launcher's Join button goes to.
    if ((duel.status == "setup" || duel.status == "warmup" || duel.status == "live") && duel.server >= 0 &&
        duel.server < static_cast<int>(servers_.size())) {
        value.set("connect", servers_[static_cast<std::size_t>(duel.server)].connect);
        value.set("ready", duel.status != "setup");
    }
    value.set("youJoined", duel.present.count(viewer) != 0);
    value.set("opponentJoined", duel.present.count(viewerIsA ? duel.b : duel.a) != 0);
    value.set("scoreYou", viewerIsA ? duel.roundsA : duel.roundsB);
    value.set("scoreThem", viewerIsA ? duel.roundsB : duel.roundsA);
    value.set("killsYou", viewerIsA ? duel.killsA : duel.killsB);
    value.set("killsThem", viewerIsA ? duel.killsB : duel.killsA);
    if (duel.status == "done") {
        value.set("result", duel.winner == 0 ? "draw" : (duel.winner == viewer ? "won" : "lost"));
        value.set("endedHow", duel.endedHow);
    }
    if (duel.status == "queued") {
        int ahead = 0;
        for (const Duel& other : duels_) {
            if (other.status == "queued" && other.acceptedAt < duel.acceptedAt) {
                ++ahead;
            }
        }
        value.set("queueAhead", ahead);
    }
    return value;
}

// Request: my duels.
TeamHttpReply DuelService::act_state(const Caller& caller)
{
    prune_locked(caller.now);
    json::Value out = json::Value::object();
    out.set("ok", true);
    out.set("enabled", !servers_.empty());
    out.set("now", caller.now);
    out.set("firstTo", settings_.firstTo);
    // No map to pick: duels are played in a free arena on the duel server.
    out.set("maps", json::Value::array());
    json::Value weapons = json::Value::array();
    for (const Weapon& weapon : settings_.weapons) {
        json::Value entry = json::Value::object();
        entry.set("id", weapon.id);
        entry.set("name", weapon_label(weapon.id));
        weapons.push_back(std::move(entry));
    }
    out.set("weapons", std::move(weapons));

    json::Value incoming = json::Value::array();
    json::Value outgoing = json::Value::array();
    json::Value active;
    json::Value finished;
    for (const Duel& duel : duels_) {
        if (duel.a != caller.steamId && duel.b != caller.steamId) {
            continue;
        }
        if (duel.status == "challenge") {
            (duel.b == caller.steamId ? incoming : outgoing).push_back(duel_json_locked(duel, caller.steamId));
        } else if (playing_status(duel.status)) {
            active = duel_json_locked(duel, caller.steamId);
        } else if (caller.now - std::max(duel.endedAt, duel.createdAt) < kKeepFinishedSeconds) {
            // The newest one that ended, so the page can say how it went.
            finished = duel_json_locked(duel, caller.steamId);
        }
    }
    out.set("incoming", std::move(incoming));
    out.set("outgoing", std::move(outgoing));
    out.set("active", std::move(active));
    out.set("last", std::move(finished));
    // The Join button refuses while they are in a match.
    out.set("inMatch", gate_.inMatch && gate_.inMatch(std::to_string(caller.steamId)));
    int won = 0;
    int lost = 0;
    int drawn = 0;
    repository_.duel_record(caller.steamId, won, lost, drawn);
    json::Value record = json::Value::object();
    record.set("won", won);
    record.set("lost", lost);
    record.set("drawn", drawn);
    out.set("record", std::move(record));
    return reply_json(out);
}

// Request: challenge somebody.
TeamHttpReply DuelService::act_challenge(const Caller& caller)
{
    if (caller.banned) {
        return fail(403, "You are banned, so you cannot challenge anyone.");
    }
    const unsigned long long target = id_of(caller.params["target"]);
    bool exists = false;
    if (target != 0 && !repository_.player_exists(target, exists)) {
        return fail(503, "Player lookup failed: " + repository_.last_error());
    }
    if (target == 0 || !exists) {
        return fail(400, "That player could not be found.");
    }
    // 30 Dec 2026: whether they are banned is not asked and not said. A banned
    // player can't accept (act_accept), so it runs out as for anybody offline.
    std::string error;
    std::string ask;
    const std::string id =
        challenge_locked(caller.steamId, target, caller.params["map"].as_string(), caller.params["weapon"].as_string(),
                         caller.now, caller.params["stopSearch"].as_bool(), error, ask);
    if (id.empty()) {
        return refuse(error, ask);
    }
    json::Value out = json::Value::object();
    out.set("ok", true);
    out.set("duelId", id);
    return reply_json(out);
}

TeamHttpReply DuelService::act_accept(const Caller& caller)
{
    if (caller.banned) {
        return fail(403, "You are banned, so you cannot play a duel.");
    }
    std::string error;
    std::string ask;
    if (!accept_locked(caller.steamId, caller.params["duelId"].as_string(), caller.now,
                       caller.params["stopSearch"].as_bool(), error, ask)) {
        return refuse(error, ask);
    }
    json::Value out = json::Value::object();
    out.set("ok", true);
    return reply_json(out);
}

TeamHttpReply DuelService::act_decline(const Caller& caller)
{
    Duel* duel = find_locked(caller.params["duelId"].as_string());
    if (duel == nullptr || duel->b != caller.steamId || duel->status != "challenge") {
        return fail(400, "That challenge is no longer open.");
    }
    duel->status = "declined";
    duel->endedAt = caller.now;
    notify_locked(duel->a, "duel_declined", "Honour duel declined",
                  duel->nameB + " turned down your honour duel.", caller.now);
    announceOwed_ = true;
    json::Value out = json::Value::object();
    out.set("ok", true);
    return reply_json(out);
}

TeamHttpReply DuelService::act_cancel(const Caller& caller)
{
    Duel* duel = find_locked(caller.params["duelId"].as_string());
    if (duel == nullptr || (duel->a != caller.steamId && duel->b != caller.steamId) || !open_status(duel->status)) {
        return fail(400, "That duel is no longer open.");
    }
    if (duel->status == "live") {
        return fail(400, "The duel has already started. Leaving the server counts as giving up after 90 seconds.");
    }
    const std::string who = caller.steamId == duel->a ? duel->nameA : duel->nameB;
    cancel_locked(*duel, who + " called the duel off.", caller.now);
    json::Value out = json::Value::object();
    out.set("ok", true);
    return reply_json(out);
}

// Request: a player's wins and losses.
TeamHttpReply DuelService::act_record(const Caller& caller)
{
    const unsigned long long steamId = id_of(caller.params["steamId"]);
    if (steamId == 0) {
        return fail(400, "Which player?");
    }
    int won = 0;
    int lost = 0;
    int drawn = 0;
    std::vector<DuelRepository::DuelRow> rows;
    if (!repository_.duel_record(steamId, won, lost, drawn) ||
        !repository_.recent_duels(steamId, kRecentDuels, rows)) {
        return fail(503, "Duel lookup failed: " + repository_.last_error());
    }
    std::vector<unsigned long long> ids;
    for (const auto& row : rows) {
        ids.push_back(row.playerA == steamId ? row.playerB : row.playerA);
    }
    std::map<unsigned long long, std::string> names;
    if (!ids.empty()) {
        repository_.get_shown_names(ids, names);
    }
    json::Value out = json::Value::object();
    out.set("ok", true);
    out.set("enabled", !servers_.empty());
    out.set("won", won);
    out.set("lost", lost);
    out.set("drawn", drawn);
    json::Value list = json::Value::array();
    for (const auto& row : rows) {
        const bool isA = row.playerA == steamId;
        const unsigned long long other = isA ? row.playerB : row.playerA;
        json::Value entry = json::Value::object();
        entry.set("id", std::to_string(row.duelId));
        entry.set("opponentId", std::to_string(other));
        const auto name = names.find(other);
        entry.set("opponentName", name == names.end() ? std::string() : name->second);
        entry.set("result", row.winner == 0 ? "draw" : (row.winner == steamId ? "won" : "lost"));
        entry.set("scoreFor", isA ? row.roundsA : row.roundsB);
        entry.set("scoreAgainst", isA ? row.roundsB : row.roundsA);
        entry.set("killsFor", isA ? row.killsA : row.killsB);
        entry.set("headshotsFor", isA ? row.headshotsA : row.headshotsB);
        entry.set("map", row.map);
        entry.set("mapName", row.map.empty() ? std::string("Aim arenas") : map_label(row.map));
        entry.set("weapon", row.weapon);
        entry.set("weaponName", weapon_label(row.weapon));
        entry.set("endedHow", row.endedHow);
        entry.set("endedAt", row.endedAt);
        list.push_back(std::move(entry));
    }
    out.set("recent", std::move(list));
    // The viewer against this player, when it is someone else's profile.
    if (steamId != caller.steamId) {
        int hw = 0;
        int hl = 0;
        int hd = 0;
        repository_.head_to_head(caller.steamId, steamId, hw, hl, hd);
        json::Value h2h = json::Value::object();
        h2h.set("won", hw);
        h2h.set("lost", hl);
        h2h.set("drawn", hd);
        out.set("headToHead", std::move(h2h));
    }
    return reply_json(out);
}

// ---------------------------------------------------------------------------
// Challenges
// ---------------------------------------------------------------------------

DuelService::Duel* DuelService::find_locked(const std::string& duelId)
{
    for (Duel& duel : duels_) {
        if (duel.id == duelId) {
            return &duel;
        }
    }
    return nullptr;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
DuelService::Duel* DuelService::active_for_locked(unsigned long long steamId)
{
    for (Duel& duel : duels_) {
        if ((duel.a == steamId || duel.b == steamId) && playing_status(duel.status)) {
            return &duel;
        }
    }
    return nullptr;
}

bool DuelService::busy_locked(unsigned long long steamId) const
{
    for (const Duel& duel : duels_) {
        if ((duel.a == steamId || duel.b == steamId) && playing_status(duel.status)) {
            return true;
        }
    }
    return false;
}

std::string DuelService::name_of_locked(unsigned long long steamId)
{
    std::string name;
    if (!testMode_) {
        repository_.get_shown_name(steamId, name);
    }
    return name.empty() ? std::string("Player ") + std::to_string(steamId % 10000) : name;
}

const DuelService::Weapon* DuelService::weapon_locked(const std::string& id) const
{
    for (const Weapon& weapon : settings_.weapons) {
        if (weapon.id == id) {
            return &weapon;
        }
    }
    return nullptr;
}

// Makes a challenge, after every check.
std::string DuelService::challenge_locked(unsigned long long from, unsigned long long to, std::string map,
                                          const std::string& weapon, long long now, bool agreed, std::string& errorOut,
                                          std::string& askOut)
{
    if (servers_.empty()) {
        errorOut = "Honour duels are not switched on yet.";
        return std::string();
    }
    if (is_fun_day(now)) {
        errorOut = kFunDayRefusal;
        return std::string();
    }
    if (from == to) {
        errorOut = "You cannot challenge yourself.";
        return std::string();
    }
    if (busy_locked(from)) {
        errorOut = "Finish the duel you are in first.";
        return std::string();
    }
    if (busy_locked(to)) {
        errorOut = "That player is in a duel right now.";
        return std::string();
    }
    // 2 Nov 2026: the duel is played in a free arena on the duel server's
    // multi-arena map, so there is no map to pick any more.
    map.clear();
    if (weapon_locked(weapon) == nullptr) {
        errorOut = "That weapon is not one of the duel weapons.";
        return std::string();
    }
    // At most ten challenges in ten minutes, so nobody can flood a player.
    std::vector<long long>& times = challengeTimes_[from];
    times.erase(std::remove_if(times.begin(), times.end(), [now](long long at) { return now - at >= 600; }),
                times.end());
    if (static_cast<int>(times.size()) >= kChallengesPerTenMinutes) {
        errorOut = "You have sent a lot of challenges. Wait a few minutes.";
        return std::string();
    }
    for (const Duel& duel : duels_) {
        // Already challenged by them: that is a yes.
        if (duel.status == "challenge" && duel.a == to && duel.b == from) {
            errorOut = "They have already challenged you. Accept theirs instead.";
            return std::string();
        }
    }
    // A cup or league match soon: their team-mates would be left waiting.
    errorOut = match_due_locked(from, now);
    if (!errorOut.empty()) {
        return std::string();
    }
    // The last thing that can say no, so nothing below has to be undone. Only
    // the one who sends it: the other player's search carries on until they
    // accept.
    const std::string duelId = "duel-" + std::to_string(now) + "-" + std::to_string(++duelCounter_);
    const std::string nameFrom = name_of_locked(from);
    if (!hold_locked({{std::to_string(from), nameFrom, duelId, false, 0, true}}, from, agreed, errorOut, askOut)) {
        return std::string();
    }
    for (Duel& duel : duels_) {
        if (duel.status != "challenge") {
            continue;
        }
        // One open challenge each: a new one replaces the old.
        if (duel.a == from) {
            duel.status = "cancelled";
            duel.reason = "A new challenge replaced this one.";
            duel.endedAt = now;
        }
    }
    times.push_back(now);
    Duel duel;
    duel.id = duelId;
    duel.a = from;
    duel.b = to;
    duel.nameA = nameFrom;
    duel.nameB = name_of_locked(to);
    duel.map = map;
    duel.weapon = weapon;
    duel.firstTo = settings_.firstTo;
    duel.createdAt = now;
    duels_.push_back(duel);
    notify_locked(to, "duel_challenge", "Honour duel challenge",
                  duel.nameA + " challenged you to an honour duel: " + weapon_label(weapon) +
                      " in the aim arenas, first to " + std::to_string(duel.firstTo) +
                      ". Open the launcher to accept.",
                  now);
    log(duel.nameA + " challenged " + duel.nameB + " (" + duel.id + ", " + map + ", " + weapon + ").");
    announceOwed_ = true;
    return duel.id;
}

// Accepts a challenge and gets the server ready.
bool DuelService::accept_locked(unsigned long long by, const std::string& duelId, long long now, bool agreed,
                                std::string& errorOut, std::string& askOut)
{
    Duel* duel = find_locked(duelId);
    if (duel == nullptr || duel->b != by || duel->status != "challenge") {
        errorOut = "That challenge is no longer open.";
        return false;
    }
    if (now - duel->createdAt >= kChallengeSeconds) {
        errorOut = "That challenge has run out.";
        return false;
    }
    if (is_fun_day(now)) {
        errorOut = kFunDayRefusal;
        return false;
    }
    if (busy_locked(duel->a) || busy_locked(duel->b)) {
        errorOut = "One of you is already in a duel.";
        return false;
    }
    errorOut = match_due_locked(by, now);
    if (!errorOut.empty()) {
        return false;
    }
    // Come up since they sent it.
    if (!match_due_locked(duel->a, now).empty()) {
        errorOut = duel->nameA + " has a cup or league match coming up, so this duel can't start now.";
        return false;
    }
    if (!hold_locked({{std::to_string(duel->b), duel->nameB, duel->id, false},
                      {std::to_string(duel->a), duel->nameA, duel->id, false}},
                     by, agreed, errorOut, askOut)) {
        return false;
    }
    duel->status = "queued";
    duel->acceptedAt = now;
    // Any other challenge to or from either player is over.
    for (Duel& other : duels_) {
        if (&other != duel && other.status == "challenge" &&
            (other.a == duel->a || other.b == duel->a || other.a == duel->b || other.b == duel->b)) {
            other.status = "cancelled";
            other.reason = "One of the players started another duel.";
            other.endedAt = now;
        }
    }
    notify_locked(duel->a, "duel_accepted", "Honour duel accepted",
                  duel->nameB + " accepted your honour duel. Open the launcher to join the server.", now);
    log(duel->nameB + " accepted " + duel->id + ".");
    assign_servers_locked(now);
    announceOwed_ = true;
    return true;
}

// ---------------------------------------------------------------------------
// Servers
//
// 2 Nov 2026 (second version): a duel server runs the Honour Duels plugin
// (honour duel plugin\honour_duels.sp) on a multi-arena aim map. Up to five
// duels share one server, each in its own arena with its own score. The host
// gives each accepted duel to a server with room ("hd_pair" over RCON), and
// the plugin writes everything that happens to the server's log as
// "HonourDuel ..." lines, which reach the host with the rest of the log.
// ---------------------------------------------------------------------------

void DuelService::assign_servers_locked(long long now)
{
    if (is_fun_day(now)) {
        // Accepted just before midnight on Wednesday: the duel server is
        // switching over to a fun mode, so these cannot be played.
        for (Duel& duel : duels_) {
            if (duel.status == "queued") {
                cancel_locked(duel, kFunDayRefusal, now);
            }
        }
        return;
    }
    for (Duel& duel : duels_) {
        if (duel.status != "queued") {
            continue;
        }
        for (std::size_t i = 0; i < servers_.size(); ++i) {
            Server& server = servers_[i];
            if (static_cast<int>(server.duelIds.size()) >= server.capacity) {
                continue;
            }
            server.duelIds.push_back(duel.id);
            duel.server = static_cast<int>(i);
            begin_setup_locked(duel, now);
            break;
        }
    }
}

void DuelService::begin_setup_locked(Duel& duel, long long now)
{
    Server& server = servers_[static_cast<std::size_t>(duel.server)];
    duel.status = "setup";
    duel.setupAt = now;
    ++duel.setupTries;
    const Weapon* weapon = weapon_locked(duel.weapon);
    const std::string primary = weapon == nullptr || weapon->primary.empty() ? std::string("-") : weapon->primary;
    const std::string secondary = weapon == nullptr || weapon->secondary.empty() ? std::string("-") : weapon->secondary;
    pendingJobs_.push_back({duel.server, "hd_pair " + duel.id + " " + std::to_string(duel.a) + " " +
                                             std::to_string(duel.b) + " " + std::to_string(duel.firstTo) + " " +
                                             primary + " " + secondary});
    log("Pairing " + duel.id + " on duel server " + server.connect + " (try " + std::to_string(duel.setupTries) + ").");
}

void DuelService::release_server_locked(Duel& duel)
{
    if (duel.server < 0 || duel.server >= static_cast<int>(servers_.size())) {
        return;
    }
    std::vector<std::string>& ids = servers_[static_cast<std::size_t>(duel.server)].duelIds;
    ids.erase(std::remove(ids.begin(), ids.end(), duel.id), ids.end());
}

void DuelService::cancel_locked(Duel& duel, const std::string& reason, long long now)
{
    const bool hadServer = duel.server >= 0 && duel.server < static_cast<int>(servers_.size());
    duel.status = "cancelled";
    duel.reason = reason;
    duel.endedAt = now;
    if (hadServer) {
        // The plugin sends both players away and frees the arena.
        pendingJobs_.push_back({duel.server, "hd_cancel " + duel.id});
        release_server_locked(duel);
    }
    for (unsigned long long player : {duel.a, duel.b}) {
        notify_locked(player, "duel_cancelled", "Honour duel called off", reason, now);
    }
    log(duel.id + " cancelled: " + reason);
    announceOwed_ = true;
}

// The duel is over. The score, kills and winner are what the plugin said
// (its "end" line); `how` is played, forfeit or time.
void DuelService::finish_locked(Duel& duel, const std::string& how, long long now)
{
    duel.endedHow = how;
    duel.endedAt = now;
    duel.status = "done";
    if (how == "time") {
        // Too long: the host ends it with the score as it stands.
        duel.winner = duel.roundsA > duel.roundsB ? duel.a : (duel.roundsB > duel.roundsA ? duel.b : 0);
        pendingJobs_.push_back({duel.server, "hd_cancel " + duel.id});
    } else if (how == "forfeit" && duel.winner == 0) {
        const bool aLeft = duel.leftAt.count(duel.a) != 0;
        const bool bLeft = duel.leftAt.count(duel.b) != 0;
        duel.winner = aLeft && !bLeft ? duel.b : (bLeft && !aLeft ? duel.a : 0);
        if (duel.endedByHost) {
            pendingJobs_.push_back({duel.server, "hd_cancel " + duel.id});
        }
    }
    release_server_locked(duel);
    if (!testMode_) {
        DuelRepository::DuelRow row;
        row.playerA = duel.a;
        row.playerB = duel.b;
        row.winner = duel.winner;
        row.roundsA = duel.roundsA;
        row.roundsB = duel.roundsB;
        row.killsA = duel.killsA;
        row.killsB = duel.killsB;
        row.headshotsA = duel.headshotsA;
        row.headshotsB = duel.headshotsB;
        row.map = duel.map;
        row.weapon = duel.weapon;
        row.firstTo = duel.firstTo;
        row.endedHow = how;
        row.startedAt = duel.liveAt;
        row.endedAt = now;
        std::string error;
        if (!repository_.ensure_connected(error) || !repository_.ensure_duel_schema(error) ||
            !repository_.insert_duel(row)) {
            log("Could not save the result of " + duel.id + ": " +
                (error.empty() ? repository_.last_error() : error));
        }
    }
    const std::string score = std::to_string(duel.roundsA) + " to " + std::to_string(duel.roundsB);
    const std::string headline =
        duel.winner == 0 ? "The honour duel between " + duel.nameA + " and " + duel.nameB + " was a draw (" +
                               score + ")."
                         : (duel.winner == duel.a ? duel.nameA : duel.nameB) + " won the honour duel " +
                               (duel.winner == duel.a ? score
                                                      : std::to_string(duel.roundsB) + " to " +
                                                            std::to_string(duel.roundsA)) +
                               (how == "forfeit" ? " (the other player left)." : ".");
    for (unsigned long long player : {duel.a, duel.b}) {
        notify_locked(player, "duel_result", "Honour duel result", headline, now);
    }
    log(duel.id + " finished (" + how + "): " + headline);
    announceOwed_ = true;
}

void DuelService::notify_locked(unsigned long long steamId, const std::string& kind, const std::string& title,
                                const std::string& detail, long long now)
{
    if (testMode_) {
        return;
    }
    std::string error;
    if (repository_.ensure_connected(error)) {
        repository_.add_notification(steamId, kind, title, detail, "{}", now);
    }
}

void DuelService::prune_locked(long long now)
{
    duels_.erase(std::remove_if(duels_.begin(), duels_.end(),
                                [now](const Duel& duel) {
                                    return !open_status(duel.status) &&
                                           now - std::max(duel.endedAt, duel.createdAt) > kKeepFinishedSeconds;
                                }),
                 duels_.end());
    for (auto it = challengeTimes_.begin(); it != challengeTimes_.end();) {
        if (it->second.empty() || now - it->second.back() > 600) {
            it = challengeTimes_.erase(it);
        } else {
            ++it;
        }
    }
}

// ---------------------------------------------------------------------------
// Timers
// ---------------------------------------------------------------------------

void DuelService::tick(long long now)
{
    std::lock_guard<std::mutex> lock(mutex_);
    // Each server sends its log here; the setting is put back now and then
    // in case the server restarted. The first time after the host starts,
    // any duels the plugin still holds are called off: the host no longer
    // knows about them.
    for (std::size_t i = 0; i < servers_.size(); ++i) {
        Server& server = servers_[i];
        if (now - server.preparedAt >= kPrepareEverySeconds) {
            std::string command = "logaddress_delall; ";
            if (!settings_.logAddress.empty()) {
                command += "logaddress_add " + settings_.logAddress + "; ";
            }
            command += "sv_logsecret " + server.secret + "; log on";
            if (!server.cleared) {
                command += "; hd_cancel all";
                server.cleared = true;
            }
            pendingJobs_.push_back({static_cast<int>(i), command});
            server.preparedAt = now;
        }
    }
    for (Duel& duel : duels_) {
        if (duel.status == "challenge" && now - duel.createdAt >= kChallengeSeconds) {
            duel.status = "expired";
            duel.endedAt = now;
            notify_locked(duel.a, "duel_expired", "Honour duel not answered",
                          duel.nameB + " did not answer your honour duel in time.", now);
            announceOwed_ = true;
        } else if (duel.status == "challenge" && gate_.inMatch && gate_.inMatch(std::to_string(duel.a))) {
            // Their cup or Major match was called: that comes first.
            duel.status = "cancelled";
            duel.reason = duel.nameA + "'s match was called, so the challenge was withdrawn.";
            duel.endedAt = now;
            announceOwed_ = true;
        } else if (duel.status == "queued" && now - duel.acceptedAt >= kQueuedSeconds) {
            cancel_locked(duel, "Every duel arena was busy for ten minutes. Try again later.", now);
        } else if (duel.status == "setup" && now - duel.setupAt >= kSetupSeconds) {
            if (duel.setupTries < kSetupTries) {
                begin_setup_locked(duel, now);
            } else {
                cancel_locked(duel, "The duel server did not answer. Try again in a few minutes.", now);
            }
        } else if (duel.status == "warmup") {
            const bool bothIn = duel.present.count(duel.a) != 0 && duel.present.count(duel.b) != 0;
            if (!bothIn && now - duel.mapStartedAt >= kJoinSeconds) {
                std::string who;
                if (duel.present.count(duel.a) == 0 && duel.present.count(duel.b) == 0) {
                    who = "Neither player joined the duel server in time.";
                } else {
                    who = (duel.present.count(duel.a) == 0 ? duel.nameA : duel.nameB) +
                          " did not join the duel server in time.";
                }
                cancel_locked(duel, who, now);
            }
        } else if (duel.status == "live") {
            // The plugin decides a forfeit itself (90 seconds). This is only in
            // case its line never arrives.
            if (duel.decidedAt != 0 && now - duel.decidedAt >= kEndLineSeconds && won_on_score(duel) != 0) {
                // The last round is won and the "end" line got lost on the way.
                duel.winner = won_on_score(duel);
                finish_locked(duel, "played", now);
                continue;
            }
            bool forfeit = false;
            for (const auto& left : duel.leftAt) {
                if (now - left.second >= kForfeitSeconds + 60) {
                    forfeit = true;
                }
            }
            if (forfeit) {
                duel.endedByHost = true;
                finish_locked(duel, "forfeit", now);
            } else if (now - duel.liveAt >= kLongestDuelSeconds) {
                finish_locked(duel, "time", now);
            }
        }
    }
    assign_servers_locked(now);
    prune_locked(now);
    sync_gate_locked();
}

// ---------------------------------------------------------------------------
// The duel server's log
// ---------------------------------------------------------------------------

DuelService::Duel* DuelService::duel_on_server_locked(int serverIndex, unsigned long long steamId)
{
    for (Duel& duel : duels_) {
        if (duel.server == serverIndex && playing_status(duel.status) && (duel.a == steamId || duel.b == steamId)) {
            return &duel;
        }
    }
    return nullptr;
}

// One log line from duel server `serverIndex` (the UDP listener, or the tests).
void DuelService::on_log_line(int serverIndex, const std::string& line, long long now)
{
    const duel_log::Event event = duel_log::parse_line(line);
    if (event.kind == duel_log::Kind::None) {
        return;
    }
    std::vector<Job> jobs;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (serverIndex < 0 || serverIndex >= static_cast<int>(servers_.size())) {
            return;
        }
        Server& server = servers_[static_cast<std::size_t>(serverIndex)];
        const auto field = [&event](const char* key) {
            const auto found = event.fields.find(key);
            return found == event.fields.end() ? std::string() : found->second;
        };
        const auto number = [&field](const char* key) { return std::atoi(field(key).c_str()); };

        if (event.kind == duel_log::Kind::Plugin) {
            Duel* duel = field("duel").empty() ? nullptr : find_locked(field("duel"));
            if (duel != nullptr && duel->server != serverIndex) {
                duel = nullptr;   // a line about a duel this server does not have
            }
            if (event.word == "arenas") {
                // The map has loaded: how many duels fit (at most five, ten players).
                server.capacity = std::max(0, std::min(settings_.perServer, number("count")));
                log("Duel server " + server.connect + " has " + field("count") + " arenas on " + field("map") +
                    " (room for " + std::to_string(server.capacity) + " duels).");
                if (server.capacity == 0) {
                    log("Duel server " + server.connect + " has no arenas: is a multi 1v1 map loaded?");
                }
            } else if (event.word == "paired" && duel != nullptr && duel->status == "setup") {
                duel->status = "warmup";
                duel->mapStartedAt = now;
                announceOwed_ = true;
                log(duel->id + " is in arena " + field("arena") + ".");
            } else if (event.word == "refused" && duel != nullptr && duel->status == "setup") {
                const std::string reason = field("reason");
                release_server_locked(*duel);
                if (reason == "full") {
                    // Fewer free arenas than the host thought: wait for the next one.
                    server.capacity = static_cast<int>(server.duelIds.size());
                    duel->status = "queued";
                    duel->server = -1;
                } else {
                    duel->server = -1;
                    cancel_locked(*duel, reason == "busy" ? "One of you is already in a duel on the server."
                                                          : "The duel server could not take this duel.",
                                  now);
                }
            } else if (event.word == "live" && duel != nullptr && duel->status == "warmup") {
                duel->status = "live";
                duel->liveAt = now;
                announceOwed_ = true;
                log(duel->id + " has started.");
            } else if (event.word == "score" && duel != nullptr && duel->status == "live") {
                duel->roundsA = number("a");
                duel->roundsB = number("b");
                duel->killsA = number("ka");
                duel->killsB = number("kb");
                duel->headshotsA = number("hsa");
                duel->headshotsB = number("hsb");
                if (duel->decidedAt == 0 && won_on_score(*duel) != 0) {
                    duel->decidedAt = now;
                }
                announceOwed_ = true;
            } else if (event.word == "left" && duel != nullptr) {
                const unsigned long long who = std::strtoull(field("steam").c_str(), nullptr, 10);
                if (who == duel->a || who == duel->b) {
                    duel->leftAt[who] = now;
                    duel->present.erase(who);
                    announceOwed_ = true;
                }
            } else if (event.word == "end" && duel != nullptr && playing_status(duel->status)) {
                duel->roundsA = number("a");
                duel->roundsB = number("b");
                duel->killsA = number("ka");
                duel->killsB = number("kb");
                duel->headshotsA = number("hsa");
                duel->headshotsB = number("hsb");
                const unsigned long long winner = std::strtoull(field("winner").c_str(), nullptr, 10);
                duel->winner = winner == duel->a || winner == duel->b ? winner : 0;
                if (duel->liveAt == 0) {
                    duel->liveAt = now;
                }
                finish_locked(*duel, field("how") == "forfeit" ? "forfeit" : "played", now);
            }
        } else if (event.kind == duel_log::Kind::Validated || event.kind == duel_log::Kind::Entered ||
                   event.kind == duel_log::Kind::SwitchedTeam) {
            Duel* duel = event.a.steamId == 0 ? nullptr : duel_on_server_locked(serverIndex, event.a.steamId);
            if (duel != nullptr) {
                if (duel->present.insert(event.a.steamId).second) {
                    announceOwed_ = true;
                }
                duel->leftAt.erase(event.a.steamId);
            }
        } else if (event.kind == duel_log::Kind::Disconnected) {
            Duel* duel = event.a.steamId == 0 ? nullptr : duel_on_server_locked(serverIndex, event.a.steamId);
            if (duel != nullptr) {
                duel->present.erase(event.a.steamId);
                announceOwed_ = true;
            }
        }
        sync_gate_locked();
        if (testMode_) {
            return;  // the tests read pendingJobs_ through tick/test_rcon_log
        }
        jobs.swap(pendingJobs_);
    }
    run_jobs(std::move(jobs));
    announce();
}

// ---------------------------------------------------------------------------
// For the tests
// ---------------------------------------------------------------------------

std::string DuelService::test_challenge(unsigned long long from, unsigned long long to, const std::string& map,
                                        const std::string& weapon, long long now, std::string& errorOut, bool agreed,
                                        std::string* askOut)
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::string ask;
    const std::string id = challenge_locked(from, to, map, weapon, now, agreed, errorOut, ask);
    sync_gate_locked();
    if (askOut != nullptr) *askOut = ask;
    return id;
}

bool DuelService::test_accept(unsigned long long by, const std::string& duelId, long long now, std::string& errorOut,
                              bool agreed, std::string* askOut)
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::string ask;
    const bool ok = accept_locked(by, duelId, now, agreed, errorOut, ask);
    sync_gate_locked();
    if (askOut != nullptr) *askOut = ask;
    return ok;
}

bool DuelService::test_find(const std::string& duelId, Duel& out) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (const Duel& duel : duels_) {
        if (duel.id == duelId) {
            out = duel;
            return true;
        }
    }
    return false;
}

std::vector<std::string> DuelService::test_rcon_log() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> out = rconLog_;
    for (const Job& job : pendingJobs_) {
        out.push_back(std::to_string(job.server) + ": " + job.command);
    }
    return out;
}

}  // namespace cs
