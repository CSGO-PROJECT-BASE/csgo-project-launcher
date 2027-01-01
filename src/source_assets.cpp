// Reads the game's own file types: packs, pictures, models, materials. What
// other files may use from here is listed in source_assets.hpp.

#include "csgo_project/source_assets.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>

namespace cs::source {

namespace {

// Little-endian readers that refuse to read past the end. Every format here
// is little-endian on disk, and so is every machine the launcher runs on, but
// going through memcpy keeps unaligned reads defined.
template <typename T>
bool read_at(const std::uint8_t* data, std::size_t size, std::size_t offset, T& out)
{
    if (offset > size || size - offset < sizeof(T)) {
        return false;
    }
    std::memcpy(&out, data + offset, sizeof(T));
    return true;
}

template <typename T>
T get(const Bytes& data, std::size_t offset, T fallback = T{})
{
    T value{};
    return read_at(data.data(), data.size(), offset, value) ? value : fallback;
}

bool in_bounds(const Bytes& data, long long offset, long long length)
{
    return offset >= 0 && length >= 0 &&
           static_cast<unsigned long long>(offset) <= data.size() &&
           static_cast<unsigned long long>(length) <= data.size() - static_cast<std::size_t>(offset);
}

std::string read_cstring(const Bytes& data, long long offset, std::size_t maxLength = 512)
{
    if (offset < 0 || static_cast<std::size_t>(offset) >= data.size()) {
        return {};
    }
    std::string out;
    for (std::size_t i = static_cast<std::size_t>(offset); i < data.size() && out.size() < maxLength; ++i) {
        if (data[i] == 0) {
            break;
        }
        out.push_back(static_cast<char>(data[i]));
    }
    return out;
}

// Reads a whole file.
bool read_file(const std::filesystem::path& path, Bytes& out, std::uint64_t offset = 0,
               std::uint64_t length = std::numeric_limits<std::uint64_t>::max())
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    in.seekg(0, std::ios::end);
    const auto end = static_cast<std::uint64_t>(in.tellg());
    if (offset > end) {
        return false;
    }
    const std::uint64_t available = end - offset;
    if (length == std::numeric_limits<std::uint64_t>::max()) {
        length = available;
    }
    if (length > available) {
        return false;
    }
    out.resize(static_cast<std::size_t>(length));
    in.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    if (length > 0) {
        in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(length));
    }
    return static_cast<std::uint64_t>(in.gcount()) == length || length == 0;
}

