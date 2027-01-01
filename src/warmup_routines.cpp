// Saves a routine and writes the files the game needs to play it. What other
// files may use from here is listed in warmup_routines.hpp.

#include "csgo_project/warmup_routines.hpp"

#include "csgo_project/game_routine_carried.hpp"
#include "csgo_project/game_routine_files.hpp"
#include "csgo_project/names_when_aiming.hpp"
#include "csgo_project/warmup_movements.hpp"
#include "csgo_project/warmup_quiet_log.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#include <initializer_list>
#include <iterator>
#include <random>
#include <sstream>
#include <system_error>
#include <vector>

// See warmup_routines.hpp.

namespace cs {
namespace warmup {

const char* const kStartConfig = "cs_routine_start";
const char* const kResumeConfig = "cs_routine_resume";

namespace {

const char* const kLogName = "cs_routine.log";
const std::size_t kMaxDrills = 12;
const std::size_t kMaxStore = 512 * 1024;
const std::uintmax_t kMaxLogRead = 512 * 1024;

// The guns a drill can hand the player. Anything else is refused, because the
// name goes into a console command.
const char* const kWeapons[] = {
    "weapon_ak47", "weapon_m4a1", "weapon_m4a1_silencer", "weapon_awp", "weapon_ssg08", "weapon_galilar",
    "weapon_famas", "weapon_aug", "weapon_sg556", "weapon_mp9", "weapon_mac10", "weapon_ump45",
    "weapon_deagle", "weapon_usp_silencer", "weapon_glock", "weapon_hkp2000", "weapon_p250", "weapon_fiveseven",
    "weapon_tec9", "weapon_cz75a",
};

bool safe_map_name(const std::string& name)
{
    if (name.empty() || name.size() > 48) {
        return false;
    }
    for (unsigned char c : name) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
    }
    return true;
}

// A normal map: a bomb or hostage map, not an aim, practice or arms race map.
bool normal_map(const std::string& name)
{
    return name.compare(0, 3, "de_") == 0 || name.compare(0, 3, "cs_") == 0;
}

// The training modes (30 Nov 2026), the way Refrag's work. Route modes walk
// the blue line on the floor, hold modes keep you on a spot pros held at the
// Major, and the rest need nothing but the map.
struct Mode {
    const char* name;
    char kind; // 'r' route, 'h' hold, 'f' free
};

const Mode kModes[] = {
    {"prefire", 'r'},  {"angles", 'r'},    {"xfire", 'r'},     {"rapid", 'r'},    {"retake", 'r'},
    {"clutch", 'r'},   {"bhop", 'r'},      {"quickfire", 'h'}, {"blitz", 'h'},    {"awpflick", 'h'},
    {"awphold", 'h'},  {"quickscope", 'h'}, {"repeek", 'h'},   {"transfer", 'h'}, {"duels", 'h'},
    {"defender", 'h'}, {"stoppush", 'h'},  {"trade", 'h'},     {"pop", 'h'},      {"aimbotz", 'h'},
    {"recoil", 'h'},   {"dm", 'f'},        {"nadr", 'f'},      {"ladder", 'f'},  {"walkdm", 'f'},
    // My movements (22 Dec 2026): runs a movement the player recorded, or is
    // free roam for recording new ones.
    {"mymove", 'f'},
};

const Mode* find_mode(const std::string& name)
{
    for (const Mode& mode : kModes) {
        if (name == mode.name) {
            return &mode;
        }
    }
    return nullptr;
}

const game_routine_files::MapFile* map_file(const std::string& map)
{
    for (const auto& file : game_routine_files::kMapFiles) {
        if (map == file.map) {
            return &file;
        }
    }
    return nullptr;
}

int map_routes(const std::string& map)
{
    const auto* file = map_file(map);
    return file ? file->routes : 0;
}

// How many generated routes a map has for one side, "t" or "ct", and when
// `site` is "A" or "B" for that site only (23 Dec 2026): the page says so
// honestly when there are none, instead of the drill quietly playing others.
int map_routes_for(const std::string& map, const std::string& side, const std::string& site, bool own)
{
    const auto* file = map_file(map);
    if (!file) {
        return 0;
    }
    const std::string text(reinterpret_cast<const char*>(file->data), file->size);
    // the owner's own prefire routes are on the end of the same data (see
    // tools/generate_game_routine_files.py); Prefires plays them too.
    const auto ownAt = text.find("].prefire <-");
    std::size_t from = 0;
    std::size_t to = 0;
    if (own) {
        if (ownAt == std::string::npos) {
            return 0;
        }
        from = ownAt;
        to = text.size();
    } else {
        from = text.find("routes = [");
        to = text.find("holds = [");
        if (from == std::string::npos || to == std::string::npos || to < from) {
            return 0;
        }
    }
    const std::string want = "side = \"" + side + "\", site = \"" + site;
    int count = 0;
    for (auto at = text.find(want, from); at != std::string::npos && at < to; at = text.find(want, at + 1)) {
        ++count;
    }
    return count;
}

int map_holds(const std::string& map)
{
    const auto* file = map_file(map);
    return file ? file->holds : 0;
}

// How many ready-made grenade lineups NADR has on a map.
int map_nades(const std::string& map)
{
    for (const auto& file : game_routine_files::kNadeFiles) {
        if (map == file.map) {
            return file.lineups;
        }
    }
    return 0;
}

// Warm-ups only use maps with routes or spots to hold (30 Nov 2026). Maps that
// would only have deathmatch and grenade practice are left out.
bool warmup_map(const std::string& map)
{
    return map_routes(map) > 0 || map_holds(map) > 0;
}

bool is_file(const std::filesystem::path& path)
{
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec);
}

// True when the file already holds exactly these bytes.
bool holds(const std::filesystem::path& path, const char* data, std::size_t size)
{
    std::error_code ec;
    const std::uintmax_t there = std::filesystem::file_size(path, ec);
    if (ec || there != size) {
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    std::string now(size, '\0');
    in.read(&now[0], static_cast<std::streamsize>(size));
    return static_cast<std::size_t>(in.gcount()) == size && now.compare(0, size, data, size) == 0;
}

// Writes a file so that nobody ever sees half of it.
bool write_file(const std::filesystem::path& path, const char* data, std::size_t size)
{
    if (holds(path, data, size)) {
        return true;
    }
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    // Written under a spare name and swapped in (23 Dec 2026, from the
    // review), so a full disk never leaves half a script where the whole one
    // was. When the swap cannot be done the file is written in place, as
    // before. A read-only file is NOT made writable here: this also writes
    // into the player's own config files, and a file they locked stays theirs
    // (own_script_ready does that for our own scripts only).
    {
        std::filesystem::path spare = path;
        spare += ".cs_new";
        bool whole = false;
        {
            std::ofstream out(spare, std::ios::binary | std::ios::trunc);
            if (out) {
                out.write(data, static_cast<std::streamsize>(size));
                out.flush();
                whole = static_cast<bool>(out);
            }
        }
        if (whole) {
            std::filesystem::rename(spare, path, ec);
            if (!ec) {
                return true;
            }
        }
        ec.clear();
        std::filesystem::remove(spare, ec);
        if (!whole) {
            return false;  // not even the spare could be written: the old file is left whole
        }
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        return false;
    }
    out.write(data, static_cast<std::streamsize>(size));
    return static_cast<bool>(out);
}

// For one of OUR OWN scripts in scripts\vscripts\csgo_project, before it
// is written: a read-only copy an older install left is made writable, and a
// spare file left by a launcher that was closed half way through a write is
// removed (the game file check would note it as an unknown file).
void own_script_ready(const std::filesystem::path& path)
{
    std::error_code ec;
    std::filesystem::permissions(path, std::filesystem::perms::owner_write, std::filesystem::perm_options::add, ec);
    ec.clear();
    std::filesystem::path spare = path;
    spare += ".cs_new";
    std::filesystem::remove(spare, ec);
}

bool write_file(const std::filesystem::path& path, const std::string& text)
{
    return write_file(path, text.data(), text.size());
}

long long clamp(long long value, long long low, long long high)
{
    return std::max(low, std::min(high, value));
}

// Letters, digits, spaces, "-" and "_" only, so the name can sit inside a
// quoted string in the routine file.
std::string safe_name(const std::string& text)
{
    std::string out;
    for (unsigned char c : text) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '-' ||
            c == '_') {
            out.push_back(static_cast<char>(c));
        }
        if (out.size() >= 40) {
            break;
        }
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out.empty() ? std::string("Warm-up") : out;
}

struct Drill {
    std::string type;
    std::string map;
    std::string weapon;
    std::string goal;
    std::string side;
    std::string variant;
    long long kills = 30;
    long long seconds = 300;
    long long bots = 6;
    long long difficulty = 1;
    bool headshots = false;
    bool offset = true;
    bool noReload = false;
    // My movements: the movement's id and name, empty for free roam.
    std::string moveId;
    std::string moveName;
};

// Reads one drill of a routine and puts right what is not allowed.
bool read_drill(const std::filesystem::path& csgo, const json::Value& in, std::size_t number, Drill& out,
                std::string& error, const std::vector<Movement>& moves)
{
    const std::string where = "Drill " + std::to_string(number) + ": ";
    out.type = in["type"].as_string();
    // Routines saved before 30 Nov 2026: spray control is the Recoil Trainer
    // now, and utility practice is NADR.
    if (out.type == "spray") {
        out.type = "recoil";
    } else if (out.type == "utility") {
        out.type = "nadr";
    }
    const Mode* mode = find_mode(out.type);
    if (mode == nullptr) {
        error = where + "this launcher does not know that kind of drill.";
        return false;
    }
    out.map = in["map"].as_string();
    if (!safe_map_name(out.map)) {
        error = where + "pick a map.";
        return false;
    }
    // Normal maps only (29 Nov 2026): no aim or practice maps.
    if (!normal_map(out.map)) {
        error = where + "pick one of the normal maps.";
        return false;
    }
    if (!warmup_map(out.map)) {
        error = where + out.map + " is not used for warm-ups, so pick another map.";
        return false;
    }
    if (!is_file(csgo / "maps" / (out.map + ".bsp"))) {
        error = where + "the map " + out.map + " is not in your game.";
        return false;
    }
    if (out.type != "nadr" && out.type != "mymove" && !is_file(csgo / "maps" / (out.map + ".nav"))) {
        error = where + "bots cannot find their way around " + out.map + ", so pick another map.";
        return false;
    }
    if (mode->kind == 'r' && map_routes(out.map) == 0) {
        error = where + "there are no routes on " + out.map + " yet, so pick another map for this mode.";
        return false;
    }
    if (mode->kind == 'h' && map_holds(out.map) == 0) {
        error = where + "there are no spots to hold on " + out.map + " yet, so pick another map for this mode.";
        return false;
    }
    out.weapon.clear();
    const std::string weapon = in["weapon"].as_string();
    for (const char* known : kWeapons) {
        if (weapon == known) {
            out.weapon = weapon;
        }
    }
    out.goal = in["goal"].as_string() == "time" ? "time" : "kills";
    // NADR counts lineups landed; a map with no ready-made lineups is free
    // practice, which can only be timed.
    if (out.type == "nadr" && map_nades(out.map) == 0) {
        out.goal = "time";
    }
    // My movements: a movement kept on this PC, on the drill's own map (its
    // points are places on that map). None picked is free roam, timed.
    // The route drills can walk one as their route (22 Dec 2026), with the
    // bots put along it the usual way; none picked is the map's own routes.
    out.moveId.clear();
    out.moveName.clear();
    const bool ownRoute = out.type == "prefire" || out.type == "angles" || out.type == "xfire" ||
                          out.type == "rapid" || out.type == "clutch";
    if (out.type == "mymove" || ownRoute) {
        const std::string id = in["move"].as_string();
        if (id.empty()) {
            if (out.type == "mymove") {
                out.goal = "time";
            }
        } else {
            const Movement* found = nullptr;
            for (const Movement& m : moves) {
                if (m.id == id) {
                    found = &m;
                }
            }
            if (found == nullptr) {
                error = where + "that movement is not on this PC any more. Pick another one.";
                return false;
            }
            if (found->map != out.map) {
                error = where + "\"" + found->name + "\" was made on " + found->map + ", so it can only run there.";
                return false;
            }
            out.moveId = found->id;
            out.moveName = found->name;
        }
    }
    out.kills = clamp(in["kills"].as_integer(30), 1, 500);
    out.seconds = clamp(in["seconds"].as_integer(300), 30, 3600);
    out.bots = clamp(in["bots"].as_integer(6), 1,
                     (out.type == "dm" || out.type == "ladder" || out.type == "walkdm") ? 15 : 10);
    out.difficulty = clamp(in["difficulty"].as_integer(1), 0, 4);
    out.headshots = in["headshots"].as_bool(false);
    out.offset = in["offset"].as_bool(true);
    out.noReload = in["noReload"].as_bool(false);
    const std::string side = in["side"].as_string();
    out.side = (side == "t" || side == "ct") ? side : std::string("any");
    // Which site for the route modes, or the target layout for Pop.
    const std::string variant = in["variant"].as_string();
    out.variant.clear();
    for (const char* known : {"A", "B", "grid", "micro", "wide", "headshot", "all", "smoke", "fire", "flash", "he",
                             "step3", "step5", "step8", "step10", "step15", "stand", "walk"}) {
        if (variant == known) {
            out.variant = variant;
        }
    }
    return true;
}

std::vector<std::string> split(const std::string& line, char separator)
{
    std::vector<std::string> parts;
    std::string part;
    for (char c : line) {
        if (c == separator) {
            parts.push_back(part);
            part.clear();
        } else {
            part.push_back(c);
        }
    }
    parts.push_back(part);
    return parts;
}

long long number(const std::string& text)
{
    long long value = 0;
    bool any = false;
    for (char c : text) {
        if (c < '0' || c > '9') {
            break;
        }
        any = true;
        if (value < 100000000000LL) {
            value = value * 10 + (c - '0');
        }
    }
    return any ? value : 0;
}


// The game runs cfg/gamemode_casual_server.cfg (if there is one) after its
// own casual settings each time a casual map loads. Our line in it calls
// wu_mapstart, which does nothing unless a routine has just set it (an
// unknown name only prints a line in the console), so a crash half way
// through a routine cannot leave a player's own casual games without bots.
// A file the player already has is never overwritten: our two lines are
// added to the end and taken away again when the routine is over
// (quiet_map_start_remove). A file we made ourselves says so on its first
// line, and only that one is ever deleted. 23 Dec 2026.
const char* const kCasualServerFile = "gamemode_casual_server.cfg";
const char* const kOurLineMade = "// Made by the CS:GO Project launcher for warm-up routines: does nothing outside a routine.";
const char* const kOurLineAdded = "// Added by the CS:GO Project launcher for warm-up routines: does nothing outside a routine.";
// The same, when the player's file had no line break at its end and one was
// added before our lines: it is taken off again with them.
const char* const kOurLineAddedBreak = "// Added by the CS:GO Project launcher for warm-up routines (after a line break): does nothing outside a routine.";
const char* const kOurCall = "wu_mapstart";
const char* const kRoutineSettings = "cs_routine_settings";

// The routine's own settings (WU.BaseSettings in 040_server_settings_and_loadout.nut,
// keep the two the same), set while the map loads so the player never sees
// the eight "Server cvar ... changed" lines; the routine sets them again,
// and a value that does not change prints nothing.
const char* const kRoutineSettingsText =
    "// Written by the CS:GO Project launcher when a warm-up routine is started.\n"
    "mp_do_warmup_period 0\nmp_warmuptime 0\nmp_freezetime 0\nmp_roundtime 60\nmp_roundtime_defuse 60\n"
    "mp_roundtime_hostage 60\nmp_ignore_round_win_conditions 1\nmp_respawn_on_death_ct 1\nmp_respawn_on_death_t 1\n"
    "mp_respawn_immunitytime 0\nmp_respawnwavetime_ct 0\nmp_respawnwavetime_t 0\nmp_autoteambalance 0\n"
    "mp_limitteams 0\nbot_quota_mode normal\nbot_chatter off\nmp_free_armor 2\nmp_buy_anywhere 1\n"
    "mp_buytime 99999\nmp_maxmoney 0\nmp_startmoney 0\nmp_afterroundmoney 0\nmp_death_drop_gun 0\n"
    "mp_death_drop_grenade 0\nmp_match_end_restart 0\nmp_timelimit 0\nmp_maxrounds 999\nmp_playercashawards 0\n"
    "mp_teamcashawards 0\nmp_give_player_c4 0\nmp_solid_teammates 1\nmp_teammates_are_enemies 0\n"
    "mp_friendlyfire 0\nsv_infinite_ammo 2\nbot_allow_grenades 0\nmp_autokick 0\nspec_freeze_time 1\n"
    "spec_freeze_panel_extended_time 0\n";

// False when the file could not be opened or read to the end (review round
// 1: a file another program held open read as empty, and the player's own
// lines were lost). Then the player's file is not touched at all.
bool read_whole(const std::filesystem::path& path, std::string& text)
{
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    text.assign(static_cast<std::size_t>(size), '\0');
    if (size > 0 && !in.read(&text[0], static_cast<std::streamsize>(size))) {
        return false;
    }
    return static_cast<std::size_t>(in.gcount()) == static_cast<std::size_t>(size) || size == 0;
}

// The player's file is replaced in one step: written next to it first, then
// moved over it, so it is never left half written.
bool replace_file(const std::filesystem::path& path, const std::string& text)
{
    std::filesystem::path temp = path;
    temp += ".cs_launcher_tmp";
    if (!write_file(temp, text)) {
        std::error_code ec;
        std::filesystem::remove(temp, ec);
        return false;
    }
#ifdef _WIN32
    const bool moved = MoveFileExW(temp.wstring().c_str(), path.wstring().c_str(),
                                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    std::error_code rec;
    std::filesystem::rename(temp, path, rec);
    const bool moved = !rec;
#endif
    if (!moved) {
        std::error_code ec;
        std::filesystem::remove(temp, ec);
    }
    return moved;
}

// Writes the settings a routine's map starts with.
bool quiet_map_start(const std::filesystem::path& csgo)
{
    if (!write_file(csgo / "cfg" / (std::string(kRoutineSettings) + ".cfg"), std::string(kRoutineSettingsText))) {
        return false;
    }
    const std::filesystem::path path = csgo / "cfg" / kCasualServerFile;
    if (!is_file(path)) {
        return write_file(path, std::string(kOurLineMade) + "\n" + kOurCall + "\n");
    }
    std::string text;
    if (!read_whole(path, text)) {
        return false;
    }
    if (text.find(kOurLineMade) != std::string::npos || text.find(kOurLineAdded) != std::string::npos ||
        text.find(kOurLineAddedBreak) != std::string::npos) {
        return true;
    }
    const char* marker = kOurLineAdded;
    if (!text.empty() && text.back() != '\n') {
        text += "\n";
        marker = kOurLineAddedBreak;
    }
    text += std::string(marker) + "\n" + kOurCall + "\n";
    return replace_file(path, text);
}

// The config the game runs to start (or carry on) a routine. The console log
// is how the results come back; sv_cheats is what lets a local game run the
// routine script, hand out guns and place the bots. `index` is the drill to
// start from: 0 for a new routine, or the drill to carry on with after the
// launcher has started a fresh game because the old one was low on memory.
// What the game does as each map of a routine loads, run from
// gamemode_casual_server.cfg (see quiet_map_start). 23 Dec 2026, video test:
// casual mode filled the map with 10 bots, the routine then kicked them all
// ("Player BOT ... left the game" down the chat) and moved you to your side
// (you "killed yourself" in the kill feed). Now no bots join and you start on
// the drill's side. It clears itself after one use, so a normal offline game
// started later is untouched; the routine sets it again before a map change.
std::string map_start_alias(const std::string& side)
{
    const std::string teams = side == "t" ? "mp_humanteam t; bot_join_team ct"
                            : side == "ct" ? "mp_humanteam ct; bot_join_team t"
                                           : "mp_humanteam any; bot_join_team any";
    return "alias wu_noop \"\"\n"
           "alias wu_mapoff \"alias wu_mapstart wu_noop\"\n"
           "alias wu_mapstart \"bot_quota 0; " + teams + "; exec " + kRoutineSettings + "; wu_mapoff\"\n";
}

std::string start_config(long long token, int index, const std::string& map, const std::string& side, bool quietLog)
{
    std::ostringstream cfg;
    cfg << "// Written by the CS:GO Project launcher when a warm-up routine is started.\n"
        // 25 Dec 2026: with the quiet log the routine writes its lines itself (warmup_quiet_log.hpp).
        << quiet_log::start_line(quietLog, kLogName)
        << "sv_cheats 1\n"
        // No warm-up period when the map loads: the routine starts straight away.
        << "mp_do_warmup_period 0\n"
        << "setinfo cs_routine_hud \"\"\n"
        << "setinfo cs_routine_go \"r" << token << "_" << index << "\"\n"
        << "alias wu_next \"script WU_Skip()\"\n"
        << "alias wu_restart \"script WU_Restart()\"\n"
        << "alias wu_quit \"script WU_Quit()\"\n"
        << "alias wu_again \"script WU_Again()\"\n"
        << "alias wu_rethrow \"script WU_Rethrow()\"\n"
        << "alias wu_clear \"script WU_Clear()\"\n"
        << "alias wu_spot \"script WU_Spot()\"\n"
        // 1 Dec 2026: the game throws the lineup for you, and a jump throw key
        // (jump and let go of the grenade on the same tick) for jump lineups.
        << "alias wu_show \"script WU_Show()\"\n"
        << "alias wu_nadecam \"script WU_NadeCam()\"\n"
        // 3 Dec 2026: a bot throws the lineup you are on, for you to watch.
        << "alias wu_watch \"script WU_Watch()\"\n"
        // 3 Dec 2026: R still reloads, and in Utility Hub it also starts
        // WATCH (the owner's choice of key). Put back to plain reload when the
        // routine ends; the launch file keeps a plain +wu_r for any game that
        // closes mid-routine.
        // The script call goes first (4 Dec 2026, play test): the game adds
        // the key's number to the end of a + command, so with the script
        // last it read "script WU_Key() 19" and failed every time.
        << "alias +wu_r \"script WU_Key(); +reload\"\n"
        << "alias -wu_r \"-reload\"\n"
        << "bind r +wu_r\n"
        << "alias +wu_jumpthrow \"+jump; -attack; -attack2\"\n"
        << "alias -wu_jumpthrow \"-jump\"\n"
        << map_start_alias(side)
        // 29 Dec 2026: the words that hide and show the names when aiming (names_when_aiming.hpp).
        << "exec " << names_when_aiming::kWordsCfg << "\n"
        << "game_type 0\n"
        << "game_mode 0\n"
        << "map " << map << "\n";
    return cfg.str();
}

} // namespace

// The normal maps (de_ and cs_) in the game's maps folder that the training
// modes have routes or spots to hold on (the rest are left out of warm-ups),
// each with whether bots can walk it (it has a .nav file) and how many routes
// and spots to hold the training modes have on it.
json::Value maps(const std::filesystem::path& csgo)
{
    json::Value list = json::Value::array();
    std::error_code ec;
    std::vector<std::string> names;
    for (std::filesystem::directory_iterator it(csgo / "maps", ec), end; !ec && it != end; it.increment(ec)) {
        const std::filesystem::path path = it->path();
        if (path.extension() != ".bsp") {
            continue;
        }
        const std::string name = path.stem().u8string();
        if (safe_map_name(name) && normal_map(name) && warmup_map(name)) {
            names.push_back(name);
        }
    }
    std::sort(names.begin(), names.end());
    for (const std::string& name : names) {
        json::Value map = json::Value::object();
        map.set("name", name);
        map.set("bots", is_file(csgo / "maps" / (name + ".nav")));
        map.set("routes", map_routes(name));
        // Same keys for the owner's own prefire routes (ownBy), which only
        // Prefires plays. An own route with no site counts for its side only.
        for (const bool own : {false, true}) {
            json::Value by = json::Value::object();
            for (const char* side : {"t", "ct"}) {
                by.set(side, map_routes_for(name, side, "", own));
                for (const char* site : {"A", "B"}) {
                    by.set(std::string(side) + site, map_routes_for(name, side, site, own));
                }
            }
            map.set(own ? "ownBy" : "routesBy", std::move(by));
        }
        map.set("holds", map_holds(name));
        map.set("nades", map_nades(name));
        list.push_back(std::move(map));
    }
    return list;
}

Prepared prepare(const std::filesystem::path& csgo, const json::Value& routine)
{
    return prepare(csgo, routine, std::vector<Movement>());
}

Prepared prepare(const std::filesystem::path& csgo, const json::Value& routine, const std::vector<Movement>& moves)
{
    return prepare(csgo, routine, moves, quiet_log::kStandard);
}

// Writes every file the game needs to play a routine.
Prepared prepare(const std::filesystem::path& csgo, const json::Value& routine, const std::vector<Movement>& moves,
                 bool quietLog)
{
    Prepared result;
    if (csgo.empty() || !is_file(csgo / "gameinfo.txt")) {
        result.error = "The launcher does not know where the game is installed yet. Start the game from the "
                       "launcher once, then try again.";
        return result;
    }
    const auto& items = routine["drills"].items();
    if (items.empty()) {
        result.error = "Add at least one drill to the routine first.";
        return result;
    }
    if (items.size() > kMaxDrills) {
        result.error = "A routine can hold " + std::to_string(kMaxDrills) + " drills at most.";
        return result;
    }
    std::vector<Drill> drills;
    for (std::size_t i = 0; i < items.size(); ++i) {
        Drill drill;
        if (!read_drill(csgo, items[i], i + 1, drill, result.error, moves)) {
            return result;
        }
        drills.push_back(drill);
    }

    std::random_device device;
    std::mt19937 engine(device());
    result.token = std::uniform_int_distribution<long long>(100000, 999999999)(engine);

    const std::filesystem::path scripts = csgo / "scripts" / "vscripts" / "csgo_project";
    // Testing (1 Dec 2026): with a file called "keep my scripts.txt" in that
    // folder, the launcher leaves the mode scripts already there alone, so a
    // fixed script can be tried straight away without building the launcher
    // again. Players never have this file, so they always get the scripts
    // built into the launcher.
    std::error_code keepError;
    const bool keepScripts = std::filesystem::exists(scripts / "keep my scripts.txt", keepError);
    bool written = true;
    if (!keepScripts) {
        // The same names and contents the game file check's list holds
        // (game_routine_carried.hpp).
        for (const game_routine_files::Carried& file : game_routine_files::carried()) {
            own_script_ready(scripts / file.name);
            written = written && write_file(scripts / file.name, reinterpret_cast<const char*>(file.data), file.size);
        }
    }

    // The token of the start before (22 Dec 2026): the routine script uses it
    // so the first route of a drill is not the one played first last time
    // (OrderAt in the routine script). Read from the old data file before it
    // is written again; 0 when there is none.
    long long lastToken = 0;
    {
        std::ifstream old(scripts / "cs_routine_data.nut");
        std::string line;
        for (int n = 0; n < 8 && std::getline(old, line); ++n) {
            const std::size_t at = line.find("token = ");
            if (at != std::string::npos) {
                lastToken = std::strtoll(line.c_str() + at + 8, nullptr, 10);
                break;
            }
        }
        if (lastToken < 0 || lastToken > 999999999) {
            lastToken = 0;
        }
    }

    std::ostringstream data;
    data << "// Written by the CS:GO Project launcher when a warm-up routine is started.\n"
         << "::WU_DATA <- {\n"
         << "\ttoken = " << result.token << ",\n"
         << "\tlast = " << lastToken << ",\n"
         << "\tname = \"" << safe_name(routine["name"].as_string()) << "\",\n"
         << "\tfinish = \"" << (routine["finish"].as_string() == "stay" ? "stay" : "menu") << "\",\n"
         << quiet_log::data_line(quietLog)
         << "\ttasks = [\n";
    for (const Drill& d : drills) {
        // Walking Deathmatch and Streak Ladder became ways to play Bot
        // Deathmatch (20 Dec 2026). The game still has the three, so the
        // choice picks which one it plays.
        std::string type = d.type;
        std::string variant = d.variant;
        if (type == "dm" && variant == "walk") {
            type = "walkdm";
            variant.clear();
        } else if (type == "dm" && variant.rfind("step", 0) == 0) {
            type = "ladder";
        } else if (variant == "stand" || variant == "walk") {
            variant.clear();
        }
        data << "\t\t{ type = \"" << type << "\", map = \"" << d.map << "\", weapon = \"" << d.weapon
             << "\", goal = \"" << d.goal << "\", kills = " << d.kills << ", secs = " << d.seconds
             << ", hs = " << (d.headshots ? "true" : "false") << ", bots = " << d.bots << ", diff = "
             << d.difficulty << ", side = \"" << d.side << "\", offset = " << (d.offset ? "true" : "false")
             << ", noreload = " << (d.noReload ? "true" : "false") << ", variant = \"" << variant << "\"";
        if (d.type == "mymove" || !d.moveName.empty()) {
            data << ", move = \"" << d.moveName << "\"";
        }
        data << " },\n";
    }
    data << "\t],\n";
    // My movements (22 Dec 2026): the movements kept for the routine's maps,
    // for !moves and !play in the game, and the ones the drills picked.
    std::vector<std::string> routineMaps;
    std::vector<std::string> picked;
    for (const Drill& d : drills) {
        routineMaps.push_back(d.map);
        if (!d.moveId.empty()) {
            picked.push_back(d.moveId);
        }
    }
    data << moves_library(moves, routineMaps, picked) << "};\n";
    own_script_ready(scripts / "cs_routine_data.nut");
    written = written && write_file(scripts / "cs_routine_data.nut", data.str());

    // The config the game runs (see start_config).
    const std::string cfgText = start_config(result.token, 0, drills.front().map, drills.front().side, quietLog);
    written = written && write_file(csgo / "cfg" / (std::string(kStartConfig) + ".cfg"), cfgText);
    // Without it the routine still runs, as before 23 Dec 2026 (bots kicked
    // at the start), for example when the player's casual file is read-only.
    quiet_map_start(csgo);
    if (!written) {
        result.error = "The launcher could not write the routine into the game folder. Check that the game "
                       "folder is not read-only.";
        return result;
    }

    // The last routine's log goes, so the new one is read by itself.
    std::error_code ec;
    std::filesystem::remove(csgo / kLogName, ec);

    result.ok = true;
    result.firstMap = drills.front().map;
    result.drills = static_cast<int>(drills.size());
    return result;
}

// Brings the scripts in the game folder up to date.
int refresh_scripts(const std::filesystem::path& csgo)
{
    const std::filesystem::path scripts = csgo / "scripts" / "vscripts" / "csgo_project";
    std::error_code ec;
    if (!std::filesystem::is_directory(scripts, ec) || ec) {
        return 0;  // never started a warm-up: nothing of ours is there
    }
    if (std::filesystem::exists(scripts / "keep my scripts.txt", ec)) {
        return 0;  // a tester's own scripts stay (see prepare)
    }
    {
        // A spare of the routine's data file, left by a launcher closed half way.
        std::filesystem::path spare = scripts / "cs_routine_data.nut.cs_new";
        std::filesystem::remove(spare, ec);
        ec.clear();
    }
    int written = 0;
    for (const game_routine_files::Carried& file : game_routine_files::carried()) {
        const char* const data = reinterpret_cast<const char*>(file.data);
        own_script_ready(scripts / file.name);
        if (!holds(scripts / file.name, data, file.size) && write_file(scripts / file.name, data, file.size)) {
            ++written;
        }
    }
    return written;
}

// How much memory the open game has left, in MB, from the last "memory:" line
// the GC wrote to gc_log.txt in the game folder (the folder above csgo), or -1
// when there is no recent line (no game open, or an older GC). 1 Dec 2026.
int game_free_mb(const std::filesystem::path& csgo)
{
    const std::filesystem::path file = csgo.parent_path() / "gc_log.txt";
    std::error_code error;
    const auto written = std::filesystem::last_write_time(file, error);
    if (error) {
        return -1;
    }
    // The GC writes the line once a minute while the game is open, so a file
    // not touched for three minutes belongs to a game that has gone.
    const auto age = std::filesystem::file_time_type::clock::now() - written;
    if (age > std::chrono::minutes(3)) {
        return -1;
    }
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        return -1;
    }
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    // The last 256 KB: while a map loads the GC writes a lot between two
    // memory lines, and 16 KB was sometimes not enough to reach one.
    const std::streamoff start = size > 262144 ? size - 262144 : 0;
    in.seekg(start);
    std::string tail((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    int freeMb = -1;
    std::istringstream lines(tail);
    std::string line;
    while (std::getline(lines, line)) {
        // "memory: 3489 MB of the game's 4095 MB in use, 606 MB free (least free so far 232 MB)"
        const std::size_t at = line.find("memory: ");
        const std::size_t cut = line.find(" MB free (");
        if (at == std::string::npos || cut == std::string::npos) {
            continue;
        }
        const std::size_t comma = line.rfind(", ", cut);
        if (comma == std::string::npos || comma < at) {
            continue;
        }
        try {
            freeMb = std::stoi(line.substr(comma + 2, cut - comma - 2));
        } catch (...) {
        }
    }
    return freeMb;
}

// Takes the launcher's own lines out of cfg/gamemode_casual_server.cfg once a
// routine is over (the file is deleted only if the launcher made it and nothing
// else is in it). 23 Dec 2026.
void quiet_map_start_remove(const std::filesystem::path& csgo)
{
    const std::filesystem::path path = csgo / "cfg" / kCasualServerFile;
    if (!is_file(path)) {
        return;
    }
    std::string text;
    if (!read_whole(path, text)) {
        return;
    }
    std::string kept;
    bool ours = false;
    bool madeByUs = false;
    bool addedBreak = false;
    std::size_t at = 0;
    bool skipCall = false;
    while (at < text.size()) {
        std::size_t end = text.find('\n', at);
        const std::size_t next = end == std::string::npos ? text.size() : end + 1;
        std::string line = text.substr(at, (end == std::string::npos ? text.size() : end) - at);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line == kOurLineMade || line == kOurLineAdded || line == kOurLineAddedBreak) {
            ours = true;
            madeByUs = madeByUs || line == kOurLineMade;
            addedBreak = addedBreak || line == kOurLineAddedBreak;
            skipCall = true;
        } else if (skipCall && line == kOurCall) {
            skipCall = false;
        } else {
            skipCall = false;
            kept += text.substr(at, next - at);
        }
        at = next;
    }
    if (!ours) {
        return;
    }
    if (addedBreak && !kept.empty() && kept.back() == '\n') {
        kept.pop_back();
    }
    std::error_code ec;
    if (madeByUs && kept.find_first_not_of(" \t\r\n") == std::string::npos) {
        std::filesystem::remove(path, ec);
    } else {
        replace_file(path, kept);
    }
}

bool write_resume_config(const std::filesystem::path& csgo, long long token, int index, const std::string& map,
                         bool quietLog)
{
    // The drill's side is not known here; the routine moves you if it must.
    quiet_map_start(csgo);  // optional, see prepare
    return write_file(csgo / "cfg" / (std::string(kResumeConfig) + ".cfg"),
                      start_config(token, index, map, "any", quietLog));
}

// Reads from the game's log how the routine goes.
LogWatch watch_log(const std::filesystem::path& csgo, long long token)
{
    LogWatch result;
    const std::filesystem::path path = csgo / kLogName;
    std::error_code ec;
    const std::uintmax_t size = std::filesystem::file_size(path, ec);
    if (csgo.empty() || ec || size == 0) {
        return result;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return result;
    }
    if (size > kMaxLogRead) {
        in.seekg(static_cast<std::streamoff>(size - kMaxLogRead));
    }
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
            line.pop_back();
        }
        const std::size_t at = line.find("WU|");
        if (at == std::string::npos) {
            continue;
        }
        const std::vector<std::string> f = split(line.substr(at), '|');
        if (f.size() < 3 || number(f[1]) != token) {
            continue;
        }
        if (f[2] == "change" && f.size() >= 5) {
            MapChange change;
            change.index = static_cast<int>(number(f[3]));
            change.map = f[4];
            result.changes.push_back(change);
        } else if (f[2] == "boot" && f.size() >= 4) {
            result.lastBoot = static_cast<int>(number(f[3]));
        } else if (f[2] == "end") {
            result.ended = true;
        }
    }
    return result;
}

