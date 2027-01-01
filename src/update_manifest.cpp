// Compares the player's files with the release before sign-in. What other
// files may use from here is listed in update_manifest.hpp.

#include "csgo_project/update_manifest.hpp"

#include "csgo_project/http_client.hpp"
#include "csgo_project/json.hpp"
#include "csgo_project/update_endpoint.hpp"

#include <fstream>
#include <iterator>
#include <string>
#include <unordered_map>

namespace cs {
namespace {

/**
 * How many differing paths travel to the UI.
 *
 * A release that touched four hundred files produces four hundred paths. The
 * player's next action is the same whether three changed or four hundred --
 * run the installer -- and a wall of paths turns a clear instruction into a
 * wall of paths. The full COUNT still crosses, because "12 files" and "400
 * files" do read differently to whoever is being asked for a screenshot.
 */
constexpr std::size_t kMaxReportedChanges = 8;

/**
 * path -> sha256, from a manifest's `files` array.
 *
 * Both documents go through this, so the comparison is symmetric and neither
 * side's ordering matters. A row missing either field is skipped rather than
 * inserted with an empty value, which would compare equal to another skipped
 * row and hide a real difference.
 */
std::unordered_map<std::string, std::string> hashes_by_path(const json::Value& manifest)
{
    std::unordered_map<std::string, std::string> table;
    const json::Value& files = manifest["files"];
    if (!files.is_array()) {
        return table;
    }
    table.reserve(files.size());
    for (const json::Value& entry : files.items()) {
        const std::string path = entry["path"].as_string();
        const std::string sha = entry["sha256"].as_string();
        if (path.empty() || sha.empty()) {
            continue;
        }
        table.emplace(path, sha);
    }
    return table;
}

std::string read_text_file(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return std::string();
    }
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

}  // namespace

// Compares this install's `.cs_manifest.json` against the release manifest.
// BLOCKING: one HTTP round trip for a ~2MB document, plus parsing two of them.
// Run it off the UI thread.
UpdateCheckResult check_for_updates(const std::filesystem::path& installDirectory,
                                    const std::string& manifestUrl)
{
    UpdateCheckResult result;

    // -- 1. The local baseline ---------------------------------------------
    //
    // The installer writes this only after a run COMPLETES, so its absence is
    // not "your files are wrong" -- it is "no install has ever finished here".
    // That is a real state: a developer build, a hand-copied folder, or an
    // install that died part way. All three are reported as a failed CHECK
    // rather than as an out-of-date install, because telling somebody their
    // files are corrupt when the launcher simply has nothing to compare
    // against is a wrong answer that costs them a 34GB re-download.
    //
    // It is still a stop. The gate does not open on a state it cannot verify.
    const std::string localText = read_text_file(installDirectory / kLocalManifestFilename);
    if (localText.empty()) {
        result.status = UpdateStatus::CheckFailed;
        result.message = "This install has no update record, so the launcher cannot tell "
                         "whether it is current. Run the CS:GO Project installer.";
        return result;
    }

    std::string parseError;
    const json::Value local = json::parse(localText, parseError);
    if (!parseError.empty() || !local["files"].is_array()) {
        result.status = UpdateStatus::CheckFailed;
        result.message = "This install's update record could not be read. "
                         "Run the CS:GO Project installer to repair it.";
        return result;
    }
    result.localVersion = local["version"].as_string();

    // -- 2. The release manifest -------------------------------------------
    if (manifestUrl.empty()) {
        result.status = UpdateStatus::CheckFailed;
        result.message = "No update source is configured, so the launcher cannot check "
                         "for updates.";
        return result;
    }

    // ~2MB across 8,226 entries, so this is a real download rather than a
    // ping -- hence the generous timeout.
    // Not a bare http_get_url. One HTTPS attempt is all this used to be, and on
    // a machine whose Schannel will not complete the handshake -- an old TLS
    // default, a missing root certificate, a clock two years out -- that single
    // attempt locks the player out of the game entirely, because this gate sits
    // in front of sign-in. fetch_update_document() tries the mirrors too, all
    // over verified HTTPS (26 Oct 2026). See update_endpoint.hpp.
    const HttpResponse response = fetch_update_document(manifestUrl, 20000);
    if (!response.success || response.statusCode != 200) {
        // Offline is the common case here and it is nobody's fault, so the
        // message still does not mention reinstalling.
        //
        // But it no longer says "check your connection" and stops. That
        // sentence was wrong for the case that actually took the community
        // down: the update server's HTTPS certificate was rejected, on
        // machines whose connection was demonstrably fine -- the same log
        // shows the inventory service and the Elo service answering, seconds
        // apart. Every player was told to check a connection that worked,
        // while the one fact that would have named the real problem was
        // fetched, put in response.errorMessage, and dropped on the floor.
        //
        // A server that ANSWERED and refused is a different failure from one
        // that could not be reached, and reads differently now.
        result.status = UpdateStatus::CheckFailed;
        if (!response.success) {
            result.message = "Could not reach the update server: " +
                             (response.errorMessage.empty()
                                  ? std::string("the request failed.")
                                  : response.errorMessage + ".") +
                             " If your connection is otherwise working, this is the update "
                             "server rather than your PC -- please report it.";
        } else {
            result.message = "The update server answered with HTTP " +
                             std::to_string(response.statusCode) +
                             " instead of the release manifest. This is the update server "
                             "rather than your PC -- please report it.";
        }
        return result;
    }

    const json::Value remote = json::parse(response.body, parseError);
    if (!parseError.empty() || !remote["files"].is_array()) {
        result.status = UpdateStatus::CheckFailed;
        result.message = "The update server sent a release manifest the launcher could "
                         "not read. Try again shortly.";
        return result;
    }
    result.remoteVersion = remote["version"].as_string();

    // -- 3. Diff the two documents -----------------------------------------
    //
    // Exactly the installer's diff_manifests(): a file is out of date when the
    // release lists it and the local record does not, or lists a different
    // hash; a file is removed when the local record has it and the release does
    // not. Nothing on disk is read, because the local document already IS the
    // record of what is on disk -- see the header.
    const std::unordered_map<std::string, std::string> localFiles = hashes_by_path(local);
    const std::unordered_map<std::string, std::string> remoteFiles = hashes_by_path(remote);

    for (const auto& [path, sha] : remoteFiles) {
        const auto found = localFiles.find(path);
        if (found != localFiles.end() && found->second == sha) {
            continue;
        }
        result.changedCount++;
        if (result.changed.size() < kMaxReportedChanges) {
            result.changed.push_back(path);
        }
    }
    for (const auto& [path, sha] : localFiles) {
        (void)sha;
        if (remoteFiles.find(path) == remoteFiles.end()) {
            result.removedCount++;
        }
    }

    // A version string that differs with no file differences would mean the
    // release was re-stamped without changing anything, which is not a reason
    // to send somebody to the installer -- so the files decide, and the
    // version is only ever reported.
    if (result.changedCount == 0 && result.removedCount == 0) {
        result.status = UpdateStatus::UpToDate;
        result.message = "This launcher is up to date.";
        return result;
    }

    result.status = UpdateStatus::OutOfDate;
    result.message = "An update is available" +
        (result.remoteVersion.empty() ? std::string() : (" (" + result.remoteVersion + ")")) +
        ". Close the launcher and run the CS:GO Project installer to update.";
    return result;
}

}  // namespace cs
