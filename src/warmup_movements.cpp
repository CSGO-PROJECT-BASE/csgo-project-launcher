#include "csgo_project/warmup_movements.hpp"

#include "csgo_project/text_filter.hpp"

#include <chrono>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <system_error>

// See warmup_movements.hpp.

namespace cs {
namespace warmup {

namespace {

const char* const kLogName = "cs_routine.log";
const char* const kCodePrefix = "CSWM-";
const int kCodeFormat = 1;
const std::uintmax_t kMaxMovesFile = 4 * 1024 * 1024;
// A damaged-looking movements file this new is not removed yet (round 3 review).
constexpr int kDamagedSettleSeconds = 10;
const std::uintmax_t kMaxLogHarvest = 4 * 1024 * 1024;
const std::size_t kSeenKept = 500;
// The most points the routine file carries for the in-game list of movements.
const std::size_t kLibraryPoints = 24000;

bool move_map_ok(const std::string& map)
{
    if (map.size() < 4 || map.size() > 47 || (map.compare(0, 3, "de_") != 0 && map.compare(0, 3, "cs_") != 0)) {
        return false;
    }
    for (unsigned char c : map) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
    }
    return true;
}

// A whole number with an optional minus, nothing else.
bool read_int(const std::string& text, int& out)
{
    if (text.empty() || text.size() > 7) {
        return false;
    }
    std::size_t i = text[0] == '-' ? 1 : 0;
    if (i >= text.size()) {
        return false;
    }
    long value = 0;
    for (; i < text.size(); ++i) {
        if (text[i] < '0' || text[i] > '9') {
            return false;
        }
        value = value * 10 + (text[i] - '0');
    }
    out = static_cast<int>(text[0] == '-' ? -value : value);
    return true;
}

std::vector<std::string> split(const std::string& text, char separator)
{
    std::vector<std::string> parts;
    std::string part;
    for (char c : text) {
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

// "x,y,z,t;x,y,z,t". With `deltas`, every point after the first is the
// change from the one before (the share code's way, which keeps it short).
bool parse_points(const std::string& text, bool deltas, std::vector<MovePoint>& out)
{
    out.clear();
    if (text.empty()) {
        return false;
    }
    const std::vector<std::string> list = split(text, ';');
    if (list.size() > kMovePointsMax) {
        return false;
    }
    MovePoint last;
    // Review round 2: a code of many big steps could add up past what an int
    // holds before move_points_ok looked at it. Sums are made in long long
    // and anything past 9,999,999 (far off any map) is refused here.
    const auto add = [](int value, int before, int& out) {
        const long long sum = static_cast<long long>(value) + before;
        if (sum > 9999999 || sum < -9999999) {
            return false;
        }
        out = static_cast<int>(sum);
        return true;
    };
    for (std::size_t i = 0; i < list.size(); ++i) {
        const std::vector<std::string> f = split(list[i], ',');
        if (f.size() != 4) {
            return false;
        }
        MovePoint p;
        if (!read_int(f[0], p.x) || !read_int(f[1], p.y) || !read_int(f[2], p.z) || !read_int(f[3], p.t)) {
            return false;
        }
        if (deltas && i > 0) {
            if (!add(p.x, last.x, p.x) || !add(p.y, last.y, p.y) || !add(p.z, last.z, p.z) || !add(p.t, last.t, p.t)) {
                return false;
            }
        }
        out.push_back(p);
        last = p;
    }
    return true;
}

// Writes the path of a recorded movement.
std::string write_points(const std::vector<MovePoint>& points, bool deltas)
{
    std::string out;
    MovePoint last;
    for (std::size_t i = 0; i < points.size(); ++i) {
        MovePoint p = points[i];
        if (deltas && i > 0) {
            p.x -= last.x;
            p.y -= last.y;
            p.z -= last.z;
            p.t -= last.t;
        }
        if (i > 0) {
            out += ';';
        }
        out += std::to_string(p.x) + ',' + std::to_string(p.y) + ',' + std::to_string(p.z) + ',' + std::to_string(p.t);
        last = points[i];
    }
    return out;
}

const char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

// Turns bytes into the base64 form used in web addresses.
std::string base64url(const std::string& bytes)
{
    std::string out;
    std::size_t i = 0;
    for (; i + 2 < bytes.size(); i += 3) {
        const unsigned v = (static_cast<unsigned char>(bytes[i]) << 16) | (static_cast<unsigned char>(bytes[i + 1]) << 8) |
                           static_cast<unsigned char>(bytes[i + 2]);
        out += kBase64[(v >> 18) & 63];
        out += kBase64[(v >> 12) & 63];
        out += kBase64[(v >> 6) & 63];
        out += kBase64[v & 63];
    }
    if (i + 1 == bytes.size()) {
        const unsigned v = static_cast<unsigned char>(bytes[i]) << 16;
        out += kBase64[(v >> 18) & 63];
        out += kBase64[(v >> 12) & 63];
    } else if (i + 2 == bytes.size()) {
        const unsigned v = (static_cast<unsigned char>(bytes[i]) << 16) | (static_cast<unsigned char>(bytes[i + 1]) << 8);
        out += kBase64[(v >> 18) & 63];
        out += kBase64[(v >> 12) & 63];
        out += kBase64[(v >> 6) & 63];
    }
    return out;
}

bool from_base64url(const std::string& text, std::string& out)
{
    out.clear();
    unsigned buffer = 0;
    int bits = 0;
    for (char c : text) {
        const char* at = c == '\0' ? nullptr : std::strchr(kBase64, c);
        if (at == nullptr) {
            return false;
        }
        buffer = (buffer << 6) | static_cast<unsigned>(at - kBase64);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += static_cast<char>((buffer >> bits) & 0xFF);
        }
    }
    return text.size() % 4 != 1;
}

struct MovesFile {
    std::vector<Movement> moves;
    std::vector<std::string> seen;
    std::vector<MoveRefusal> refused;
    // Review round 3: a file that is there but could not be read is never
    // written over (the run number moved to its own file for the same reason).
    MovesFileState state = MovesFileState::Missing;
    // the owner (22 Dec 2026): only when the whole file was read and it is not
    // a movements file (empty, cut short, not json). Never set for a file
    // that was held, too big, or could not be read for any other reason.
    bool damaged = false;
};

const char* const kRefusalWhy[] = {"total", "map", "name", "broken"};

bool refusal_why_ok(const std::string& why)
{
    for (const char* w : kRefusalWhy) {
        if (why == w) {
            return true;
        }
    }
    return false;
}

// Writes a text file, with its folder when that is missing.
bool write_text(const std::filesystem::path& path, const std::string& text)
{
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    std::filesystem::path fresh = path;
    fresh += ".new";
    {
        std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
        if (!out) {
            return false;
        }
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!out) {
            return false;
        }
    }
    std::filesystem::rename(fresh, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        std::filesystem::rename(fresh, path, ec);
    }
    return !ec;
}

// Reads the saved movements. A damaged file is never written over.
MovesFile read_file(const std::filesystem::path& file)
{
    MovesFile result;
    std::error_code ec;
    const bool there = std::filesystem::exists(file, ec);
    if (!ec && !there) {
        return result;
    }
    // From here on the file is there (or Windows would not say): anything
    // that goes wrong leaves it Unreadable, and so untouched.
    result.state = MovesFileState::Unreadable;
    if (ec) {
        return result;
    }
    const std::uintmax_t size = std::filesystem::file_size(file, ec);
    if (!ec && size == 0) {
        result.damaged = true;  // left empty by a save that never finished
        return result;
    }
    if (ec || size > kMaxMovesFile) {
        return result;
    }
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        return result;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (in.bad() || text.size() != size) {
        return result;
    }
    std::string parseError;
    const json::Value doc = json::parse(text, parseError);
    if (!parseError.empty() || !doc.is_object()) {
        // Every byte was read, so nothing held it: the file itself is bad.
        result.damaged = true;
        return result;
    }
    result.state = MovesFileState::Ok;
    for (const json::Value& m : doc["moves"].items()) {
        Movement move;
        move.id = m["id"].as_string();
        move.name = clean_move_name(m["name"].as_string());
        move.map = m["map"].as_string();
        move.made = m["made"].as_integer(0);
        move.from = m["from"].as_string() == "code" ? "code" : "me";
        std::string error;
        if (move.id.empty() || move.id.size() > 40 || !move_map_ok(move.map) || !move_name_ok(move.name, error) ||
            !parse_points(m["p"].as_string(), false, move.points) || !move_points_ok(move.points, error)) {
            continue;
        }
        if (result.moves.size() < kMovesMax) {
            result.moves.push_back(std::move(move));
        }
    }
    for (const json::Value& s : doc["seen"].items()) {
        if (s.is_string() && s.as_string().size() <= 40 && result.seen.size() < kSeenKept) {
            result.seen.push_back(s.as_string());
        }
    }
    for (const json::Value& r : doc["refused"].items()) {
        MoveRefusal refusal;
        refusal.name = clean_move_name(r["name"].as_string());
        refusal.map = r["map"].as_string();
        refusal.why = r["why"].as_string();
        refusal.at = r["at"].as_integer(0);
        if (refusal.name.empty() || !move_map_ok(refusal.map) || !refusal_why_ok(refusal.why) ||
            result.refused.size() >= kRefusalsKept) {
            continue;
        }
        result.refused.push_back(std::move(refusal));
    }
    return result;
}

// Saves the movements.
bool write_file(const std::filesystem::path& file, const MovesFile& data, std::string& error)
{
    if (data.state == MovesFileState::Unreadable) {
        error = kMovesUnreadable;
        return false;
    }
    json::Value doc = json::Value::object();
    doc.set("version", 1);
    json::Value list = json::Value::array();
    for (const Movement& m : data.moves) {
        json::Value item = json::Value::object();
        item.set("id", m.id);
        item.set("name", m.name);
        item.set("map", m.map);
        item.set("made", m.made);
        item.set("from", m.from);
        item.set("p", write_points(m.points, false));
        list.push_back(std::move(item));
    }
    doc.set("moves", std::move(list));
    json::Value seen = json::Value::array();
    const std::size_t from = data.seen.size() > kSeenKept ? data.seen.size() - kSeenKept : 0;
    for (std::size_t i = from; i < data.seen.size(); ++i) {
        seen.push_back(data.seen[i]);
    }
    doc.set("seen", std::move(seen));
    doc.set("refused", refusals_json(data.refused));
    if (!write_text(file, doc.serialize())) {
        error = "Your movements could not be saved on this PC.";
        return false;
    }
    return true;
}

std::string lower(const std::string& text)
{
    std::string out = text;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

bool name_taken(const std::vector<Movement>& moves, const std::string& map, const std::string& name)
{
    for (const Movement& m : moves) {
        if (m.map == map && lower(m.name) == lower(name)) {
            return true;
        }
    }
    return false;
}

std::size_t count_on(const std::vector<Movement>& moves, const std::string& map)
{
    return static_cast<std::size_t>(
        std::count_if(moves.begin(), moves.end(), [&map](const Movement& m) { return m.map == map; }));
}

double length_of(const std::vector<MovePoint>& points)
{
    double total = 0;
    for (std::size_t i = 1; i < points.size(); ++i) {
        const double dx = points[i].x - points[i - 1].x;
        const double dy = points[i].y - points[i - 1].y;
        const double dz = points[i].z - points[i - 1].z;
        total += std::sqrt(dx * dx + dy * dy + dz * dz);
    }
    return total;
}

} // namespace

// Letters, digits, spaces, "-" and "_", spaces squeezed, at most 24 (the same as
// the game script's CleanName).
std::string clean_move_name(const std::string& raw)
{
    std::string out;
    bool space = false;
    for (unsigned char c : raw) {
        if (c == ' ') {
            space = !out.empty();
            continue;
        }
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok) {
            continue;
        }
        if (space) {
            out.push_back(' ');
            space = false;
        }
        out.push_back(static_cast<char>(c));
        if (out.size() >= kMoveNameMax) {
            break;
        }
    }
    return out;
}

// Whether a cleaned name can be kept: 2 to 24 long, no blocked word. Sets error
// to words for the player when not.
bool move_name_ok(const std::string& name, std::string& error)
{
    if (name.size() < 2 || name.size() > kMoveNameMax || clean_move_name(name) != name) {
        error = "A movement's name is 2 to 24 letters, numbers, spaces, - or _.";
        return false;
    }
    std::string match;
    if (text_filter::contains_blocked_word(name, match)) {
        error = "That name is not allowed. Pick another one.";
        return false;
    }
    return true;
}

// Whether the points make a movement: 2 to 400, on the map, time never going
// back, no step longer than kMoveStepMax. Sets error when not.
bool move_points_ok(const std::vector<MovePoint>& points, std::string& error)
{
    if (points.size() < 2 || points.size() > kMovePointsMax) {
        error = "A movement has 2 to " + std::to_string(kMovePointsMax) + " points.";
        return false;
    }
    for (std::size_t i = 0; i < points.size(); ++i) {
        const MovePoint& p = points[i];
        if (std::abs(p.x) > kMoveCoordMax || std::abs(p.y) > kMoveCoordMax || std::abs(p.z) > kMoveCoordMax ||
            p.t < 0 || p.t > kMoveTenthsMax) {
            error = "A point of this movement is off the map.";
            return false;
        }
        if (i > 0) {
            const MovePoint& q = points[i - 1];
            if (p.t < q.t || std::abs(p.x - q.x) > kMoveStepMax || std::abs(p.y - q.y) > kMoveStepMax ||
                std::abs(p.z - q.z) > kMoveStepMax) {
                error = "This movement jumps about in a way no player can move.";
                return false;
            }
        }
    }
    if (length_of(points) < 32.0) {
        error = "This movement is too short.";
        return false;
    }
    return true;
}

const char* const kMovesUnreadable =
    "Your saved movements could not be read, so nothing was changed. The file is kept as it is.";

MovesFileState moves_file_state(const std::filesystem::path& file)
{
    return read_file(file).state;
}

std::filesystem::path moves_run_file(const std::filesystem::path& file)
{
    std::filesystem::path run = file;
    run.replace_extension(".run");
    return run;
}

long long read_moves_run(const std::filesystem::path& file)
{
    std::error_code ec;
    const std::filesystem::path path = moves_run_file(file);
    const std::uintmax_t size = std::filesystem::file_size(path, ec);
    if (ec || size == 0 || size > 32) {
        return 0;
    }
    std::ifstream in(path, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) {
        text.pop_back();
    }
    // Digits only, 1 to 18 of them, so it always fits and is never negative.
    if (text.empty() || text.size() > 18 || text.find_first_not_of("0123456789") != std::string::npos) {
        return 0;
    }
    return std::stoll(text);
}

std::vector<Movement> read_moves(const std::filesystem::path& file)
{
    return read_file(file).moves;
}

// the owner (22 Dec 2026, "tell them its damaged and needs redone and delete
// it"): removes the movements file only when it is truly damaged -- every byte
// was read and it is empty or not a movements file.
bool remove_damaged_moves(const std::filesystem::path& file)
{
    if (!read_file(file).damaged) {
        return false;
    }
    std::error_code ec;
    // Round 3 review: with two launchers open, the other one may be in the
    // middle of a save. A file written in the last few seconds is left for
    // the next look.
    const auto written = std::filesystem::last_write_time(file, ec);
    if (ec) {
        return false;
    }
    const auto age = std::filesystem::file_time_type::clock::now() - written;
    if (age < std::chrono::seconds(kDamagedSettleSeconds)) {
        return false;
    }
    return std::filesystem::remove(file, ec) && !ec;
}

MovesFileState read_moves_checked(const std::filesystem::path& file, std::vector<Movement>& out)
{
    MovesFile data = read_file(file);
    out = std::move(data.moves);
    if (data.state == MovesFileState::Unreadable) {
        out.clear();
    }
    return data.state;
}

bool write_moves(const std::filesystem::path& file, const std::vector<Movement>& moves, std::string& error)
{
    MovesFile data = read_file(file);
    data.moves = moves;
    if (data.moves.size() > kMovesMax) {
        data.moves.resize(kMovesMax);
    }
    return write_file(file, data, error);
}

// For the Warm-up page: id, name, map, from, made, points, seconds, length (game
// units) and the share code of each.
json::Value moves_json(const std::vector<Movement>& moves)
{
    json::Value list = json::Value::array();
    for (const Movement& m : moves) {
        json::Value item = json::Value::object();
        item.set("id", m.id);
        item.set("name", m.name);
        item.set("map", m.map);
        item.set("from", m.from);
        item.set("made", m.made);
        item.set("points", static_cast<int>(m.points.size()));
        item.set("seconds", m.points.empty() ? 0.0 : m.points.back().t / 10.0);
        item.set("length", static_cast<int>(length_of(m.points)));
        item.set("code", move_code(m));
        list.push_back(std::move(item));
    }
    return list;
}

std::string move_code(const Movement& move)
{
    const std::string text = std::to_string(kCodeFormat) + "|" + move.map + "|" + move.name + "|" +
                             write_points(move.points, true);
    return kCodePrefix + base64url(text);
}

// The movement in a share code (id, made and from are left for the caller).
bool move_from_code(const std::string& code, Movement& out, std::string& error)
{
    error = "That is not a movement code. They start CSWM-.";
    std::string text = code;
    while (!text.empty() && (text.back() == ' ' || text.back() == '\n' || text.back() == '\r' || text.back() == '\t')) {
        text.pop_back();
    }
    std::size_t lead = 0;
    while (lead < text.size() && (text[lead] == ' ' || text[lead] == '\n' || text[lead] == '\r' || text[lead] == '\t')) {
        ++lead;
    }
    text = text.substr(lead);
    if (text.compare(0, 5, kCodePrefix) != 0) {
        return false;
    }
    if (text.size() > kMoveCodeMax) {
        error = "That code is too long to be a movement.";
        return false;
    }
    std::string plain;
    if (!from_base64url(text.substr(5), plain)) {
        error = "That code is broken. Copy it again, all of it.";
        return false;
    }
    for (unsigned char c : plain) {
        if (c < 32 || c > 126) {
            error = "That code is broken. Copy it again, all of it.";
            return false;
        }
    }
    const std::vector<std::string> f = split(plain, '|');
    if (f.size() != 4) {
        error = "That code is broken. Copy it again, all of it.";
        return false;
    }
    if (f[0] != std::to_string(kCodeFormat)) {
        error = "That code is from a newer launcher. Update yours, then try again.";
        return false;
    }
    Movement move;
    move.map = f[1];
    if (!move_map_ok(move.map)) {
        error = "That code is for a map warm-ups do not use.";
        return false;
    }
    move.name = clean_move_name(f[2]);
    if (move.name != f[2] || !move_name_ok(move.name, error)) {
        if (move.name != f[2]) {
            error = "That code's name has letters a movement cannot have.";
        }
        return false;
    }
    if (!parse_points(f[3], true, move.points)) {
        error = "That code is broken. Copy it again, all of it.";
        return false;
    }
    if (!move_points_ok(move.points, error)) {
        return false;
    }
    error.clear();
    out = std::move(move);
    return true;
}

// Adds a movement from a share code, keeping the limits (per map and in all). A
// name already used on that map gets " 2", " 3" and so on. Returns false with
// error in words when it cannot be added.
bool add_move(std::vector<Movement>& moves, Movement move, std::string& error)
{
    if (moves.size() >= kMovesMax) {
        error = "You have " + std::to_string(kMovesMax) + " movements, the most kept. Delete a few first.";
        return false;
    }
    if (count_on(moves, move.map) >= kMovesPerMap) {
        error = "You have " + std::to_string(kMovesPerMap) + " movements on that map, the most kept. Delete one first.";
        return false;
    }
    if (name_taken(moves, move.map, move.name)) {
        const std::string base = move.name.substr(0, kMoveNameMax - 3);
        for (int n = 2; n < 100; ++n) {
            const std::string tried = base + " " + std::to_string(n);
            if (!name_taken(moves, move.map, tried)) {
                move.name = tried;
                break;
            }
        }
        if (name_taken(moves, move.map, move.name)) {
            error = "You already have a movement with that name on that map.";
            return false;
        }
    }
    if (move.made == 0) {
        move.made = static_cast<long long>(std::time(nullptr));
    }
    moves.insert(moves.begin(), std::move(move));
    return true;
}

namespace {

// The whole lines of a routine log (review round 2: the game may still be
// writing the last one), or empty when it has no movement lines.
std::string whole_log_lines(const std::filesystem::path& path)
{
    std::error_code ec;
    const std::uintmax_t size = std::filesystem::file_size(path, ec);
    if (ec || size == 0) {
        return std::string();
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::string();
    }
    if (size > kMaxLogHarvest) {
        in.seekg(static_cast<std::streamoff>(size - kMaxLogHarvest));
    }
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::size_t lastNewLine = text.rfind('\n');
    if (lastNewLine == std::string::npos) {
        return std::string();
    }
    text.resize(lastNewLine + 1);
    if (text.find("|rec") == std::string::npos) {
        return std::string();
    }
    return text;
}

// Logs kept aside at a routine start (review round 3), beside the movements
// file: "<name>_waiting_<order>_<run>.log". The order is a counter, one more
// than the highest waiting, so they are taken oldest first (a newer routine's
// recording must win over an older routine's delete), and two copies of the
// same routine never write over each other (round 3 check, tests I and K).
const char* const kWaitingPart = "_waiting_";
constexpr std::size_t kWaitingKept = 5;

struct WaitingLog {
    std::filesystem::path path;
    std::string run;
    unsigned long long order = 0;
};

bool all_digits(const std::string& text, std::size_t most)
{
    return !text.empty() && text.size() <= most && text.find_first_not_of("0123456789") == std::string::npos;
}

// Oldest first.
std::vector<WaitingLog> waiting_logs(const std::filesystem::path& file)
{
    std::vector<WaitingLog> out;
    const std::string prefix = file.stem().string() + kWaitingPart;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(file.parent_path(), ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.size() <= prefix.size() + 4 || name.compare(0, prefix.size(), prefix) != 0 ||
            name.compare(name.size() - 4, 4, ".log") != 0) {
            continue;
        }
        const std::string middle = name.substr(prefix.size(), name.size() - prefix.size() - 4);
        const std::size_t cut = middle.find('_');
        if (cut == std::string::npos) {
            continue;
        }
        const std::string order = middle.substr(0, cut);
        const std::string run = middle.substr(cut + 1);
        if (!all_digits(order, 9) || !all_digits(run, 18)) {
            continue;
        }
        out.push_back({it->path(), run, std::stoull(order)});
    }
    std::sort(out.begin(), out.end(), [](const WaitingLog& x, const WaitingLog& y) { return x.order < y.order; });
    return out;
}

// Puts the movement lines of one routine's log into data. Returns how many
// changes it made.
int take_lines(const std::string& text, const std::string& run, MovesFile& data)
{
    int changes = 0;
    // Parts of each recording, by "<token>:<id>".
    std::map<std::string, std::map<int, std::string>> parts;
    const auto refuse = [&data](const std::string& name, const std::string& map, const std::string& why) {
        MoveRefusal refusal;
        refusal.name = clean_move_name(name);
        refusal.map = map;
        refusal.why = why;
        refusal.at = static_cast<long long>(std::time(nullptr));
        if (refusal.name.empty() || !move_map_ok(refusal.map)) {
            return;
        }
        data.refused.insert(data.refused.begin(), std::move(refusal));
        if (data.refused.size() > kRefusalsKept) {
            data.refused.resize(kRefusalsKept);
        }
    };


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
        // The game script prints its lines at the very start; anything else
        // (a chat line that has "WU|" in it, say) is not one of them.
        if (line.compare(0, 3, "WU|") != 0) {
            continue;
        }
        const std::vector<std::string> f = split(line, '|');
        if (f.size() < 6 || f[1] != run || f[2].compare(0, 3, "rec") != 0) {
            continue;
        }
        // The id: the drill number times 10,000,000 plus the game time.
        const std::string& id = f[3];
        if (id.empty() || id.size() > 10 || id.find_first_not_of("0123456789") != std::string::npos) {
            continue;
        }
        const std::string key = f[1] + ":" + id;
        if (f[2] == "recpart" && f.size() == 6) {
            int part = 0;
            if (read_int(f[4], part) && part >= 0 && part < 64 && f[5].size() < 4000) {
                parts[key][part] = f[5];
            }
            continue;
        }
        if (f[2] == "recsave" && f.size() == 8) {
            const std::map<int, std::string> got = std::move(parts[key]);
            parts.erase(key);
            if (std::find(data.seen.begin(), data.seen.end(), key) != data.seen.end()) {
                continue;
            }
            data.seen.push_back(key);
            ++changes;
            int count = 0;
            int points = 0;
            const bool counted = read_int(f[4], count) && read_int(f[5], points) && count > 0 && count <= 64;
            std::string joined;
            bool whole = counted;
            for (int i = 0; i < count && whole; ++i) {
                const auto found = got.find(i);
                whole = found != got.end();
                if (whole) {
                    joined += (i > 0 ? ";" : "") + found->second;
                }
            }
            Movement move;
            move.id = "m" + f[1] + "x" + id;
            move.map = f[6];
            move.name = clean_move_name(f[7]);
            move.from = "me";
            std::string error;
            if (!move_map_ok(move.map)) {
                continue;
            }
            if (move.name != f[7] || !move_name_ok(move.name, error)) {
                refuse(f[7], move.map, "name");
                continue;
            }
            if (!whole || !parse_points(joined, false, move.points) ||
                static_cast<int>(move.points.size()) != points || !move_points_ok(move.points, error)) {
                refuse(move.name, move.map, "broken");
                continue;
            }
            bool known = false;
            for (const Movement& m : data.moves) {
                known = known || m.id == move.id;
            }
            if (known) {
                continue;
            }
            if (data.moves.size() >= kMovesMax) {
                refuse(move.name, move.map, "total");
                continue;
            }
            if (count_on(data.moves, move.map) >= kMovesPerMap) {
                refuse(move.name, move.map, "map");
                continue;
            }
            if (!add_move(data.moves, std::move(move), error)) {
                refuse(f[7], f[6], "map");
            }
        } else if (f[2] == "recdel" && f.size() == 6) {
            const std::string delKey = f[1] + ":d" + id;
            if (std::find(data.seen.begin(), data.seen.end(), delKey) != data.seen.end()) {
                continue;
            }
            data.seen.push_back(delKey);
            ++changes;
            // Every movement of that name on that map, the ones from codes
            // too: the game finds them by name (by design, review round 1).
            const std::string map = f[4];
            const std::string name = lower(f[5]);
            data.moves.erase(std::remove_if(data.moves.begin(), data.moves.end(),
                                            [&](const Movement& m) { return m.map == map && lower(m.name) == name; }),
                             data.moves.end());
        }
    }
    return changes;
}

} // namespace

