// Builds the 3D view of an item from the player's own game files. What other
// files may use from here is listed in item_preview.hpp.

#include "csgo_project/item_preview.hpp"
#include "csgo_project/sticker_modeller.hpp"

#include "csgo_project/webview_profile.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>

namespace cs {

namespace {

constexpr const char* kCustomizationRoot = "materials/models/weapons/customization/";

float to_float(const std::string& text, float fallback)
{
    if (text.empty()) {
        return fallback;
    }
    char* end = nullptr;
    const float value = std::strtof(text.c_str(), &end);
    return end == text.c_str() ? fallback : value;
}

int to_int(const std::string& text, int fallback)
{
    if (text.empty()) {
        return fallback;
    }
    char* end = nullptr;
    const long value = std::strtol(text.c_str(), &end, 10);
    return end == text.c_str() ? fallback : static_cast<int>(value);
}

void parse_triplet(const std::string& text, float out[3])
{
    // VMT vectors come bracketed ("[2.1 2.4 3]", "{255 0 0}"); items_game's do not.
    std::string plain = text;
    for (char& ch : plain) {
        if (ch == '[' || ch == ']' || ch == '{' || ch == '}' || ch == ',') {
            ch = ' ';
        }
    }
    std::istringstream in(plain);
    for (int i = 0; i < 3; ++i) {
        if (!(in >> out[i])) {
            out[i] = 0.0F;
        }
    }
}

std::string lower(std::string text)
{
    for (char& ch : text) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return text;
}

bool ends_with(const std::string& text, const std::string& suffix)
{
    return text.size() >= suffix.size() && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string stem_of(const std::string& path)
{
    const std::size_t slash = path.rfind('/');
    std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
    const std::size_t dot = name.rfind('.');
    if (dot != std::string::npos) {
        name.resize(dot);
    }
    return name;
}

// A cache file name for a game path: readable, flat, and unable to escape the
// cache folder (no separators, no "..").
std::string cache_name(const std::string& normalizedPath)
{
    std::string out;
    out.reserve(normalizedPath.size());
    for (const char ch : normalizedPath) {
        if (std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '-') {
            out.push_back(ch);
        } else if (ch == '/' ) {
            out += "__";
        } else if (ch == '.') {
            out.push_back('_');
        }
    }
    return out;
}

// Writes a file so that nobody ever sees half of it.
bool write_atomically(const std::filesystem::path& path, const void* data, std::size_t size)
{
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::filesystem::path temp = path;
    temp += ".part";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) {
            return false;
        }
        out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
        if (!out) {
            return false;
        }
    }
    std::filesystem::rename(temp, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        ec.clear();
        std::filesystem::rename(temp, path, ec);
    }
    return !ec;
}

json::Value color_json(const int rgb[3])
{
    json::Value c = json::Value::array();
    for (int i = 0; i < 3; ++i) {
        c.push_back(rgb[i]);
    }
    return c;
}

json::Value vec3_json(const float v[3])
{
    json::Value c = json::Value::array();
    for (int i = 0; i < 3; ++i) {
        c.push_back(static_cast<double>(v[i]));
    }
    return c;
}

json::Value string_or_null(const std::string& text)
{
    return text.empty() ? json::Value() : json::Value(text);
}

// Applies a "patch" VMT on top of the material it includes. Only the shapes
// CS:GO's weapon materials use: include + insert/replace blocks.
source::KvNode resolve_material(const source::GameFiles& files, const std::string& vmtPath, int depth = 0)
{
    source::KvNode empty;
    const auto data = files.read(vmtPath);
    if (!data || depth > 4) {
        return empty;
    }
    const source::KvNode root =
        source::parse_keyvalues(std::string_view(reinterpret_cast<const char*>(data->data()), data->size()));
    if (root.children.empty()) {
        return empty;
    }
    const source::KvNode& shader = root.children.front();
    if (lower(shader.key) != "patch") {
        return shader;
    }
    std::string include = source::normalize_path(shader.get("include"));
    if (include.empty()) {
        return empty;
    }
    source::KvNode base = resolve_material(files, include, depth + 1);
    for (const char* section : {"insert", "replace"}) {
        if (const source::KvNode* block = shader.find(section)) {
            for (const source::KvNode& entry : block->children) {
                bool replaced = false;
                for (source::KvNode& existing : base.children) {
                    if (lower(existing.key) == lower(entry.key)) {
                        existing = entry;
                        replaced = true;
                        break;
                    }
                }
                if (!replaced) {
                    base.children.push_back(entry);
                }
            }
        }
    }
    return base;
}

std::string texture_path(const std::string& value)
{
    if (value.empty()) {
        return {};
    }
    std::string path = source::normalize_path(value);
    if (ends_with(path, ".vtf")) {
        path.resize(path.size() - 4);
    }
    if (path.rfind("materials/", 0) != 0) {
        path = "materials/" + path;
    }
    return path + ".vtf";
}

// Reads one .mdl and its .vvd/.vtx out of the game files, in the reference pose.
bool load_model_files(const source::GameFiles& files, const std::string& path, source::StudioModel& into, std::string& why)
{
    const std::string base = ends_with(path, ".mdl") ? path.substr(0, path.size() - 4) : path;
    const auto mdl = files.read(base + ".mdl");
    const auto vvd = files.read(base + ".vvd");
    auto vtx = files.read(base + ".dx90.vtx");
    if (!vtx) {
        vtx = files.read(base + ".vtx");
    }
    if (!mdl || !vvd || !vtx) {
        why = "the game is missing " + base + ".mdl (or its .vvd/.vtx)";
        return false;
    }
    std::string reason;
    if (!source::load_studio_model(*mdl, *vvd, *vtx, into, reason)) {
        why = "could not read " + base + ".mdl: " + reason;
        return false;
    }
    return true;
}

constexpr const char* kStatTrakBone = "v_weapon.stattrack";

const source::Attachment* find_bone(const source::StudioModel& model, const std::string& name)
{
    for (const source::Attachment& bone : model.bones) {
        if (lower(bone.name) == name) {
            return &bone;
        }
    }
    return nullptr;
}

// How much smaller `small` is than `large`, two copies of one mesh (same
// vertices, same order) that may be posed differently: the knife inspect
// models are the viewmodel scaled down (0.6 for most, 0.7 or 0.8 for some,
// 1 for the Shadow Daggers) and bound with the blade open. Measured over the
// vertices around the StatTrak bone, which all sit on one rigid part, so a
// folded blade elsewhere does not upset it. 1 when it cannot be measured.
float mesh_scale(const source::StudioModel& large, const source::StudioModel& small)
{
    if (large.vertices.size() != small.vertices.size() || large.vertices.empty()) {
        return 1.0F;
    }
    const source::Attachment* bone = find_bone(large, kStatTrakBone);
    if (!bone) {
        return 1.0F;
    }
    const float at[3] = {bone->matrix[3], bone->matrix[7], bone->matrix[11]};
    const std::size_t count = large.vertex_count();
    std::vector<std::pair<float, std::size_t>> nearest;
    nearest.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const float* p = &large.vertices[i * 8];
        const float dx = p[0] - at[0], dy = p[1] - at[1], dz = p[2] - at[2];
        nearest.emplace_back(dx * dx + dy * dy + dz * dz, i);
    }
    const std::size_t keep = std::min<std::size_t>(48, nearest.size());
    std::partial_sort(nearest.begin(), nearest.begin() + static_cast<std::ptrdiff_t>(keep), nearest.end());
    std::vector<float> ratios;
    for (std::size_t a = 0; a < keep; ++a) {
        for (std::size_t b = a + 1; b < keep; ++b) {
            const float* la = &large.vertices[nearest[a].second * 8];
            const float* lb = &large.vertices[nearest[b].second * 8];
            const float* sa = &small.vertices[nearest[a].second * 8];
            const float* sb = &small.vertices[nearest[b].second * 8];
            const float dl = std::sqrt((la[0] - lb[0]) * (la[0] - lb[0]) + (la[1] - lb[1]) * (la[1] - lb[1]) +
                                       (la[2] - lb[2]) * (la[2] - lb[2]));
            const float ds = std::sqrt((sa[0] - sb[0]) * (sa[0] - sb[0]) + (sa[1] - sb[1]) * (sa[1] - sb[1]) +
                                       (sa[2] - sb[2]) * (sa[2] - sb[2]));
            if (dl > 0.05F) {
                ratios.push_back(ds / dl);
            }
        }
    }
    if (ratios.empty()) {
        return 1.0F;
    }
    std::nth_element(ratios.begin(), ratios.begin() + static_cast<std::ptrdiff_t>(ratios.size() / 2), ratios.end());
    const float scale = ratios[ratios.size() / 2];
    return scale > 0.1F && scale < 4.0F ? scale : 1.0F;
}

// ---------------------------------------------------------------------------
// Placed stickers (csgo_gc's free sticker placement, 20 Oct 2026).
//
// The game keeps a model for every placed sticker it has drawn, generated
// from the gun's own triangles under the sticker (client_stickers.cpp), in a
// pack of its own under csgo\stickers_generated\ and listed in index.txt:
//
//   6|<hash>|<gun model>|<body>|<slot>|<key across>|<key up>|<key rotate>|<key half>|
//     <across>|<up>|<rotate>|<size>|<bone>|<verts>
//
// The pack holds gen_<hash>.mdl/.vvd/.dx90.vtx (the gun's vertices, in its
// bind pose: the same space as the viewmodel the viewer draws) and the
// shading sheet the game baked for that spot. When the game has made one,
// the viewer draws exactly what the game draws. When it has not (another
// player's craft, a pack the game's cache cap took), the slot's stock decal
// model gives the sticker's frame -- centre, out, up, size -- which is moved
// by the placement the way csgo_gc's WrapFor moves it, and the viewer
// projects the art onto the gun from there.

struct V3 {
    float x = 0, y = 0, z = 0;
};
V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float length(V3 a) { return std::sqrt(dot(a, a)); }
bool normalize(V3& a)
{
    const float len = length(a);
    if (len < 1.0e-6F) {
        return false;
    }
    a = a * (1.0F / len);
    return true;
}
json::Value v3_json(V3 v)
{
    const float values[3] = {v.x, v.y, v.z};
    return vec3_json(values);
}

struct StickerFrame {
    V3 centre, out, up, across;
    float half = 0.0F;  // half the sticker's width, in model units
};

// The sticker frame a slot's decal model describes: a least-squares fit of
// position ~ centre + (u - 1/2) A + (1/2 - v) B over its vertices (the art's
// u runs to the right, its v down the sticker), with `out` the mean of its
// normals. csgo_gc's StockFrameOf measures the same model the same way.
bool fit_sticker_frame(const source::StudioModel& decal, StickerFrame& frame)
{
    const std::size_t count = decal.vertex_count();
    if (count < 3) {
        return false;
    }
    double m[3][3] = {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}};
    double rhs[3][3] = {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}};  // [coordinate][basis]
    double normal[3] = {0, 0, 0};
    for (std::size_t i = 0; i < count; ++i) {
        const float* v = &decal.vertices[i * 8];
        const double f[3] = {1.0, static_cast<double>(v[6]) - 0.5, 0.5 - static_cast<double>(v[7])};
        for (int a = 0; a < 3; ++a) {
            for (int b = 0; b < 3; ++b) {
                m[a][b] += f[a] * f[b];
            }
            for (int k = 0; k < 3; ++k) {
                rhs[k][a] += f[a] * static_cast<double>(v[k]);
            }
        }
        for (int k = 0; k < 3; ++k) {
            normal[k] += static_cast<double>(v[3 + k]);
        }
    }
    const double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                       m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    if (std::fabs(det) < 1.0e-9) {
        return false;
    }
    double inv[3][3];
    inv[0][0] = (m[1][1] * m[2][2] - m[1][2] * m[2][1]) / det;
    inv[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) / det;
    inv[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) / det;
    inv[1][0] = (m[1][2] * m[2][0] - m[1][0] * m[2][2]) / det;
    inv[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) / det;
    inv[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) / det;
    inv[2][0] = (m[1][0] * m[2][1] - m[1][1] * m[2][0]) / det;
    inv[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) / det;
    inv[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) / det;
    double solved[3][3];  // [coordinate][basis]: centre, A, B
    for (int k = 0; k < 3; ++k) {
        for (int a = 0; a < 3; ++a) {
            solved[k][a] = inv[a][0] * rhs[k][0] + inv[a][1] * rhs[k][1] + inv[a][2] * rhs[k][2];
        }
    }
    const V3 centre = {static_cast<float>(solved[0][0]), static_cast<float>(solved[1][0]), static_cast<float>(solved[2][0])};
    const V3 a = {static_cast<float>(solved[0][1]), static_cast<float>(solved[1][1]), static_cast<float>(solved[2][1])};
    const V3 b = {static_cast<float>(solved[0][2]), static_cast<float>(solved[1][2]), static_cast<float>(solved[2][2])};
    V3 out = {static_cast<float>(normal[0]), static_cast<float>(normal[1]), static_cast<float>(normal[2])};
    if (!normalize(out)) {
        out = cross(a, b);
        if (!normalize(out)) {
            return false;
        }
    }
    V3 up = b - out * dot(b, out);
    if (!normalize(up)) {
        return false;
    }
    const float width = length(a);
    const float height = length(b);
    if (width < 0.05F || height < 0.05F) {
        return false;
    }
    frame.centre = centre;
    frame.out = out;
    frame.up = up;
    frame.across = cross(up, out);  // right = up x out, as csgo_gc lays the decal out
    frame.half = 0.25F * (width + height);
    return true;
}

// The gun's surface under a point: the nearest front-facing triangle along
// -out, within `reach` either side. Fills `point` and the smoothed normal.
bool surface_under(const source::StudioModel& gun, V3 from, V3 out, float reach, V3& point, V3& normal)
{
    const V3 origin = from + out * reach;
    const V3 dir = out * -1.0F;
    float best = 2.0F * reach;
    bool found = false;
    const std::size_t vertexCount = gun.vertex_count();
    for (std::size_t t = 0; t + 2 < gun.indices.size(); t += 3) {
        const std::uint32_t i0 = gun.indices[t], i1 = gun.indices[t + 1], i2 = gun.indices[t + 2];
        if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount) {
            continue;
        }
        const float* p0 = &gun.vertices[i0 * 8];
        const float* p1 = &gun.vertices[i1 * 8];
        const float* p2 = &gun.vertices[i2 * 8];
        const V3 a = {p0[0], p0[1], p0[2]}, b = {p1[0], p1[1], p1[2]}, c = {p2[0], p2[1], p2[2]};
        // Moeller-Trumbore
        const V3 e1 = b - a, e2 = c - a;
        const V3 pv = cross(dir, e2);
        const float det = dot(e1, pv);
        if (det < 1.0e-8F) {
            continue;  // back-facing (or edge-on) to the sticker's out
        }
        const float invDet = 1.0F / det;
        const V3 tv = origin - a;
        const float u = dot(tv, pv) * invDet;
        if (u < -0.001F || u > 1.001F) {
            continue;
        }
        const V3 qv = cross(tv, e1);
        const float v = dot(dir, qv) * invDet;
        if (v < -0.001F || u + v > 1.001F) {
            continue;
        }
        const float distance = dot(e2, qv) * invDet;
        if (distance < 0.0F || distance >= best) {
            continue;
        }
        best = distance;
        point = origin + dir * distance;
        const float wa = 1.0F - u - v;
        normal = V3{p0[3], p0[4], p0[5]} * wa + V3{p1[3], p1[4], p1[5]} * u + V3{p2[3], p2[4], p2[5]} * v;
        if (!normalize(normal)) {
            normal = cross(e1, e2);
            normalize(normal);
        }
        found = true;
    }
    return found;
}

// One line of csgo_gc's stickers_generated\index.txt.
struct GeneratedLine {
    std::string hash;
    std::string pack;  // the pack the model is in: "m_<hash>", or one shared with other models ("m_b<id>")
    std::string model;
    int body = 0;
    int slot = 0;
    StickerPlacement placement;
};