// What the console log says about the routine that ran last.
json::Value read_log(const std::filesystem::path& csgo)
{
    json::Value result = json::Value::object();
    result.set("found", false);
    const std::filesystem::path path = csgo / kLogName;
    std::error_code ec;
    const std::uintmax_t size = std::filesystem::file_size(path, ec);
    if (csgo.empty() || ec || size == 0) {
        return result;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return result;
    }
    if (size > kMaxLogRead) {
        in.seekg(static_cast<std::streamoff>(size - kMaxLogRead));
    }
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

    long long token = 0;
    std::string name;
    std::string state = "running";
    long long total = 0;
    long long current = 0;
    std::string currentType;
    std::string currentMap;
    std::vector<std::vector<std::string>> tasks;

    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string line = text.substr(start, end - start);
        start = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
            line.pop_back();
        }
        const std::size_t at = line.find("WU|");
        if (at == std::string::npos) {
            continue;
        }
        const std::vector<std::string> f = split(line.substr(at), '|');
        if (f.size() < 3) {
            continue;
        }
        const long long lineToken = number(f[1]);
        if (lineToken == 0) {
            continue;
        }
        if (lineToken != token) {
            // A new routine starts the picture again.
            token = lineToken;
            name.clear();
            state = "running";
            total = 0;
            current = 0;
            currentType.clear();
            currentMap.clear();
            tasks.clear();
        }
        const std::string& kind = f[2];
        if (kind == "start" && f.size() >= 5) {
            total = number(f[3]);
            name = f[4];
        } else if (kind == "begin" && f.size() >= 6) {
            current = number(f[3]);
            currentType = f[4];
            currentMap = f[5];
        } else if (kind == "task" && f.size() >= 14) {
            // A drill that was restarted is only kept once, as it ended.
            tasks.erase(std::remove_if(tasks.begin(), tasks.end(),
                                       [&f](const std::vector<std::string>& t) { return t[3] == f[3]; }),
                        tasks.end());
            tasks.push_back(f);
        } else if (kind == "end" && f.size() >= 4) {
            state = f[3] == "done" ? "done" : "quit";
        }
    }
    if (token == 0) {
        return result;
    }

    long long age = 0;
    const auto written = std::filesystem::last_write_time(path, ec);
    if (!ec) {
        age = std::chrono::duration_cast<std::chrono::seconds>(std::filesystem::file_time_type::clock::now() -
                                                                written)
                  .count();
    }

    result.set("found", true);
    result.set("token", token);
    result.set("name", name);
    result.set("state", state);
    result.set("total", total);
    result.set("current", current);
    result.set("currentType", currentType);
    result.set("currentMap", currentMap);
    result.set("ageSeconds", std::max<long long>(0, age));
    json::Value list = json::Value::array();
    for (const auto& f : tasks) {
        json::Value task = json::Value::object();
        task.set("index", number(f[3]));
        task.set("type", f[4]);
        task.set("map", f[5]);
        task.set("status", f[6]);
        task.set("kills", number(f[7]));
        task.set("deaths", number(f[8]));
        task.set("seconds", static_cast<double>(number(f[9])) / 10.0);
        task.set("target", number(f[10]));
        task.set("goal", f[11]);
        task.set("averageMs", number(f[12]));
        task.set("bestMs", number(f[13]));
        task.set("headshots", f.size() >= 15 ? number(f[14]) : 0);
        task.set("rounds", f.size() >= 16 ? number(f[15]) : 0);
        list.push_back(std::move(task));
    }
    result.set("tasks", std::move(list));
    return result;
}