// Reads the routine's console log in `csgo` and puts every movement kept
// (recsave) or deleted (recdel) there into `file`.
int harvest_moves(const std::filesystem::path& csgo, const std::filesystem::path& file)
{
    if (csgo.empty() || file.empty()) {
        return 0;
    }
    // Review round 3: logs kept aside when a routine started while the
    // movements could not be saved come first, then this routine's own log.
    struct Source {
        std::string text;
        std::string run;
        std::filesystem::path waiting;
    };
    std::vector<Source> sources;
    for (const WaitingLog& w : waiting_logs(file)) {
        sources.push_back({whole_log_lines(w.path), w.run, w.path});
    }
    // Only the routine the launcher started counts (review round 2).
    const long long runNumber = read_moves_run(file);
    if (runNumber > 0) {
        std::string text = whole_log_lines(csgo / kLogName);
        if (!text.empty()) {
            sources.push_back({std::move(text), std::to_string(runNumber), std::filesystem::path()});
        }
    }
    bool any = false;
    for (const Source& source : sources) {
        any = any || !source.text.empty();
    }
    const auto done_with_waiting = [&sources]() {
        for (const Source& source : sources) {
            // One that could not be read (held by another program) waits
            // for the next look: only logs with movement lines are kept aside.
            if (!source.waiting.empty() && !source.text.empty()) {
                std::error_code ec;
                std::filesystem::remove(source.waiting, ec);
            }
        }
    };
    if (!any) {
        done_with_waiting();
        return 0;
    }
    MovesFile data = read_file(file);
    if (data.state == MovesFileState::Unreadable) {
        // Review round 3: never written over. The log lines stay until the
        // next routine starts (or wait aside), so a file that was only
        // locked for a moment still gets them on the next look.
        return -2;
    }
    int changes = 0;
    for (const Source& source : sources) {
        if (!source.text.empty()) {
            changes += take_lines(source.text, source.run, data);
        }
    }
    if (changes == 0) {
        done_with_waiting();
        return 0;
    }
    std::string error;
    if (!write_file(file, data, error)) {
        return -1;
    }
    done_with_waiting();
    return changes;
}

