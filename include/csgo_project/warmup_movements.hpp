#pragma once

// ---------------------------------------------------------------------------
// My movements (22 Dec 2026, the owner's ask): players record their own way round
// a map in a warm-up (!start, !finish, !name in the game's chat), keep it on
// this PC, run it again as a drill and share it with a code.
//
// The game script cannot write files, so a movement that is kept is printed to
// the routine's console log (cs_routine.log) in short lines:
//   WU|<token>|recpart|<id>|<part>|x,y,z,t;x,y,z,t;...
//   WU|<token>|recsave|<id>|<parts>|<points>|<map>|<name>
//   WU|<token>|recdel|<id>|<map>|<name>
// The id is the drill number times 10,000,000 plus the game time, so two
// maps of one routine never give the same one.
// harvest() reads them into warmup_movements.json in the player's own folder
// (beside warmup_routines.json, so an update never touches it). Each line is
// taken once: the file remembers which ones it has had.
//
// A movement is a list of points: where the player's feet were (whole game
// units) and t, tenths of a second since the start. The same shape as the
// routes in the map files with a time added, so spot files made with the
// radar spot picker can become the same thing later.
//
// Share codes start "CSWM-" (CS:GO Project Warm-up Movement). Nothing is
// kept on the host. A code is checked as hard as a recording: known map name,
// clean name with no blocked words, at most 400 points, every point on the map
// and every step a size a player can move. Anything else is refused whole.
//
// Plain file work with no Windows calls, tested in tools/warmup_routine_tests.cpp.
// ---------------------------------------------------------------------------

