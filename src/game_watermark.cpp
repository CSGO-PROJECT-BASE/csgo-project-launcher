#include "csgo_project/game_watermark.hpp"

#include "csgo_project/game_watermark_files.hpp"

#include <cstdint>
#include <fstream>
#include <system_error>
#include <vector>

// See game_watermark.hpp. The archive handling here matches
// GC\tools\pbin_item_floats.py (read_entries / write_zip) exactly, so the
// launcher, pbin_watermark.py and pbin_item_floats.py can each run on what
// the others wrote.

namespace cs {
namespace {

const char* const kHud = "panorama\\layout\\hud\\hud.xml";
const char* const kMenu = "panorama\\layout\\mainmenu.xml";
const char* const kScript = "panorama\\scripts\\cs_watermark.js";
const char* const kStyle = "panorama\\styles\\cs_watermark.css";
const char* const kBackupPrefix = "panorama\\_cs_watermark_orig\\";
const std::size_t kEnvelopeHead = 4 + 512;  // "PAN\x02" + signature

const char* const kFontPattern = "\t<fontpattern>csgoproject</fontpattern>";
const char* const kStyleInclude = "\t\t<include src=\"file://{resources}/styles/cs_watermark.css\" />";
const char* const kScriptInclude = "\t\t<include src=\"file://{resources}/scripts/cs_watermark.js\" />";

// Font files earlier launchers put in the game; removed if found. The first
// is an early test build's name, the other two are the Groovello and Creato
// Display fonts used before the switch to Fraunces Soft (29 Sep 2026).
const char* const kOldFonts[] = {
    "csgoproject-creatodisplay-bold.ttf",
    "csgoproject-wordmark.ttf",
    "csgoproject-creato-bold.ttf",
};

struct Entry {
    std::string name;
    std::string data;
    std::uint16_t time = 0;
    std::uint16_t date = 0;
    std::uint32_t attr = 0;
};

std::string bytes(const unsigned char* data, std::size_t size)
{
    return std::string(reinterpret_cast<const char*>(data), size);
}

std::uint16_t u16(const std::string& s, std::size_t at)
{
    return static_cast<std::uint16_t>(static_cast<unsigned char>(s[at])
                                      | (static_cast<unsigned char>(s[at + 1]) << 8));
}

std::uint32_t u32(const std::string& s, std::size_t at)
{
    return static_cast<std::uint32_t>(u16(s, at)) | (static_cast<std::uint32_t>(u16(s, at + 2)) << 16);
}

void put16(std::string& out, std::uint32_t v)
{
    out.push_back(static_cast<char>(v & 0xFF));
    out.push_back(static_cast<char>((v >> 8) & 0xFF));
}

void put32(std::string& out, std::uint32_t v)
{
    put16(out, v & 0xFFFF);
    put16(out, v >> 16);
}

// The check number (CRC32) zip files use.
std::uint32_t crc32(const std::string& data)
{
    static std::uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            }
            table[i] = c;
        }
        ready = true;
    }
    std::uint32_t crc = 0xFFFFFFFFu;
    for (unsigned char b : data) {
        crc = table[(crc ^ b) & 0xFF] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

// Reads the list of files inside code.pbin.
bool read_entries(const std::string& zb, std::vector<Entry>& entries, std::string& comment,
                  std::string& error)
{
    const std::size_t eocd = zb.rfind(std::string("PK\x05\x06", 4));
    if (eocd == std::string::npos || eocd + 22 > zb.size()) {
        error = "code.pbin has no zip directory";
        return false;
    }
    const std::uint16_t count = u16(zb, eocd + 10);
    std::size_t pos = u32(zb, eocd + 16);
    const std::uint16_t commentLength = u16(zb, eocd + 20);
    if (eocd + 22 + commentLength > zb.size()) {
        error = "code.pbin's zip comment runs past the end";
        return false;
    }
    comment = zb.substr(eocd + 22, commentLength);
    for (std::uint16_t i = 0; i < count; ++i) {
        if (pos + 46 > zb.size() || zb.compare(pos, 4, std::string("PK\x01\x02", 4)) != 0) {
            error = "code.pbin's zip directory is damaged";
            return false;
        }
        Entry e;
        const std::uint16_t method = u16(zb, pos + 10);
        e.time = u16(zb, pos + 12);
        e.date = u16(zb, pos + 14);
        const std::uint16_t nameLength = u16(zb, pos + 28);
        const std::uint16_t extraLength = u16(zb, pos + 30);
        const std::uint16_t entryCommentLength = u16(zb, pos + 32);
        e.attr = u32(zb, pos + 38);
        const std::uint32_t local = u32(zb, pos + 42);
        if (pos + 46 + nameLength > zb.size()) {
            error = "code.pbin's zip directory is damaged";
            return false;
        }
        e.name = zb.substr(pos + 46, nameLength);
        pos += 46 + nameLength + extraLength + entryCommentLength;
        if (method != 0) {
            error = e.name + " in code.pbin is compressed";
            return false;
        }
        // Sizes come from the local header, not the directory, as in
        // pbin_item_floats.py (an old in-place edit left some wrong).
        if (local + 30 > zb.size() || zb.compare(local, 4, std::string("PK\x03\x04", 4)) != 0) {
            error = "code.pbin is missing the data for " + e.name;
            return false;
        }
        const std::uint32_t size = u32(zb, local + 18);
        const std::size_t start = local + 30 + u16(zb, local + 26) + u16(zb, local + 28);
        if (start + size > zb.size()) {
            error = "code.pbin's data for " + e.name + " runs past the end";
            return false;
        }
        e.data = zb.substr(start, size);
        entries.push_back(std::move(e));
    }
    return true;
}

// Writes code.pbin's zip part back.
std::string write_zip(const std::vector<Entry>& entries, const std::string& comment)
{
    std::string out;
    std::string central;
    for (const Entry& e : entries) {
        const std::uint32_t crc = crc32(e.data);
        const std::uint32_t offset = static_cast<std::uint32_t>(out.size());
        const std::uint32_t size = static_cast<std::uint32_t>(e.data.size());
        put32(out, 0x04034b50);
        put16(out, 10);
        put16(out, 0);
        put16(out, 0);
        put16(out, e.time);
        put16(out, e.date);
        put32(out, crc);
        put32(out, size);
        put32(out, size);
        put16(out, static_cast<std::uint32_t>(e.name.size()));
        put16(out, 0);
        out += e.name;
        out += e.data;

        put32(central, 0x02014b50);
        put16(central, 20);
        put16(central, 10);
        put16(central, 0);
        put16(central, 0);
        put16(central, e.time);
        put16(central, e.date);
        put32(central, crc);
        put32(central, size);
        put32(central, size);
        put16(central, static_cast<std::uint32_t>(e.name.size()));
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put32(central, e.attr);
        put32(central, offset);
        central += e.name;
    }
    const std::uint32_t centralOffset = static_cast<std::uint32_t>(out.size());
    out += central;
    put32(out, 0x06054b50);
    put16(out, 0);
    put16(out, 0);
    put16(out, static_cast<std::uint32_t>(entries.size()));
    put16(out, static_cast<std::uint32_t>(entries.size()));
    put32(out, static_cast<std::uint32_t>(central.size()));
    put32(out, centralOffset);
    put16(out, static_cast<std::uint32_t>(comment.size()));
    out += comment;
    return out;
}

std::string replace_all(std::string text, const std::string& from, const std::string& to)
{
    std::size_t at = 0;
    while ((at = text.find(from, at)) != std::string::npos) {
        text.replace(at, from.size(), to);
        at += to.size();
    }
    return text;
}

std::size_t count_of(const std::string& text, const std::string& what)
{
    std::size_t n = 0;
    for (std::size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + what.size())) {
        ++n;
    }
    return n;
}