// Review round 3 should fix: when the movements could not be taken at a routine
// start, the old routine log is copied beside the movements file as
// "<name>_waiting_<order>_<run>.log" before the new start deletes it, and
// harvest_moves takes them in later, oldest first (then removes them).
bool keep_log_aside(const std::filesystem::path& csgo, const std::filesystem::path& file, std::string& error)
{
    const long long runNumber = read_moves_run(file);
    if (csgo.empty() || file.empty() || runNumber <= 0 || whole_log_lines(csgo / kLogName).empty()) {
        return true;  // nothing in it to keep
    }
    auto waiting = waiting_logs(file);
    const unsigned long long order = waiting.empty() ? 1 : waiting.back().order + 1;
    char orderText[16];
    std::snprintf(orderText, sizeof(orderText), "%06llu", order);
    const std::filesystem::path aside =
        file.parent_path() / (file.stem().string() + kWaitingPart + orderText + "_" + std::to_string(runNumber) + ".log");
    std::error_code ec;
    std::filesystem::copy_file(csgo / kLogName, aside, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        error = "Your movements from the last routine could not be kept just now. Try again in a moment.";
        return false;
    }
    // At most a few wait: the oldest go first, never the one just kept.
    waiting = waiting_logs(file);
    for (std::size_t i = 0; i + kWaitingKept < waiting.size(); ++i) {
        if (waiting[i].path != aside) {
            std::filesystem::remove(waiting[i].path, ec);
        }
    }
    return true;
}