// Reads one line about a sticker model the game made.
bool parse_generated_line(const std::string& line, GeneratedLine& out)
{
    std::vector<std::string> fields;
    std::size_t start = 0;
    while (start <= line.size()) {
        const std::size_t end = line.find('|', start);
        fields.push_back(line.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    if (fields.size() < 15 || fields[0] != "6") {
        return false;
    }
    out.hash = fields[1];
    out.model = source::normalize_path(fields[2]);
    out.body = to_int(fields[3], 0);
    out.slot = to_int(fields[4], -1);
    out.placement.across = to_float(fields[9], 0.0F);
    out.placement.up = to_float(fields[10], 0.0F);
    out.placement.rotate = to_float(fields[11], 0.0F);
    out.placement.size = to_float(fields[12], 1.0F);
    out.placement.set = true;
    for (const char ch : out.hash) {
        if (!std::isxdigit(static_cast<unsigned char>(ch))) {
            return false;
        }
    }
    // A 16th field names the pack (since 23 Oct 2026: several models made
    // together share one); without it the model has a pack of its own.
    out.pack = "m_" + out.hash;
    if (fields.size() >= 16 && fields[15].size() > 2 && fields[15].compare(0, 2, "m_") == 0) {
        bool plain = true;
        for (const char ch : fields[15]) {
            plain = plain && (std::isalnum(static_cast<unsigned char>(ch)) || ch == '_');
        }
        if (plain) {
            out.pack = fields[15];
        }
    }
    return !out.hash.empty() && out.slot >= 0;
}

// Whether the game's record of a placement is the one asked for. The GC
// writes its floats with nine digits, the launcher's copy went through the
// file and the host with four decimals, so they are compared loosely.
bool same_placement(const StickerPlacement& a, const StickerPlacement& b)
{
    // (not "near": that is a Windows macro)
    const auto within = [](float x, float y, float tolerance) { return std::fabs(x - y) <= tolerance; };
    float turn = std::fabs(a.rotate - b.rotate);
    turn = std::fmin(turn, std::fabs(turn - 360.0F));
    return within(a.across, b.across, 0.002F) && within(a.up, b.up, 0.002F) && turn <= 0.02F &&
           within(a.size, b.size, 0.002F);
}

}  // namespace

// ---------------------------------------------------------------------------

std::filesystem::path ItemPreviewService::cache_directory()
{
    std::filesystem::path base = local_app_data_directory();
    if (base.empty()) {
        std::error_code ec;
        base = std::filesystem::temp_directory_path(ec);
    }
    return base / "CSGO Project" / "item_preview";
}

void ItemPreviewService::set_logger(std::function<void(const std::string&)> logger)
{
    std::lock_guard<std::mutex> lock(configMutex_);
    logger_ = std::move(logger);
}

void ItemPreviewService::log(const std::string& line) const
{
    std::function<void(const std::string&)> logger;
    {
        std::lock_guard<std::mutex> lock(configMutex_);
        logger = logger_;
    }
    if (logger) {
        logger("item preview: " + line);
    }
}

void ItemPreviewService::configure(const std::filesystem::path& gameExecutable, const std::filesystem::path& itemsGame)
{
    // Its own small lock, not the one prepare() holds for a whole extraction:
    // this runs on the UI thread, which used to freeze here until a preview
    // still being prepared (a second or more, the first time) had finished.
    std::lock_guard<std::mutex> lock(configMutex_);
    gameExecutable_ = gameExecutable;
    itemsGame_ = itemsGame;
}

ItemPreviewService::Placement ItemPreviewService::roll_placement(const PaintKit& kit, int seed)
{
    // The game seeds Valve's uniform stream with the paint seed and draws the
    // offset X, offset Y and rotation in that order, each from its kit range.
    // A kit whose ranges are all fixed rolls the same placement for every seed.
    source::UniformRandomStream rng(seed);
    Placement placement;
    placement.offsetX = rng.random_float(kit.offsetXStart, kit.offsetXEnd);
    placement.offsetY = rng.random_float(kit.offsetYStart, kit.offsetYEnd);
    placement.rotation = rng.random_float(kit.rotateStart, kit.rotateEnd);
    // "Pseudo-random values based on skin's seed for grunge and wear", drawn
    // from the same stream right after, so every item's scratches land in
    // their own place even at the same float.
    placement.wearScale = rng.random_float(1.6F, 1.8F);
    placement.wearOffsetX = rng.random_float(0.0F, 1.0F);
    placement.wearOffsetY = rng.random_float(0.0F, 1.0F);
    placement.wearRotation = rng.random_float(0.0F, 360.0F);
    placement.grungeScale = rng.random_float(1.6F, 1.8F);
    placement.grungeOffsetX = rng.random_float(0.0F, 1.0F);
    placement.grungeOffsetY = rng.random_float(0.0F, 1.0F);
    placement.grungeRotation = rng.random_float(0.0F, 360.0F);
    return placement;
}

const ItemPreviewService::Weapon* ItemPreviewService::weapon(int defIndex) const
{
    const auto it = weapons_.find(defIndex);
    return it == weapons_.end() ? nullptr : &it->second;
}

const ItemPreviewService::PaintKit* ItemPreviewService::paint_kit(int id) const
{
    const auto it = paintKits_.find(id);
    return it == paintKits_.end() ? nullptr : &it->second;
}

int ItemPreviewService::model_def(int defIndex, int paintKit) const
{
    if (paintKit <= 0) {
        return defIndex;
    }
    const auto it = cs2MeshDefs_.find({defIndex, paintKit});
    return it != cs2MeshDefs_.end() && weapons_.count(it->second) ? it->second : defIndex;
}

const ItemPreviewService::PaintKit* ItemPreviewService::seed_variant(const PaintKit& kit, int seed) const
{
    const auto found = seedVariants_.find(kit.id);
    if (found == seedVariants_.end() || found->second.empty()) {
        return &kit;
    }
    // As csgo_gc's SeedVariantFor: the seed's stream, the draws before
    // CS2's own skipped, then CS2's value, and the step whose range holds it
    // (the top step also takes the range's end).
    const PaintKit* first = paint_kit(found->second.front());
    if (!first) {
        return &kit;
    }
    source::UniformRandomStream rng(seed);
    for (int i = 0; i < first->variantDraw; ++i) {
        rng.random_float();
    }
    const float rolled = rng.random_float(first->variantMin, first->variantMax);
    for (const int id : found->second) {
        const PaintKit* step = paint_kit(id);
        if (step && rolled >= step->variantLo &&
            (rolled < step->variantHi || (step->variantHi >= first->variantMax && rolled <= step->variantHi))) {
            return step;
        }
    }
    return &kit;
}

// Parses items_game text into the tables below (replacing them).
bool ItemPreviewService::load_schema_text(const std::string& text, std::string& error)
{
    weapons_.clear();
    paintKits_.clear();
    stickerMaterials_.clear();
    cs2MeshDefs_.clear();
    seedVariants_.clear();
    const source::KvNode root = source::parse_keyvalues(text);
    const source::KvNode* schema = root.find("items_game");
    if (!schema) {
        error = "items_game.txt has no items_game block";
        return false;
    }

    std::map<std::string, const source::KvNode*> prefabs;
    std::vector<const source::KvNode*> items;
    // The inventory icons, (def, kit) -> icon_path: for model_def.
    std::map<std::pair<int, int>, std::string> iconPaths;
    for (const source::KvNode& section : schema->children) {
        const std::string key = lower(section.key);
        if (key == "alternate_icons2") {
            for (const source::KvNode& group : section.children) {
                if (!group.isBlock || lower(group.key) != "weapon_icons") {
                    continue;
                }
                for (const source::KvNode& icon : group.children) {
                    const long long id = std::strtoll(icon.key.c_str(), nullptr, 10);
                    if (id > 0 && icon.isBlock) {
                        iconPaths.emplace(std::make_pair(static_cast<int>(id >> 16), static_cast<int>((id & 0xFFFF) >> 2)),
                                          lower(icon.get("icon_path")));
                    }
                }
            }
        } else if (key == "prefabs") {
            for (const source::KvNode& prefab : section.children) {
                prefabs[lower(prefab.key)] = &prefab;
            }
        } else if (key == "items") {
            for (const source::KvNode& item : section.children) {
                items.push_back(&item);
            }
        } else if (key == "sticker_kits") {
            for (const source::KvNode& node : section.children) {
                const int id = to_int(node.key, -1);
                const std::string material = node.get("sticker_material");
                if (id > 0 && node.isBlock && !material.empty()) {
                    stickerMaterials_[id] = material;
                }
            }
        } else if (key == "paint_kits") {
            // Every key a kit leaves out comes from kit 0 ("default"), as
            // CPaintKit::InitFromKV does -- so a kit without "phongintensity"
            // shines at 255, not 0, and one without "pattern_scale" is 0.5.
            // The defaults below are CPaintKit's own constructor values, for
            // the case where kit 0 has not been read yet.
            for (const source::KvNode& node : section.children) {
                if (!node.isBlock) {
                    continue;
                }
                const int id = to_int(node.key, -1);
                if (id < 0) {
                    continue;
                }
                const PaintKit& d = defaultKit_;
                PaintKit kit = d;
                kit.id = id;
                kit.name = node.get("name", d.name);
                kit.style = to_int(node.get("style"), d.style);
                kit.pattern = node.get("pattern", d.pattern);
                kit.normal = node.get("normal", d.normal);
                kit.useNormal = to_int(node.get("use_normal"), d.useNormal ? 1 : 0) != 0;
                for (int c = 0; c < 4; ++c) {
                    const std::string key = "color" + std::to_string(c);
                    if (node.find(key) == nullptr) {
                        continue;
                    }
                    float rgb[3] = {0, 0, 0};
                    parse_triplet(node.get(key), rgb);
                    for (int k = 0; k < 3; ++k) {
                        kit.colors[c][k] = std::clamp(static_cast<int>(rgb[k]), 0, 255);
                    }
                }
                kit.patternScale = to_float(node.get("pattern_scale"), d.patternScale);
                kit.offsetXStart = to_float(node.get("pattern_offset_x_start"), d.offsetXStart);
                kit.offsetXEnd = to_float(node.get("pattern_offset_x_end"), d.offsetXEnd);
                kit.offsetYStart = to_float(node.get("pattern_offset_y_start"), d.offsetYStart);
                kit.offsetYEnd = to_float(node.get("pattern_offset_y_end"), d.offsetYEnd);
                kit.rotateStart = to_float(node.get("pattern_rotate_start"), d.rotateStart);
                kit.rotateEnd = to_float(node.get("pattern_rotate_end"), d.rotateEnd);
                kit.wearRemapMin = to_float(node.get("wear_remap_min"), d.wearRemapMin);
                kit.wearRemapMax = to_float(node.get("wear_remap_max"), d.wearRemapMax);
                kit.wearDefault = to_float(node.get("wear_default"), d.wearDefault);
                kit.phongExponent = to_float(node.get("phongexponent"), d.phongExponent);
                kit.phongIntensity = to_float(node.get("phongintensity"), d.phongIntensity);
                kit.phongAlbedoBoost = to_float(node.get("phongalbedoboost"), d.phongAlbedoBoost);
                kit.ignoreWeaponSizeScale = to_int(node.get("ignore_weapon_size_scale"), d.ignoreWeaponSizeScale ? 1 : 0) != 0;
                kit.onlyFirstMaterial = to_int(node.get("only_first_material"), d.onlyFirstMaterial ? 1 : 0) != 0;
                kit.pearlescent = to_float(node.get("pearlescent"), d.pearlescent);
                kit.vmtPath = source::normalize_path(node.get("vmt_path"));
                // The CS2 ports' own keys: never taken from kit 0.
                kit.compositeName = lower(node.get("cs2_composite_name"));
                kit.variantOf = 0;
                {
                    int parent = 0;
                    int draw = 0;
                    float range[4] = {0.0F, 1.0F, 0.0F, 1.0F};
                    const std::string variant = node.get("cs2_seed_variant");
                    if (!variant.empty() &&
                        std::sscanf(variant.c_str(), "%d %d %f %f %f %f", &parent, &draw, &range[0], &range[1],
                                    &range[2], &range[3]) == 6 &&
                        parent > 0 && draw >= 0 && draw < 64) {
                        kit.variantOf = parent;
                        kit.variantDraw = draw;
                        kit.variantMin = range[0];
                        kit.variantMax = range[1];
                        kit.variantLo = range[2];
                        kit.variantHi = range[3];
                    }
                }
                if (const source::KvNode* overrides = node.find("vmt_overrides")) {
                    for (const source::KvNode& entry : overrides->children) {
                        if (!entry.isBlock) {
                            kit.vmtOverrides.emplace_back(lower(entry.key), entry.value);
                        }
                    }
                }
                if (id == 0) {
                    defaultKit_ = kit;
                }
                // Later blocks refine earlier ones (the schema appends), so merge
                // by keeping the newest definition of an id.
                paintKits_[kit.id] = kit;
            }
        }
    }

    // Prefab-aware lookup: the item first, then each named prefab in turn,
    // depth first, as the schema's own inheritance works.
    std::function<const source::KvNode*(const source::KvNode&, const std::string&, int)> lookup =
        [&](const source::KvNode& node, const std::string& key, int depth) -> const source::KvNode* {
        if (const source::KvNode* found = node.find(key)) {
            return found;
        }
        if (depth > 12) {
            return nullptr;
        }
        // "prefab" is a space-separated list. Split by hand: this runs for
        // every item at every level of its prefab chain, and a string stream
        // each time made up a good part of reading the schema.
        const std::string names = node.get("prefab");
        std::size_t pos = 0;
        while (pos < names.size()) {
            while (pos < names.size() && std::isspace(static_cast<unsigned char>(names[pos]))) {
                ++pos;
            }
            const std::size_t start = pos;
            while (pos < names.size() && !std::isspace(static_cast<unsigned char>(names[pos]))) {
                ++pos;
            }
            if (pos == start) {
                break;
            }
            const auto it = prefabs.find(lower(names.substr(start, pos - start)));
            if (it != prefabs.end()) {
                if (const source::KvNode* found = lookup(*it->second, key, depth + 1)) {
                    return found;
                }
            }
        }
        return nullptr;
    };

    // One attribute, wherever in the prefab chain it is set. Unlike lookup()
    // this looks inside every "attributes" block on the way: a weapon's own
    // block (its damage, its price) must not hide the "stattrak model" its
    // prefab sets, and a prefab can have two blocks (the "secondary" one does).
    std::function<std::string(const source::KvNode&, const std::string&, int)> attribute =
        [&](const source::KvNode& node, const std::string& key, int depth) -> std::string {
        for (const source::KvNode& block : node.children) {
            if (block.isBlock && lower(block.key) == "attributes") {
                if (const source::KvNode* found = block.find(key)) {
                    if (!found->isBlock && !found->value.empty()) {
                        return found->value;
                    }
                }
            }
        }
        if (depth > 12) {
            return {};
        }
        const std::string names = node.get("prefab");
        std::size_t pos = 0;
        while (pos < names.size()) {
            while (pos < names.size() && std::isspace(static_cast<unsigned char>(names[pos]))) {
                ++pos;
            }
            const std::size_t start = pos;
            while (pos < names.size() && !std::isspace(static_cast<unsigned char>(names[pos]))) {
                ++pos;
            }
            if (pos == start) {
                break;
            }
            const auto it = prefabs.find(lower(names.substr(start, pos - start)));
            if (it != prefabs.end()) {
                std::string found = attribute(*it->second, key, depth + 1);
                if (!found.empty()) {
                    return found;
                }
            }
        }
        return {};
    };

    for (const source::KvNode* item : items) {
        const int defIndex = to_int(item->key, -1);
        if (defIndex <= 0 || !item->isBlock) {
            continue;
        }
        Weapon weapon;
        weapon.defIndex = defIndex;
        weapon.name = item->get("name");
        if (const source::KvNode* model = lookup(*item, "model_player", 0)) {
            weapon.modelPlayer = source::normalize_path(model->value);
        }
        if (const source::KvNode* model = lookup(*item, "model_world", 0)) {
            weapon.modelWorld = source::normalize_path(model->value);
        }
        if (weapon.modelPlayer.empty() && weapon.modelWorld.empty()) {
            continue;  // cases, stickers, music kits ...
        }
        weapon.gloves = weapon.modelPlayer.find("/arms/") != std::string::npos;
        if (const source::KvNode* attributes = lookup(*item, "attributes", 0)) {
            weapon.iconModel = source::normalize_path(attributes->get("icon display model"));
        }
        weapon.statTrakModel = source::normalize_path(attribute(*item, "stattrak model", 0));
        if (const source::KvNode* paint = lookup(*item, "paint_data", 0)) {
            for (const source::KvNode& entry : paint->children) {
                if (!entry.isBlock) {
                    continue;
                }
                PaintableMaterial material;
                material.name = lower(entry.get("Name"));
                material.material = lower(entry.get("OrigMat", material.name));
                material.folder = lower(entry.get("FolderName", material.name));
                material.uvScale = to_float(entry.get("UVScale"), 1.0F);
                material.weaponLength = to_float(entry.get("WeaponLength"), 0.0F);
                material.viewmodelDim = to_int(entry.get("ViewmodelDim"), 2048);
                material.baseTextureOverride = to_int(entry.get("BaseTextureOverride"), 0) != 0;
                material.mirrorPattern = to_int(entry.get("MirrorPattern"), 0) != 0;
                if (weapon.gloves) {
                    // "materials/models/weapons/v_models/arms/glove_x/glove_x_left.vmt"
                    material.name = source::normalize_path(material.name);
                    std::string base = material.name;
                    if (const std::size_t slash = base.rfind('/'); slash != std::string::npos) {
                        base = base.substr(slash + 1);
                    }
                    if (ends_with(base, ".vmt")) {
                        base.resize(base.size() - 4);
                    }
                    material.material = base;
                }
                if (!material.name.empty()) {
                    weapon.paintable.push_back(material);
                }
            }
        }
        if (const source::KvNode* stickers = lookup(*item, "stickers", 0)) {
            for (const source::KvNode& slot : stickers->children) {
                const int index = to_int(slot.key, -1);
                // 0-9: csgo_gc's ten slots (it was 0-7 until 21 Oct 2026,
                // which hid the prefab's blocks for the ninth and tenth)
                if (index < 0 || index > 9 || !slot.isBlock) {
                    continue;
                }
                if (weapon.stickerGeometry.size() <= static_cast<std::size_t>(index)) {
                    weapon.stickerGeometry.resize(static_cast<std::size_t>(index) + 1);
                    weapon.stickerMaterial.resize(static_cast<std::size_t>(index) + 1);
                }
                weapon.stickerGeometry[static_cast<std::size_t>(index)] =
                    source::normalize_path(slot.get("viewmodel_geometry"));
                weapon.stickerMaterial[static_cast<std::size_t>(index)] =
                    source::normalize_path(slot.get("viewmodel_material"));
            }
        }
        // inventory_image_data is inherited key by key down the prefab chain
        // (the Glock's own block has the camera offset and its lights, the
        // camera angles come from weapon_base), so every block on the chain
        // is gathered, nearest first, and each value is taken from the first
        // block that has it. Taking the nearest block whole left such weapons
        // with no camera at all (20 Oct 2026).
        std::vector<const source::KvNode*> imageBlocks;
        std::function<void(const source::KvNode&, int)> gatherImage = [&](const source::KvNode& node, int depth) {
            if (const source::KvNode* found = node.find("inventory_image_data")) {
                if (found->isBlock) {
                    imageBlocks.push_back(found);
                }
            }
            if (depth > 12) {
                return;
            }
            const std::string names = node.get("prefab");
            std::size_t pos = 0;
            while (pos < names.size()) {
                while (pos < names.size() && std::isspace(static_cast<unsigned char>(names[pos]))) {
                    ++pos;
                }
                const std::size_t start = pos;
                while (pos < names.size() && !std::isspace(static_cast<unsigned char>(names[pos]))) {
                    ++pos;
                }
                if (pos == start) {
                    break;
                }
                const auto it = prefabs.find(lower(names.substr(start, pos - start)));
                if (it != prefabs.end()) {
                    gatherImage(*it->second, depth + 1);
                }
            }
        };
        gatherImage(*item, 0);
        const auto imageValue = [&imageBlocks](const char* key) -> std::string {
            for (const source::KvNode* block : imageBlocks) {
                if (const source::KvNode* found = block->find(key)) {
                    if (!found->isBlock && !found->value.empty()) {
                        return found->value;
                    }
                }
            }
            return {};
        };
        const auto imageBlock = [&imageBlocks](const char* key) -> const source::KvNode* {
            for (const source::KvNode* block : imageBlocks) {
                if (const source::KvNode* found = block->find(key)) {
                    if (found->isBlock) {
                        return found;
                    }
                }
            }
            return nullptr;
        };
        {
            const std::string angles = imageValue("camera_angles");
            if (!angles.empty()) {
                parse_triplet(angles, weapon.cameraAngles);
                parse_triplet(imageValue("camera_offset"), weapon.cameraOffset);
                weapon.cameraFov = to_float(imageValue("camera_fov"), 0.0F);
                weapon.hasCamera = true;
            }
            weapon.iconOverrideDefaultLight = to_int(imageValue("override_default_light"), 0) != 0;
            struct LightKey {
                const char* key;
                const char* name;
                bool spot;
            };
            static const LightKey kLightKeys[] = {
                {"spot_light_key", "key", true},
                {"spot_light_rim", "rim", true},
                {"point_light_accent", "accent", false},
            };
            for (const LightKey& light : kLightKeys) {
                const source::KvNode* block = imageBlock(light.key);
                if (!block) {
                    continue;
                }
                Weapon::IconLight iconLight;
                iconLight.name = light.name;
                iconLight.spot = light.spot;
                parse_triplet(block->get("position"), iconLight.position);
                parse_triplet(block->get("lookat"), iconLight.lookAt);
                const std::string color = block->get("color");
                if (color.empty()) {
                    continue;
                }
                parse_triplet(color, iconLight.color);
                iconLight.innerCone = to_float(block->get("inner_cone"), 0.0F);
                iconLight.outerCone = to_float(block->get("outer_cone"), 0.0F);
                weapon.iconLights.push_back(iconLight);
            }
        }
        weapons_[defIndex] = std::move(weapon);
    }
    if (weapons_.empty()) {
        error = "items_game.txt describes no weapons";
        return false;
    }
    // CS2 ports (6 Nov 2026, model_def). Their icons are keyed on the stock
    // gun (the item IS def N + the kit) but rendered from, and named after,
    // the CS2-mesh item: econ/default_generated/weapon_ak47_cs2_<kit>_light.
    // So a kit whose icon names item 9000 + N is drawn on 9000 + N. (The CS2
    // Doppler knives keep the stock knife models: no 9000 + N to name.)
    for (const auto& [pair, path] : iconPaths) {
        const int cs2Def = 9000 + pair.first;
        const auto mesh = pair.first > 0 && pair.first < 1000 && pair.second > 0 ? weapons_.find(cs2Def) : weapons_.end();
        if (mesh == weapons_.end() || mesh->second.name.empty()) {
            continue;
        }
        const std::string prefix = "econ/default_generated/" + lower(mesh->second.name) + "_";
        if (path.compare(0, prefix.size(), prefix) == 0) {
            cs2MeshDefs_[pair] = cs2Def;
        }
    }
    for (const auto& [id, kit] : paintKits_) {
        if (kit.variantOf > 0 && kit.variantOf != id) {
            seedVariants_[kit.variantOf].push_back(id);
        }
    }
    return true;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void ItemPreviewService::configure_pack(const std::filesystem::path& packRoot, const std::filesystem::path& itemsGame,
                                        const std::filesystem::path& cacheRoot, const std::string& urlBase)
{
    std::lock_guard<std::mutex> lock(configMutex_);
    packRoot_ = packRoot;
    itemsGame_ = itemsGame;
    cacheOverride_ = cacheRoot;
    urlBase_ = urlBase;
    gameExecutable_.clear();
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::filesystem::path ItemPreviewService::active_cache_root() const
{
    std::lock_guard<std::mutex> lock(configMutex_);
    return cacheOverride_.empty() ? cache_directory() : cacheOverride_;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void ItemPreviewService::set_cache_root(const std::filesystem::path& cacheRoot)
{
    std::lock_guard<std::mutex> lock(configMutex_);
    cacheOverride_ = cacheRoot;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void ItemPreviewService::set_file_recorder(std::function<void(const std::string&)> recorder)
{
    files_.set_recorder(std::move(recorder));
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void ItemPreviewService::set_write_hooks(std::function<bool()> mayWrite,
                                         std::function<void(const std::filesystem::path&)> written,
                                         std::function<void(const std::filesystem::path&)> found)
{
    // Called once at configure, before any prepare, so no lock is needed
    // against prepare; mutex_ keeps it in step with one that is running.
    std::lock_guard<std::mutex> lock(mutex_);
    mayWrite_ = std::move(mayWrite);
    written_ = std::move(written);
    found_ = std::move(found);
}

bool ItemPreviewService::ensure_open(std::string& error)
{
    // The paths as configured right now; the rest of this call works on the copies.
    std::filesystem::path gameExecutable;
    std::filesystem::path itemsGame;
    std::filesystem::path packRoot;
    std::filesystem::path cacheOverride;
    std::string urlBase;
    {
        std::lock_guard<std::mutex> lock(configMutex_);
        gameExecutable = gameExecutable_;
        itemsGame = itemsGame_;
        packRoot = packRoot_;
        cacheOverride = cacheOverride_;
        urlBase = urlBase_;
    }
    // A pack is opened under its own folder's name, so a change between a
    // pack and a game (never made, but cheap to get right) reopens.
    const std::filesystem::path openKey = packRoot.empty() ? gameExecutable : packRoot / "<pack>";
    if (opened_ && openedExecutable_ == openKey && openedItemsGame_ == itemsGame && openedUrlBase_ == urlBase &&
        (cacheOverride.empty() || cacheRoot_ == cacheOverride)) {
        return true;
    }
    openedUrlBase_ = urlBase;
    // A failed open is retried on every request rather than remembered: the
    // usual cause is a game path not set yet, and the fix should take effect
    // the next time the player clicks, not after a restart.
    opened_ = false;
    openedExecutable_ = openKey;
    openedItemsGame_ = itemsGame;
    openError_.clear();

    const auto fail = [&](const std::string& why) {
        openError_ = why;
        error = why;
        log(why);
        return false;
    };

    std::filesystem::path content;
    std::error_code ec;
    std::string why;
    if (!packRoot.empty()) {
        if (!std::filesystem::is_directory(packRoot, ec)) {
            return fail("The phone 3D pack is not on this host yet (" + packRoot.u8string() + ").");
        }
        content = packRoot;
        if (!files_.open(content, why)) {
            return fail("Could not read the phone 3D pack: " + why);
        }
    } else {
        if (gameExecutable.empty()) {
            return fail("Set the path to CSGO Project.exe in Settings to preview items in 3D.");
        }
        // The content folder: <game>/csgo normally; the exe's own folder when the
        // install keeps pak01 beside it.
        const std::filesystem::path gameDir = gameExecutable.parent_path();
        for (const std::filesystem::path& candidate : {gameDir / "csgo", gameDir, gameDir.parent_path() / "csgo"}) {
            if (std::filesystem::is_regular_file(candidate / "pak01_dir.vpk", ec)) {
                content = candidate;
                break;
            }
        }
        if (content.empty()) {
            return fail("Could not find pak01_dir.vpk next to " + gameExecutable.filename().u8string() +
                        " (looked in csgo\\ and the game folder).");
        }
        if (!files_.open(content, why) || !why.empty()) {
            return fail("Could not read the game's files: " + why);
        }
    }

    // The schema: the game's own scripts\items\items_game.txt when it has
    // one (the game reads only that loose file), else the launcher's copy.
    // The game's own first so the sticker slots are the game's: the
    // launcher's copy had only the Five-SeveN's first four, so its added
    // slots started from slot 0's spot here and from slot 1's in the game,
    // and a sticker that looked fine here sat off the end of the slide in
    // game (22 Oct 2026).
    std::string schemaText;
    for (const std::filesystem::path& candidate : {content / "scripts" / "items" / "items_game.txt", itemsGame}) {
        std::ifstream in(candidate, std::ios::binary);
        if (in) {
            schemaText.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        if (!schemaText.empty()) {
            break;
        }
    }
    if (schemaText.empty()) {
        if (const auto data = files_.read("scripts/items/items_game.txt")) {
            schemaText.assign(reinterpret_cast<const char*>(data->data()), data->size());
        }
    }
    if (schemaText.empty()) {
        return fail("Could not read items_game.txt (neither the game's scripts\\items nor assets\\gc).");
    }
    if (!load_schema_text(schemaText, why)) {
        return fail(why);
    }

    customizationFiles_.clear();
    madeStickers_.clear();  // made from the files just closed
    for (const std::string& path : files_.list(kCustomizationRoot)) {
        if (ends_with(path, ".vtf")) {
            customizationFiles_.push_back(path);
        }
    }

    cacheRoot_ = cacheOverride.empty() ? cache_directory() : cacheOverride;
    std::filesystem::create_directories(cacheRoot_ / kCacheVersion, ec);

    log("opened " + content.u8string() + ": " + std::to_string(weapons_.size()) + " weapons, " +
        std::to_string(paintKits_.size()) + " paint kits, " + std::to_string(customizationFiles_.size()) +
        " customization textures");
    opened_ = true;
    return true;
}

std::string ItemPreviewService::url_for(const std::filesystem::path& file) const
{
    std::error_code ec;
    const std::string relative = std::filesystem::relative(file, cacheRoot_, ec).generic_u8string();
    if (!openedUrlBase_.empty()) {
        return openedUrlBase_ + relative;
    }
    return std::string("https://") + kVirtualHost + "/" + relative;
}

// `frame` picks one frame of an animated sheet (the StatTrak digits).
std::string ItemPreviewService::extract_texture(const std::string& vtfPath, std::vector<std::string>& notes, int frame)
{
    if (vtfPath.empty()) {
        return {};
    }
    const std::string normalized = source::normalize_path(vtfPath);
    // Frame 0 keeps the plain name every cache already has.
    const std::string frameSuffix = frame > 0 ? "_frame" + std::to_string(frame) : std::string();
    const std::filesystem::path target =
        cacheRoot_ / kCacheVersion / "tex" / (cache_name(normalized) + frameSuffix + ".dds");
    // A sheet flagged CLAMPS/CLAMPT in its VTF header (the Fade's gradient is
    // one) must not repeat; the flag lives in a tiny sidecar next to the
    // cached DDS so a cached sheet still reports it.
    const std::filesystem::path clampFile = target.string() + ".clamp";
    const std::filesystem::path depthFile = target.string() + ".depth";
    std::error_code ec;
    if (std::filesystem::is_regular_file(target, ec) && std::filesystem::file_size(target, ec) > 128) {
        const std::string url = url_for(target);
        std::ifstream clampIn(clampFile);
        std::string clamp;
        if (clampIn && std::getline(clampIn, clamp) && !clamp.empty()) {
            clamp_[url] = {clamp.find('s') != std::string::npos, clamp.find('t') != std::string::npos};
        }
        std::ifstream depthIn(depthFile);
        std::string depth;
        if (depthIn && std::getline(depthIn, depth) && to_int(depth, 1) > 1) {
            volume_[url] = to_int(depth, 1);
        }
        found_cache(target);  // found made: counts as used, so the limit cannot take it from this answer
        return url;
    }
    const auto vtf = files_.read(normalized);
    if (!vtf) {
        notes.push_back("missing texture " + normalized);
        return {};
    }
    return convert_texture(target, *vtf, normalized, notes, frame);
}

// The same for a VTF that is not in the game's files but already in hand (one
// out of a csgo_gc sticker pack); `name` is what the cache file is named after.
std::string ItemPreviewService::extract_texture_bytes(const std::string& name, const source::Bytes& vtf,
                                                      std::vector<std::string>& notes)
{
    const std::string normalized = source::normalize_path(name);
    const std::filesystem::path target = cacheRoot_ / kCacheVersion / "tex" / (cache_name(normalized) + ".dds");
    std::error_code ec;
    if (std::filesystem::is_regular_file(target, ec) && std::filesystem::file_size(target, ec) > 128) {
        found_cache(target);
        return url_for(target);
    }
    return convert_texture(target, vtf, normalized, notes, 0);
}

// Turns one of the game's textures into a picture the web page can show.
std::string ItemPreviewService::convert_texture(const std::filesystem::path& target, const source::Bytes& vtf,
                                                const std::string& name, std::vector<std::string>& notes, int frame)
{
    const std::filesystem::path clampFile = target.string() + ".clamp";
    const std::filesystem::path depthFile = target.string() + ".depth";
    source::Bytes dds;
    source::TextureInfo info;
    std::string error;
    if (!source::vtf_to_dds(vtf, dds, info, error, frame)) {
        notes.push_back(name + ": " + error);
        log(name + ": " + error);
        return {};
    }
    if (!may_write_cache()) {
        notes.push_back("no room on the drive to make " + name);
        return {};
    }
    if (!write_atomically(target, dds.data(), dds.size())) {
        notes.push_back("could not write the cache file for " + name);
        return {};
    }
    const std::string url = url_for(target);
    if (info.depth > 1) {
        volume_[url] = info.depth;
        const std::string marker = std::to_string(info.depth);
        write_atomically(depthFile, marker.data(), marker.size());
    }
    if (vtf.size() >= 24) {
        std::uint32_t flags = 0;
        std::memcpy(&flags, vtf.data() + 20, sizeof(flags));
        const bool clampS = (flags & 0x4U) != 0;  // TEXTUREFLAGS_CLAMPS
        const bool clampT = (flags & 0x8U) != 0;  // TEXTUREFLAGS_CLAMPT
        if (clampS || clampT) {
            clamp_[url] = {clampS, clampT};
            const std::string marker = std::string(clampS ? "s" : "") + (clampT ? "t" : "");
            write_atomically(clampFile, marker.data(), marker.size());
        }
    }
    wrote_cache(target);  // after the side files, so they are counted with it
    return url;
}

// csgo_gc gives a placed sticker the game has not baked a shading sheet for
// a flat one: red 134, green 250, blue 185 (the means of Valve's own bakes;
// see BakePatchAo in client_stickers.cpp). The same sheet here, as a 4x4
// uncompressed DDS, so such a sticker wears and shades like it does in game.
std::string ItemPreviewService::flat_sticker_ao(std::vector<std::string>& notes)
{
    const std::filesystem::path target = cacheRoot_ / kCacheVersion / "tex" / "sticker_ao_flat.dds";
    std::error_code ec;
    if (std::filesystem::is_regular_file(target, ec) && std::filesystem::file_size(target, ec) == 128 + 64) {
        found_cache(target);
        return url_for(target);
    }
    std::vector<std::uint8_t> dds(128 + 64, 0);
    const auto put32 = [&dds](std::size_t at, std::uint32_t value) {
        std::memcpy(dds.data() + at, &value, sizeof(value));
    };
    std::memcpy(dds.data(), "DDS ", 4);
    put32(4, 124);
    put32(8, 0x1 | 0x2 | 0x4 | 0x8 | 0x1000);  // caps, height, width, pitch, pixel format
    put32(12, 4);
    put32(16, 4);
    put32(20, 16);  // pitch: 4 pixels of 4 bytes
    put32(28, 1);   // mips
    put32(76, 32);  // pixel format size
    put32(80, 0x40 | 0x1);  // RGB + alpha
    put32(88, 32);
    put32(92, 0x00FF0000);
    put32(96, 0x0000FF00);
    put32(100, 0x000000FF);
    put32(104, 0xFF000000);
    put32(108, 0x1000);  // DDSCAPS_TEXTURE
    for (std::size_t i = 0; i < 16; ++i) {
        std::uint8_t* px = dds.data() + 128 + i * 4;
        px[0] = 185;  // b
        px[1] = 250;  // g
        px[2] = 134;  // r
        px[3] = 255;  // a
    }
    if (!may_write_cache()) {
        notes.push_back("no room on the drive for the flat sticker shading sheet");
        return {};
    }
    if (!write_atomically(target, dds.data(), dds.size())) {
        notes.push_back("could not write the flat sticker shading sheet");
        return {};
    }
    wrote_cache(target);
    return url_for(target);
}

// Reads one of the game's materials: its pictures and how it shines.
ItemPreviewService::MaterialInfo ItemPreviewService::read_material(const std::string& material,
                                                                   const std::vector<std::string>& dirs)
{
    MaterialInfo info;
    std::vector<std::string> candidates;
    for (const std::string& dir : dirs) {
        candidates.push_back("materials/" + dir + material + ".vmt");
    }
    candidates.push_back("materials/" + material + ".vmt");
    for (const std::string& candidate : candidates) {
        const std::string path = source::normalize_path(candidate);
        if (!files_.exists(path)) {
            continue;
        }
        const source::KvNode shader = resolve_material(files_, path);
        info.found = true;
        info.baseTexture = texture_path(shader.get("$basetexture"));
        info.bumpmap = texture_path(shader.get("$bumpmap"));
        info.exponentTexture = texture_path(shader.get("$phongexponenttexture"));
        info.phongExponent = to_float(shader.get("$phongexponent"), 4.0F);
        info.phongBoost = to_float(shader.get("$phongboost"), 1.0F);
        // -1 means "not set": the game then falls back to $phongboost for the
        // albedo-tinted specular (cs_custom_weapon_visualsdata_processor).
        info.phongAlbedoBoost = to_float(shader.get("$phongalbedoboost"), -1.0F);
        info.phongAlbedoTint = to_float(shader.get("$phongalbedotint"), 0.0F) != 0.0F;
        // "no_arms" and friends: a material drawn fully transparent.
        info.hidden = to_float(shader.get("$alpha"), 1.0F) <= 0.0F || to_int(shader.get("$no_draw"), 0) != 0;
        return info;
    }
    return info;
}

// Finds the pattern picture of a skin.
std::string ItemPreviewService::find_pattern(const std::string& pattern, int style) const
{
    if (pattern.empty()) {
        return {};
    }
    const std::string wanted = source::normalize_path(pattern);
    // The game's own rule first (cs_custom_weapon_visualsdata_processor):
    // models/weapons/customization/paints/<style folder>/<pattern>.vtf, the
    // folder named after the paint style. Only then the loose search -- which
    // is how the Fade (style 6, "paints/anodized_air/fade.vtf") used to pick
    // up "customization/materials/fade.vtf", a different sheet.
    static const char* const kStyleFolders[] = {
        "original", "solid", "hydrographic", "spray", "anodized",
        "anodized_multi", "anodized_air", "custom", "antiqued", "gunsmith",
    };
    if (style >= 0 && style < static_cast<int>(std::size(kStyleFolders))) {
        const std::string exact = std::string(kCustomizationRoot) + "paints/" + kStyleFolders[style] + "/" + wanted + ".vtf";
        if (std::binary_search(customizationFiles_.begin(), customizationFiles_.end(), exact) ||
            files_.exists(exact)) {
            return exact;
        }
    }
    for (const char* folder : {"paints/", "paints_gunsmith/", "paints/custom/", ""}) {
        const std::string candidate = std::string(kCustomizationRoot) + folder + wanted + ".vtf";
        if (std::binary_search(customizationFiles_.begin(), customizationFiles_.end(), candidate) ||
            files_.exists(candidate)) {
            return candidate;
        }
    }
    // Anywhere under customization/, matching the whole relative tail.
    const std::string tail = "/" + wanted + ".vtf";
    for (const std::string& path : customizationFiles_) {
        if (ends_with(path, tail)) {
            return path;
        }
    }
    return {};
}

std::string ItemPreviewService::find_customization(const std::string& folder, const std::string& suffix,
                                                   const std::string& name) const
{
    // e.g. .../customization/rif_ak47/rif_ak47_ao.vtf; the file prefix is not
    // always the folder name, so only the suffix is required to match.
    const std::string prefix = std::string(kCustomizationRoot) + folder + "/";
    const std::string tail = "_" + suffix + ".vtf";
    // The name the game's compositor asks for first (<Name>_<suffix>): a CS2
    // gun's folder holds one set per kit (rif_ak47_cs2_ak47_autoexec_camo_masks
    // beside rif_ak47_cs2_masks), and the first one in the folder was some
    // other kit's mask and AO (6 Nov 2026).
    if (!name.empty()) {
        const std::string exact = prefix + name + tail;
        if (std::binary_search(customizationFiles_.begin(), customizationFiles_.end(), exact)) {
            return exact;
        }
    }
    auto it = std::lower_bound(customizationFiles_.begin(), customizationFiles_.end(), prefix);
    for (; it != customizationFiles_.end() && it->compare(0, prefix.size(), prefix) == 0; ++it) {
        if (it->find('/', prefix.size()) == std::string::npos && ends_with(*it, tail)) {
            return *it;
        }
    }
    return {};
}

std::string ItemPreviewService::find_shared(const std::string& token) const
{
    const std::string prefix = std::string(kCustomizationRoot) + "shared/";
    for (const std::string& path : customizationFiles_) {
        if (path.compare(0, prefix.size(), prefix) == 0 && stem_of(path).find(token) != std::string::npos) {
            return path;
        }
    }
    return {};
}

// Turns a game model into the simple form the web page draws.
bool ItemPreviewService::write_mesh(const source::StudioModel& model, const std::string& modelBase,
                                     std::filesystem::path& file, std::string& error)
{
    file = cacheRoot_ / kCacheVersion / "mesh" / (cache_name(modelBase) + ".bin");
    std::error_code ec;
    const std::size_t bytes = model.vertices.size() * sizeof(float) + model.indices.size() * sizeof(std::uint32_t);
    if (std::filesystem::is_regular_file(file, ec) && std::filesystem::file_size(file, ec) == bytes) {
        found_cache(file);
        return true;
    }
    std::vector<std::uint8_t> blob(bytes);
    std::memcpy(blob.data(), model.vertices.data(), model.vertices.size() * sizeof(float));
    std::memcpy(blob.data() + model.vertices.size() * sizeof(float), model.indices.data(),
                model.indices.size() * sizeof(std::uint32_t));
    if (!may_write_cache()) {
        error = "No room on the drive for the preview cache.";
        return false;
    }
    if (!write_atomically(file, blob.data(), blob.size())) {
        error = "Could not write the preview cache (" + file.parent_path().u8string() + ").";
        return false;
    }
    wrote_cache(file);
    return true;
}

// ---------------------------------------------------------------------------
// Gloves. The game paints them with the CustomCharacter shader, not
// CustomWeapon (cs_custom_clothing_visualsdata_processor.cpp): the paint kit
// is a whole VMT of composite parameters, the hand's own "character" VMT
// supplies the bump map and masks, and the composite runs once per hand with
// the seed offset by the hand's index and the right hand's pattern mirrored.
// Everything the viewer's port of custom_character_fxc.h needs is sent as
// data; the arithmetic lives in scene.ts.
void ItemPreviewService::prepare_glove_materials(const Weapon& w, const PaintKit* kit,
                                                 const ItemPreviewRequest& request,
                                                 const source::StudioModel& model, json::Value& materials,
                                                 std::vector<std::string>& notes)
{
    source::KvNode skin;
    bool haveSkin = false;
    if (kit) {
        if (kit->vmtPath.empty()) {
            notes.push_back("paint kit " + kit->name + " has no vmt_path; the hands are shown unpainted");
        } else {
            skin = resolve_material(files_, kit->vmtPath);
            haveSkin = !skin.children.empty();
            if (!haveSkin) {
                notes.push_back("missing " + kit->vmtPath);
            }
        }
    }
    const auto value_of = [](const source::KvNode& node, const char* key, const std::string& fallback) {
        return node.get(key, fallback);
    };

    for (std::size_t m = 0; m < model.materials.size(); ++m) {
        const std::string& name = model.materials[m];
        json::Value material = json::Value::object();
        material.set("name", name);
        const std::string shortName = stem_of(name);
        const PaintableMaterial* paintable = nullptr;
        int materialId = 0;
        for (std::size_t i = 0; i < w.paintable.size(); ++i) {
            if (w.paintable[i].material == shortName) {
                paintable = &w.paintable[i];
                materialId = static_cast<int>(i);
                break;
            }
        }
        // The hand's own material: the kit's vmt_overrides go on top of it.
        source::KvNode orig = paintable ? resolve_material(files_, paintable->name)
                                        : resolve_material(files_, "materials/" + name + ".vmt");
        if (orig.children.empty()) {
            for (const std::string& dir : model.materialDirs) {
                orig = resolve_material(files_, source::normalize_path("materials/" + dir + name + ".vmt"));
                if (!orig.children.empty()) {
                    break;
                }
            }
        }
        if (kit) {
            for (const auto& [key, value] : kit->vmtOverrides) {
                bool replaced = false;
                for (source::KvNode& existing : orig.children) {
                    if (lower(existing.key) == key) {
                        existing.value = value;
                        replaced = true;
                        break;
                    }
                }
                if (!replaced) {
                    source::KvNode node;
                    node.key = key;
                    node.value = value;
                    orig.children.push_back(node);
                }
            }
        }
        const bool painted = haveSkin && paintable != nullptr;
        material.set("painted", painted);
        // What the drawn material reads: the composite replaces base, bump
        // and masks1, so those three are the hand's own sheets going in.
        material.set("base", string_or_null(extract_texture(texture_path(value_of(orig, "$basetexture", "")), notes)));
        material.set("normal", string_or_null(extract_texture(texture_path(value_of(orig, "$bumpmap", "")), notes)));
        material.set("exponent", json::Value());
        material.set("phongExponent", static_cast<double>(to_float(value_of(orig, "$phongexponent", ""), 20.0F)));
        material.set("phongBoost", static_cast<double>(to_float(value_of(orig, "$phongboost", ""), 1.0F)));
        material.set("phongAlbedoBoost", static_cast<double>(to_float(value_of(orig, "$phongalbedoboost", ""), -1.0F)));
        material.set("phongAlbedoTint", true);
        material.set("hidden", to_float(value_of(orig, "$alpha", ""), 1.0F) <= 0.0F ||
                                   to_int(value_of(orig, "$no_draw", ""), 0) != 0);

        json::Value glove = json::Value::object();
        glove.set("masks1", string_or_null(extract_texture(texture_path(value_of(orig, "$masks1", "")), notes)));
        glove.set("baseAlphaPhongMask", to_int(value_of(orig, "$basealphaphongmask", ""), 0) != 0);
        glove.set("baseAlphaEnvMask", to_int(value_of(orig, "$basealphaenvmask", ""), 0) != 0);
        glove.set("bumpAlphaEnvMask", to_int(value_of(orig, "$bumpalphaenvmask", ""), 0) != 0);
        float tint[3] = {1, 1, 1};
        parse_triplet(value_of(orig, "$phongtint", ""), tint);
        glove.set("phongTint", vec3_json(tint));
        // $envmaptint defaults to white when the hand has a cubemap at all;
        // without $envmap the character shader adds no reflection.
        const bool hasEnvmap = !value_of(orig, "$envmap", "").empty();
        float envTint[3] = {1, 1, 1};
        if (!value_of(orig, "$envmaptint", "").empty()) {
            parse_triplet(value_of(orig, "$envmaptint", ""), envTint);
        }
        glove.set("envmap", hasEnvmap);
        glove.set("envmapTint", vec3_json(envTint));
        glove.set("mirror", paintable ? paintable->mirrorPattern : false);
        glove.set("materialId", materialId);

        if (painted) {
            // Every key of the kit's VMT, as written: the viewer parses the
            // vectors itself, so a new key never needs a launcher change.
            json::Value params = json::Value::object();
            for (const source::KvNode& entry : skin.children) {
                if (!entry.isBlock) {
                    params.set(lower(entry.key), entry.value);
                }
            }
            glove.set("params", std::move(params));
            json::Value textures = json::Value::object();
            const auto sheet = [&](const char* key, const std::string& fallback) {
                const std::string path = texture_path(value_of(skin, key, fallback));
                return string_or_null(path.empty() ? std::string() : extract_texture(path, notes));
            };
            textures.set("materialMask", sheet("$materialmask", ""));
            textures.set("ao", sheet("$ao", ""));
            textures.set("grunge", sheet("$grunge", ""));
            textures.set("detail", sheet("$detail", ""));
            textures.set("detailNormal", sheet("$detailnormal", ""));
            textures.set("pattern", sheet("$pattern", ""));
            textures.set("noise", sheet("$noise", "models/weapons/customization/materials/noise"));
            glove.set("textures", std::move(textures));

            // RandomSeed( seed + material id ): pattern offset x, y, rotation,
            // then grunge offset x, y, rotation, each from the kit VMT's
            // ranges (defaults 0..1 and 0..360).
            source::UniformRandomStream rng(request.paintSeed + materialId);
            json::Value placement = json::Value::object();
            const auto range = [&](const char* startKey, const char* endKey, float s0, float e0) {
                const float lo = to_float(value_of(skin, startKey, ""), s0);
                const float hi = to_float(value_of(skin, endKey, ""), e0);
                return rng.random_float(lo, hi);
            };
            placement.set("offsetX", static_cast<double>(range("$pattern_offset_x_start", "$pattern_offset_x_end", 0.0F, 1.0F)));
            placement.set("offsetY", static_cast<double>(range("$pattern_offset_y_start", "$pattern_offset_y_end", 0.0F, 1.0F)));
            placement.set("rotation", static_cast<double>(range("$pattern_rotate_start", "$pattern_rotate_end", 0.0F, 360.0F)));
            placement.set("grungeOffsetX", static_cast<double>(rng.random_float(0.0F, 1.0F)));
            placement.set("grungeOffsetY", static_cast<double>(rng.random_float(0.0F, 1.0F)));
            placement.set("grungeRotation", static_cast<double>(rng.random_float(0.0F, 360.0F)));
            placement.set("patternScale", static_cast<double>(to_float(value_of(skin, "$patternscale", ""), 1.0F)));
            placement.set("grungeScale", static_cast<double>(to_float(value_of(skin, "$grungescale", ""), 1.0F)));
            glove.set("placement", std::move(placement));
        }
        material.set("glove", std::move(glove));
        materials.push_back(std::move(material));
    }
}

// Gets everything ready that the 3D view of an item needs.
bool ItemPreviewService::prepare(const ItemPreviewRequest& request, json::Value& out, std::string& error)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (!ensure_open(error)) {
        return false;
    }
    // A sticker item: just the sticker, no weapon under it.
    if (request.stickerKit > 0) {
        return prepare_loose_sticker(request, out, error);
    }
    // A CS2 port (the stock gun + its CS2 kit) is drawn on CS2's mesh, the
    // schema's item 9000 + N (model_def), as the game draws it.
    const Weapon* weaponPtr = weapon(model_def(request.defIndex, request.paintKit));
    if (!weaponPtr) {
        error = "This item has no 3D model.";
        return false;
    }
    const Weapon& w = *weaponPtr;
    clamp_.clear();
    volume_.clear();
    const std::string lowerName = lower(w.name);

    std::vector<std::string> notes;

    // -- model ---------------------------------------------------------------
    // The first-person model, so that stickers (first-person decal geometry)
    // line up. Knives are the exception: several folding ones (flip knife)
    // are bound with the blade folded into the handle and only open in their
    // animations, which the viewer does not play; their world models are
    // bound open, share the same materials, and take no stickers.
    const bool knife = lowerName.find("knife") != std::string::npos;
    std::string modelPath = (knife && !w.modelWorld.empty()) || w.modelPlayer.empty() ? w.modelWorld : w.modelPlayer;
    // Gloves: the game poses the hands for its icons with a dedicated model
    // ("icon display model"); the viewmodel is bound flat, fingers splayed.
    if (w.gloves && !w.iconModel.empty() && files_.exists(w.iconModel)) {
        modelPath = w.iconModel;
    }
    // First person (the Loadout combo, 20 Oct 2026): the viewmodel, knives
    // included, posed as it is held; and for gloves, their own first-person
    // arms, bone-merged onto that posed weapon instead of the icon model.
    const bool firstPerson = !request.viewmodelSequences.empty() && !w.gloves && !w.modelPlayer.empty();
    const bool mergedArms = w.gloves && request.armsOnto != nullptr && !w.modelPlayer.empty();
    if (firstPerson || mergedArms) {
        modelPath = w.modelPlayer;
    }
    if (!ends_with(modelPath, ".mdl")) {
        modelPath += ".mdl";
    }
    // A StatTrak knife: the counter is cut into the blade, on the bone
    // "v_weapon.stattrack", and the world model has no such bone. The game's
    // own inspect model of the knife (v_knife_x_inspect.mdl) has it and is
    // bound with the blade open, so a StatTrak knife is shown with that.
    const bool wantsStatTrak = request.statTrak >= 0 && !w.statTrakModel.empty() && !w.gloves;
    std::string knifeViewmodel;
    if (knife && wantsStatTrak && !w.modelPlayer.empty() && !firstPerson) {
        std::string inspect = w.modelPlayer;
        if (ends_with(inspect, ".mdl")) {
            inspect.resize(inspect.size() - 4);
        }
        knifeViewmodel = inspect + ".mdl";
        inspect += "_inspect.mdl";
        if (files_.exists(inspect)) {
            modelPath = inspect;
        } else {
            knifeViewmodel.clear();
        }
    }
    const std::string modelBase = modelPath.substr(0, modelPath.size() - 4);

    // Reads one .mdl and its .vvd/.vtx out of the game files.
    const auto load_posed = [this](const std::string& path, source::StudioModel& into, std::string& why,
                                   const source::PoseRequest& pose) {
        const std::string base = ends_with(path, ".mdl") ? path.substr(0, path.size() - 4) : path;
        const auto mdl = files_.read(base + ".mdl");
        const auto vvd = files_.read(base + ".vvd");
        auto vtx = files_.read(base + ".dx90.vtx");
        if (!vtx) {
            vtx = files_.read(base + ".vtx");
        }
        if (!mdl || !vvd || !vtx) {
            why = "the game is missing " + base + ".mdl (or its .vvd/.vtx)";
            return false;
        }
        const auto ani = pose.pose ? files_.read(base + ".ani") : std::nullopt;
        // A model with no sequences of its own (the knife viewmodels) takes
        // them from its $includemodel; hand that over for the pose.
        source::PoseRequest withAnimations = pose;
        std::optional<source::Bytes> animationMdl;
        std::optional<source::Bytes> animationAni;
        if (pose.pose) {
            for (const std::string& include : source::include_models(*mdl)) {
                const std::string includeBase = ends_with(include, ".mdl") ? include.substr(0, include.size() - 4) : include;
                animationMdl = files_.read(includeBase + ".mdl");
                if (animationMdl) {
                    animationAni = files_.read(includeBase + ".ani");
                    withAnimations.animationMdl = &*animationMdl;
                    withAnimations.animationAni = animationAni ? &*animationAni : nullptr;
                    break;
                }
            }
        }
        std::string reason;
        if (!source::load_studio_model(*mdl, *vvd, *vtx, into, reason, withAnimations, ani ? &*ani : nullptr)) {
            why = "could not read " + base + ".mdl: " + reason;
            return false;
        }
        return true;
    };

    source::StudioModel model;
    std::filesystem::path meshFile;
    // What the mesh is cached as: one file per model AND pose, because the
    // cache trusts a file of the right size, and a model posed two ways is
    // the same size both times.
    std::string meshKey = modelBase;
    {
        std::string why;
        // The glove icon model is bound flat with the arms spread; its one
        // sequence is the pose the icons are shot in.
        source::PoseRequest pose;
        pose.pose = w.gloves && !mergedArms;
        if (firstPerson) {
            pose.pose = true;
            pose.sequences = request.viewmodelSequences;
        }
        if (mergedArms) {
            pose.mergeOnto = request.armsOnto;
        }
        if (!load_posed(modelPath, model, why, pose)) {
            error = "Could not open the 3D model: " + why + ".";
            log(error);
            return false;
        }
        // ("_fp_" / "_held_": the first build's "_vm_" / "_on_" files were
        // written before frame animations were read, unposed but the same
        // size, so they must not be found again.)
        if (firstPerson) {
            meshKey += "_fp_" + (model.posed ? model.poseSequence : std::string("bind"));
        } else if (mergedArms) {
            meshKey += "_held_" + request.armsOntoKey;
        } else if (model.posed) {
            meshKey += "_posed";
        }
        if (!write_mesh(model, meshKey, meshFile, error)) {
            return false;
        }
        if (request.bonesOut) {
            *request.bonesOut = model.bones;
        }
    }

    // -- paint kit -----------------------------------------------------------
    const PaintKit* kit = request.paintKit > 0 ? paint_kit(request.paintKit) : nullptr;
    if (request.paintKit > 0 && !kit) {
        notes.push_back("paint kit " + std::to_string(request.paintKit) + " is not in items_game.txt");
    }
    // CS2's Heat Treated: the colour step this seed rolls (seed_variant).
    if (kit && !w.gloves) {
        kit = seed_variant(*kit, request.paintSeed);
    }

    // -- materials -------------------------------------------------------------
    json::Value materials = json::Value::array();
    bool firstPaintableSeen = false;
    if (w.gloves) {
        prepare_glove_materials(w, kit, request, model, materials, notes);
        firstPaintableSeen = true;
    }
    for (std::size_t m = 0; !w.gloves && m < model.materials.size(); ++m) {
        const std::string& name = model.materials[m];
        json::Value material = json::Value::object();
        material.set("name", name);

        const MaterialInfo vmt = read_material(name, model.materialDirs);

        // Which paint_data entry (if any) paints this material.
        const std::string shortName = stem_of(name);
        const PaintableMaterial* paintable = nullptr;
        for (const PaintableMaterial& candidate : w.paintable) {
            if (candidate.material == shortName || candidate.name == shortName) {
                paintable = &candidate;
                break;
            }
        }
        const bool isFirst = paintable && &w.paintable.front() == paintable;
        const bool painted = kit && kit->style > 0 && paintable &&
                             (!kit->onlyFirstMaterial || isFirst);
        material.set("painted", painted);

        // "some default skins have baked-in paint, so must be overridden with a
        // simplified version of the texture": when the kit paints this material
        // and paint_data says BaseTextureOverride, the game composites over
        // customization/<folder>/<name>.vtf instead of the weapon's own diffuse.
        std::string base = vmt.baseTexture;
        if (painted && paintable->baseTextureOverride) {
            const std::string simplified = std::string(kCustomizationRoot) + paintable->folder + "/" + paintable->name + ".vtf";
            if (files_.exists(simplified)) {
                base = simplified;
            } else {
                notes.push_back("no simplified base " + simplified + "; using the weapon's own");
            }
        }
        material.set("base", string_or_null(extract_texture(base, notes)));
        material.set("normal", string_or_null(extract_texture(vmt.bumpmap, notes)));
        material.set("exponent", string_or_null(extract_texture(vmt.exponentTexture, notes)));
        material.set("phongExponent", static_cast<double>(vmt.phongExponent));
        material.set("phongBoost", static_cast<double>(vmt.phongBoost));
        material.set("phongAlbedoBoost", static_cast<double>(vmt.phongAlbedoBoost));
        material.set("phongAlbedoTint", vmt.phongAlbedoTint);
        material.set("hidden", vmt.hidden);
        if (paintable) {
            json::Value custom = json::Value::object();
            // The kit's own inputs when it names them (cs2_composite_name), else the gun's.
            const std::string inputs = painted && !kit->compositeName.empty() ? kit->compositeName : paintable->name;
            custom.set("ao", string_or_null(extract_texture(find_customization(paintable->folder, "ao", inputs), notes)));
            custom.set("masks", string_or_null(extract_texture(find_customization(paintable->folder, "masks", inputs), notes)));
            // pos (object-space positions, HDR-packed in the workbench's own
            // scaled space) and surface (object-space normals) drive the
            // spray-paint styles' box projection; the kit's offsets were tuned
            // against exactly these sheets, so they are used as-is. Only pulled
            // for those styles: pos is 4 MB uncompressed.
            const bool triplanar = kit && (kit->style == 3 || kit->style == 6);
            custom.set("pos", string_or_null(triplanar ? extract_texture(find_customization(paintable->folder, "pos", inputs), notes) : std::string()));
            custom.set("surface", string_or_null(triplanar ? extract_texture(find_customization(paintable->folder, "surface", inputs), notes) : std::string()));
            custom.set("uvScale", static_cast<double>(paintable->uvScale));
            custom.set("weaponLength", static_cast<double>(paintable->weaponLength));
            custom.set("dim", paintable->viewmodelDim);
            material.set("custom", std::move(custom));
            firstPaintableSeen = true;
        }
        materials.push_back(std::move(material));
    }
    if (kit && !firstPaintableSeen) {
        notes.push_back("no model material matched the weapon's paint_data, so the finish is not shown");
    }

    json::Value paint;  // null for a vanilla weapon
    if (w.gloves) {
        if (kit) {
            paint = json::Value::object();
            paint.set("id", kit->id);
            paint.set("name", kit->name);
            paint.set("style", 0);
            paint.set("wear", static_cast<double>(std::clamp(request.wear, 0.0F, 1.0F)));
        }
    } else if (kit && kit->style > 0) {
        paint = json::Value::object();
        paint.set("id", kit->id);
        paint.set("name", kit->name);
        paint.set("style", kit->style);
        json::Value colors = json::Value::array();
        for (int c = 0; c < 4; ++c) {
            colors.push_back(color_json(kit->colors[c]));
        }
        paint.set("colors", std::move(colors));
        const std::string patternPath = find_pattern(kit->pattern, kit->style);
        if (!kit->pattern.empty() && patternPath.empty()) {
            notes.push_back("pattern texture '" + kit->pattern + "' not found");
        }
        paint.set("pattern", string_or_null(extract_texture(patternPath, notes)));
        paint.set("patternNormal",
                  string_or_null(kit->useNormal ? extract_texture(find_pattern(kit->normal, kit->style), notes) : std::string()));
        const Placement placement = roll_placement(*kit, request.paintSeed);
        paint.set("scale", static_cast<double>(kit->patternScale));
        paint.set("ignoreWeaponSize", kit->ignoreWeaponSizeScale);
        paint.set("offsetX", static_cast<double>(placement.offsetX));
        paint.set("offsetY", static_cast<double>(placement.offsetY));
        paint.set("rotation", static_cast<double>(placement.rotation));
        paint.set("wearScale", static_cast<double>(placement.wearScale));
        paint.set("wearOffsetX", static_cast<double>(placement.wearOffsetX));
        paint.set("wearOffsetY", static_cast<double>(placement.wearOffsetY));
        paint.set("wearRotation", static_cast<double>(placement.wearRotation));
        paint.set("grungeScale", static_cast<double>(placement.grungeScale));
        paint.set("grungeOffsetX", static_cast<double>(placement.grungeOffsetX));
        paint.set("grungeOffsetY", static_cast<double>(placement.grungeOffsetY));
        paint.set("grungeRotation", static_cast<double>(placement.grungeRotation));
        paint.set("wear", static_cast<double>(std::clamp(request.wear, 0.0F, 1.0F)));
        paint.set("wearMin", static_cast<double>(kit->wearRemapMin));
        paint.set("wearMax", static_cast<double>(kit->wearRemapMax));
        paint.set("phongExponent", static_cast<double>(kit->phongExponent));
        paint.set("phongIntensity", static_cast<double>(kit->phongIntensity));
        paint.set("albedoBoost", static_cast<double>(kit->phongAlbedoBoost));
        paint.set("pearlescent", static_cast<double>(kit->pearlescent));
        paint.set("grunge", string_or_null(extract_texture(find_shared("grunge"), notes)));
        paint.set("wearTexture", string_or_null(extract_texture(find_shared("wear"), notes)));
    }

    // -- stickers ------------------------------------------------------------
    // First person, the game draws each sticker on its own small decal model
    // (the prefab's viewmodel_geometry for that slot), bone-merged onto the
    // viewmodel. Both are authored in the same bind pose, so in model space
    // the decal already sits on the weapon's surface: no placement maths.
    //
    // A sticker the player MOVED (csgo_gc's free placement, 20 Oct 2026) is
    // not on its slot's decal model any more: placed_sticker_json finds the
    // model the game generated for that spot, or hands the viewer a frame to
    // project the art with. Such a sticker may sit in a slot the schema does
    // not have a decal model for (slots 6-9 are csgo_gc's own); its material
    // then borrows slot 0's, as csgo_gc does.
    json::Value stickers = json::Value::array();
    // First person: the weapon unposed, loaded once if a moved sticker needs it.
    source::StudioModel bindGun;
    bool haveBindGun = false;
    for (const ItemPreviewSticker& sticker : request.stickers) {
        if (sticker.kit <= 0 || sticker.slot < 0) {
            continue;
        }
        const bool placed = sticker.placement.set && !knife && !w.gloves;
        const bool hasGeometry = static_cast<std::size_t>(sticker.slot) < w.stickerGeometry.size() &&
                                 !w.stickerGeometry[static_cast<std::size_t>(sticker.slot)].empty();
        // A sticker in one of csgo_gc's added slots with no placement saved
        // (21 Oct 2026: a crafted one whose placement a stale launcher's
        // save lost): the game draws it on slot 0's spot -- the slot's prefab
        // block borrows slot 0's decal model -- so it is drawn there here
        // too, instead of being left off the gun while the bar shows it.
        const bool onSlot0 = !hasGeometry && !placed && !knife && !w.gloves && !w.stickerGeometry.empty()
                             && !w.stickerGeometry[0].empty();
        if (!hasGeometry && !placed && !onSlot0) {
            notes.push_back("no sticker slot " + std::to_string(sticker.slot) + " on " + w.name);
            continue;
        }
        if (onSlot0) {
            log(w.name + ": slot " + std::to_string(sticker.slot)
                      + ": no placement saved; drawn on slot 0's spot, as the game draws it");
        }
        // csgo_gc's own slots (the sixth and up) have no decal model of their
        // own: the game starts them from slot 0's spot and the placement
        // moves them from there (client_stickers.cpp, "a sixth sticker slot
        // and beyond"). So the frame a moved one is placed by is slot 0's.
        // (Its decal is only ever a frame here, never drawn for this slot.)
        const std::size_t frameSlot = hasGeometry ? static_cast<std::size_t>(sticker.slot) : 0;
        const bool hasFrameGeometry = frameSlot < w.stickerGeometry.size() && !w.stickerGeometry[frameSlot].empty();
        source::StudioModel decal;
        // First person: the slot's decal in the bind pose too, which a moved
        // sticker's frame is worked out against (see placed_sticker_json).
        source::StudioModel bindDecal;
        bool haveBindDecal = false;
        std::filesystem::path decalFile;
        bool haveDecal = false;
        if (hasFrameGeometry) {
            const std::string& geometry = w.stickerGeometry[frameSlot];
            std::string why;
            // First person, the decal is bone-merged onto the posed weapon,
            // as the game attaches it.
            source::PoseRequest decalPose;
            if (firstPerson) {
                decalPose.mergeOnto = &model.bones;
            }
            if (firstPerson && placed) {
                std::string ignored;
                haveBindDecal = load_posed(geometry, bindDecal, ignored, source::PoseRequest{});
            }
            if (!load_posed(geometry, decal, why, decalPose)) {
                notes.push_back("sticker slot " + std::to_string(sticker.slot) + ": " + why);
                if (!placed) {
                    continue;
                }
            } else {
                std::string decalBase = ends_with(geometry, ".mdl") ? geometry.substr(0, geometry.size() - 4) : geometry;
                if (firstPerson) {
                    decalBase += "_on_" + meshKey;
                }
                if (!write_mesh(decal, decalBase, decalFile, why)) {
                    notes.push_back(why);
                    if (!placed) {
                        continue;
                    }
                } else {
                    haveDecal = true;
                }
            }
        }
        if (!placed && !haveDecal) {
            continue;
        }

        // The slot's own base material: the decal's AO sheet and wear remap,
        // which the sticker kit's material is merged over.
        source::KvNode base;
        {
            std::size_t materialSlot = static_cast<std::size_t>(sticker.slot);
            if (materialSlot >= w.stickerMaterial.size() || w.stickerMaterial[materialSlot].empty()) {
                materialSlot = 0;  // an added slot borrows the first slot's material, as csgo_gc does
            }
            if (materialSlot < w.stickerMaterial.size() && !w.stickerMaterial[materialSlot].empty()) {
                base = resolve_material(files_, w.stickerMaterial[materialSlot]);
            }
        }
        json::Value entry = json::Value::object();
        entry.set("slot", sticker.slot);
        entry.set("kit", sticker.kit);
        entry.set("wear", static_cast<double>(std::clamp(sticker.wear, 0.0F, 1.0F)));
        std::string placedAo;
        if (placed) {
            json::Value placement = json::Value::object();
            placement.set("across", static_cast<double>(sticker.placement.across));
            placement.set("up", static_cast<double>(sticker.placement.up));
            placement.set("rotate", static_cast<double>(sticker.placement.rotate));
            placement.set("size", static_cast<double>(sticker.placement.size));
            entry.set("placement", std::move(placement));
            bool placedOk = false;
            if (firstPerson) {
                // Worked out on the gun as the inspect shows it (the bind
                // pose), then carried onto the posed one.
                if (!haveBindGun) {
                    std::string why;
                    haveBindGun = load_posed(modelPath, bindGun, why, source::PoseRequest{});
                }
                placedOk = haveBindGun &&
                           placed_sticker_json(w, sticker, bindGun, haveBindDecal ? &bindDecal : nullptr, entry, placedAo, notes,
                                               &model.bones, haveDecal ? &decal : nullptr, meshKey);
            } else {
                placedOk = placed_sticker_json(w, sticker, model, haveDecal ? &decal : nullptr, entry, placedAo, notes);
            }
            if (!placedOk) {
                // Where the game shows nothing, nothing is shown.
                if (entry.has("offGun") || !haveDecal || !hasGeometry) {
                    continue;
                }
                // Shown on its slot's own spot after all; the note says why.
                entry.set("url", url_for(decalFile));
                entry.set("vertexCount", static_cast<long long>(decal.vertex_count()));
                entry.set("indexCount", static_cast<long long>(decal.indices.size()));
                entry.set("generated", false);
                placedAo.clear();
            }
        } else {
            entry.set("url", url_for(decalFile));
            entry.set("vertexCount", static_cast<long long>(decal.vertex_count()));
            entry.set("indexCount", static_cast<long long>(decal.indices.size()));
        }
        // First person, the bone the decal rides on: it follows that bone
        // when the weapon animates.
        // (A moved sticker already says which bone its own model rides on.)
        if (firstPerson && haveDecal && !decal.dominantBone.empty() && !entry.has("follow")) {
            entry.set("follow", decal.dominantBone);
        }
        if (!sticker_material_json(sticker.kit, std::move(base), entry, notes)) {
            continue;
        }
        if (!placedAo.empty()) {
            // The game's own bake for that spot (or the flat sheet), not the
            // slot's: that one is drawn for the stock spot's surface.
            entry.set("ao", placedAo);
        }
        stickers.push_back(std::move(entry));
    }

    // -- the sticker studio's frames (21 Oct 2026) -----------------------------
    // Where each of the ten slots sits before any placement: the slot's own
    // decal model's frame (fit_sticker_frame, the measure a placed sticker
    // starts from above), so the studio can move a new sticker from it with
    // the viewer's port of WrapFor and show what this very code will draw
    // once the craft is made. Slots the schema has no decal model for borrow
    // slot 0's, as csgo_gc starts its added slots there. Guns only, and in
    // the bind pose only: a knife or a glove takes no sticker, and first
    // person the frames would be in the wrong pose.
    json::Value stickerFrames = json::Value::array();
    if (!knife && !w.gloves && !firstPerson) {
        // (Logged, not added to `notes`: a note lights the "something is
        // missing" warning on every inspect of the gun, and a slot the studio
        // cannot measure costs a plain inspect nothing.)
        std::map<std::string, std::pair<bool, StickerFrame>> fitted;  // by decal model
        const auto frame_of = [&](std::size_t frameSlot) -> const std::pair<bool, StickerFrame>* {
            if (frameSlot >= w.stickerGeometry.size() || w.stickerGeometry[frameSlot].empty()) {
                return nullptr;
            }
            const std::string& geometry = w.stickerGeometry[frameSlot];
            auto found = fitted.find(geometry);
            if (found == fitted.end()) {
                source::StudioModel decal;
                StickerFrame frame;
                std::string why;
                const bool ok = load_posed(geometry, decal, why, source::PoseRequest{}) && fit_sticker_frame(decal, frame);
                if (!ok) {
                    log(w.name + ": sticker slot " + std::to_string(frameSlot) + " gives the sticker studio no frame" +
                        (why.empty() ? std::string() : " (" + why + ")") + "; it starts from slot 1's spot");
                }
                found = fitted.emplace(geometry, std::make_pair(ok, frame)).first;
            }
            return found->second.first ? &found->second : nullptr;
        };
        for (int slot = 0; slot < kGcStickerSlots; ++slot) {
            const auto* own = frame_of(static_cast<std::size_t>(slot));
            const auto* fitted0 = own ? own : frame_of(0);
            if (!fitted0) {
                continue;
            }
            const StickerFrame& frame = fitted0->second;
            json::Value entry = json::Value::object();
            entry.set("slot", slot);
            entry.set("centre", v3_json(frame.centre));
            entry.set("out", v3_json(frame.out));
            entry.set("up", v3_json(frame.up));
            entry.set("across", v3_json(frame.across));
            entry.set("half", static_cast<double>(frame.half));
            entry.set("borrowed", !own);
            stickerFrames.push_back(std::move(entry));
        }
    }

    // -- StatTrak ------------------------------------------------------------
    json::Value statTrak;
    if (wantsStatTrak) {
        // The inspect knives are the viewmodel scaled down, and the game
        // fits them with smaller copies of the counter to match; measured
        // here against the viewmodel rather than guessed per knife.
        float scale = 1.0F;
        if (!knifeViewmodel.empty()) {
            source::StudioModel viewmodel;
            std::string why;
            if (load_model_files(files_, knifeViewmodel, viewmodel, why)) {
                scale = mesh_scale(viewmodel, model);
            }
        }
        statTrak = prepare_stat_trak(w, request, model, meshKey, scale, notes);
        if (firstPerson && statTrak.is_object()) {
            statTrak.set("follow", kStatTrakBone);
        }
    }

    json::Value modelJson = json::Value::object();
    modelJson.set("url", url_for(meshFile));
    modelJson.set("path", modelPath);
    modelJson.set("vertexCount", static_cast<long long>(model.vertex_count()));
    modelJson.set("indexCount", static_cast<long long>(model.indices.size()));
    json::Value parts = json::Value::array();
    for (const source::MeshPart& part : model.parts) {
        json::Value p = json::Value::object();
        p.set("material", part.material);
        p.set("first", static_cast<long long>(part.firstIndex));
        p.set("count", static_cast<long long>(part.indexCount));
        parts.push_back(std::move(p));
    }
    modelJson.set("parts", std::move(parts));
    modelJson.set("boundsMin", vec3_json(model.boundsMin));
    modelJson.set("boundsMax", vec3_json(model.boundsMax));
    modelJson.set("posed", model.posed);
    // How it was posed, first person (the Loadout combo's debug view).
    if (firstPerson || mergedArms) {
        json::Value poseJson = json::Value::object();
        poseJson.set("sequence", model.poseSequence);
        poseJson.set("mergedBones", model.mergedBones);
        poseJson.set("boneCount", model.boneCount);
        poseJson.set("note", model.poseNote);
        json::Value sequenceList = json::Value::array();
        for (const std::string& name : model.sequences) {
            sequenceList.push_back(name);
        }
        poseJson.set("sequences", std::move(sequenceList));
        json::Value boneList = json::Value::array();
        for (const source::Attachment& bone : model.bones) {
            boneList.push_back(bone.name);
        }
        poseJson.set("bones", std::move(boneList));
        modelJson.set("pose", std::move(poseJson));
    }
    // The icon camera the model carries (the glove icons have a
    // "camera_inventory" attachment), as the viewer's starting view.
    for (const source::Attachment& attachment : model.attachments) {
        if (lower(attachment.name) != "camera_inventory") {
            continue;
        }
        json::Value cameraJson = json::Value::object();
        const float position[3] = {attachment.matrix[3], attachment.matrix[7], attachment.matrix[11]};
        const float forward[3] = {attachment.matrix[0], attachment.matrix[4], attachment.matrix[8]};
        const float up[3] = {attachment.matrix[2], attachment.matrix[6], attachment.matrix[10]};
        cameraJson.set("position", vec3_json(position));
        cameraJson.set("forward", vec3_json(forward));
        cameraJson.set("up", vec3_json(up));
        modelJson.set("inventoryCamera", std::move(cameraJson));
        break;
    }

    out = json::Value::object();
    out.set("weapon", w.name);
    out.set("gloves", w.gloves);
    out.set("model", std::move(modelJson));
    out.set("materials", std::move(materials));
    out.set("paint", std::move(paint));
    out.set("stickers", std::move(stickers));
    if (stickerFrames.size() > 0) {
        out.set("stickerFrames", std::move(stickerFrames));
    }
    out.set("statTrak", std::move(statTrak));
    if (w.hasCamera) {
        json::Value camera = json::Value::object();
        camera.set("angles", vec3_json(w.cameraAngles));
        camera.set("offset", vec3_json(w.cameraOffset));
        camera.set("fov", static_cast<double>(w.cameraFov));
        out.set("camera", std::move(camera));
    } else {
        out.set("camera", json::Value());
    }
    // The icon renderer's lights for this weapon (20 Oct 2026), so the viewer
    // can light the model the way the item picture is lit. Source values, in
    // the model's own space; the viewer turns them into its own units.
    {
        json::Value lights = json::Value::array();
        for (const Weapon::IconLight& light : w.iconLights) {
            json::Value entry = json::Value::object();
            entry.set("name", light.name);
            entry.set("spot", light.spot);
            entry.set("position", vec3_json(light.position));
            entry.set("lookAt", vec3_json(light.lookAt));
            entry.set("color", vec3_json(light.color));
            entry.set("innerCone", static_cast<double>(light.innerCone));
            entry.set("outerCone", static_cast<double>(light.outerCone));
            lights.push_back(std::move(entry));
        }
        out.set("lights", std::move(lights));
        out.set("lightsOverrideDefault", w.iconOverrideDefaultLight);
    }
    // Sheets that must not repeat (VTF CLAMPS/CLAMPT), by URL.
    json::Value clampList = json::Value::object();
    for (const auto& [url, flags] : clamp_) {
        json::Value pair = json::Value::array();
        pair.push_back(flags.first);
        pair.push_back(flags.second);
        clampList.set(url, std::move(pair));
    }
    out.set("clamp", std::move(clampList));
    // Volume sheets (the glove detail / grunge stacks), by URL: slice count.
    // They are cached as one tall image, the slices stacked top to bottom.
    json::Value volumeList = json::Value::object();
    for (const auto& [url, depth] : volume_) {
        volumeList.set(url, depth);
    }
    out.set("volume", std::move(volumeList));
    json::Value noteList = json::Value::array();
    for (const std::string& note : notes) {
        noteList.push_back(note);
    }
    out.set("notes", std::move(noteList));
    if (!notes.empty()) {
        std::string joined;
        for (const std::string& note : notes) {
            joined += (joined.empty() ? "" : "; ") + note;
        }
        log(w.name + " kit " + std::to_string(request.paintKit) + ": " + joined);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Stickers. The game builds a sticker's material the way econ_item_view.cpp
// does: the slot's base material (the decal's AO sheet and wear remap) with
// the sticker kit's own material merged over it, then the slot's wear
// stamped in as $wearprogress. The viewer gets every parameter the
// WeaponDecal shader reads (weapondecal_dx9_helper.h defaults).
bool ItemPreviewService::sticker_material_json(int kit, source::KvNode material, json::Value& entry,
                                               std::vector<std::string>& notes)
{
    const auto materialIt = stickerMaterials_.find(kit);
    if (materialIt != stickerMaterials_.end()) {
        const std::string vmt = source::normalize_path(
            "materials/models/weapons/customization/stickers/" + materialIt->second + ".vmt");
        if (files_.exists(vmt)) {
            const source::KvNode kitMaterial = resolve_material(files_, vmt);
            for (const source::KvNode& line : kitMaterial.children) {
                bool replaced = false;
                for (source::KvNode& existing : material.children) {
                    if (lower(existing.key) == lower(line.key)) {
                        existing = line;
                        replaced = true;
                        break;
                    }
                }
                if (!replaced) {
                    material.children.push_back(line);
                }
            }
        } else {
            notes.push_back("sticker material " + vmt + " is missing");
        }
    } else {
        notes.push_back("sticker kit " + std::to_string(kit) + " is not in items_game.txt");
    }
    const std::string textureUrl = extract_texture(texture_path(material.get("$basetexture")), notes);
    if (textureUrl.empty()) {
        notes.push_back("no artwork for sticker kit " + std::to_string(kit));
        return false;
    }

    const auto tint = [&](const char* key, float fallback) {
        float rgb[3] = {fallback, fallback, fallback};
        const std::string value = material.get(key);
        if (!value.empty()) {
            // "[255 202 73]" or "[.2 .5 1]"
            std::string cleaned;
            for (const char ch : value) {
                cleaned.push_back(ch == '[' || ch == ']' || ch == '{' || ch == '}' ? ' ' : ch);
            }
            parse_triplet(cleaned, rgb);
        }
        json::Value c = json::Value::array();
        for (int i = 0; i < 3; ++i) {
            c.push_back(static_cast<double>(rgb[i]));
        }
        return c;
    };
    const auto number = [&](const char* key, float fallback) {
        return static_cast<double>(to_float(material.get(key), fallback));
    };

    entry.set("texture", textureUrl);
    entry.set("ao", string_or_null(extract_texture(texture_path(material.get("$aotexture")), notes)));
    entry.set("normal", string_or_null(extract_texture(texture_path(material.get("$normalmap")), notes)));
    entry.set("holoMask", string_or_null(extract_texture(texture_path(material.get("$holomask")), notes)));
    entry.set("holoSpectrum", string_or_null(extract_texture(texture_path(material.get("$holospectrum")), notes)));
    entry.set("scratches", string_or_null(extract_texture(
        texture_path(material.get("$weartexture", "models/weapons/customization/shared/paint_wear")), notes)));
    entry.set("grunge", string_or_null(extract_texture(
        texture_path(material.get("$grungetexture", "models/weapons/customization/shared/sticker_paper")), notes)));
    entry.set("style", to_int(material.get("$decalstyle"), 1));
    entry.set("colorTint", tint("$colortint", 255.0F));
    entry.set("colorTint2", tint("$colortint2", 0.0F));
    entry.set("colorTint3", tint("$colortint3", 0.0F));
    entry.set("colorTint4", tint("$colortint4", 0.0F));
    entry.set("envmapTint", tint("$envmaptint", 1.0F));
    entry.set("wearRemapMin", number("$wearremapmin", 0.8F));
    entry.set("wearRemapMid", number("$wearremapmid", 0.75F));
    entry.set("wearRemapMax", number("$wearremapmax", 1.0F));
    entry.set("wearWidthMin", number("$wearwidthmin", 0.06F));
    entry.set("wearWidthMax", number("$wearwidthmax", 0.12F));
    entry.set("unwearStrength", number("$unwearstrength", 0.2F));
    entry.set("wearBias", number("$wearbias", 0.0F));
    entry.set("grungeScale", number("$grungescale", 2.0F));
    entry.set("desatBaseTint", number("$desatbasetint", 0.0F));
    entry.set("phongExponent", number("$phongexponent", 4.0F));
    entry.set("phongBoost", number("$phongboost", 1.0F));
    entry.set("phongAlbedoBoost", number("$phongalbedoboost", 1.0F));
    entry.set("phongAlbedoTint", number("$phongalbedotint", 0.0F));
    return true;
}

// Where the game keeps the models it made for placed stickers: its own
// stickers_generated, or -- a game in a folder it may not write to (Program
// Files without admin rights, 22 Oct 2026) -- the player's
// %LOCALAPPDATA%\CSGO Project\stickers_generated (client_stickers.cpp,
// GeneratedDirectory).
static std::vector<std::filesystem::path> generated_directories(const std::filesystem::path& gameContent)
{
    std::vector<std::filesystem::path> dirs{gameContent / "stickers_generated"};
    const std::filesystem::path local = local_app_data_directory();
    if (!local.empty()) {
        dirs.push_back(local / "CSGO Project" / "stickers_generated");
    }
    return dirs;
}

// One sticker with its exact place, for the 3D view.
bool ItemPreviewService::placed_sticker_json(const Weapon& w, const ItemPreviewSticker& sticker,
                                             const source::StudioModel& gun, const source::StudioModel* stockDecal,
                                             json::Value& entry, std::string& aoUrl, std::vector<std::string>& notes,
                                             const std::vector<source::Attachment>* mergeOnto,
                                             const source::StudioModel* posedStockDecal, const std::string& poseKey)
{
    const std::string slotText = "slot " + std::to_string(sticker.slot) + ": placed sticker: ";
    const StickerPlacement& placement = sticker.placement;

    // -- the game's own model for this spot ------------------------------------
    std::filesystem::path generatedDir;
    std::error_code ec;
    GeneratedLine best;
    bool found = false;
    for (const std::filesystem::path& dir : generated_directories(files_.root())) {
        std::ifstream index(dir / "index.txt");
        std::string line;
        const std::string wanted = source::normalize_path(w.modelPlayer);
        while (index && std::getline(index, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
                line.pop_back();
            }
            GeneratedLine parsed;
            if (!parse_generated_line(line, parsed) || parsed.slot != sticker.slot || parsed.model != wanted ||
                !same_placement(parsed.placement, placement)) {
                continue;
            }
            // The gun as the viewer shows it is body 0; a model made for
            // another body group still sits in the right place. The latest
            // line wins among equals: the game appends as it generates.
            if (!found || parsed.body == 0 || best.body != 0) {
                best = parsed;
                generatedDir = dir;
                found = true;
            }
        }
    }
    if (found) {
        const std::filesystem::path packFile = generatedDir / (best.pack + "_dir.vpk");
        const std::uintmax_t packSize = std::filesystem::is_regular_file(packFile, ec) ? std::filesystem::file_size(packFile, ec) : 0;
        source::VpkArchive pack;
        std::string why;
        if (packSize == 0) {
            notes.push_back(slotText + "the game's model pack " + best.pack + " is gone (its cache was trimmed); placed by hand");
        } else if (!pack.open(packFile, why)) {
            notes.push_back(slotText + "the game's model pack could not be read (" + why + "); placed by hand");
        } else {
            const std::string base = "models/weapons/stickers/v_models/gen_" + best.hash;
            const auto mdl = pack.read(base + ".mdl");
            const auto vvd = pack.read(base + ".vvd");
            const auto vtx = pack.read(base + ".dx90.vtx");
            source::StudioModel generated;
            std::filesystem::path meshFile;
            // First person it is bone-merged onto the posed weapon like any decal.
            source::PoseRequest merge;
            merge.mergeOnto = mergeOnto;
            if (!mdl || !vvd || !vtx) {
                notes.push_back(slotText + "the game's model pack is missing the model; placed by hand");
            } else if (!source::load_studio_model(*mdl, *vvd, *vtx, generated, why, merge, nullptr)) {
                notes.push_back(slotText + "the game's model could not be read (" + why + "); placed by hand");
            } else if (!write_mesh(generated,
                                   "stickers_generated/gen_" + best.hash + "_" + std::to_string(packSize) +
                                       (mergeOnto ? "_on_" + poseKey : std::string()),
                                   meshFile, why)) {
                notes.push_back(slotText + why);
            } else {
                entry.set("url", url_for(meshFile));
                entry.set("vertexCount", static_cast<long long>(generated.vertex_count()));
                entry.set("indexCount", static_cast<long long>(generated.indices.size()));
                entry.set("generated", true);
                if (mergeOnto && !generated.dominantBone.empty()) {
                    entry.set("follow", generated.dominantBone);
                }
                // Its shading: the sheet the game baked for the spot, else
                // the flat one the game itself falls back on.
                const auto ao = pack.read("materials/stickers/generated/ao_" + best.hash + ".vtf");
                if (ao) {
                    aoUrl = extract_texture_bytes("stickers_generated/ao_" + best.hash + "_" + std::to_string(packSize), *ao, notes);
                }
                if (aoUrl.empty()) {
                    aoUrl = flat_sticker_ao(notes);
                }
                return true;
            }
        }
    }

    // -- not made by the game yet: made here, by the game's own code -----------
    // (sticker_modeller.hpp, 22 Oct 2026) -- the very model the game will
    // make for this spot. Or, when the game would find nothing of the gun
    // under the sticker, nothing: the game draws no sticker there either.
    {
        bool offGun = false;
        std::string why;
        if (made_sticker_json(w, sticker.slot, placement, entry, aoUrl, mergeOnto, poseKey, offGun, why, notes)) {
            return true;
        }
        if (offGun) {
            notes.push_back(slotText + "the game shows nothing here (" + why + ")");
            entry.set("offGun", true);
            return false;
        }
        notes.push_back(slotText + "the game would draw a decal here, not a model (" + why + "); projected");
    }

    // -- placed by hand: the slot's frame, moved as csgo_gc moves it ------------
    if (!stockDecal) {
        notes.push_back(slotText + "the game has not made its model yet (open the item in game once), and slot " +
                        std::to_string(sticker.slot) + " has no decal model to place it from");
        return false;
    }
    StickerFrame frame;
    if (!fit_sticker_frame(*stockDecal, frame)) {
        notes.push_back(slotText + "the slot's decal model gives no usable frame");
        return false;
    }
    // WrapFor: slide along the slot's own across/up, settle on the surface
    // there, lay the up onto it, turn, then scale.
    V3 centre = frame.centre + frame.across * placement.across + frame.up * placement.up;
    V3 out = frame.out;
    V3 onSurface, surfaceNormal;
    if (surface_under(gun, centre, frame.out, 3.0F, onSurface, surfaceNormal)) {
        centre = onSurface;
        out = surfaceNormal;
    }
    V3 up = frame.up - out * dot(frame.up, out);
    if (!normalize(up)) {
        up = frame.up;
    }
    const V3 side = cross(up, out);
    const float radians = placement.rotate * 3.14159265F / 180.0F;
    up = up * std::cos(radians) + side * std::sin(radians);
    normalize(up);
    V3 across = cross(up, out);
    // First person: the frame was found on the gun in its bind pose; the
    // slot decal's bone carries it to where that bone now is.
    if (mergeOnto && posedStockDecal && !stockDecal->dominantBone.empty()) {
        for (const source::Attachment& skin : posedStockDecal->skinning) {
            if (lower(skin.name) != lower(stockDecal->dominantBone)) {
                continue;
            }
            const float* m = skin.matrix;
            const auto point = [m](V3 p) {
                return V3{m[0] * p.x + m[1] * p.y + m[2] * p.z + m[3], m[4] * p.x + m[5] * p.y + m[6] * p.z + m[7],
                          m[8] * p.x + m[9] * p.y + m[10] * p.z + m[11]};
            };
            const auto direction = [m](V3 d) {
                V3 r{m[0] * d.x + m[1] * d.y + m[2] * d.z, m[4] * d.x + m[5] * d.y + m[6] * d.z, m[8] * d.x + m[9] * d.y + m[10] * d.z};
                normalize(r);
                return r;
            };
            centre = point(centre);
            out = direction(out);
            up = direction(up);
            across = direction(across);
            entry.set("follow", stockDecal->dominantBone);
            break;
        }
    }
    json::Value frameJson = json::Value::object();
    frameJson.set("centre", v3_json(centre));
    frameJson.set("out", v3_json(out));
    frameJson.set("up", v3_json(up));
    frameJson.set("across", v3_json(across));
    frameJson.set("half", static_cast<double>(frame.half * std::clamp(placement.size, 0.5F, 2.0F)));
    entry.set("url", json::Value());
    entry.set("vertexCount", 0LL);
    entry.set("indexCount", 0LL);
    entry.set("generated", false);
    entry.set("frame", std::move(frameJson));
    aoUrl = flat_sticker_ao(notes);
    return true;
}

// A placed sticker's model made here, by the game's own code (see
// sticker_modeller.hpp): `entry` gets its mesh as for a model the game made,
// `aoUrl` its shading. False with `why` when there is none; `offGun` when
// that is because nothing of the gun is under the sticker. What was made is
// kept for the session (the same spot asked for again costs nothing).
bool ItemPreviewService::made_sticker_json(const Weapon& w, int slot, const StickerPlacement& placement,
                                           json::Value& entry, std::string& aoUrl,
                                           const std::vector<source::Attachment>* mergeOnto, const std::string& poseKey,
                                           bool& offGun, std::string& why, std::vector<std::string>& notes)
{
    offGun = false;
    why.clear();
    char key[600];
    std::snprintf(key, sizeof(key), "%s|%d|%.5f|%.5f|%.5f|%.5f", w.modelPlayer.c_str(), slot,
                  static_cast<double>(placement.across), static_cast<double>(placement.up),
                  static_cast<double>(placement.rotate), static_cast<double>(placement.size));
    auto made = madeStickers_.find(key);
    if (made == madeStickers_.end()) {
        StickerModelRequest request;
        request.gunModel = w.modelPlayer;
        request.slot = slot;
        request.across = placement.across;
        request.up = placement.up;
        request.rotate = placement.rotate;
        request.size = placement.size;
        request.slotGeometry = w.stickerGeometry;
        const StickerModelFileReader read = [this](const std::string& path, std::vector<std::uint8_t>& data) {
            const auto bytes = files_.read(path);
            if (!bytes) {
                return false;
            }
            data.assign(bytes->begin(), bytes->end());
            return true;
        };
        if (madeStickers_.size() >= 256) {
            madeStickers_.clear();
        }
        made = madeStickers_.emplace(key, make_sticker_model(request, read)).first;
        const StickerModel& model = made->second;
        log(w.name + ": slot " + std::to_string(slot) + ": " +
            (model.built ? "made its sticker model gen_" + model.hash + " (" + std::to_string(model.vertices) +
                               " vertices), as the game will"
                         : std::string(model.offGun ? "nothing of the gun under the sticker: " : "no sticker model: ") +
                               model.why));
    }
    const StickerModel& model = made->second;
    if (!model.built) {
        offGun = model.offGun;
        why = model.why;
        return false;
    }
    source::StudioModel mesh;
    source::PoseRequest merge;
    merge.mergeOnto = mergeOnto;
    std::string error;
    std::filesystem::path meshFile;
    if (!source::load_studio_model(model.mdl, model.vvd, model.vtx, mesh, error, merge, nullptr)) {
        why = "its model could not be read back (" + error + ")";
        return false;
    }
    if (!write_mesh(mesh, "stickers_made/gen_" + model.hash + (mergeOnto ? "_on_" + poseKey : std::string()), meshFile,
                    error)) {
        why = error;
        return false;
    }
    entry.set("url", url_for(meshFile));
    entry.set("vertexCount", static_cast<long long>(mesh.vertex_count()));
    entry.set("indexCount", static_cast<long long>(mesh.indices.size()));
    entry.set("generated", true);
    if (mergeOnto && !mesh.dominantBone.empty()) {
        entry.set("follow", mesh.dominantBone);
    }
    aoUrl = model.ao.empty() ? std::string() : extract_texture_bytes("stickers_made/ao_" + model.hash, model.ao, notes);
    if (aoUrl.empty()) {
        aoUrl = flat_sticker_ao(notes);
    }
    return true;
}

// The shape of a sticker on this place of the gun.
bool ItemPreviewService::sticker_model(int defIndex, int slot, const StickerPlacement& placement, json::Value& out,
                                       std::string& error, int paintKit)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (!ensure_open(error)) {
        return false;
    }
    const Weapon* w = weapon(model_def(defIndex, paintKit));
    if (!w || w->gloves) {
        error = "This item takes no stickers.";
        return false;
    }
    out = json::Value::object();
    std::string aoUrl;
    std::string why;
    std::vector<std::string> notes;
    bool offGun = false;
    const bool built = made_sticker_json(*w, slot, placement, out, aoUrl, nullptr, std::string(), offGun, why, notes);
    out.set("slot", slot);
    out.set("built", built);
    out.set("offGun", offGun);
    out.set("why", why);
    if (built) {
        out.set("ao", aoUrl.empty() ? json::Value() : json::Value(aoUrl));
    } else {
        out.set("url", json::Value());
        out.set("vertexCount", 0LL);
        out.set("indexCount", 0LL);
        out.set("ao", json::Value());
    }
    return true;
}

// A sticker item on its own (12 Oct 2026). CS:GO has no model for one -- its
// inspect screen only showed the flat picture -- so, like CS2, the viewer
// draws the sticker on a flat card cut to the art's outline, with the
// sticker's own WeaponDecal material on the front (so holo and foil catch
// the light as it turns) and the paper backing on the back. All that is
// needed from here is that material: no model, and an unapplied sticker is
// never scraped.
bool ItemPreviewService::prepare_loose_sticker(const ItemPreviewRequest& request, json::Value& out, std::string& error)
{
    clamp_.clear();
    volume_.clear();
    std::vector<std::string> notes;

    json::Value entry = json::Value::object();
    entry.set("slot", -1);
    entry.set("kit", request.stickerKit);
    entry.set("wear", 0.0);
    entry.set("url", json::Value());
    entry.set("vertexCount", 0LL);
    entry.set("indexCount", 0LL);
    if (!sticker_material_json(request.stickerKit, source::KvNode(), entry, notes)) {
        std::string joined;
        for (const std::string& note : notes) {
            joined += (joined.empty() ? "" : "; ") + note;
        }
        log("sticker kit " + std::to_string(request.stickerKit) + ": " + joined);
        error = "This sticker's picture is not in the game files.";
        return false;
    }
    json::Value stickers = json::Value::array();
    stickers.push_back(std::move(entry));

    out = json::Value::object();
    out.set("weapon", std::string("sticker"));
    out.set("sticker", true);
    out.set("gloves", false);
    out.set("model", json::Value());
    out.set("materials", json::Value::array());
    out.set("paint", json::Value());
    out.set("stickers", std::move(stickers));
    out.set("statTrak", json::Value());
    out.set("camera", json::Value());
    out.set("lights", json::Value::array());
    out.set("lightsOverrideDefault", false);
    json::Value clampList = json::Value::object();
    for (const auto& [url, flags] : clamp_) {
        json::Value pair = json::Value::array();
        pair.push_back(flags.first);
        pair.push_back(flags.second);
        clampList.set(url, std::move(pair));
    }
    out.set("clamp", std::move(clampList));
    out.set("volume", json::Value::object());
    json::Value noteList = json::Value::array();
    for (const std::string& note : notes) {
        noteList.push_back(note);
    }
    out.set("notes", std::move(noteList));
    if (!notes.empty()) {
        std::string joined;
        for (const std::string& note : notes) {
            joined += (joined.empty() ? "" : "; ") + note;
        }
        log("sticker kit " + std::to_string(request.stickerKit) + ": " + joined);
    }
    return true;
}

// ---------------------------------------------------------------------------
// StatTrak. The game shows the counter as its own small model (the weapon's
// "stattrak model" attribute) bone-merged onto the weapon: the counter's one
// bone, "v_weapon.stattrack", takes the transform of the weapon's bone of the
// same name. The digits are separate meshes, one per decimal place, whose
// materials carry a StatTrakDigit proxy: it sets the sheet's frame to that
// place's digit of the kill count (the sheets hold one digit per frame, and
// the knife sheets an eleventh, blank frame for leading zeros).
json::Value ItemPreviewService::prepare_stat_trak(const Weapon& w, const ItemPreviewRequest& request,
                                                  const source::StudioModel& model, const std::string& modelBase,
                                                  float scale, std::vector<std::string>& notes)
{
    if (request.statTrak < 0 || w.statTrakModel.empty() || w.gloves) {
        return json::Value();
    }
    const source::Attachment* target = find_bone(model, kStatTrakBone);
    if (!target) {
        notes.push_back("the model has no StatTrak bone, so the counter is not shown");
        return json::Value();
    }
    std::string path = w.statTrakModel;
    if (!ends_with(path, ".mdl")) {
        path += ".mdl";
    }
    source::StudioModel counter;
    std::string why;
    if (!load_model_files(files_, path, counter, why)) {
        notes.push_back("StatTrak counter: " + why);
        return json::Value();
    }

    // Counter model space -> its bone (normally the identity) -> the
    // weapon's bone -> weapon model space, with the knife scale in between.
    // Rigid, so the inverse of the counter's bone is its transpose.
    float inv[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    if (const source::Attachment* own = find_bone(counter, kStatTrakBone)) {
        const float* m = own->matrix;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                inv[r * 4 + c] = m[c * 4 + r];
            }
            inv[r * 4 + 3] = -(m[0 * 4 + r] * m[3] + m[1 * 4 + r] * m[7] + m[2 * 4 + r] * m[11]);
        }
    }
    const float* t = target->matrix;
    for (std::size_t i = 0; i < counter.vertex_count(); ++i) {
        float* v = &counter.vertices[i * 8];
        float local[3];
        float normal[3];
        for (int r = 0; r < 3; ++r) {
            local[r] = (inv[r * 4 + 0] * v[0] + inv[r * 4 + 1] * v[1] + inv[r * 4 + 2] * v[2] + inv[r * 4 + 3]) * scale;
            normal[r] = inv[r * 4 + 0] * v[3] + inv[r * 4 + 1] * v[4] + inv[r * 4 + 2] * v[5];
        }
        for (int r = 0; r < 3; ++r) {
            v[r] = t[r * 4 + 0] * local[0] + t[r * 4 + 1] * local[1] + t[r * 4 + 2] * local[2] + t[r * 4 + 3];
            v[3 + r] = t[r * 4 + 0] * normal[0] + t[r * 4 + 1] * normal[1] + t[r * 4 + 2] * normal[2];
        }
    }
    // One cache file per weapon (and knife scale): the counter is baked into
    // that weapon's space.
    std::string counterBase = path.substr(0, path.size() - 4);
    std::string meshName = modelBase + "__" + stem_of(counterBase);
    if (scale != 1.0F) {
        meshName += "_s" + std::to_string(static_cast<int>(scale * 1000.0F + 0.5F));
    }
    std::filesystem::path meshFile;
    if (!write_mesh(counter, meshName, meshFile, why)) {
        notes.push_back(why);
        return json::Value();
    }

    const long long kills = std::clamp(request.statTrak, 0, 999999);
    std::vector<bool> used(counter.materials.size(), false);
    for (const source::MeshPart& part : counter.parts) {
        if (part.material >= 0 && static_cast<std::size_t>(part.material) < used.size()) {
            used[static_cast<std::size_t>(part.material)] = true;
        }
    }
    json::Value materials = json::Value::array();
    for (std::size_t m = 0; m < counter.materials.size(); ++m) {
        const std::string& name = counter.materials[m];
        json::Value material = json::Value::object();
        material.set("name", name);
        material.set("painted", false);
        // The "error" body group's materials (shown in game when the counter
        // cannot be trusted) are not part of the default body: skipped.
        if (!used[m]) {
            material.set("hidden", true);
            material.set("base", json::Value());
            material.set("normal", json::Value());
            material.set("exponent", json::Value());
            material.set("phongExponent", 4.0);
            material.set("phongBoost", 1.0);
            materials.push_back(std::move(material));
            continue;
        }
        std::string vmtPath;
        for (const std::string& dir : counter.materialDirs) {
            const std::string candidate = source::normalize_path("materials/" + dir + name + ".vmt");
            if (files_.exists(candidate)) {
                vmtPath = candidate;
                break;
            }
        }
        if (vmtPath.empty()) {
            vmtPath = source::normalize_path("materials/" + name + ".vmt");
        }
        const source::KvNode shader = resolve_material(files_, vmtPath);
        if (shader.children.empty()) {
            notes.push_back("StatTrak material " + vmtPath + " is missing");
        }

        // Which decimal place this mesh shows, and whether it blanks leading zeros.
        int digit = -1;
        bool trimZeros = false;
        float illumMin = 1.0F;
        float illumMax = 1.0F;
        if (const source::KvNode* proxies = shader.find("proxies")) {
            for (const source::KvNode& proxy : proxies->children) {
                const std::string kind = lower(proxy.key);
                if (kind == "stattrakdigit" && lower(proxy.get("resultvar")) == "$frame") {
                    digit = std::clamp(to_int(proxy.get("displaydigit"), 0), 0, 9);
                    trimZeros = to_int(proxy.get("trimzeros"), 0) != 0;
                } else if (kind == "stattrakillum") {
                    illumMin = to_float(proxy.get("minval"), 1.0F);
                    illumMax = to_float(proxy.get("maxval"), 1.0F);
                }
            }
        }
        int frame = 0;
        bool blank = false;
        if (digit >= 0) {
            long long place = 1;
            for (int d = 0; d < digit; ++d) {
                place *= 10;
            }
            frame = static_cast<int>((kills / place) % 10);
            // The ones place always shows, so a fresh knife reads 0.
            blank = trimZeros && digit > 0 && kills < place;
        }
        material.set("hidden", blank || to_float(shader.get("$alpha"), 1.0F) <= 0.0F);
        material.set("base", string_or_null(blank ? std::string()
                                                  : extract_texture(texture_path(shader.get("$basetexture")), notes, frame)));
        material.set("normal", string_or_null(blank ? std::string()
                                                    : extract_texture(texture_path(shader.get("$bumpmap")), notes, frame)));
        material.set("exponent", string_or_null(extract_texture(texture_path(shader.get("$phongexponenttexture")), notes)));
        material.set("phongExponent", static_cast<double>(to_float(shader.get("$phongexponent"), 4.0F)));
        material.set("phongBoost", static_cast<double>(to_float(shader.get("$phongboost"), 1.0F)));
        material.set("phongAlbedoBoost", static_cast<double>(to_float(shader.get("$phongalbedoboost"), -1.0F)));
        material.set("phongAlbedoTint", to_float(shader.get("$phongalbedotint"), 0.0F) != 0.0F);
        material.set("digit", digit >= 0);
        material.set("unlit", lower(shader.key) == "unlitgeneric");
        material.set("alphaTest", to_int(shader.get("$alphatest"), 0) != 0);
        // $color times the glow the StatTrakIllum proxy adds, taken halfway.
        float color[3] = {1, 1, 1};
        if (!shader.get("$color").empty()) {
            parse_triplet(shader.get("$color"), color);
        }
        const float glow = (illumMin + illumMax) * 0.5F;
        for (float& c : color) {
            c *= glow;
        }
        material.set("tint", vec3_json(color));
        materials.push_back(std::move(material));
    }

    json::Value parts = json::Value::array();
    for (const source::MeshPart& part : counter.parts) {
        json::Value p = json::Value::object();
        p.set("material", part.material);
        p.set("first", static_cast<long long>(part.firstIndex));
        p.set("count", static_cast<long long>(part.indexCount));
        parts.push_back(std::move(p));
    }
    json::Value out = json::Value::object();
    out.set("kills", kills);
    out.set("url", url_for(meshFile));
    out.set("vertexCount", static_cast<long long>(counter.vertex_count()));
    out.set("indexCount", static_cast<long long>(counter.indices.size()));
    out.set("parts", std::move(parts));
    out.set("materials", std::move(materials));
    return out;
}

// ---------------------------------------------------------------------------
// The Loadout combo (20 Oct 2026): a weapon held in first person, in the
// side's gloves. The game draws the viewmodel posed by its animation and
// bone-merges the arms onto it (C_BaseViewModel + the gloves' model_player,
// EF_BONEMERGE): every arm bone takes the weapon's bone of the same name.
// This does the same once, for the first frame of the idle, so both meshes
// come back in the weapon's model space, ready to be drawn together.
bool ItemPreviewService::prepare_loadout(const ItemPreviewRequest& weapon, const ItemPreviewRequest& gloves,
                                         json::Value& out, std::string& error)
{
    std::vector<source::Attachment> bones;
    ItemPreviewRequest weaponRequest = weapon;
    if (weaponRequest.viewmodelSequences.empty()) {
        // The held idle: by activity first (every CS:GO viewmodel has one),
        // then by the usual labels.
        weaponRequest.viewmodelSequences = {"ACT_VM_IDLE", "idle", "idle1", "idle_raw"};
    }
    weaponRequest.bonesOut = &bones;
    json::Value weaponJson;
    if (!prepare(weaponRequest, weaponJson, error)) {
        return false;
    }

    json::Value debug = json::Value::object();
    debug.set("weaponBones", static_cast<long long>(bones.size()));
    json::Value armsJson;  // null when there are no gloves, or they could not be merged
    if (gloves.defIndex > 0) {
        const Weapon* glove = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            glove = this->weapon(gloves.defIndex);
        }
        if (!glove || !glove->gloves) {
            debug.set("armsError", "def index " + std::to_string(gloves.defIndex) + " is not a pair of gloves");
        } else if (bones.empty()) {
            debug.set("armsError", "the weapon's model has no bones to merge onto");
        } else {
            ItemPreviewRequest armsRequest = gloves;
            armsRequest.armsOnto = &bones;
            const json::Value& weaponModel = weaponJson["model"];
            armsRequest.armsOntoKey = weaponModel["path"].as_string() + "_" + weaponModel["pose"]["sequence"].as_string();
            std::string armsError;
            if (!prepare(armsRequest, armsJson, armsError)) {
                debug.set("armsError", armsError);
                armsJson = json::Value();
            } else if (armsJson["model"]["pose"]["mergedBones"].as_integer(0) <= 0) {
                debug.set("armsError", "none of the arms' bones matched the weapon's");
            }
        }
    }
    // -- animation --------------------------------------------------------
    // The draw, the idle and the inspect, played on the weapon's skeleton;
    // the weapon and the arms each get their bind pose, weights and a
    // skinning matrix per bone per frame, so the viewer can play them on the
    // meshes it already has. Anything that goes wrong here only costs the
    // animation: the still preview stands.
    {
        std::lock_guard<std::mutex> lock(mutex_);
        animate_loadout(weaponJson, armsJson, debug);
    }

    out = json::Value::object();
    out.set("weapon", std::move(weaponJson));
    out.set("arms", std::move(armsJson));
    out.set("debug", std::move(debug));
    return true;
}

namespace {

// The animations the combo plays, by the names the viewmodels use: the draw
// (the USP-S's silenced draw is labelled "draw"), the held idle, and the
// inspect ("lookat01" on every 2023 viewmodel, knives included).
const std::vector<std::pair<std::string, std::vector<std::string>>>& combo_animations()
{
    static const std::vector<std::pair<std::string, std::vector<std::string>>> list = {
        {"draw", {"draw", "ACT_VM_DRAW"}},
        {"idle", {"ACT_VM_IDLE", "idle", "idle1"}},
        {"inspect", {"lookat01"}},
    };
    return list;
}

}  // namespace

void ItemPreviewService::animate_loadout(json::Value& weaponJson, json::Value& armsJson, json::Value& debug)
{
    // Reads one model's .mdl/.vvd/.vtx/.ani and its include's .mdl/.ani.
    struct ModelFiles {
        std::optional<source::Bytes> mdl, vvd, vtx, ani, includeMdl, includeAni;
    };
    const auto read_model = [this](const std::string& path) {
        ModelFiles files;
        const std::string base = ends_with(path, ".mdl") ? path.substr(0, path.size() - 4) : path;
        files.mdl = files_.read(base + ".mdl");
        files.vvd = files_.read(base + ".vvd");
        files.vtx = files_.read(base + ".dx90.vtx");
        if (!files.vtx) {
            files.vtx = files_.read(base + ".vtx");
        }
        files.ani = files_.read(base + ".ani");
        if (files.mdl) {
            for (const std::string& include : source::include_models(*files.mdl)) {
                const std::string includeBase = ends_with(include, ".mdl") ? include.substr(0, include.size() - 4) : include;
                files.includeMdl = files_.read(includeBase + ".mdl");
                if (files.includeMdl) {
                    files.includeAni = files_.read(includeBase + ".ani");
                    break;
                }
            }
        }
        return files;
    };
    const auto write_floats = [this](const std::string& key, const std::vector<float>& data, std::string& url) {
        const std::filesystem::path file = cacheRoot_ / kCacheVersion / "anim" / (cache_name(key) + ".bin");
        std::error_code ec;
        if (!(std::filesystem::is_regular_file(file, ec) && std::filesystem::file_size(file, ec) == data.size() * sizeof(float))) {
            if (!write_atomically(file, data.data(), data.size() * sizeof(float))) {
                return false;
            }
        }
        url = url_for(file);
        return true;
    };

    const std::string weaponPath = weaponJson["model"]["path"].as_string();
    const ModelFiles weapon = read_model(weaponPath);
    if (!weapon.mdl || !weapon.vvd || !weapon.vtx) {
        debug.set("animationError", "the weapon's model files could not be read again");
        return;
    }
    // The weapon's skeleton played out, per animation.
    std::vector<std::pair<std::string, source::SequenceFrames>> played;
    json::Value missing = json::Value::array();
    for (const auto& [name, wanted] : combo_animations()) {
        source::SequenceFrames frames;
        std::string why;
        if (source::sequence_frames(*weapon.mdl, weapon.ani ? &*weapon.ani : nullptr,
                                    weapon.includeMdl ? &*weapon.includeMdl : nullptr,
                                    weapon.includeAni ? &*weapon.includeAni : nullptr, wanted, frames, why)) {
            played.emplace_back(name, std::move(frames));
        } else {
            missing.push_back(name + ": " + why);
        }
    }
    debug.set("animationsMissing", std::move(missing));
    if (played.empty()) {
        return;
    }

    // One model's skin and its frames for every animation, onto its preview JSON.
    const auto skin_model = [&](json::Value& preview, const ModelFiles& files, const std::string& path, const char* label) {
        if (!files.mdl || !files.vvd || !files.vtx) {
            debug.set(std::string(label) + "SkinError", "model files missing");
            return;
        }
        source::StudioModel bind;
        source::PoseRequest request;
        request.keepSkin = true;
        std::string why;
        if (!source::load_studio_model(*files.mdl, *files.vvd, *files.vtx, bind, why, request, nullptr)) {
            debug.set(std::string(label) + "SkinError", why);
            return;
        }
        if (static_cast<long long>(bind.vertex_count()) != preview["model"]["vertexCount"].as_integer(-1)) {
            debug.set(std::string(label) + "SkinError", "the skin's vertex count does not match the mesh");
            return;
        }
        // Keyed by the weapon too: the arms' frames are the weapon's.
        const std::string base = path + "__" + weaponPath;
        std::string skinUrl;
        if (!write_floats(base + "_skin", bind.skin, skinUrl)) {
            debug.set(std::string(label) + "SkinError", "could not write the skin to the preview cache");
            return;
        }
        json::Value skin = json::Value::object();
        skin.set("url", skinUrl);
        skin.set("vertexCount", static_cast<long long>(bind.vertex_count()));
        json::Value boneNames = json::Value::array();
        for (const source::Attachment& bone : bind.bones) {
            boneNames.push_back(bone.name);
        }
        skin.set("bones", std::move(boneNames));
        json::Value animations = json::Value::array();
        for (const auto& [name, frames] : played) {
            std::vector<float> matrices;
            int boneCount = 0;
            if (!source::skinning_frames(*files.mdl, frames, matrices, boneCount, why)) {
                debug.set(std::string(label) + "SkinError", name + ": " + why);
                continue;
            }
            std::string url;
            if (!write_floats(base + "_" + frames.sequence + "_frames", matrices, url)) {
                continue;
            }
            json::Value animation = json::Value::object();
            animation.set("name", name);
            animation.set("sequence", frames.sequence);
            animation.set("fps", static_cast<double>(frames.fps));
            animation.set("frames", frames.frames);
            animation.set("boneCount", boneCount);
            animation.set("url", url);
            animations.push_back(std::move(animation));
        }
        skin.set("animations", std::move(animations));
        preview.set("skin", std::move(skin));
    };

    skin_model(weaponJson, weapon, weaponPath, "weapon");
    if (armsJson.is_object()) {
        const std::string armsPath = armsJson["model"]["path"].as_string();
        skin_model(armsJson, read_model(armsPath), armsPath, "arms");
    }
}

}  // namespace cs