#include "csgo_project/json.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace cs {
namespace warmup {

constexpr std::size_t kMovePointsMax = 400;
constexpr std::size_t kMoveNameMax = 24;
constexpr std::size_t kMovesMax = 300;
constexpr std::size_t kMovesPerMap = 30;
constexpr std::size_t kMoveCodeMax = 16000;
// 3 minutes, in tenths of a second, with a little over for the last point.
constexpr int kMoveTenthsMax = 1850;
constexpr int kMoveCoordMax = 32768;
// The longest step between two kept points: the recorder keeps a point every
// 128 units at most, and stops when the player is moved further than 260 in
// a tenth of a second.
constexpr int kMoveStepMax = 600;

struct MovePoint {
    int x = 0;
    int y = 0;
    int z = 0;
    int t = 0;
};

struct Movement {
    std::string id;
    std::string name;
    std::string map;
    std::vector<MovePoint> points;
    long long made = 0;
    // "me" for one recorded on this PC, "code" for one from a share code.
    std::string from = "me";
};

// Letters, digits, spaces, "-" and "_", spaces squeezed, at most 24 (the
// same as the game script's CleanName).
std::string clean_move_name(const std::string& raw);

// Whether a cleaned name can be kept: 2 to 24 long, no blocked word. Sets
// error to words for the player when not.
bool move_name_ok(const std::string& name, std::string& error);

// Whether the points make a movement: 2 to 400, on the map, time never going
// back, no step longer than kMoveStepMax. Sets error when not.
bool move_points_ok(const std::vector<MovePoint>& points, std::string& error);

// The file's movements, newest first. Anything that does not pass the checks
// above is left out. Empty when the file cannot be read.
std::vector<Movement> read_moves(const std::filesystem::path& file);
// The movements and whether the file could be read, from ONE read (review
// round 3 should fix: a second read for the list could come back empty if
// another program held the file just then, and saving that list lost the
// rest). The list is empty when the state is Unreadable.
enum class MovesFileState;
MovesFileState read_moves_checked(const std::filesystem::path& file, std::vector<Movement>& out);
// Review round 3 (22 Dec 2026): refuses, with kMovesUnreadable, when the file
// is there but cannot be read, so a damaged or locked file is never written
// over (every movement in it would be lost).
bool write_moves(const std::filesystem::path& file, const std::vector<Movement>& moves, std::string& error);

// Whether the movements file can be read. Missing is fine (nothing saved
// yet); Unreadable is a file that is there but is cut short, broken or
// locked. Nothing ever writes over an Unreadable file: it is kept as it is.
enum class MovesFileState { Missing, Ok, Unreadable };
MovesFileState moves_file_state(const std::filesystem::path& file);
extern const char* const kMovesUnreadable;
// the owner (22 Dec 2026, "tell them its damaged and needs redone and delete
// it"): removes the movements file only when it is truly damaged -- every
// byte was read and it is empty or not a movements file. A file that is
// held, locked, too big or could not be read for any other reason is never
// removed, and nothing else (the waiting logs, the run number) is touched.
// Round 3 review: one written in the last 10 seconds is left for the next
// look (a second launcher may be saving it). True when it was removed.
bool remove_damaged_moves(const std::filesystem::path& file);

// For the Warm-up page: id, name, map, from, made, points, seconds, length
// (game units) and the share code of each.
json::Value moves_json(const std::vector<Movement>& moves);

std::string move_code(const Movement& move);
// The movement in a share code (id, made and from are left for the caller).
bool move_from_code(const std::string& code, Movement& out, std::string& error);

// Adds a movement from a share code, keeping the limits (per map and in all).
// A name already used on that map gets " 2", " 3" and so on. Returns false
// with error in words when it cannot be added.
bool add_move(std::vector<Movement>& moves, Movement move, std::string& error);

// Reads the routine's console log in `csgo` and puts every movement kept
// (recsave) or deleted (recdel) there into `file`. Returns how many changes it
// made, 0 when there were none, -1 when the file could not be saved, -2 when
// the movements file is there but cannot be read (it is then left alone).
//
// Review round 2 (22 Dec 2026): only whole lines that START with "WU|" and
// carry this routine's own number (set_moves_run, written when the launcher
// starts the routine) count, so a chat line such as
// "Enemy : WU|1|recsave|..." never does. The last line counts only once it
// ends in a new line (the game may still be writing it).
int harvest_moves(const std::filesystem::path& csgo, const std::filesystem::path& file);

// The number of the routine the launcher has just started. Only its log lines
// are taken by harvest_moves. Review round 3: kept in its own small file
// beside the movements (moves_run_file), so a start never writes the
// movements file itself.
bool set_moves_run(const std::filesystem::path& file, long long run, std::string& error);
// Review round 3 should fix: when the movements could not be taken at a
// routine start, the old routine log is copied beside the movements file as
// "<name>_waiting_<order>_<run>.log" before the new start deletes it, and
// harvest_moves takes them in later, oldest first (then removes them). At
// most 5 wait. Returns
// false, with words for the player, when it could not be copied.
bool keep_log_aside(const std::filesystem::path& csgo, const std::filesystem::path& file, std::string& error);
std::filesystem::path moves_run_file(const std::filesystem::path& file);
long long read_moves_run(const std::filesystem::path& file);

// A movement the game kept that the launcher could not keep, for a line on
// the Warm-up page. why: "total" (300 kept), "map" (30 on that map), "name"
// (the name is not allowed), "broken" (the log lines were not whole).
struct MoveRefusal {
    std::string name;
    std::string map;
    std::string why;
    long long at = 0;
};
constexpr std::size_t kRefusalsKept = 10;
std::vector<MoveRefusal> read_refusals(const std::filesystem::path& file);
bool clear_refusals(const std::filesystem::path& file, std::string& error);
json::Value refusals_json(const std::vector<MoveRefusal>& refusals);

// The routine file's library of movements for the maps in `maps`, as the
// game script reads it (WU_DATA.mine): the ids in `picked` always, then the
// newest, at most kMovesPerMap on each map and 24,000 points in all. Also
// WU_DATA.mineCount: how many the launcher keeps in all (total) and on each
// of `maps`, so the game can say "no room" before it says "Kept".
std::string moves_library(const std::vector<Movement>& moves, const std::vector<std::string>& maps,
                          const std::vector<std::string>& picked);

} // namespace warmup
} // namespace cs