bool set_moves_run(const std::filesystem::path& file, long long run, std::string& error)
{
    // Review round 3: its own file. Writing the run number into the
    // movements file on every start lost every movement when that file was
    // cut short or locked at that moment (it read as empty and was saved so).
    if (!write_text(moves_run_file(file), std::to_string(run > 0 ? run : 0) + "\n")) {
        error = "The routine's number for movements could not be saved on this PC.";
        return false;
    }
    return true;
}

std::vector<MoveRefusal> read_refusals(const std::filesystem::path& file)
{
    return read_file(file).refused;
}

bool clear_refusals(const std::filesystem::path& file, std::string& error)
{
    MovesFile data = read_file(file);
    if (data.state == MovesFileState::Unreadable) {
        error = kMovesUnreadable;
        return false;
    }
    if (data.refused.empty()) {
        return true;
    }
    data.refused.clear();
    return write_file(file, data, error);
}

json::Value refusals_json(const std::vector<MoveRefusal>& refusals)
{
    json::Value list = json::Value::array();
    for (const MoveRefusal& r : refusals) {
        json::Value item = json::Value::object();
        item.set("name", r.name);
        item.set("map", r.map);
        item.set("why", r.why);
        item.set("at", r.at);
        list.push_back(std::move(item));
    }
    return list;
}