bool ieq(std::string_view a, std::string_view b)
{
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// paths

// Lower case, forward slashes, no leading "./" or "/". VPK directories store
// paths this way and the game looks files up case-insensitively, so every lookup
// goes through this first.
std::string normalize_path(std::string_view path)
{
    std::string out;
    out.reserve(path.size());
    for (char ch : path) {
        if (ch == '\\') {
            ch = '/';
        }
        if (ch == '/' && !out.empty() && out.back() == '/') {
            continue;  // collapse "a//b"
        }
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    while (out.rfind("./", 0) == 0) {
        out.erase(0, 2);
    }
    while (!out.empty() && out.front() == '/') {
        out.erase(0, 1);
    }
    return out;
}

// ---------------------------------------------------------------------------
// VPK

namespace {
constexpr std::uint32_t kVpkSignature = 0x55AA1234;
constexpr std::uint16_t kVpkEmbedded = 0x7FFF;
}

// Opens the index of a pack file (VPK) and reads which files are in it.
bool VpkArchive::open(const std::filesystem::path& dirFile, std::string& error)
{
    entries_.clear();
    preload_.clear();
    dirFile_ = dirFile;

    const std::string stem = dirFile.stem().string();  // "pak01_dir"
    const std::size_t dirPos = stem.rfind("_dir");
    if (dirPos == std::string::npos) {
        error = dirFile.filename().string() + " is not a *_dir.vpk file";
        return false;
    }
    chunkStem_ = stem.substr(0, dirPos);

    Bytes header;
    if (!read_file(dirFile, header, 0, 28) && !read_file(dirFile, header, 0, 12)) {
        error = "could not read " + dirFile.filename().string();
        return false;
    }
    const auto signature = get<std::uint32_t>(header, 0);
    const auto version = get<std::uint32_t>(header, 4);
    const auto treeSize = get<std::uint32_t>(header, 8);
    if (signature != kVpkSignature || (version != 1 && version != 2)) {
        error = dirFile.filename().string() + " is not a version 1 or 2 VPK";
        return false;
    }
    const std::uint32_t headerSize = version == 1 ? 12 : 28;
    embeddedDataStart_ = headerSize + treeSize;

    Bytes tree;
    if (!read_file(dirFile, tree, headerSize, treeSize)) {
        error = "the directory tree of " + dirFile.filename().string() + " is truncated";
        return false;
    }

    std::size_t pos = 0;
    const auto next_string = [&](std::string& out) -> bool {
        const auto* begin = tree.data() + pos;
        const auto* end = tree.data() + tree.size();
        const auto* zero = std::find(begin, end, std::uint8_t{0});
        if (zero == end) {
            return false;
        }
        out.assign(reinterpret_cast<const char*>(begin), static_cast<std::size_t>(zero - begin));
        pos = static_cast<std::size_t>(zero - tree.data()) + 1;
        return true;
    };

    std::string extension;
    std::string directory;
    std::string name;
    while (next_string(extension) && !extension.empty()) {
        while (next_string(directory) && !directory.empty()) {
            while (next_string(name) && !name.empty()) {
                // crc(4) preload(2) archive(2) offset(4) length(4) terminator(2)
                if (pos + 18 > tree.size()) {
                    error = "the directory tree of " + dirFile.filename().string() + " ends mid-entry";
                    return false;
                }
                Entry entry;
                const auto preloadBytes = get<std::uint16_t>(tree, pos + 4);
                entry.archiveIndex = get<std::uint16_t>(tree, pos + 6);
                entry.offset = get<std::uint32_t>(tree, pos + 8);
                entry.length = get<std::uint32_t>(tree, pos + 12);
                pos += 18;
                if (preloadBytes > 0) {
                    if (pos + preloadBytes > tree.size()) {
                        error = "a preload block in " + dirFile.filename().string() + " runs past the tree";
                        return false;
                    }
                    entry.preloadOffset = static_cast<std::uint32_t>(preload_.size());
                    entry.preloadLength = preloadBytes;
                    preload_.insert(preload_.end(), tree.begin() + static_cast<std::ptrdiff_t>(pos),
                                    tree.begin() + static_cast<std::ptrdiff_t>(pos + preloadBytes));
                    pos += preloadBytes;
                }
                std::string full;
                if (directory != " ") {
                    full = directory + "/";
                }
                full += name;
                if (extension != " ") {
                    full += "." + extension;
                }
                entries_.emplace(normalize_path(full), entry);
            }
        }
    }
    if (entries_.empty()) {
        error = dirFile.filename().string() + " lists no files";
        return false;
    }
    return true;
}

std::filesystem::path VpkArchive::chunk_path(std::uint16_t index) const
{
    char suffix[16];
    std::snprintf(suffix, sizeof(suffix), "_%03u.vpk", static_cast<unsigned>(index));
    return dirFile_.parent_path() / (chunkStem_ + suffix);
}

bool VpkArchive::contains(const std::string& normalizedPath) const
{
    return entries_.count(normalizedPath) != 0;
}

// Reads one file out of a pack.
std::optional<Bytes> VpkArchive::read(const std::string& normalizedPath) const
{
    const auto it = entries_.find(normalizedPath);
    if (it == entries_.end()) {
        return std::nullopt;
    }
    const Entry& entry = it->second;
    if (entry.preloadLength == 0 && entry.length > 0) {
        // The usual case (CS:GO preloads nothing for models and textures):
        // read straight into the result rather than into a second buffer
        // that is then copied across.
        Bytes body;
        const bool ok = entry.archiveIndex == kVpkEmbedded
            ? read_file(dirFile_, body, static_cast<std::uint64_t>(embeddedDataStart_) + entry.offset, entry.length)
            : read_file(chunk_path(entry.archiveIndex), body, entry.offset, entry.length);
        if (!ok) {
            return std::nullopt;
        }
        return body;
    }
    Bytes out(preload_.begin() + entry.preloadOffset,
              preload_.begin() + entry.preloadOffset + entry.preloadLength);
    if (entry.length > 0) {
        Bytes body;
        const bool ok = entry.archiveIndex == kVpkEmbedded
            ? read_file(dirFile_, body, static_cast<std::uint64_t>(embeddedDataStart_) + entry.offset, entry.length)
            : read_file(chunk_path(entry.archiveIndex), body, entry.offset, entry.length);
        if (!ok) {
            return std::nullopt;
        }
        out.insert(out.end(), body.begin(), body.end());
    }
    return out;
}

std::vector<std::string> VpkArchive::list(std::string_view prefix) const
{
    const std::string wanted = normalize_path(prefix);
    std::vector<std::string> out;
    for (const auto& [path, entry] : entries_) {
        if (path.compare(0, wanted.size(), wanted) == 0) {
            out.push_back(path);
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

// ---------------------------------------------------------------------------
// GameFiles

// Opens the game's folder with its packs, in the order the game looks in them.
bool GameFiles::open(const std::filesystem::path& contentRoot, std::string& error)
{
    vpks_.clear();
    root_.clear();
    std::error_code ec;
    if (!std::filesystem::is_directory(contentRoot, ec)) {
        error = "the game content folder " + contentRoot.string() + " does not exist";
        return false;
    }
    root_ = contentRoot;

    // pak01 first: it is the game's main archive and the one the engine
    // searches first. Anything else ending in _dir.vpk follows, by name.
    std::vector<std::filesystem::path> dirs;
    for (const auto& item : std::filesystem::directory_iterator(contentRoot, ec)) {
        const std::string name = normalize_path(item.path().filename().string());
        if (name.size() > 8 && name.compare(name.size() - 8, 8, "_dir.vpk") == 0) {
            dirs.push_back(item.path());
        }
    }
    std::sort(dirs.begin(), dirs.end(), [](const auto& a, const auto& b) {
        const bool aMain = normalize_path(a.filename().string()) == "pak01_dir.vpk";
        const bool bMain = normalize_path(b.filename().string()) == "pak01_dir.vpk";
        if (aMain != bMain) {
            return aMain;
        }
        return a.filename() < b.filename();
    });
    std::string firstError;
    for (const auto& dir : dirs) {
        auto archive = std::make_unique<VpkArchive>();
        std::string why;
        if (archive->open(dir, why)) {
            vpks_.push_back(std::move(archive));
        } else if (firstError.empty()) {
            firstError = why;
        }
    }
    if (vpks_.empty()) {
        error = dirs.empty() ? "no pak01_dir.vpk in " + contentRoot.string() : firstError;
        // Loose files alone are still a usable (if unlikely) install.
    }
    return true;
}

void GameFiles::set_recorder(std::function<void(const std::string&)> recorder)
{
    std::lock_guard<std::mutex> lock(recorderMutex_);
    recorder_ = std::move(recorder);
}

void GameFiles::record(const std::string& normalizedPath) const
{
    std::function<void(const std::string&)> recorder;
    {
        std::lock_guard<std::mutex> lock(recorderMutex_);
        recorder = recorder_;
    }
    if (recorder) {
        recorder(normalizedPath);
    }
}

bool GameFiles::exists(std::string_view path) const
{
    const std::string normalized = normalize_path(path);
    std::error_code ec;
    if (!root_.empty() && std::filesystem::is_regular_file(root_ / normalized, ec)) {
        record(normalized);
        return true;
    }
    for (const auto& vpk : vpks_) {
        if (vpk->contains(normalized)) {
            record(normalized);
            return true;
        }
    }
    return false;
}

// Reads one file, from the folder or from a pack.
std::optional<Bytes> GameFiles::read(std::string_view path) const
{
    const std::string normalized = normalize_path(path);
    std::error_code ec;
    if (!root_.empty()) {
        const std::filesystem::path loose = root_ / normalized;
        if (std::filesystem::is_regular_file(loose, ec)) {
            Bytes data;
            if (read_file(loose, data)) {
                record(normalized);
                return data;
            }
        }
    }
    for (const auto& vpk : vpks_) {
        if (auto data = vpk->read(normalized)) {
            record(normalized);
            return data;
        }
    }
    return std::nullopt;
}

// Lists the files that start with this name.
std::vector<std::string> GameFiles::list(std::string_view prefix) const
{
    std::vector<std::string> out;
    for (const auto& vpk : vpks_) {
        auto part = vpk->list(prefix);
        out.insert(out.end(), part.begin(), part.end());
    }
    // Loose files under the prefix's folder, so an overridden texture is found
    // even when the archive does not have it at all.
    const std::string wanted = normalize_path(prefix);
    const std::size_t slash = wanted.rfind('/');
    if (!root_.empty() && slash != std::string::npos) {
        std::error_code ec;
        const std::filesystem::path folder = root_ / wanted.substr(0, slash);
        if (std::filesystem::is_directory(folder, ec)) {
            for (const auto& item : std::filesystem::recursive_directory_iterator(folder, ec)) {
                if (!item.is_regular_file(ec)) {
                    continue;
                }
                const std::string rel = normalize_path(
                    std::filesystem::relative(item.path(), root_, ec).generic_string());
                if (rel.compare(0, wanted.size(), wanted) == 0) {
                    out.push_back(rel);
                }
            }
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// ---------------------------------------------------------------------------
// KeyValues

const KvNode* KvNode::find(std::string_view name) const
{
    for (const KvNode& child : children) {
        if (ieq(child.key, name)) {
            return &child;
        }
    }
    return nullptr;
}

std::string KvNode::get(std::string_view name, std::string_view fallback) const
{
    const KvNode* node = find(name);
    return node && !node->isBlock ? node->value : std::string(fallback);
}

namespace {

struct KvLexer {
    std::string_view text;
    std::size_t pos = 0;

    enum class Kind { End, Open, Close, String };

    void skip_space_and_comments()
    {
        for (;;) {
            while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) {
                ++pos;
            }
            if (pos + 1 < text.size() && text[pos] == '/' && text[pos + 1] == '/') {
                while (pos < text.size() && text[pos] != '\n') {
                    ++pos;
                }
                continue;
            }
            break;
        }
    }

    Kind next(std::string& out, bool& wasConditional)
    {
        wasConditional = false;
        skip_space_and_comments();
        if (pos >= text.size()) {
            return Kind::End;
        }
        const char ch = text[pos];
        if (ch == '{') {
            ++pos;
            return Kind::Open;
        }
        if (ch == '}') {
            ++pos;
            return Kind::Close;
        }
        out.clear();
        if (ch == '"') {
            ++pos;
            while (pos < text.size() && text[pos] != '"') {
                if (text[pos] == '\\' && pos + 1 < text.size() &&
                    (text[pos + 1] == '"' || text[pos + 1] == '\\')) {
                    ++pos;
                }
                out.push_back(text[pos++]);
            }
            ++pos;  // closing quote (or end)
            return Kind::String;
        }
        if (ch == '[') {
            const std::size_t close = text.find(']', pos);
            pos = close == std::string_view::npos ? text.size() : close + 1;
            wasConditional = true;
            return Kind::String;
        }
        while (pos < text.size()) {
            const char c = text[pos];
            if (std::isspace(static_cast<unsigned char>(c)) || c == '{' || c == '}' || c == '"') {
                break;
            }
            out.push_back(c);
            ++pos;
        }
        return Kind::String;
    }
};

// Reads one block of Valve's text format.
void parse_block(KvLexer& lexer, KvNode& parent, int depth)
{
    std::string token;
    bool conditional = false;
    for (;;) {
        KvLexer::Kind kind = lexer.next(token, conditional);
        if (conditional) {
            continue;  // a stray [$X] between entries
        }
        if (kind == KvLexer::Kind::End || kind == KvLexer::Kind::Close) {
            return;
        }
        if (kind == KvLexer::Kind::Open) {
            // A block with no key: parse into a throwaway so braces stay balanced.
            KvNode ignored;
            if (depth < 64) {
                parse_block(lexer, ignored, depth + 1);
            }
            continue;
        }
        KvNode node;
        node.key = token;
        if (!token.empty() && token[0] == '#') {
            // #base / #include "file": skip the operand.
            lexer.next(token, conditional);
            continue;
        }
        kind = lexer.next(token, conditional);
        while (conditional) {
            kind = lexer.next(token, conditional);
        }
        if (kind == KvLexer::Kind::Open) {
            node.isBlock = true;
            if (depth < 64) {
                parse_block(lexer, node, depth + 1);
            }
        } else if (kind == KvLexer::Kind::String) {
            node.value = token;
            // An optional trailing conditional: "key" "value" [$WIN32]. Only
            // looked for, not lexed: reading the next token and rewinding read
            // every key of a multi-megabyte items_game.txt twice.
            lexer.skip_space_and_comments();
            if (lexer.pos < lexer.text.size() && lexer.text[lexer.pos] == '[') {
                const std::size_t close = lexer.text.find(']', lexer.pos);
                lexer.pos = close == std::string_view::npos ? lexer.text.size() : close + 1;
            }
        } else {
            parent.children.push_back(std::move(node));
            return;
        }
        parent.children.push_back(std::move(node));
    }
}

}  // namespace

KvNode parse_keyvalues(std::string_view text)
{
    // A UTF-8 byte order mark is not a token.
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
        text.remove_prefix(3);
    }
    KvNode root;
    root.isBlock = true;
    KvLexer lexer{text, 0};
    parse_block(lexer, root, 0);
    return root;
}

// ---------------------------------------------------------------------------
// VTF -> DDS

namespace {

enum VtfFormat : int {
    RGBA8888 = 0, ABGR8888 = 1, RGB888 = 2, BGR888 = 3, RGB565 = 4, I8 = 5, IA88 = 6, P8 = 7,
    A8 = 8, RGB888_BLUESCREEN = 9, BGR888_BLUESCREEN = 10, ARGB8888 = 11, BGRA8888 = 12,
    DXT1 = 13, DXT3 = 14, DXT5 = 15, BGRX8888 = 16, BGR565 = 17, BGRX5551 = 18, BGRA4444 = 19,
    DXT1_ONEBITALPHA = 20, BGRA5551 = 21, UV88 = 22, UVWQ8888 = 23, RGBA16161616F = 24,
    RGBA16161616 = 25, UVLX8888 = 26,
};

const char* format_name(int format)
{
    static const char* names[] = {
        "RGBA8888", "ABGR8888", "RGB888", "BGR888", "RGB565", "I8", "IA88", "P8", "A8",
        "RGB888_BLUESCREEN", "BGR888_BLUESCREEN", "ARGB8888", "BGRA8888", "DXT1", "DXT3", "DXT5",
        "BGRX8888", "BGR565", "BGRX5551", "BGRA4444", "DXT1_ONEBITALPHA", "BGRA5551", "UV88",
        "UVWQ8888", "RGBA16161616F", "RGBA16161616", "UVLX8888",
    };
    return format >= 0 && format < static_cast<int>(sizeof(names) / sizeof(names[0])) ? names[format] : "unknown";
}

// Bytes for one image of the format; 0 for a format we cannot size.
std::size_t image_bytes(int format, int width, int height)
{
    const auto w = static_cast<std::size_t>(std::max(1, width));
    const auto h = static_cast<std::size_t>(std::max(1, height));
    const std::size_t blocks = ((w + 3) / 4) * ((h + 3) / 4);
    switch (format) {
    case DXT1: case DXT1_ONEBITALPHA: return blocks * 8;
    case DXT3: case DXT5: return blocks * 16;
    case RGBA8888: case ABGR8888: case ARGB8888: case BGRA8888: case BGRX8888:
    case UVWQ8888: case UVLX8888: return w * h * 4;
    case RGB888: case BGR888: case RGB888_BLUESCREEN: case BGR888_BLUESCREEN: return w * h * 3;
    case RGB565: case IA88: case BGR565: case BGRX5551: case BGRA4444: case BGRA5551: case UV88:
        return w * h * 2;
    case I8: case P8: case A8: return w * h;
    case RGBA16161616F: case RGBA16161616: return w * h * 8;
    default: return 0;
    }
}

float half_to_float(std::uint16_t h)
{
    const std::uint32_t sign = (h >> 15) & 1;
    const std::uint32_t exponent = (h >> 10) & 0x1F;
    const std::uint32_t mantissa = h & 0x3FF;
    float value;
    if (exponent == 0) {
        value = std::ldexp(static_cast<float>(mantissa), -24);
    } else if (exponent == 31) {
        value = mantissa ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity();
    } else {
        value = std::ldexp(static_cast<float>(mantissa + 1024), static_cast<int>(exponent) - 25);
    }
    return sign ? -value : value;
}

std::uint8_t expand(std::uint32_t value, int bits)
{
    const std::uint32_t max = (1u << bits) - 1u;
    return static_cast<std::uint8_t>((value * 255u + max / 2) / max);
}

// One uncompressed image -> BGRA8.
bool to_bgra(int format, const std::uint8_t* src, int width, int height, std::uint8_t* dst)
{
    const std::size_t count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    for (std::size_t i = 0; i < count; ++i) {
        std::uint8_t r = 0, g = 0, b = 0, a = 255;
        switch (format) {
        case RGBA8888: case UVWQ8888: case UVLX8888:
            r = src[i * 4]; g = src[i * 4 + 1]; b = src[i * 4 + 2]; a = src[i * 4 + 3]; break;
        case ABGR8888:
            a = src[i * 4]; b = src[i * 4 + 1]; g = src[i * 4 + 2]; r = src[i * 4 + 3]; break;
        case ARGB8888:
            // Not the order the name suggests: the bytes are G B A R. Checked
            // against srctools/VTFLib on a known image (tools/item_preview_tests).
            g = src[i * 4]; b = src[i * 4 + 1]; a = src[i * 4 + 2]; r = src[i * 4 + 3]; break;
        case BGRA8888:
            b = src[i * 4]; g = src[i * 4 + 1]; r = src[i * 4 + 2]; a = src[i * 4 + 3]; break;
        case BGRX8888:
            b = src[i * 4]; g = src[i * 4 + 1]; r = src[i * 4 + 2]; break;
        case RGB888: case RGB888_BLUESCREEN:
            r = src[i * 3]; g = src[i * 3 + 1]; b = src[i * 3 + 2];
            if (format == RGB888_BLUESCREEN && r == 0 && g == 0 && b == 255) { a = 0; b = 0; }
            break;
        case BGR888: case BGR888_BLUESCREEN:
            b = src[i * 3]; g = src[i * 3 + 1]; r = src[i * 3 + 2];
            if (format == BGR888_BLUESCREEN && r == 0 && g == 0 && b == 255) { a = 0; b = 0; }
            break;
        case RGB565: {
            const std::uint16_t v = static_cast<std::uint16_t>(src[i * 2] | (src[i * 2 + 1] << 8));
            r = expand(v & 0x1F, 5); g = expand((v >> 5) & 0x3F, 6); b = expand(v >> 11, 5);
            break;
        }
        case BGR565: {
            const std::uint16_t v = static_cast<std::uint16_t>(src[i * 2] | (src[i * 2 + 1] << 8));
            b = expand(v & 0x1F, 5); g = expand((v >> 5) & 0x3F, 6); r = expand(v >> 11, 5);
            break;
        }
        case BGRX5551: case BGRA5551: {
            const std::uint16_t v = static_cast<std::uint16_t>(src[i * 2] | (src[i * 2 + 1] << 8));
            b = expand(v & 0x1F, 5); g = expand((v >> 5) & 0x1F, 5); r = expand((v >> 10) & 0x1F, 5);
            a = format == BGRA5551 ? ((v >> 15) ? 255 : 0) : 255;
            break;
        }
        case BGRA4444: {
            const std::uint16_t v = static_cast<std::uint16_t>(src[i * 2] | (src[i * 2 + 1] << 8));
            b = expand(v & 0xF, 4); g = expand((v >> 4) & 0xF, 4); r = expand((v >> 8) & 0xF, 4);
            a = expand((v >> 12) & 0xF, 4);
            break;
        }
        case I8: r = g = b = src[i]; break;
        case A8: r = g = b = 0; a = src[i]; break;
        case IA88: r = g = b = src[i * 2]; a = src[i * 2 + 1]; break;
        case UV88: r = src[i * 2]; g = src[i * 2 + 1]; b = 0; break;
        case RGBA16161616F: case RGBA16161616: {
            float c[4];
            for (int k = 0; k < 4; ++k) {
                const std::uint16_t v = static_cast<std::uint16_t>(src[i * 8 + k * 2] | (src[i * 8 + k * 2 + 1] << 8));
                c[k] = format == RGBA16161616F ? half_to_float(v) : static_cast<float>(v) / 65535.0F;
            }
            const auto q = [](float f) {
                // HDR: a plain clamp. The preview never shows an HDR texture as
                // anything but a fallback, and tone mapping it is not worth it.
                return static_cast<std::uint8_t>(std::lround(std::clamp(f, 0.0F, 1.0F) * 255.0F));
            };
            r = q(c[0]); g = q(c[1]); b = q(c[2]); a = q(c[3]);
            break;
        }
        default:
            return false;
        }
        dst[i * 4] = b; dst[i * 4 + 1] = g; dst[i * 4 + 2] = r; dst[i * 4 + 3] = a;
    }
    return true;
}

void put32(Bytes& out, std::size_t offset, std::uint32_t value)
{
    std::memcpy(out.data() + offset, &value, 4);
}

}  // namespace

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool shrink_vtf(Bytes& vtf, int maxSide)
{
    if (maxSide < 4 || vtf.size() < 80 || std::memcmp(vtf.data(), "VTF\0", 4) != 0) {
        return false;
    }
    const auto major = get<std::uint32_t>(vtf, 4);
    const auto minor = get<std::uint32_t>(vtf, 8);
    const auto headerSize = get<std::uint32_t>(vtf, 12);
    int width = get<std::uint16_t>(vtf, 16);
    int height = get<std::uint16_t>(vtf, 18);
    const auto flags = get<std::uint32_t>(vtf, 20);
    const int frames = std::max<int>(1, get<std::uint16_t>(vtf, 24));
    const int format = get<std::int32_t>(vtf, 52);
    int mips = get<std::uint8_t>(vtf, 56);
    const int lowFormat = get<std::int32_t>(vtf, 57);
    const int lowWidth = get<std::uint8_t>(vtf, 61);
    const int lowHeight = get<std::uint8_t>(vtf, 62);
    const int depth = minor >= 2 ? std::max<int>(1, get<std::uint16_t>(vtf, 63)) : 1;
    constexpr std::uint32_t kEnvMap = 0x4000;
    if (major != 7 || minor > 5 || (flags & kEnvMap) != 0 || depth != 1 || mips < 2 || mips > 16 || width <= 0 ||
        height <= 0) {
        return false;
    }
    switch (format) {
    case DXT1: case DXT1_ONEBITALPHA: case DXT3: case DXT5:
    case RGBA8888: case ABGR8888: case ARGB8888: case BGRA8888: case BGRX8888:
    case RGB888: case BGR888: case I8: case A8: case IA88:
        break;
    default:
        return false;
    }
    if (std::max(width, height) <= maxSide) {
        return false;
    }
    // Where the picture's sizes start, and that nothing else follows them.
    std::size_t dataStart = 0;
    if (minor >= 3) {
        const auto resourceCount = get<std::uint32_t>(vtf, 68);
        if (resourceCount > 32 || 80 + static_cast<std::size_t>(resourceCount) * 8 > vtf.size()) {
            return false;
        }
        bool found = false;
        for (std::uint32_t i = 0; i < resourceCount; ++i) {
            const std::size_t at = 80 + static_cast<std::size_t>(i) * 8;
            if (vtf[at] == 0x30 && vtf[at + 1] == 0 && vtf[at + 2] == 0) {
                dataStart = get<std::uint32_t>(vtf, at + 4);
                found = true;
            }
        }
        if (!found) {
            return false;
        }
        for (std::uint32_t i = 0; i < resourceCount; ++i) {
            const std::size_t at = 80 + static_cast<std::size_t>(i) * 8;
            const bool hasData = (vtf[at + 3] & 0x2) == 0;
            const bool picture = vtf[at] == 0x30 && vtf[at + 1] == 0 && vtf[at + 2] == 0;
            if (hasData && !picture && get<std::uint32_t>(vtf, at + 4) > dataStart) {
                return false;  // something stored after the picture: not cut
            }
        }
    } else {
        std::size_t lowBytes = 0;
        if (lowFormat >= 0 && lowWidth > 0 && lowHeight > 0) {
            lowBytes = image_bytes(lowFormat, lowWidth, lowHeight);
        }
        dataStart = headerSize + lowBytes;
    }
    std::size_t total = 0;
    for (int mip = 0; mip < mips; ++mip) {
        const std::size_t one = image_bytes(format, std::max(1, width >> mip), std::max(1, height >> mip));
        if (one == 0) {
            return false;
        }
        total += one * static_cast<std::size_t>(frames);
    }
    if (dataStart == 0 || dataStart + total != vtf.size()) {
        return false;
    }
    // The largest size is the last thing in the file.
    std::size_t end = vtf.size();
    while (mips > 1 && std::max(width, height) > maxSide) {
        end -= image_bytes(format, width, height) * static_cast<std::size_t>(frames);
        width = std::max(1, width / 2);
        height = std::max(1, height / 2);
        --mips;
    }
    vtf.resize(end);
    const auto put16 = [&vtf](std::size_t at, int value) {
        vtf[at] = static_cast<std::uint8_t>(value & 0xFF);
        vtf[at + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    };
    put16(16, width);
    put16(18, height);
    vtf[56] = static_cast<std::uint8_t>(mips);
    return true;
}

// Converts a VTF to a DDS that three.js's DDSLoader reads directly.
bool vtf_to_dds(const Bytes& vtf, Bytes& dds, TextureInfo& info, std::string& error, int frame)
{
    if (vtf.size() < 64 || std::memcmp(vtf.data(), "VTF\0", 4) != 0) {
        error = "not a VTF file";
        return false;
    }
    const auto major = get<std::uint32_t>(vtf, 4);
    const auto minor = get<std::uint32_t>(vtf, 8);
    const auto headerSize = get<std::uint32_t>(vtf, 12);
    const int width = get<std::uint16_t>(vtf, 16);
    const int height = get<std::uint16_t>(vtf, 18);
    const auto flags = get<std::uint32_t>(vtf, 20);
    const int frames = std::max<int>(1, get<std::uint16_t>(vtf, 24));
    const auto startFrame = get<std::uint16_t>(vtf, 26);
    const int format = get<std::int32_t>(vtf, 52);
    // 7 Oct 2026: never more than 16. A 65,536 wide picture has 17 sizes at
    // most, and the sums below halve the width once per size; a damaged file
    // that claimed 200 sizes would ask for a halving the processor cannot do.
    const int mips = std::clamp<int>(get<std::uint8_t>(vtf, 56), 1, 16);
    const int lowFormat = get<std::int32_t>(vtf, 57);
    const int lowWidth = get<std::uint8_t>(vtf, 61);
    const int lowHeight = get<std::uint8_t>(vtf, 62);
    const int depth = minor >= 2 ? std::max<int>(1, get<std::uint16_t>(vtf, 63)) : 1;

    // 7.6 is Strata Source's, with compressed resources; CS:GO writes 7.5 at most.
    if (major != 7 || minor > 5) {
        error = "VTF version " + std::to_string(major) + "." + std::to_string(minor) + " is not supported";
        return false;
    }
    if (width <= 0 || height <= 0) {
        error = "VTF has no image";
        return false;
    }

    constexpr std::uint32_t kEnvMap = 0x4000;
    int faces = 1;
    if (flags & kEnvMap) {
        faces = (minor < 5 && startFrame != 0xFFFF) ? 7 : 6;
    }

    info.width = width;
    info.height = height;
    info.mipCount = mips;
    info.depth = depth;
    info.frames = frames;
    frame = std::clamp(frame, 0, frames - 1);
    info.vtfFormat = format;
    info.formatName = format_name(format);
    info.compressed = format == DXT1 || format == DXT1_ONEBITALPHA || format == DXT3 || format == DXT5;

    if (image_bytes(format, width, height) == 0 || format == P8) {
        error = std::string("VTF format ") + info.formatName + " is not supported";
        return false;
    }

    // Where the high-resolution data starts.
    std::size_t dataStart = 0;
    if (minor >= 3) {
        const auto resourceCount = get<std::uint32_t>(vtf, 68);
        bool found = false;
        for (std::uint32_t i = 0; i < resourceCount && i < 32; ++i) {
            const std::size_t at = 80 + static_cast<std::size_t>(i) * 8;
            if (at + 8 > vtf.size()) {
                break;
            }
            if (vtf[at] == 0x30 && vtf[at + 1] == 0 && vtf[at + 2] == 0) {
                dataStart = get<std::uint32_t>(vtf, at + 4);
                found = true;
                break;
            }
        }
        if (!found) {
            error = "VTF has no high-resolution image resource";
            return false;
        }
    } else {
        std::size_t lowBytes = 0;
        if (lowFormat >= 0 && lowWidth > 0 && lowHeight > 0) {
            lowBytes = image_bytes(lowFormat, lowWidth, lowHeight);
        }
        dataStart = headerSize + lowBytes;
    }

    // Offsets of the wanted frame / face 0 / slice 0 for every mip. VTF writes
    // the smallest mip first; within a mip, frames, then faces, then slices.
    std::vector<std::size_t> mipOffset(static_cast<std::size_t>(mips));
    std::vector<std::size_t> mipSize(static_cast<std::size_t>(mips));
    std::size_t cursor = dataStart;
    for (int mip = mips - 1; mip >= 0; --mip) {
        const int mw = std::max(1, width >> mip);
        const int mh = std::max(1, height >> mip);
        const int md = std::max(1, depth >> mip);
        const std::size_t one = image_bytes(format, mw, mh);
        mipOffset[static_cast<std::size_t>(mip)] =
            cursor + one * static_cast<std::size_t>(frame) * static_cast<std::size_t>(faces) * static_cast<std::size_t>(md);
        mipSize[static_cast<std::size_t>(mip)] = one;
        cursor += one * static_cast<std::size_t>(frames) * static_cast<std::size_t>(faces) *
                  static_cast<std::size_t>(md);
    }
    if (!in_bounds(vtf, static_cast<long long>(mipOffset[0]), static_cast<long long>(mipSize[0]))) {
        error = "VTF image data is truncated";
        return false;
    }
    // A volume texture: the top mip's slices, stacked into one tall image.
    // Nothing downstream samples a volume at a distance, and the layout of
    // the smaller mips of a volume is not consistent between files (CS:GO's
    // glove sheets keep four slices at mip 1 for DXT and two for BGRA), so
    // the top level is taken from the end of the data, where it always is.
    if (depth > 1) {
        const std::size_t slice = mipSize[0];
        const std::size_t total = slice * static_cast<std::size_t>(depth);
        if (vtf.size() < dataStart + total) {
            error = "VTF volume data is truncated";
            return false;
        }
        const std::size_t start = vtf.size() - total;
        const std::size_t outSlice = info.compressed ? slice : static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4;
        dds.assign(128 + outSlice * static_cast<std::size_t>(depth), 0);
        constexpr std::uint32_t kCaps = 0x1, kHeight = 0x2, kWidth = 0x4, kPitch = 0x8, kPixelFormat = 0x1000, kLinear = 0x80000;
        std::memcpy(dds.data(), "DDS ", 4);
        put32(dds, 4, 124);
        put32(dds, 8, kCaps | kHeight | kWidth | kPixelFormat | (info.compressed ? kLinear : kPitch));
        put32(dds, 12, static_cast<std::uint32_t>(height * depth));
        put32(dds, 16, static_cast<std::uint32_t>(width));
        put32(dds, 20, static_cast<std::uint32_t>(info.compressed ? total : static_cast<std::size_t>(width) * 4));
        put32(dds, 28, 1);
        put32(dds, 76, 32);
        if (info.compressed) {
            put32(dds, 80, 0x4);
            const char* fourcc = (format == DXT3) ? "DXT3" : (format == DXT5) ? "DXT5" : "DXT1";
            std::memcpy(dds.data() + 84, fourcc, 4);
        } else {
            put32(dds, 80, 0x40 | 0x1);
            put32(dds, 88, 32);
            put32(dds, 92, 0x00FF0000);
            put32(dds, 96, 0x0000FF00);
            put32(dds, 100, 0x000000FF);
            put32(dds, 104, 0xFF000000);
        }
        put32(dds, 108, 0x1000);
        for (int z = 0; z < depth; ++z) {
            const std::uint8_t* src = vtf.data() + start + slice * static_cast<std::size_t>(z);
            std::uint8_t* dst = dds.data() + 128 + outSlice * static_cast<std::size_t>(z);
            if (info.compressed) {
                std::memcpy(dst, src, slice);
            } else if (!to_bgra(format, src, width, height, dst)) {
                error = std::string("VTF format ") + info.formatName + " is not supported";
                return false;
            }
        }
        info.mipCount = 1;
        return true;
    }

    // A file whose small mips are cut short still has a perfectly good top
    // level; keep the longest complete run from mip 0.
    int keptMips = 0;
    for (int mip = 0; mip < mips; ++mip) {
        if (!in_bounds(vtf, static_cast<long long>(mipOffset[static_cast<std::size_t>(mip)]),
                       static_cast<long long>(mipSize[static_cast<std::size_t>(mip)]))) {
            break;
        }
        keptMips = mip + 1;
    }
    info.mipCount = keptMips;

    // -- DDS header ------------------------------------------------------
    constexpr std::uint32_t DDSD_CAPS = 0x1, DDSD_HEIGHT = 0x2, DDSD_WIDTH = 0x4, DDSD_PITCH = 0x8,
                            DDSD_PIXELFORMAT = 0x1000, DDSD_MIPMAPCOUNT = 0x20000, DDSD_LINEARSIZE = 0x80000;
    constexpr std::uint32_t DDPF_ALPHAPIXELS = 0x1, DDPF_FOURCC = 0x4, DDPF_RGB = 0x40;
    constexpr std::uint32_t DDSCAPS_COMPLEX = 0x8, DDSCAPS_TEXTURE = 0x1000, DDSCAPS_MIPMAP = 0x400000;

    std::size_t bodySize = 0;
    for (int mip = 0; mip < keptMips; ++mip) {
        const int mw = std::max(1, width >> mip);
        const int mh = std::max(1, height >> mip);
        bodySize += info.compressed ? mipSize[static_cast<std::size_t>(mip)]
                                    : static_cast<std::size_t>(mw) * static_cast<std::size_t>(mh) * 4;
    }
    dds.assign(128 + bodySize, 0);
    std::memcpy(dds.data(), "DDS ", 4);
    put32(dds, 4, 124);
    put32(dds, 8, DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PIXELFORMAT | DDSD_MIPMAPCOUNT |
                      (info.compressed ? DDSD_LINEARSIZE : DDSD_PITCH));
    put32(dds, 12, static_cast<std::uint32_t>(height));
    put32(dds, 16, static_cast<std::uint32_t>(width));
    put32(dds, 20, static_cast<std::uint32_t>(info.compressed ? mipSize[0] : static_cast<std::size_t>(width) * 4));
    put32(dds, 28, static_cast<std::uint32_t>(keptMips));
    put32(dds, 76, 32);  // pixel format size
    if (info.compressed) {
        put32(dds, 80, DDPF_FOURCC);
        const char* fourcc = (format == DXT3) ? "DXT3" : (format == DXT5) ? "DXT5" : "DXT1";
        std::memcpy(dds.data() + 84, fourcc, 4);
    } else {
        put32(dds, 80, DDPF_RGB | DDPF_ALPHAPIXELS);
        put32(dds, 88, 32);
        put32(dds, 92, 0x00FF0000);
        put32(dds, 96, 0x0000FF00);
        put32(dds, 100, 0x000000FF);
        put32(dds, 104, 0xFF000000);
    }
    put32(dds, 108, DDSCAPS_TEXTURE | (keptMips > 1 ? (DDSCAPS_MIPMAP | DDSCAPS_COMPLEX) : 0));

    std::size_t out = 128;
    for (int mip = 0; mip < keptMips; ++mip) {
        const int mw = std::max(1, width >> mip);
        const int mh = std::max(1, height >> mip);
        const std::uint8_t* src = vtf.data() + mipOffset[static_cast<std::size_t>(mip)];
        if (info.compressed) {
            std::memcpy(dds.data() + out, src, mipSize[static_cast<std::size_t>(mip)]);
            out += mipSize[static_cast<std::size_t>(mip)];
        } else {
            if (!to_bgra(format, src, mw, mh, dds.data() + out)) {
                error = std::string("VTF format ") + info.formatName + " is not supported";
                return false;
            }
            out += static_cast<std::size_t>(mw) * static_cast<std::size_t>(mh) * 4;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// MDL / VVD / VTX

namespace {

constexpr int kVvdVertexSize = 48;
constexpr int kMdlTextureSize = 64;
constexpr int kMdlBodyPartSize = 16;
constexpr int kMdlModelSize = 148;
constexpr int kMdlMeshSize = 116;
constexpr int kVtxVertexSize = 9;

struct VtxIndices {
    // Per MDL mesh (flattened over bodyparts/models in file order): triangles
    // as indices into that mesh's own vertices.
    std::vector<std::vector<std::uint32_t>> meshTriangles;
};

// Walks the VTX for LOD 0 of model 0 of every body part. `stripGroupSize` is
// 25 bytes classically and 33 in CS:GO's v49 files, which added topology
// indices to the header; the caller tries both. Returns false when any offset
// or index is out of range, which is how the wrong guess is detected.
bool walk_vtx(const Bytes& vtx, int stripGroupSize, const std::vector<std::vector<int>>& meshVertexCounts,
              VtxIndices& out, std::string& error)
{
    out.meshTriangles.clear();
    const auto version = get<std::int32_t>(vtx, 0);
    if (version != 7) {
        error = "VTX version " + std::to_string(version) + " is not 7";
        return false;
    }
    const auto bodyPartCount = get<std::int32_t>(vtx, 28);
    const auto bodyPartOffset = get<std::int32_t>(vtx, 32);
    if (bodyPartCount != static_cast<int>(meshVertexCounts.size())) {
        error = "VTX and MDL disagree on the body part count";
        return false;
    }
    for (int bp = 0; bp < bodyPartCount; ++bp) {
        const long long bpPos = bodyPartOffset + bp * 8LL;
        if (!in_bounds(vtx, bpPos, 8)) {
            error = "VTX body part out of range";
            return false;
        }
        const auto modelCount = get<std::int32_t>(vtx, static_cast<std::size_t>(bpPos));
        const auto modelOffset = get<std::int32_t>(vtx, static_cast<std::size_t>(bpPos + 4));
        if (modelCount < 1) {
            continue;  // an empty body part: the MDL side has no meshes either
        }
        const long long modelPos = bpPos + modelOffset;  // model 0
        if (!in_bounds(vtx, modelPos, 8)) {
            error = "VTX model out of range";
            return false;
        }
        const auto lodCount = get<std::int32_t>(vtx, static_cast<std::size_t>(modelPos));
        const auto lodOffset = get<std::int32_t>(vtx, static_cast<std::size_t>(modelPos + 4));
        const std::vector<int>& counts = meshVertexCounts[static_cast<std::size_t>(bp)];
        if (lodCount < 1) {
            for (std::size_t m = 0; m < counts.size(); ++m) {
                out.meshTriangles.emplace_back();
            }
            continue;
        }
        const long long lodPos = modelPos + lodOffset;  // LOD 0
        if (!in_bounds(vtx, lodPos, 12)) {
            error = "VTX LOD out of range";
            return false;
        }
        const auto meshCount = get<std::int32_t>(vtx, static_cast<std::size_t>(lodPos));
        const auto meshOffset = get<std::int32_t>(vtx, static_cast<std::size_t>(lodPos + 4));
        if (meshCount != static_cast<int>(counts.size())) {
            error = "VTX and MDL disagree on a mesh count";
            return false;
        }
        for (int m = 0; m < meshCount; ++m) {
            const long long meshPos = lodPos + meshOffset + m * 9LL;
            if (!in_bounds(vtx, meshPos, 9)) {
                error = "VTX mesh out of range";
                return false;
            }
            const auto groupCount = get<std::int32_t>(vtx, static_cast<std::size_t>(meshPos));
            const auto groupOffset = get<std::int32_t>(vtx, static_cast<std::size_t>(meshPos + 4));
            std::vector<std::uint32_t> triangles;
            const int meshVertices = counts[static_cast<std::size_t>(m)];
            for (int g = 0; g < groupCount; ++g) {
                const long long groupPos = meshPos + groupOffset + static_cast<long long>(g) * stripGroupSize;
                if (!in_bounds(vtx, groupPos, stripGroupSize)) {
                    error = "VTX strip group out of range";
                    return false;
                }
                const auto vertCount = get<std::int32_t>(vtx, static_cast<std::size_t>(groupPos));
                const auto vertOffset = get<std::int32_t>(vtx, static_cast<std::size_t>(groupPos + 4));
                const auto indexCount = get<std::int32_t>(vtx, static_cast<std::size_t>(groupPos + 8));
                const auto indexOffset = get<std::int32_t>(vtx, static_cast<std::size_t>(groupPos + 12));
                if (vertCount < 0 || indexCount < 0 || indexCount % 3 != 0 ||
                    !in_bounds(vtx, groupPos + vertOffset, static_cast<long long>(vertCount) * kVtxVertexSize) ||
                    !in_bounds(vtx, groupPos + indexOffset, static_cast<long long>(indexCount) * 2)) {
                    error = "VTX strip group data out of range";
                    return false;
                }
                std::vector<std::uint16_t> meshVertexIds(static_cast<std::size_t>(vertCount));
                for (int v = 0; v < vertCount; ++v) {
                    const auto id = get<std::uint16_t>(
                        vtx, static_cast<std::size_t>(groupPos + vertOffset + static_cast<long long>(v) * kVtxVertexSize + 4));
                    if (id >= meshVertices) {
                        error = "VTX vertex refers past its mesh";
                        return false;
                    }
                    meshVertexIds[static_cast<std::size_t>(v)] = id;
                }
                // Source's strips are triangle lists in practice (studiomdl has
                // written STRIP_IS_TRILIST for every model since 2004), so the
                // group's index buffer is already the triangle list; the strip
                // headers only partition it for bone state changes.
                for (int i = 0; i < indexCount; ++i) {
                    const auto index = get<std::uint16_t>(
                        vtx, static_cast<std::size_t>(groupPos + indexOffset + static_cast<long long>(i) * 2));
                    if (index >= vertCount) {
                        error = "VTX index out of range";
                        return false;
                    }
                    triangles.push_back(meshVertexIds[index]);
                }
            }
            out.meshTriangles.push_back(std::move(triangles));
        }
    }
    return true;
}

// -- skeleton and the first frame of an animation -----------------------------
//
// Just enough of studio.h to pose a model: the bone table, one frame of one
// animation, and the attachment table. The compressed forms are the engine's
// (Quaternion48/64, Vector48, and the RLE'd mstudioanimvalue_t streams, of
// which only the first value is ever needed here).

constexpr int kMdlBoneSize = 216;
constexpr int kMdlAnimDescSize = 100;
constexpr int kMdlSeqDescSize = 212;
constexpr int kMdlAttachmentSize = 92;

constexpr std::uint8_t STUDIO_ANIM_RAWPOS = 0x01;
constexpr std::uint8_t STUDIO_ANIM_RAWROT = 0x02;
constexpr std::uint8_t STUDIO_ANIM_ANIMPOS = 0x04;
constexpr std::uint8_t STUDIO_ANIM_ANIMROT = 0x08;
constexpr std::uint8_t STUDIO_ANIM_DELTA = 0x10;
constexpr std::uint8_t STUDIO_ANIM_RAWROT2 = 0x20;

struct Mat34 {
    float m[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
};

Mat34 concat(const Mat34& a, const Mat34& b)
{
    Mat34 r;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 4; ++j) {
            r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j] + (j == 3 ? a.m[i][3] : 0.0F);
        }
    }
    return r;
}

// QuaternionMatrix(q, pos): the engine's (x, y, z, w) quaternion to a row-major 3x4.
Mat34 quaternion_matrix(const float q[4], const float pos[3])
{
    Mat34 r;
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    r.m[0][0] = 1.0F - 2.0F * y * y - 2.0F * z * z;
    r.m[1][0] = 2.0F * x * y + 2.0F * w * z;
    r.m[2][0] = 2.0F * x * z - 2.0F * w * y;
    r.m[0][1] = 2.0F * x * y - 2.0F * w * z;
    r.m[1][1] = 1.0F - 2.0F * x * x - 2.0F * z * z;
    r.m[2][1] = 2.0F * y * z + 2.0F * w * x;
    r.m[0][2] = 2.0F * x * z + 2.0F * w * y;
    r.m[1][2] = 2.0F * y * z - 2.0F * w * x;
    r.m[2][2] = 1.0F - 2.0F * x * x - 2.0F * y * y;
    r.m[0][3] = pos[0];
    r.m[1][3] = pos[1];
    r.m[2][3] = pos[2];
    return r;
}

// AngleQuaternion(RadianEuler): the engine's x = roll, y = pitch, z = yaw order.
void angle_quaternion(const float angles[3], float q[4])
{
    const float sy = std::sin(angles[2] * 0.5F), cy = std::cos(angles[2] * 0.5F);
    const float sp = std::sin(angles[1] * 0.5F), cp = std::cos(angles[1] * 0.5F);
    const float sr = std::sin(angles[0] * 0.5F), cr = std::cos(angles[0] * 0.5F);
    q[0] = sr * cp * cy - cr * sp * sy;
    q[1] = cr * sp * cy + sr * cp * sy;
    q[2] = cr * cp * sy - sr * sp * cy;
    q[3] = cr * cp * cy + sr * sp * sy;
}

void quaternion48(const Bytes& data, std::size_t at, float q[4])
{
    const auto x = get<std::uint16_t>(data, at);
    const auto y = get<std::uint16_t>(data, at + 2);
    const auto zw = get<std::uint16_t>(data, at + 4);
    const bool wneg = (zw & 0x8000U) != 0;
    const auto z = static_cast<std::uint16_t>(zw & 0x7FFFU);
    q[0] = (static_cast<int>(x) - 32768) * (1.0F / 32768.0F);
    q[1] = (static_cast<int>(y) - 32768) * (1.0F / 32768.0F);
    q[2] = (static_cast<int>(z) - 16384) * (1.0F / 16384.0F);
    q[3] = std::sqrt(std::max(0.0F, 1.0F - q[0] * q[0] - q[1] * q[1] - q[2] * q[2]));
    if (wneg) q[3] = -q[3];
}

void quaternion64(const Bytes& data, std::size_t at, float q[4])
{
    const auto v = get<std::uint64_t>(data, at);
    const auto x = static_cast<int>(v & 0x1FFFFFU);
    const auto y = static_cast<int>((v >> 21) & 0x1FFFFFU);
    const auto z = static_cast<int>((v >> 42) & 0x1FFFFFU);
    const bool wneg = ((v >> 63) & 1U) != 0;
    q[0] = static_cast<float>((x - 1048576) * (1.0 / 1048576.5));
    q[1] = static_cast<float>((y - 1048576) * (1.0 / 1048576.5));
    q[2] = static_cast<float>((z - 1048576) * (1.0 / 1048576.5));
    q[3] = std::sqrt(std::max(0.0F, 1.0F - q[0] * q[0] - q[1] * q[1] - q[2] * q[2]));
    if (wneg) q[3] = -q[3];
}

// Quaternion48S (CS:GO's "smallest three" packing): three 15-bit elements
// and the index they start at, the largest element rebuilt from the unit
// length. Used by frame animations (STUDIO_FRAME_CONST_ROT2 / ANIM_ROT2).
// The element order was checked against v_pist_223's idle, whose gun bone
// decodes to its own reference rotation.
void quaternion48s(const Bytes& data, std::size_t at, float q[4])
{
    const auto s0 = get<std::uint16_t>(data, at);
    const auto s1 = get<std::uint16_t>(data, at + 2);
    const auto s2 = get<std::uint16_t>(data, at + 4);
    const int offset = ((s0 >> 15) << 1) | (s1 >> 15);
    const bool negative = (s2 >> 15) != 0;
    constexpr float kScale = 1.0F / 23168.0F;
    float small[3] = {(static_cast<int>(s0 & 0x7FFFU) - 16384) * kScale, (static_cast<int>(s1 & 0x7FFFU) - 16384) * kScale,
                      (static_cast<int>(s2 & 0x7FFFU) - 16384) * kScale};
    float sum = 0.0F;
    for (int k = 0; k < 3; ++k) {
        q[(offset + k) % 4] = small[k];
        sum += small[k] * small[k];
    }
    const float largest = std::sqrt(std::max(0.0F, 1.0F - sum));
    q[(offset + 3) % 4] = negative ? -largest : largest;
}

void vector48(const Bytes& data, std::size_t at, float v[3])
{
    for (int k = 0; k < 3; ++k) {
        v[k] = half_to_float(get<std::uint16_t>(data, at + static_cast<std::size_t>(k) * 2));
    }
}

// One frame of an RLE value stream (mstudioanimvalue_t runs of {valid,
// total} then `valid` shorts; past `valid` the last value holds), as the
// engine's ExtractAnimValue reads it.
float anim_value(const Bytes& data, std::size_t stream, int frame)
{
    std::size_t at = stream;
    int k = std::max(0, frame);
    for (int guard = 0; guard < 65536; ++guard) {
        const auto valid = get<std::uint8_t>(data, at);
        const auto total = get<std::uint8_t>(data, at + 1);
        if (total == 0) {
            return 0.0F;
        }
        if (total > k) {
            if (valid == 0) {
                return 0.0F;
            }
            const int index = valid > k ? k + 1 : valid;
            return static_cast<float>(get<std::int16_t>(data, at + static_cast<std::size_t>(index) * 2));
        }
        k -= total;
        at += static_cast<std::size_t>(valid + 1) * 2;
    }
    return 0.0F;
}

// One frame of an mstudioanim_valueptr_t: three RLE streams, one per axis.
// An absent stream (offset 0) is the value 0.
void anim_values(const Bytes& data, std::size_t at, const float scale[3], float out[3], int frame)
{
    for (int k = 0; k < 3; ++k) {
        const auto offset = get<std::int16_t>(data, at + static_cast<std::size_t>(k) * 2);
        out[k] = 0.0F;
        if (offset == 0) {
            continue;
        }
        out[k] = anim_value(data, at + static_cast<std::size_t>(offset), frame) * scale[k];
    }
}

struct Bone {
    std::string name;
    int parent = -1;
    float pos[3] = {0, 0, 0};
    float quat[4] = {0, 0, 0, 1};
    float rot[3] = {0, 0, 0};
    float posScale[3] = {0, 0, 0};
    float rotScale[3] = {0, 0, 0};
    Mat34 poseToBone;
};

// Reads the bones of a model.
bool read_bones(const Bytes& mdl, std::vector<Bone>& bones, std::string& error)
{
    const auto count = get<std::int32_t>(mdl, 156);
    const auto offset = get<std::int32_t>(mdl, 160);
    if (count < 0 || count > 1024 || !in_bounds(mdl, offset, count * static_cast<long long>(kMdlBoneSize))) {
        error = "MDL bone table out of range";
        return false;
    }
    bones.resize(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        const std::size_t at = static_cast<std::size_t>(offset) + static_cast<std::size_t>(i) * kMdlBoneSize;
        Bone& bone = bones[static_cast<std::size_t>(i)];
        bone.name = read_cstring(mdl, static_cast<long long>(at) + get<std::int32_t>(mdl, at));
        bone.parent = get<std::int32_t>(mdl, at + 4);
        if (bone.parent >= i) {
            error = "MDL bone " + std::to_string(i) + " has a parent after it";
            return false;
        }
        for (int k = 0; k < 3; ++k) {
            bone.pos[k] = get<float>(mdl, at + 32 + static_cast<std::size_t>(k) * 4);
            bone.rot[k] = get<float>(mdl, at + 60 + static_cast<std::size_t>(k) * 4);
            bone.posScale[k] = get<float>(mdl, at + 72 + static_cast<std::size_t>(k) * 4);
            bone.rotScale[k] = get<float>(mdl, at + 84 + static_cast<std::size_t>(k) * 4);
        }
        for (int k = 0; k < 4; ++k) {
            bone.quat[k] = get<float>(mdl, at + 44 + static_cast<std::size_t>(k) * 4);
        }
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) {
                bone.poseToBone.m[r][c] = get<float>(mdl, at + 96 + static_cast<std::size_t>(r * 4 + c) * 4);
            }
        }
    }
    return true;
}

// The first frame of the first sequence's animation as one local transform
// per bone (the reference pose for bones the animation leaves alone). False
// when the model has no usable animation, with `why` saying what was missing.
// Every sequence's label and activity name (mstudioseqdesc_t: szlabelindex
// at 4, szactivitynameindex at 8, both from the descriptor's own start).
std::vector<std::pair<std::string, std::string>> sequence_names(const Bytes& mdl)
{
    std::vector<std::pair<std::string, std::string>> names;
    const auto seqCount = get<std::int32_t>(mdl, 188);
    const auto seqOffset = get<std::int32_t>(mdl, 192);
    if (seqCount <= 0 || seqCount > 4096 || !in_bounds(mdl, seqOffset, seqCount * static_cast<long long>(kMdlSeqDescSize))) {
        return names;
    }
    for (int i = 0; i < seqCount; ++i) {
        const long long at = seqOffset + static_cast<long long>(i) * kMdlSeqDescSize;
        const std::string label = read_cstring(mdl, at + get<std::int32_t>(mdl, static_cast<std::size_t>(at + 4)), 128);
        const std::string activity = read_cstring(mdl, at + get<std::int32_t>(mdl, static_cast<std::size_t>(at + 8)), 128);
        names.emplace_back(label, activity);
    }
    return names;
}

// One frame of one sequence as a local transform per bone (the reference
// pose for bones the animation leaves alone). False when the model has no
// usable animation, with `why` saying what was missing. (It began as frame 0
// only, for the glove icons -- hence the name.)
bool first_frame(const Bytes& mdl, const Bytes* ani, const std::vector<Bone>& bones, std::vector<Mat34>& local, std::string& why,
                 int sequence = 0, int frame = 0)
{
    const auto animCount = get<std::int32_t>(mdl, 180);
    const auto animOffset = get<std::int32_t>(mdl, 184);
    const auto seqCount = get<std::int32_t>(mdl, 188);
    const auto seqOffset = get<std::int32_t>(mdl, 192);
    if (animCount <= 0 || !in_bounds(mdl, animOffset, animCount * static_cast<long long>(kMdlAnimDescSize))) {
        why = "the model has no animations";
        return false;
    }
    // The sequence's first blend names the animation; without sequences, animation 0.
    if (sequence < 0 || sequence >= seqCount) {
        sequence = 0;
    }
    int animIndex = 0;
    if (seqCount > 0 && in_bounds(mdl, seqOffset + static_cast<long long>(sequence) * kMdlSeqDescSize, kMdlSeqDescSize)) {
        const std::size_t seq = static_cast<std::size_t>(seqOffset) + static_cast<std::size_t>(sequence) * kMdlSeqDescSize;
        const auto animIndexIndex = get<std::int32_t>(mdl, seq + 60);
        animIndex = get<std::int16_t>(mdl, seq + static_cast<std::size_t>(animIndexIndex));
    }
    if (animIndex < 0 || animIndex >= animCount) {
        animIndex = 0;
    }
    const std::size_t desc = static_cast<std::size_t>(animOffset) + static_cast<std::size_t>(animIndex) * kMdlAnimDescSize;
    const auto animBlock = get<std::int32_t>(mdl, desc + 52);
    const auto animDataIndex = get<std::int32_t>(mdl, desc + 56);
    const auto sectionFrames = get<std::int32_t>(mdl, desc + 84);
    const auto frameCount = std::max(1, get<std::int32_t>(mdl, desc + 16));
    frame = std::clamp(frame, 0, frameCount - 1);
    int localFrame = frame;
    const Bytes* data = &mdl;
    long long start = static_cast<long long>(desc) + animDataIndex;
    if (sectionFrames > 0) {
        // Sectioned animations: {animblock, animindex} per section of
        // `sectionFrames` frames; on a long one the very last frame is a
        // section of its own (mstudioanimdesc_t::pAnim).
        int sectionNumber = frame / sectionFrames;
        if (frameCount > sectionFrames && frame == frameCount - 1) {
            sectionNumber = frameCount / sectionFrames + 1;
            localFrame = 0;
        } else {
            localFrame = frame - sectionNumber * sectionFrames;
        }
        const auto sectionIndex = get<std::int32_t>(mdl, desc + 80);
        const std::size_t section = desc + static_cast<std::size_t>(sectionIndex) + static_cast<std::size_t>(sectionNumber) * 8;
        const auto sectionBlock = get<std::int32_t>(mdl, section);
        const auto sectionData = get<std::int32_t>(mdl, section + 4);
        if (sectionBlock == 0) {
            start = static_cast<long long>(desc) + sectionData;
        } else {
            if (!ani) {
                why = "the animation lives in a .ani file the model does not have";
                return false;
            }
            const auto blockOffset = get<std::int32_t>(mdl, 356);
            const auto blockStart = get<std::int32_t>(mdl, static_cast<std::size_t>(blockOffset) + static_cast<std::size_t>(sectionBlock) * 8);
            data = ani;
            start = static_cast<long long>(blockStart) + sectionData;
        }
    } else if (animBlock != 0) {
        if (!ani) {
            why = "the animation lives in a .ani file the model does not have";
            return false;
        }
        const auto blockCount = get<std::int32_t>(mdl, 352);
        const auto blockOffset = get<std::int32_t>(mdl, 356);
        if (animBlock < 0 || animBlock >= blockCount || !in_bounds(mdl, blockOffset + animBlock * 8LL, 8)) {
            why = "the animation's block is out of range";
            return false;
        }
        const auto blockStart = get<std::int32_t>(mdl, static_cast<std::size_t>(blockOffset) + static_cast<std::size_t>(animBlock) * 8);
        data = ani;
        start = static_cast<long long>(blockStart) + animDataIndex;
    }

    local.resize(bones.size());
    for (std::size_t i = 0; i < bones.size(); ++i) {
        local[i] = quaternion_matrix(bones[i].quat, bones[i].pos);
    }
    const auto animFlags = get<std::int32_t>(mdl, desc + 12);
    if (animFlags & 0x20) {
        return true;  // STUDIO_ALLZEROS: no data, the reference pose
    }
    if (animFlags & 0x40) {
        // STUDIO_FRAMEANIM (CS:GO's viewmodels): mstudio_frame_anim_t --
        // {constantsoffset, frameoffset, framelength, unused[3]}, then one
        // flag byte per bone. Each bone reads its rotation, then its
        // position, from the constants (the same every frame) or from the
        // frame's own record, advancing a cursor in each.
        if (!in_bounds(*data, start, 24 + static_cast<long long>(bones.size()))) {
            why = "the frame animation runs past the end of the file";
            return false;
        }
        const std::size_t base = static_cast<std::size_t>(start);
        std::size_t constant = base + static_cast<std::size_t>(get<std::int32_t>(*data, base));
        std::size_t frameData = base + static_cast<std::size_t>(get<std::int32_t>(*data, base + 4)) +
                            static_cast<std::size_t>(localFrame) * static_cast<std::size_t>(std::max(0, get<std::int32_t>(*data, base + 8)));
        const bool delta = (animFlags & 0x04) != 0;
        for (std::size_t i = 0; i < bones.size(); ++i) {
            const auto flags = get<std::uint8_t>(*data, base + 24 + i);
            if (flags == 0) {
                continue;
            }
            const Bone& bone = bones[i];
            float q[4] = {bone.quat[0], bone.quat[1], bone.quat[2], bone.quat[3]};
            float pos[3] = {bone.pos[0], bone.pos[1], bone.pos[2]};
            if (delta) {
                q[0] = q[1] = q[2] = 0.0F; q[3] = 1.0F;
                pos[0] = pos[1] = pos[2] = 0.0F;
            }
            if (flags & 0x40) {         // STUDIO_FRAME_CONST_ROT2: Quaternion48S, constants
                quaternion48s(*data, constant, q);
                constant += 6;
            } else if (flags & 0x02) {  // STUDIO_FRAME_RAWROT: Quaternion48, constants
                quaternion48(*data, constant, q);
                constant += 6;
            } else if (flags & 0x80) {  // STUDIO_FRAME_ANIM_ROT2: Quaternion48S, frame
                quaternion48s(*data, frameData, q);
                frameData += 6;
            } else if (flags & 0x08) {  // STUDIO_FRAME_ANIMROT: Quaternion48, frame
                quaternion48(*data, frameData, q);
                frameData += 6;
            }
            if (flags & 0x20) {         // STUDIO_FRAME_CONST_POS2: Vector48, constants
                vector48(*data, constant, pos);
                constant += 6;
            } else if (flags & 0x01) {  // STUDIO_FRAME_RAWPOS: Vector48, constants
                vector48(*data, constant, pos);
                constant += 6;
            } else if (flags & 0x04) {  // STUDIO_FRAME_ANIMPOS: Vector48, frame
                vector48(*data, frameData, pos);
                frameData += 6;
            } else if (flags & 0x10) {  // STUDIO_FRAME_FULLANIMPOS: Vector, frame
                for (int k = 0; k < 3; ++k) pos[k] = get<float>(*data, frameData + static_cast<std::size_t>(k) * 4);
                frameData += 12;
            }
            local[i] = quaternion_matrix(q, pos);
        }
        return true;
    }
    // The chain of mstudioanim_t: {byte bone; byte flags; short nextoffset}
    // then rotation (Quaternion64 / Quaternion48 / value pointers) and
    // position (Vector48 / value pointers), as pQuat64/pQuat48/pRotV/pPos/pPosV lay them out.
    long long at = start;
    for (int guard = 0; guard < 4096; ++guard) {
        if (!in_bounds(*data, at, 4)) {
            why = "the animation data runs past the end of the file";
            return false;
        }
        const auto boneIndex = get<std::uint8_t>(*data, static_cast<std::size_t>(at));
        const auto flags = get<std::uint8_t>(*data, static_cast<std::size_t>(at) + 1);
        const auto next = get<std::int16_t>(*data, static_cast<std::size_t>(at) + 2);
        if (boneIndex < bones.size()) {
            const Bone& bone = bones[boneIndex];
            const std::size_t payload = static_cast<std::size_t>(at) + 4;
            float q[4] = {bone.quat[0], bone.quat[1], bone.quat[2], bone.quat[3]};
            float pos[3] = {bone.pos[0], bone.pos[1], bone.pos[2]};
            const bool delta = (flags & STUDIO_ANIM_DELTA) != 0;
            if (delta) {
                q[0] = q[1] = q[2] = 0.0F; q[3] = 1.0F;
                pos[0] = pos[1] = pos[2] = 0.0F;
            }
            std::size_t rotSize = 0;
            if (flags & STUDIO_ANIM_RAWROT2) {
                quaternion64(*data, payload, q);
                rotSize = 8;
            } else if (flags & STUDIO_ANIM_RAWROT) {
                quaternion48(*data, payload, q);
                rotSize = 6;
            } else if (flags & STUDIO_ANIM_ANIMROT) {
                float angles[3];
                anim_values(*data, payload, bone.rotScale, angles, localFrame);
                if (!delta) {
                    for (int k = 0; k < 3; ++k) angles[k] += bone.rot[k];
                }
                angle_quaternion(angles, q);
                rotSize = 6;
            }
            if (flags & STUDIO_ANIM_RAWPOS) {
                // pPos(): after a raw quaternion only (value pointers sit elsewhere)
                const std::size_t posAt = payload + ((flags & STUDIO_ANIM_RAWROT) ? 6 : 0) + ((flags & STUDIO_ANIM_RAWROT2) ? 8 : 0);
                vector48(*data, posAt, pos);
            } else if (flags & STUDIO_ANIM_ANIMPOS) {
                // pPosV(): after the rotation value pointers, if any
                const std::size_t posAt = payload + ((flags & STUDIO_ANIM_ANIMROT) ? 6 : 0);
                float offset[3];
                anim_values(*data, posAt, bone.posScale, offset, localFrame);
                for (int k = 0; k < 3; ++k) pos[k] = (delta ? 0.0F : bone.pos[k]) + offset[k];
            }
            (void)rotSize;
            local[boneIndex] = quaternion_matrix(q, pos);
        }
        if (next == 0) {
            break;
        }
        at += next;
    }
    return true;
}

// Reads the places on a model where things are attached.
bool read_attachments(const Bytes& mdl, const std::vector<Mat34>& boneToWorld, std::vector<Attachment>& out)
{
    const auto count = get<std::int32_t>(mdl, 240);
    const auto offset = get<std::int32_t>(mdl, 244);
    if (count <= 0 || count > 1024 || !in_bounds(mdl, offset, count * static_cast<long long>(kMdlAttachmentSize))) {
        return false;
    }
    for (int i = 0; i < count; ++i) {
        const std::size_t at = static_cast<std::size_t>(offset) + static_cast<std::size_t>(i) * kMdlAttachmentSize;
        Attachment attachment;
        attachment.name = read_cstring(mdl, static_cast<long long>(at) + get<std::int32_t>(mdl, at));
        const auto bone = get<std::int32_t>(mdl, at + 8);
        Mat34 localMatrix;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) {
                localMatrix.m[r][c] = get<float>(mdl, at + 12 + static_cast<std::size_t>(r * 4 + c) * 4);
            }
        }
        const Mat34 world = bone >= 0 && static_cast<std::size_t>(bone) < boneToWorld.size()
                                ? concat(boneToWorld[static_cast<std::size_t>(bone)], localMatrix)
                                : localMatrix;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) {
                attachment.matrix[r * 4 + c] = world.m[r][c];
            }
        }
        out.push_back(std::move(attachment));
    }
    return true;
}

}  // namespace

bool load_studio_model(const Bytes& mdl, const Bytes& vvd, const Bytes& vtx, StudioModel& out, std::string& error,
                       bool poseFirstSequence, const Bytes* ani)
{
    PoseRequest pose;
    pose.pose = poseFirstSequence;
    return load_studio_model(mdl, vvd, vtx, out, error, pose, ani);
}

// LOD 0 of the first model in every body part with skin family 0's materials. In
// the reference pose by default -- enough to show a weapon, and what the game's
// own icons use for one.
bool load_studio_model(const Bytes& mdl, const Bytes& vvd, const Bytes& vtx, StudioModel& out, std::string& error,
                       const PoseRequest& poseRequest, const Bytes* ani)
{
    const bool poseFirstSequence = poseRequest.pose;
    out = StudioModel{};
    if (mdl.size() < 408 || std::memcmp(mdl.data(), "IDST", 4) != 0) {
        error = "not an MDL file";
        return false;
    }
    out.version = get<std::int32_t>(mdl, 4);
    if (out.version < 44 || out.version > 49) {
        error = "MDL version " + std::to_string(out.version) + " is not supported";
        return false;
    }
    const auto checksum = get<std::int32_t>(mdl, 8);
    out.name = read_cstring(mdl, 12, 64);

    const auto textureCount = get<std::int32_t>(mdl, 204);
    const auto textureOffset = get<std::int32_t>(mdl, 208);
    const auto cdCount = get<std::int32_t>(mdl, 212);
    const auto cdOffset = get<std::int32_t>(mdl, 216);
    const auto skinRefCount = get<std::int32_t>(mdl, 220);
    const auto skinFamilyCount = get<std::int32_t>(mdl, 224);
    const auto skinOffset = get<std::int32_t>(mdl, 228);
    const auto bodyPartCount = get<std::int32_t>(mdl, 232);
    const auto bodyPartOffset = get<std::int32_t>(mdl, 236);

    if (textureCount < 0 || textureCount > 1024 || !in_bounds(mdl, textureOffset, textureCount * 64LL)) {
        error = "MDL texture table out of range";
        return false;
    }
    for (int i = 0; i < textureCount; ++i) {
        const long long at = textureOffset + static_cast<long long>(i) * kMdlTextureSize;
        out.materials.push_back(normalize_path(read_cstring(mdl, at + get<std::int32_t>(mdl, static_cast<std::size_t>(at)))));
    }
    if (cdCount < 0 || cdCount > 256 || !in_bounds(mdl, cdOffset, cdCount * 4LL)) {
        error = "MDL material folder table out of range";
        return false;
    }
    for (int i = 0; i < cdCount; ++i) {
        std::string dir = normalize_path(read_cstring(mdl, get<std::int32_t>(mdl, static_cast<std::size_t>(cdOffset + i * 4LL))));
        if (!dir.empty() && dir.back() != '/') {
            dir.push_back('/');
        }
        out.materialDirs.push_back(dir);
    }
    // Skin family 0: skin reference -> texture index.
    std::vector<int> skin(static_cast<std::size_t>(std::max(0, skinRefCount)));
    for (int r = 0; r < skinRefCount; ++r) {
        skin[static_cast<std::size_t>(r)] = r;
        if (skinFamilyCount > 0 && in_bounds(mdl, skinOffset + r * 2LL, 2)) {
            skin[static_cast<std::size_t>(r)] = get<std::int16_t>(mdl, static_cast<std::size_t>(skinOffset + r * 2LL));
        }
    }

    // -- VVD ---------------------------------------------------------------
    if (vvd.size() < 64 || std::memcmp(vvd.data(), "IDSV", 4) != 0) {
        error = "not a VVD file";
        return false;
    }
    if (get<std::int32_t>(vvd, 8) != checksum) {
        error = "the VVD does not belong to this MDL (checksum mismatch)";
        return false;
    }
    const auto lod0Vertices = get<std::int32_t>(vvd, 16);
    const auto fixupCount = get<std::int32_t>(vvd, 48);
    const auto fixupOffset = get<std::int32_t>(vvd, 52);
    const auto vertexOffset = get<std::int32_t>(vvd, 56);
    if (lod0Vertices <= 0 || !in_bounds(vvd, vertexOffset, static_cast<long long>(lod0Vertices) * kVvdVertexSize)) {
        error = "VVD vertex data out of range";
        return false;
    }
    // LOD 0's vertex list: the raw array, or the fixup table's runs of it.
    std::vector<int> vertexSource;
    vertexSource.reserve(static_cast<std::size_t>(lod0Vertices));
    if (fixupCount > 0) {
        if (!in_bounds(vvd, fixupOffset, fixupCount * 12LL)) {
            error = "VVD fixup table out of range";
            return false;
        }
        const long long totalVertices = (static_cast<long long>(vvd.size()) - vertexOffset) / kVvdVertexSize;
        for (int f = 0; f < fixupCount; ++f) {
            const long long at = fixupOffset + f * 12LL;
            const auto lod = get<std::int32_t>(vvd, static_cast<std::size_t>(at));
            const auto source = get<std::int32_t>(vvd, static_cast<std::size_t>(at + 4));
            const auto count = get<std::int32_t>(vvd, static_cast<std::size_t>(at + 8));
            if (lod < 0) {
                continue;
            }
            if (source < 0 || count < 0 || source + static_cast<long long>(count) > totalVertices) {
                error = "VVD fixup out of range";
                return false;
            }
            for (int v = 0; v < count; ++v) {
                vertexSource.push_back(source + v);
            }
        }
    } else {
        for (int v = 0; v < lod0Vertices; ++v) {
            vertexSource.push_back(v);
        }
    }
    // -- skeleton ----------------------------------------------------------
    // The bones are always read (the attachments hang off them); the
    // vertices are only re-skinned when a pose was asked for.
    std::vector<Bone> bones;
    if (!read_bones(mdl, bones, error)) {
        return false;
    }
    out.boneCount = static_cast<int>(bones.size());
    std::vector<Mat34> local(bones.size());
    for (std::size_t i = 0; i < bones.size(); ++i) {
        local[i] = quaternion_matrix(bones[i].quat, bones[i].pos);
    }
    // The sequences: the model's own, or -- when it has none and the caller
    // handed over its $includemodel (the knives keep every animation in
    // v_knife_x_anim.mdl) -- that model's, its bones matched by name.
    const bool fromInclude = poseRequest.animationMdl != nullptr && get<std::int32_t>(mdl, 188) <= 0;
    const Bytes& animMdl = fromInclude ? *poseRequest.animationMdl : mdl;
    const Bytes* animAni = fromInclude ? poseRequest.animationAni : ani;
    const auto names = sequence_names(animMdl);
    for (const auto& [label, activity] : names) {
        out.sequences.push_back(activity.empty() ? label : label + " (" + activity + ")");
    }
    if (poseFirstSequence && !bones.empty()) {
        // The first wanted sequence the model has, by activity or label.
        int sequence = -1;
        for (const std::string& wanted : poseRequest.sequences) {
            for (std::size_t i = 0; i < names.size() && sequence < 0; ++i) {
                if (ieq(names[i].first, wanted) || ieq(names[i].second, wanted)) {
                    sequence = static_cast<int>(i);
                }
            }
            if (sequence >= 0) {
                break;
            }
        }
        if (sequence < 0 && !poseRequest.sequences.empty()) {
            out.poseNote = "none of the wanted sequences is in the model; used its first";
        }
        if (sequence < 0) {
            sequence = 0;
        }
        std::string why;
        bool framed = false;
        if (fromInclude) {
            std::vector<Bone> animBones;
            std::vector<Mat34> animLocal;
            if (read_bones(animMdl, animBones, why) && first_frame(animMdl, animAni, animBones, animLocal, why, sequence)) {
                for (std::size_t i = 0; i < bones.size(); ++i) {
                    for (std::size_t j = 0; j < animBones.size(); ++j) {
                        if (ieq(animBones[j].name, bones[i].name)) {
                            local[i] = animLocal[j];
                            break;
                        }
                    }
                }
                framed = true;
            }
        } else {
            framed = first_frame(mdl, ani, bones, local, why, sequence);
        }
        if (framed) {
            out.posed = true;
            if (static_cast<std::size_t>(sequence) < out.sequences.size()) {
                out.poseSequence = out.sequences[static_cast<std::size_t>(sequence)];
            }
        } else {
            out.poseNote = why;
        }
        // (otherwise the reference pose stands; the caller can see `posed`)
    }
    std::vector<Mat34> boneToWorld(bones.size());
    // Bone-merge: a matched bone takes the parent model's matrix outright.
    std::vector<const Attachment*> merged(bones.size(), nullptr);
    if (poseRequest.mergeOnto) {
        for (std::size_t i = 0; i < bones.size(); ++i) {
            for (const Attachment& parentBone : *poseRequest.mergeOnto) {
                if (ieq(parentBone.name, bones[i].name)) {
                    merged[i] = &parentBone;
                    ++out.mergedBones;
                    break;
                }
            }
        }
        if (out.mergedBones > 0) {
            out.posed = true;
        } else {
            out.poseNote = "no bone of this model matches the model it is merged onto";
        }
    }
    for (std::size_t i = 0; i < bones.size(); ++i) {
        if (merged[i]) {
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 4; ++c) {
                    boneToWorld[i].m[r][c] = merged[i]->matrix[r * 4 + c];
                }
            }
            continue;
        }
        boneToWorld[i] = bones[i].parent < 0 ? local[i] : concat(boneToWorld[static_cast<std::size_t>(bones[i].parent)], local[i]);
    }
    // Per bone, bind space -> posed model space.
    std::vector<Mat34> skinning(bones.size());
    for (std::size_t i = 0; i < bones.size(); ++i) {
        skinning[i] = concat(boneToWorld[i], bones[i].poseToBone);
    }
    read_attachments(mdl, boneToWorld, out.attachments);
    out.skinning.reserve(bones.size());
    for (std::size_t i = 0; i < bones.size(); ++i) {
        Attachment skin;
        skin.name = bones[i].name;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) {
                skin.matrix[r * 4 + c] = skinning[i].m[r][c];
            }
        }
        out.skinning.push_back(std::move(skin));
    }
    out.bones.reserve(bones.size());
    for (std::size_t i = 0; i < bones.size(); ++i) {
        Attachment bone;
        bone.name = bones[i].name;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) {
                bone.matrix[r * 4 + c] = boneToWorld[i].m[r][c];
            }
        }
        out.bones.push_back(std::move(bone));
    }

    out.vertices.reserve(vertexSource.size() * 8);
    std::vector<float> boneWeight(bones.size(), 0.0F);
    if (poseRequest.keepSkin) {
        out.skin.reserve(vertexSource.size() * 12);
    }
    for (int source : vertexSource) {
        const std::size_t at = static_cast<std::size_t>(vertexOffset) + static_cast<std::size_t>(source) * kVvdVertexSize;
        float v[8];
        for (int k = 0; k < 8; ++k) {
            v[k] = get<float>(vvd, at + 16 + static_cast<std::size_t>(k) * 4);
        }
        {
            // The bind pose and the weights, for a viewer that animates the
            // mesh itself; and which bone carries the most of it.
            const int boneCount = std::min<int>(3, get<std::uint8_t>(vvd, at + 15));
            float weights[3] = {0, 0, 0};
            float indices[3] = {0, 0, 0};
            float total = 0.0F;
            for (int b = 0; b < boneCount; ++b) {
                const float weight = get<float>(vvd, at + static_cast<std::size_t>(b) * 4);
                const auto boneIndex = get<std::uint8_t>(vvd, at + 12 + static_cast<std::size_t>(b));
                if (boneIndex >= bones.size() || weight <= 0.0F) {
                    continue;
                }
                weights[b] = weight;
                indices[b] = static_cast<float>(boneIndex);
                total += weight;
                boneWeight[boneIndex] += weight;
            }
            if (poseRequest.keepSkin) {
                for (int k = 0; k < 6; ++k) {
                    out.skin.push_back(v[k]);
                }
                for (int b = 0; b < 3; ++b) {
                    out.skin.push_back(total > 0.0F ? weights[b] / total : (b == 0 ? 1.0F : 0.0F));
                }
                for (int b = 0; b < 3; ++b) {
                    out.skin.push_back(indices[b]);
                }
            }
        }
        if (out.posed) {
            // mstudioboneweight_t: float weight[3]; byte bone[3]; byte numbones.
            const int boneCount = std::min<int>(3, get<std::uint8_t>(vvd, at + 15));
            float p[3] = {0, 0, 0};
            float n[3] = {0, 0, 0};
            float total = 0.0F;
            for (int b = 0; b < boneCount; ++b) {
                const float weight = get<float>(vvd, at + static_cast<std::size_t>(b) * 4);
                const auto boneIndex = get<std::uint8_t>(vvd, at + 12 + static_cast<std::size_t>(b));
                if (boneIndex >= skinning.size() || weight <= 0.0F) {
                    continue;
                }
                const Mat34& m = skinning[boneIndex];
                for (int r = 0; r < 3; ++r) {
                    p[r] += weight * (m.m[r][0] * v[0] + m.m[r][1] * v[1] + m.m[r][2] * v[2] + m.m[r][3]);
                    n[r] += weight * (m.m[r][0] * v[3] + m.m[r][1] * v[4] + m.m[r][2] * v[5]);
                }
                total += weight;
            }
            if (total > 0.0F) {
                const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                for (int r = 0; r < 3; ++r) {
                    v[r] = p[r] / total;
                    v[3 + r] = length > 0.0F ? n[r] / length : n[r];
                }
            }
        }
        for (int k = 0; k < 8; ++k) {
            out.vertices.push_back(v[k]);
        }
    }

    if (!bones.empty()) {
        const auto heaviest = std::max_element(boneWeight.begin(), boneWeight.end());
        out.dominantBone = bones[static_cast<std::size_t>(heaviest - boneWeight.begin())].name;
    }

    // -- MDL body parts / models / meshes ------------------------------------
    struct MdlMesh {
        int material;
        int firstVertex;  // into out.vertices (vertex units)
        int vertexCount;
    };
    std::vector<std::vector<int>> meshVertexCounts;
    std::vector<MdlMesh> meshes;
    if (bodyPartCount < 0 || bodyPartCount > 64 || !in_bounds(mdl, bodyPartOffset, bodyPartCount * 16LL)) {
        error = "MDL body part table out of range";
        return false;
    }
    for (int bp = 0; bp < bodyPartCount; ++bp) {
        const long long bpPos = bodyPartOffset + static_cast<long long>(bp) * kMdlBodyPartSize;
        const auto modelCount = get<std::int32_t>(mdl, static_cast<std::size_t>(bpPos + 4));
        const auto modelOffset = get<std::int32_t>(mdl, static_cast<std::size_t>(bpPos + 12));
        std::vector<int> counts;
        if (modelCount >= 1) {
            const long long modelPos = bpPos + modelOffset;
            if (!in_bounds(mdl, modelPos, kMdlModelSize)) {
                error = "MDL model out of range";
                return false;
            }
            const auto meshCount = get<std::int32_t>(mdl, static_cast<std::size_t>(modelPos + 72));
            const auto meshOffset = get<std::int32_t>(mdl, static_cast<std::size_t>(modelPos + 76));
            const auto modelVertexIndex = get<std::int32_t>(mdl, static_cast<std::size_t>(modelPos + 84));
            if (meshCount < 0 || meshCount > 1024 || !in_bounds(mdl, modelPos + meshOffset, meshCount * static_cast<long long>(kMdlMeshSize))) {
                error = "MDL mesh table out of range";
                return false;
            }
            const int modelFirst = modelVertexIndex / kVvdVertexSize;
            for (int m = 0; m < meshCount; ++m) {
                const long long meshPos = modelPos + meshOffset + static_cast<long long>(m) * kMdlMeshSize;
                MdlMesh mesh{};
                mesh.material = get<std::int32_t>(mdl, static_cast<std::size_t>(meshPos));
                mesh.vertexCount = get<std::int32_t>(mdl, static_cast<std::size_t>(meshPos + 8));
                mesh.firstVertex = modelFirst + get<std::int32_t>(mdl, static_cast<std::size_t>(meshPos + 12));
                if (mesh.vertexCount < 0 || mesh.firstVertex < 0 ||
                    static_cast<std::size_t>(mesh.firstVertex) + static_cast<std::size_t>(mesh.vertexCount) > out.vertex_count()) {
                    error = "MDL mesh vertices run past the VVD";
                    return false;
                }
                if (mesh.material >= 0 && static_cast<std::size_t>(mesh.material) < skin.size()) {
                    mesh.material = skin[static_cast<std::size_t>(mesh.material)];
                }
                if (mesh.material < 0 || mesh.material >= textureCount) {
                    mesh.material = 0;
                }
                counts.push_back(mesh.vertexCount);
                meshes.push_back(mesh);
            }
        }
        meshVertexCounts.push_back(std::move(counts));
    }

    // -- VTX ---------------------------------------------------------------
    if (vtx.size() < 36 || get<std::int32_t>(vtx, 16) != checksum) {
        error = "the VTX does not belong to this MDL (checksum mismatch)";
        return false;
    }
    VtxIndices walked;
    std::string vtxError;
    bool ok = false;
    // CS:GO's v49 models carry the extra topology fields; older ones do not.
    const int first = out.version >= 49 ? 33 : 25;
    const int second = out.version >= 49 ? 25 : 33;
    ok = walk_vtx(vtx, first, meshVertexCounts, walked, vtxError);
    if (!ok) {
        std::string ignored;
        ok = walk_vtx(vtx, second, meshVertexCounts, walked, ignored);
    }
    if (!ok) {
        error = vtxError;
        return false;
    }

    for (std::size_t m = 0; m < meshes.size() && m < walked.meshTriangles.size(); ++m) {
        const auto& triangles = walked.meshTriangles[m];
        if (triangles.empty()) {
            continue;
        }
        MeshPart part;
        part.material = meshes[m].material;
        part.firstIndex = static_cast<std::uint32_t>(out.indices.size());
        for (std::size_t i = 0; i + 2 < triangles.size(); i += 3) {
            const auto base = static_cast<std::uint32_t>(meshes[m].firstVertex);
            // Source faces are clockwise; WebGL's front face is counter-clockwise.
            out.indices.push_back(base + triangles[i]);
            out.indices.push_back(base + triangles[i + 2]);
            out.indices.push_back(base + triangles[i + 1]);
        }
        part.indexCount = static_cast<std::uint32_t>(out.indices.size()) - part.firstIndex;
        // Merge with the previous part when it continues the same material.
        if (!out.parts.empty() && out.parts.back().material == part.material &&
            out.parts.back().firstIndex + out.parts.back().indexCount == part.firstIndex) {
            out.parts.back().indexCount += part.indexCount;
        } else {
            out.parts.push_back(part);
        }
    }
    if (out.indices.empty()) {
        error = "the model has no triangles at LOD 0";
        return false;
    }

    // Bounds over the vertices actually drawn.
    bool firstVertex = true;
    for (const std::uint32_t index : out.indices) {
        const float* p = &out.vertices[static_cast<std::size_t>(index) * 8];
        for (int k = 0; k < 3; ++k) {
            if (firstVertex || p[k] < out.boundsMin[k]) out.boundsMin[k] = p[k];
            if (firstVertex || p[k] > out.boundsMax[k]) out.boundsMax[k] = p[k];
        }
        firstVertex = false;
    }
    return true;
}