bool replace_once(std::string& text, const std::string& from, const std::string& to,
                  const char* where, std::string& error)
{
    if (count_of(text, from) != 1) {
        error = std::string(where) + ": the place to add the watermark was not found exactly once";
        return false;
    }
    text.replace(text.find(from), from.size(), to);
    return true;
}

std::string to_crlf(const std::string& text)
{
    return replace_all(replace_all(text, "\r\n", "\n"), "\n", "\r\n");
}

// The panel, indented two tabs, one line per line of watermark_panel.xml,
// then a blank line. Same text as pbin_watermark.py's panel().
std::string panel(const char* id, const char* extraClass)
{
    std::string source = replace_all(bytes(game_watermark_files::kPanel, sizeof(game_watermark_files::kPanel)),
                                     "\r\n", "\n");
    while (!source.empty() && source.back() == '\n') {
        source.pop_back();
    }
    source = replace_all(replace_all(source, "%ID%", id), "%CLASS%", extraClass);
    std::string out;
    std::size_t start = 0;
    while (true) {
        const std::size_t end = source.find('\n', start);
        out += "\t\t" + source.substr(start, end == std::string::npos ? std::string::npos : end - start) + "\n";
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    return out + "\n";
}

bool patch_hud(std::string& t, std::string& error)
{
    const std::string old = "\t\t<include src=\"file://{resources}/styles/hud/hud.css\" />\n\t</styles>\n";
    const std::string added = "\t\t<include src=\"file://{resources}/styles/hud/hud.css\" />\n"
                              + std::string(kStyleInclude) + "\n\t</styles>\n\t<scripts>\n"
                              + kScriptInclude + "\n\t</scripts>\n";
    if (!replace_once(t, old, added, "hud.xml", error)) {
        return false;
    }
    const std::string anchor = "\t\t<CSGOHudTeamCounter id=\"HudTeamCounter\"";
    return replace_once(t, anchor, panel("CsWatermarkHud", "cs-watermark--hud") + anchor, "hud.xml", error);
}

bool patch_menu(std::string& t, std::string& error)
{
    const std::string style = "<include src=\"file://{resources}/styles/mainmenu.css\" />";
    if (!replace_once(t, style, style + "\n" + kStyleInclude, "mainmenu.xml", error)) {
        return false;
    }
    const std::string script = "<include src=\"file://{resources}/scripts/mainmenu.js\" />";
    if (!replace_once(t, script, script + "\n" + kScriptInclude, "mainmenu.xml", error)) {
        return false;
    }
    const std::string anchor = "\t\t<CSGOPopupManager id=\"PopupManager\"";
    return replace_once(t, anchor, panel("CsWatermarkMenu", "cs-watermark--menu") + anchor, "mainmenu.xml",
                        error);
}

bool edit_text(std::string& data, bool (*fn)(std::string&, std::string&), std::string& error)
{
    const bool crlf = data.find("\r\n") != std::string::npos;
    std::string work = crlf ? replace_all(data, "\r\n", "\n") : data;
    if (!fn(work, error)) {
        return false;
    }
    data = crlf ? replace_all(work, "\n", "\r\n") : work;
    return true;
}

bool read_file(const std::filesystem::path& path, std::string& out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return !in.bad();
}

// Written beside the target first and then moved over it, so a failure half
// way never leaves the game with a damaged file.
bool write_file(const std::filesystem::path& path, const std::string& data, std::string& error)
{
    std::filesystem::path temp = path;
    temp += ".cs_new";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out.write(data.data(), static_cast<std::streamsize>(data.size()));
        out.close();
        if (!out) {
            error = "could not write " + temp.u8string();
            std::error_code ignored;
            std::filesystem::remove(temp, ignored);
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(temp, path, ec);
    if (ec) {
        error = "could not replace " + path.u8string() + " (" + ec.message() + ")";
        std::error_code ignored;
        std::filesystem::remove(temp, ignored);
        return false;
    }
    return true;
}

} // namespace

namespace game_watermark_detail {

// Both return the patched text, identical to the input when it is already
// current, or an empty string with `error` set.
std::string patch_pbin(const std::string& blob, std::string& error)
{
    if (blob.size() < kEnvelopeHead + 1 || blob.compare(0, 4, std::string("PAN\x02", 4)) != 0) {
        error = "code.pbin does not start the way it should";
        return std::string();
    }
    const std::string head = blob.substr(0, kEnvelopeHead);
    const std::string trailer = blob.substr(blob.size() - 1);
    std::vector<Entry> entries;
    std::string comment;
    if (!read_entries(blob.substr(kEnvelopeHead, blob.size() - kEnvelopeHead - 1), entries, comment, error)) {
        return std::string();
    }

    // Start again from the untouched layouts an earlier run kept.
    const std::string prefix = kBackupPrefix;
    std::vector<Entry> kept;
    for (const Entry& e : entries) {
        if (e.name.compare(0, prefix.size(), prefix) == 0 || e.name == kScript || e.name == kStyle) {
            continue;
        }
        Entry copy = e;
        for (const Entry& b : entries) {
            if (b.name == prefix + e.name) {
                copy.data = b.data;
            }
        }
        kept.push_back(std::move(copy));
    }

    std::size_t hud = kept.size();
    std::size_t menu = kept.size();
    for (std::size_t i = 0; i < kept.size(); ++i) {
        if (kept[i].name == kHud) {
            hud = i;
        } else if (kept[i].name == kMenu) {
            menu = i;
        }
    }
    if (hud == kept.size() || menu == kept.size()) {
        error = "code.pbin has no HUD or main menu layout";
        return std::string();
    }
    for (std::size_t i : {hud, menu}) {
        if (kept[i].data.find("CsWatermark") != std::string::npos) {
            error = kept[i].name + " already has a watermark but no kept original";
            return std::string();
        }
    }

    // Keep the originals, in the same order pbin_watermark.py does.
    for (std::size_t i : {hud, menu}) {
        Entry backup = kept[i];
        backup.name = prefix + kept[i].name;
        kept.push_back(std::move(backup));
    }
    if (!edit_text(kept[hud].data, patch_hud, error) || !edit_text(kept[menu].data, patch_menu, error)) {
        return std::string();
    }

    Entry script = kept[hud];
    script.name = kScript;
    script.data = to_crlf(bytes(game_watermark_files::kScript, sizeof(game_watermark_files::kScript)));
    Entry style = kept[hud];
    style.name = kStyle;
    style.data = to_crlf(bytes(game_watermark_files::kStyle, sizeof(game_watermark_files::kStyle)));
    kept.push_back(std::move(script));
    kept.push_back(std::move(style));

    return head + write_zip(kept, comment) + trailer;
}

std::string patch_fonts_conf(const std::string& text, std::string& error)
{
    if (text.find("<fontpattern>csgoproject</fontpattern>") != std::string::npos) {
        return text;
    }
    const std::string anchor = "\t<fontpattern>notomono-regular</fontpattern>";
    const std::string nl = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    std::string out = text;
    if (!replace_once(out, anchor, anchor + nl + kFontPattern, "fonts.conf", error)) {
        return std::string();
    }
    return out;
}

} // namespace game_watermark_detail

// Makes sure the small mark is in the menu files, and leaves them alone when
// something is not as expected.
GameWatermarkResult ensure_game_watermark(const std::filesystem::path& gameRoot)
{
    GameWatermarkResult result;
    const std::filesystem::path panorama = gameRoot / "csgo" / "panorama";
    const std::filesystem::path pbinPath = panorama / "code.pbin";
    const std::filesystem::path confPath = panorama / "fonts" / "fonts.conf";

    std::string pbin;
    std::string conf;
    if (!read_file(pbinPath, pbin) || !read_file(confPath, conf)) {
        result.message = "the game's interface files were not found in " + panorama.u8string();
        return result;
    }

    // Work everything out before writing anything.
    std::string error;
    const std::string newPbin = game_watermark_detail::patch_pbin(pbin, error);
    if (newPbin.empty()) {
        result.message = error;
        return result;
    }
    const std::string newConf = game_watermark_detail::patch_fonts_conf(conf, error);
    if (newConf.empty()) {
        result.message = error;
        return result;
    }

    std::string written;
    const struct {
        const char* name;
        const unsigned char* data;
        std::size_t size;
    } fonts[] = {
        {"csgoproject-brand.ttf", game_watermark_files::kFontWordmark, sizeof(game_watermark_files::kFontWordmark)},
        {"csgoproject-text.ttf", game_watermark_files::kFontName, sizeof(game_watermark_files::kFontName)},
    };
    for (const auto& font : fonts) {
        const std::filesystem::path path = panorama / "fonts" / font.name;
        const std::string want = bytes(font.data, font.size);
        std::string have;
        if (!read_file(path, have) || have != want) {
            if (!write_file(path, want, error)) {
                result.message = error;
                return result;
            }
            written += std::string(written.empty() ? "" : ", ") + font.name;
        }
    }
    for (const char* oldFont : kOldFonts) {
        std::error_code ec;
        if (std::filesystem::remove(panorama / "fonts" / oldFont, ec)) {
            written += std::string(written.empty() ? "removed " : ", removed ") + oldFont;
        }
    }
    if (newConf != conf) {
        if (!write_file(confPath, newConf, error)) {
            result.message = error;
            return result;
        }
        written += std::string(written.empty() ? "" : ", ") + "fonts.conf";
    }
    if (newPbin != pbin) {
        if (!write_file(pbinPath, newPbin, error)) {
            result.message = error;
            return result;
        }
        written += std::string(written.empty() ? "" : ", ") + "code.pbin";
    }

    result.ok = true;
    result.changed = !written.empty();
    result.message = written.empty() ? "already up to date" : "updated " + written;
    return result;
}

} // namespace cs
