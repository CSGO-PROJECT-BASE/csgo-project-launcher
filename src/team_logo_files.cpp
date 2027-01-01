// Puts team logos on the player's PC for the scoreboard. What other files may
// use from here is listed in team_logo_files.hpp.

#include "csgo_project/team_logo_files.hpp"

#include "csgo_project/json.hpp"
#include "csgo_project/team_client.hpp"
#include "csgo_project/team_logo.hpp"

#include <fstream>
#include <iterator>
#include <system_error>

namespace cs {
namespace team_logo_files {
namespace {

/** Reads a whole file; empty when it does not exist or cannot be read. */
std::string read_all(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::string();
    }
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

/** Writes `bytes` unless the file already holds exactly them. True when a write happened. */
bool write_if_changed(const std::filesystem::path& path, const std::string& bytes, std::string& errorOut)
{
    std::error_code ignored;
    if (std::filesystem::exists(path, ignored) && read_all(path) == bytes) {
        return false;
    }
    std::filesystem::create_directories(path.parent_path(), ignored);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        errorOut = "could not write " + path.string();
        return false;
    }
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!out) {
        errorOut = "could not write " + path.string();
        return false;
    }
    return true;
}

/** Only the id's digits: the id becomes a file name and must stay one. */
bool plain_id(const std::string& id)
{
    if (id.empty() || id.size() > 20) {
        return false;
    }
    for (const char c : id) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    return true;
}

}  // namespace

std::filesystem::path panorama_dir(const std::filesystem::path& gameRoot)
{
    return gameRoot / "csgo" / "materials" / "panorama" / "images" / "tournaments" / "teams";
}

std::filesystem::path scaleform_dir(const std::filesystem::path& gameRoot)
{
    return gameRoot / "csgo" / "resource" / "flash" / "econ" / "tournaments" / "teams";
}

std::string svg_for_png(const std::string& pngBase64)
{
    // Panorama's SVG loader takes an embedded raster image; the viewport is
    // the 256 px square the host produced, so no scaling maths is needed
    // here and the HUD scales it like any tournament logo.
    return "<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:xlink=\"http://www.w3.org/1999/xlink\""
           " width=\"256\" height=\"256\" viewBox=\"0 0 256 256\">"
           "<image width=\"256\" height=\"256\" xlink:href=\"data:image/png;base64," + pngBase64 + "\"/>"
           "</svg>\n";
}

// Fetches and installs the logos of `teamIds` (empty ids skipped). Returns how
// many files were written; `noteOut` says what happened, for the log.
int install(AppHost& host, const std::filesystem::path& executable, const std::vector<std::string>& teamIds,
            std::string& noteOut)
{
    noteOut.clear();
    if (executable.empty()) {
        noteOut = "no game path";
        return 0;
    }
    const std::filesystem::path gameRoot = executable.parent_path();
    std::error_code ignored;
    if (!std::filesystem::is_directory(gameRoot / "csgo", ignored)) {
        noteOut = "no csgo folder beside " + executable.filename().string();
        return 0;
    }

    int written = 0;
    TeamClient client(host);
    for (const std::string& teamId : teamIds) {
        if (!plain_id(teamId)) {
            continue;
        }
        json::Value params = json::Value::object();
        params.set("teamId", teamId);
        const TeamClient::Reply reply = client.call("team_get", params);
        if (!reply.ok) {
            noteOut += (noteOut.empty() ? "" : "; ") + std::string("team ") + teamId + ": " +
                       (reply.error.empty() ? "no answer" : reply.error);
            continue;
        }
        const std::string logo = reply.result["logo256"].as_string();
        if (!reply.result["team"]["hasLogo"].as_bool(false) || logo.empty()) {
            continue;  // no logo: the match config carries no "logo" key for this side either
        }
        // Strip a data: prefix if the host ever sends one; the file wants bare base64.
        std::string base64 = logo;
        const std::size_t comma = base64.find(',');
        if (base64.rfind("data:", 0) == 0 && comma != std::string::npos) {
            base64 = base64.substr(comma + 1);
        }
        std::string png;
        if (!team_logo::base64_decode(base64, png) || png.empty()) {
            noteOut += (noteOut.empty() ? "" : "; ") + std::string("team ") + teamId + ": logo is not base64";
            continue;
        }
        const std::string name = "cl_" + teamId;
        std::string error;
        if (write_if_changed(panorama_dir(gameRoot) / (name + ".svg"), svg_for_png(base64), error)) {
            ++written;
        }
        if (write_if_changed(panorama_dir(gameRoot) / (name + ".png"), png, error)) {
            ++written;
        }
        if (write_if_changed(scaleform_dir(gameRoot) / (name + ".png"), png, error)) {
            ++written;
        }
        if (!error.empty()) {
            noteOut += (noteOut.empty() ? "" : "; ") + error;
        }
    }
    if (noteOut.empty()) {
        noteOut = std::to_string(written) + " logo file(s) written";
    }
    return written;
}

}  // namespace team_logo_files
}  // namespace cs