namespace {

Mat34 mat_from(const float* m)
{
    Mat34 out;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c) {
            out.m[r][c] = m[r * 4 + c];
        }
    }
    return out;
}

void mat_append(std::vector<float>& out, const Mat34& m)
{
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c) {
            out.push_back(m.m[r][c]);
        }
    }
}

int find_sequence(const std::vector<std::pair<std::string, std::string>>& names, const std::vector<std::string>& wanted)
{
    for (const std::string& want : wanted) {
        for (std::size_t i = 0; i < names.size(); ++i) {
            if (ieq(names[i].first, want) || ieq(names[i].second, want)) {
                return static_cast<int>(i);
            }
        }
    }
    return -1;
}

}  // namespace

// Every frame (up to `maxFrames`) of the first of `wanted` -- matched on
// activity or label, as PoseRequest::sequences -- that the model has, or that
// its include has when it has no sequences of its own (`animationMdl` /
// `animationAni`, as PoseRequest).
bool sequence_frames(const Bytes& mdl, const Bytes* ani, const Bytes* animationMdl, const Bytes* animationAni,
                     const std::vector<std::string>& wanted, SequenceFrames& out, std::string& error, int maxFrames)
{
    out = SequenceFrames{};
    if (mdl.size() < 408 || std::memcmp(mdl.data(), "IDST", 4) != 0) {
        error = "not an MDL file";
        return false;
    }
    std::vector<Bone> bones;
    if (!read_bones(mdl, bones, error)) {
        return false;
    }
    const bool fromInclude = animationMdl != nullptr && get<std::int32_t>(mdl, 188) <= 0;
    const Bytes& animMdl = fromInclude ? *animationMdl : mdl;
    const Bytes* animAni = fromInclude ? animationAni : ani;
    const auto names = sequence_names(animMdl);
    const int sequence = find_sequence(names, wanted);
    if (sequence < 0) {
        error = "the model has none of the wanted sequences";
        return false;
    }
    std::vector<Bone> animBones;
    if (fromInclude && !read_bones(animMdl, animBones, error)) {
        return false;
    }
    // The animation the sequence's first blend names: its frame count and rate.
    const std::size_t seq = static_cast<std::size_t>(get<std::int32_t>(animMdl, 192)) +
                            static_cast<std::size_t>(sequence) * kMdlSeqDescSize;
    const int animIndex = get<std::int16_t>(animMdl, seq + static_cast<std::size_t>(get<std::int32_t>(animMdl, seq + 60)));
    const std::size_t desc = static_cast<std::size_t>(get<std::int32_t>(animMdl, 184)) +
                             static_cast<std::size_t>(std::max(0, animIndex)) * kMdlAnimDescSize;
    out.frames = std::clamp(get<std::int32_t>(animMdl, desc + 16), 1, std::max(1, maxFrames));
    const float fps = get<float>(animMdl, desc + 8);
    out.fps = fps > 0.0F && fps < 1000.0F ? fps : 30.0F;
    out.sequence = names[static_cast<std::size_t>(sequence)].second.empty()
                       ? names[static_cast<std::size_t>(sequence)].first
                       : names[static_cast<std::size_t>(sequence)].first + " (" + names[static_cast<std::size_t>(sequence)].second + ")";
    for (const Bone& bone : bones) {
        out.bones.push_back(bone.name);
    }
    // The include's bone for each of ours, by name.
    std::vector<int> fromAnim(bones.size(), -1);
    if (fromInclude) {
        for (std::size_t i = 0; i < bones.size(); ++i) {
            for (std::size_t j = 0; j < animBones.size(); ++j) {
                if (ieq(animBones[j].name, bones[i].name)) {
                    fromAnim[i] = static_cast<int>(j);
                    break;
                }
            }
        }
    }
    out.boneToModel.reserve(static_cast<std::size_t>(out.frames) * bones.size() * 12);
    std::vector<Mat34> local;
    std::vector<Mat34> animLocal;
    std::vector<Mat34> world(bones.size());
    for (int frame = 0; frame < out.frames; ++frame) {
        std::string why;
        if (fromInclude) {
            if (!first_frame(animMdl, animAni, animBones, animLocal, why, sequence, frame)) {
                error = why;
                return false;
            }
            local.resize(bones.size());
            for (std::size_t i = 0; i < bones.size(); ++i) {
                local[i] = fromAnim[i] >= 0 ? animLocal[static_cast<std::size_t>(fromAnim[i])]
                                            : quaternion_matrix(bones[i].quat, bones[i].pos);
            }
        } else if (!first_frame(mdl, ani, bones, local, why, sequence, frame)) {
            error = why;
            return false;
        }
        for (std::size_t i = 0; i < bones.size(); ++i) {
            world[i] = bones[i].parent < 0 ? local[i] : concat(world[static_cast<std::size_t>(bones[i].parent)], local[i]);
            mat_append(out.boneToModel, world[i]);
        }
    }
    return true;
}