// The page's document. Empty when there is none yet.
std::string read_store(const std::filesystem::path& file)
{
    std::error_code ec;
    const std::uintmax_t size = std::filesystem::file_size(file, ec);
    if (ec || size == 0 || size > kMaxStore) {
        return {};
    }
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        return {};
    }
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string parseError;
    const json::Value parsed = json::parse(text, parseError);
    if (!parseError.empty() || !parsed.is_object()) {
        return {};
    }
    return text;
}

// Saves the player's routines.
bool write_store(const std::filesystem::path& file, const std::string& document, std::string& error)
{
    if (document.size() > kMaxStore) {
        error = "That is too many routines to keep. Delete a few first.";
        return false;
    }
    std::string parseError;
    const json::Value parsed = json::parse(document, parseError);
    if (!parseError.empty() || !parsed.is_object()) {
        error = "The routines could not be saved.";
        return false;
    }
    // Written beside itself first, so a save that is cut short cannot leave
    // half a file behind.
    std::filesystem::path fresh = file;
    fresh += ".new";
    if (!write_file(fresh, document)) {
        error = "The routines could not be saved on this PC.";
        return false;
    }
    std::error_code ec;
    std::filesystem::rename(fresh, file, ec);
    if (ec) {
        std::filesystem::remove(file, ec);
        std::filesystem::rename(fresh, file, ec);
    }
    if (ec) {
        error = "The routines could not be saved on this PC.";
        return false;
    }
    return true;
}

// 5 Dec 2026. The folder each player's own launcher files live in
// (%APPDATA%\CsgoProject), outside the game folder, so an update can never write
// over or remove the routines kept there.
std::filesystem::path own_folder()
{
#ifdef _WIN32
    const wchar_t* appData = _wgetenv(L"APPDATA");
    if (appData == nullptr || *appData == L'\0') {
        return {};
    }
    return std::filesystem::path(appData) / L"CsgoProject";
#else
    const char* appData = std::getenv("APPDATA");
    if (appData == nullptr || *appData == '\0') {
        return {};
    }
    return std::filesystem::path(appData) / "CsgoProject";
#endif
}

} // namespace warmup
} // namespace cs