std::string moves_library(const std::vector<Movement>& moves, const std::vector<std::string>& maps,
                          const std::vector<std::string>& picked)
{
    // The picked ones always go in; then the newest on each map, up to
    // kMovesPerMap a map and kLibraryPoints in all, so the routine file
    // stays small.
    std::vector<const Movement*> chosen;
    std::size_t budget = kLibraryPoints;
    const auto usable = [](const Movement& m) {
        std::string error;
        return move_map_ok(m.map) && move_name_ok(m.name, error) && move_points_ok(m.points, error);
    };
    for (const Movement& m : moves) {
        if (std::find(picked.begin(), picked.end(), m.id) != picked.end() && usable(m) &&
            std::find(maps.begin(), maps.end(), m.map) != maps.end()) {
            chosen.push_back(&m);
            budget = budget > m.points.size() ? budget - m.points.size() : 0;
        }
    }
    for (const Movement& m : moves) {
        if (std::find(chosen.begin(), chosen.end(), &m) != chosen.end() ||
            std::find(maps.begin(), maps.end(), m.map) == maps.end() || m.points.size() > budget || !usable(m)) {
            continue;
        }
        const std::size_t on = static_cast<std::size_t>(std::count_if(
            chosen.begin(), chosen.end(), [&m](const Movement* c) { return c->map == m.map; }));
        if (on >= kMovesPerMap) {
            continue;
        }
        chosen.push_back(&m);
        budget -= m.points.size();
    }
    // Oldest first on each map, so the numbers in !moves stay put as new
    // ones come.
    std::stable_sort(chosen.begin(), chosen.end(), [](const Movement* x, const Movement* y) { return x->made < y->made; });
    std::ostringstream out;
    out << "\tmine = {\n";
    std::vector<std::string> done;
    for (const std::string& map : maps) {
        if (!move_map_ok(map) || std::find(done.begin(), done.end(), map) != done.end()) {
            continue;
        }
        done.push_back(map);
        out << "\t\t" << map << " = [\n";
        for (const Movement* m : chosen) {
            if (m->map != map) {
                continue;
            }
            out << "\t\t\t{ name = \"" << m->name << "\", p = [ ";
            for (std::size_t i = 0; i < m->points.size(); ++i) {
                const MovePoint& p = m->points[i];
                out << (i > 0 ? "," : "") << "[" << p.x << "," << p.y << "," << p.z << "," << p.t << "]";
            }
            out << " ] },\n";
        }
        out << "\t\t],\n";
    }
    out << "\t},\n";
    // Review round 2: how many the launcher keeps, counting the ones the game
    // was not given, so the game says "no room" itself instead of "Kept".
    out << "\tmineCount = {\n\t\ttotal = " << moves.size() << ",\n";
    for (const std::string& map : done) {
        out << "\t\t" << map << " = " << count_on(moves, map) << ",\n";
    }
    out << "\t},\n";
    return out.str();
}

} // namespace warmup
} // namespace cs