// Skinning matrices for every frame of `frames`, for a model bone-merged onto
// the skeleton `frames` was played on -- the weapon itself, its arms, a sticker
// decal: bone-to-model(frame) x pose-to-bone, as frames x this model's bones x
// 12 floats.
bool skinning_frames(const Bytes& mdl, const SequenceFrames& frames, std::vector<float>& out, int& boneCount,
                     std::string& error)
{
    out.clear();
    std::vector<Bone> bones;
    if (!read_bones(mdl, bones, error)) {
        return false;
    }
    boneCount = static_cast<int>(bones.size());
    const std::size_t parentBones = frames.bones.size();
    if (parentBones == 0 || frames.boneToModel.size() < static_cast<std::size_t>(frames.frames) * parentBones * 12) {
        error = "no frames to skin with";
        return false;
    }
    std::vector<int> match(bones.size(), -1);
    for (std::size_t i = 0; i < bones.size(); ++i) {
        for (std::size_t j = 0; j < parentBones; ++j) {
            if (ieq(frames.bones[j], bones[i].name)) {
                match[i] = static_cast<int>(j);
                break;
            }
        }
    }
    out.reserve(static_cast<std::size_t>(frames.frames) * bones.size() * 12);
    std::vector<Mat34> world(bones.size());
    for (int frame = 0; frame < frames.frames; ++frame) {
        const float* base = frames.boneToModel.data() + static_cast<std::size_t>(frame) * parentBones * 12;
        for (std::size_t i = 0; i < bones.size(); ++i) {
            if (match[i] >= 0) {
                world[i] = mat_from(base + static_cast<std::size_t>(match[i]) * 12);
            } else {
                const Mat34 local = quaternion_matrix(bones[i].quat, bones[i].pos);
                world[i] = bones[i].parent < 0 ? local : concat(world[static_cast<std::size_t>(bones[i].parent)], local);
            }
            mat_append(out, concat(world[i], bones[i].poseToBone));
        }
    }
    return true;
}

// The model's $includemodel paths (normalised), where shared animations live.
std::vector<std::string> include_models(const Bytes& mdl)
{
    std::vector<std::string> out;
    if (mdl.size() < 408 || std::memcmp(mdl.data(), "IDST", 4) != 0) {
        return out;
    }
    // mstudiomodelgroup_t: {szlabelindex, sznameindex}, from the entry's own start.
    const auto count = get<std::int32_t>(mdl, 336);
    const auto offset = get<std::int32_t>(mdl, 340);
    if (count <= 0 || count > 64 || !in_bounds(mdl, offset, count * 8LL)) {
        return out;
    }
    for (int i = 0; i < count; ++i) {
        const long long at = offset + i * 8LL;
        const std::string name = read_cstring(mdl, at + get<std::int32_t>(mdl, static_cast<std::size_t>(at + 4)));
        if (!name.empty()) {
            out.push_back(normalize_path(name));
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// UniformRandomStream -- vstdlib/random.cpp, verbatim in behaviour.

namespace {
constexpr int IA = 16807;
constexpr int IM = 2147483647;
constexpr int IQ = 127773;
constexpr int IR = 2836;
constexpr int NTAB = 32;
constexpr int NDIV = 1 + (IM - 1) / NTAB;
constexpr double AM = 1.0 / IM;
constexpr double EPS = 1.2e-7;
constexpr double RNMX = 1.0 - EPS;
}

void UniformRandomStream::set_seed(int seed)
{
    idum_ = seed < 0 ? seed : -seed;
    iy_ = 0;
}

// The next number of the game's own random number generator, so a pattern looks
// the same here as in the game.
int UniformRandomStream::generate()
{
    int j;
    int k;
    if (idum_ <= 0 || !iy_) {
        if (-idum_ < 1) {
            idum_ = 1;
        } else {
            idum_ = -idum_;
        }
        for (j = NTAB + 7; j >= 0; --j) {
            k = idum_ / IQ;
            idum_ = IA * (idum_ - k * IQ) - IR * k;
            if (idum_ < 0) {
                idum_ += IM;
            }
            if (j < NTAB) {
                iv_[j] = idum_;
            }
        }
        iy_ = iv_[0];
    }
    k = idum_ / IQ;
    idum_ = IA * (idum_ - k * IQ) - IR * k;
    if (idum_ < 0) {
        idum_ += IM;
    }
    j = iy_ / NDIV;
    if (j >= NTAB || j < 0) {
        j = (j % NTAB) & 0x7fffffff;
    }
    iy_ = iv_[j];
    iv_[j] = idum_;
    return iy_;
}

float UniformRandomStream::random_float(float low, float high)
{
    // As vstdlib writes it: `float fl = AM * GenerateRandomNumber();` with AM a
    // double macro, so the product is a double rounded once to float.
    float fl = static_cast<float>(AM * static_cast<double>(generate()));
    if (fl > static_cast<float>(RNMX)) {
        fl = static_cast<float>(RNMX);
    }
    return (fl * (high - low)) + low;
}

int UniformRandomStream::random_int(int low, int high)
{
    const unsigned int range = static_cast<unsigned int>(high - low + 1);
    if (range <= 1) {
        return low;
    }
    const unsigned int maxAcceptable = 0x7FFFFFFFu - ((0x7FFFFFFFu + 1u) % range);
    unsigned int n;
    do {
        n = static_cast<unsigned int>(generate());
    } while (n > maxAcceptable);
    return low + static_cast<int>(n % range);
}

}  // namespace cs::source
