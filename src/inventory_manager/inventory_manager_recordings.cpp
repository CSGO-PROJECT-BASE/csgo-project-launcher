// ---------------------------------------------------------------------------
// Links to match recordings: a player's own, and the Case Watch ones.
//
// Split out of inventory_manager.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_manager_internal.hpp"

namespace cs {

#ifdef CS_ADMIN_BUILD

// ---------------------------------------------------------------------------
// The Montage Maker's server recordings (28 Nov 2026).
//
// Who may ask is the caller's business (host_runtime.cpp checks the identity
// token and the membership). What is checked HERE, every time, is that the
// player played in the match the recording is of.
// ---------------------------------------------------------------------------
bool InventoryManager::player_match_demos(unsigned long long steamId64, int limit,
                                          std::vector<PlayerMatchDemo>& out)
{
    out.clear();
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_ || steamId64 == 0) {
        return false;
    }
    limit = std::max(1, std::min(30, limit));
    const long long since = static_cast<long long>(std::time(nullptr)) - 14LL * 86400;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT d.filename, h.map_name, h.timestamp FROM elo_history h"
                         " JOIN match_demos d ON d.match_key = h.match_id"
                         " WHERE h.steam_id = ? AND h.timestamp >= ? AND h.match_id <> ''"
                         " ORDER BY h.timestamp DESC LIMIT " + std::to_string(limit),
                         {steamId64, since}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        if (row.columns.size() < 3) {
            continue;
        }
        PlayerMatchDemo demo;
        demo.file = row.columns[0].value_or("");
        demo.map = row.columns[1].value_or("");
        demo.playedAt = std::atoll(row.columns[2].value_or("0").c_str());
        // Only a plain name, with no folder: the same rule the link has.
        if (demo.file.find('/') == std::string::npos && plain_server_demo_name(demo.file)) {
            out.push_back(std::move(demo));
        }
    }
    return true;
}

// Makes a link to a recording that works for a short time.
bool InventoryManager::player_match_demo_link(unsigned long long steamId64, const std::string& file,
                                              std::string& urlOut, std::string& errorOut)
{
    urlOut.clear();
    errorOut.clear();
    if (file.find('/') != std::string::npos || file.find('\\') != std::string::npos ||
        !plain_server_demo_name(file)) {
        errorOut = "That is not a recording name the game servers use.";
        return false;
    }
    std::lock_guard<std::mutex> lock(backendMutex_);
    if (status_.backendMode != BackendMode::HostDatabase || !repository_ || steamId64 == 0) {
        errorOut = "Recordings are not available right now.";
        return false;
    }
    std::vector<DbRow> rows;
    if (!database_.query("SELECT 1 FROM match_demos d JOIN elo_history h ON h.match_id = d.match_key"
                         " WHERE d.filename = ? AND h.steam_id = ? AND h.match_id <> '' LIMIT 1",
                         {file, steamId64}, rows)) {
        errorOut = "The match could not be looked up. Try again in a moment.";
        return false;
    }
    if (rows.empty()) {
        errorOut = "That is not a recording of a match you played in.";
        return false;
    }
    const DemoDownloadSettings settings = demo_download_settings();
    if (settings.address.empty() || settings.secret.size() < 32) {
        errorOut = "Recording downloads are not turned on for this community yet.";
        return false;
    }
    const std::string server;  // empty: the box looks in every server's folder
    const long long expires = static_cast<long long>(std::time(nullptr)) + 30 * 60;
    const std::string signedText = "v1\n" + server + "\n" + file + "\n" + std::to_string(expires);
    const std::vector<std::uint8_t> key(settings.secret.begin(), settings.secret.end());
    hashing::Digest mac{};
    if (!hashing::hmac_sha256(key, signedText, mac)) {
        errorOut = "The host could not sign the download link.";
        return false;
    }
    urlOut = settings.address + "/demo?server=&file=" + url_encode_component(file) + "&exp=" +
             std::to_string(expires) + "&sig=" + hashing::to_hex(mac);
    return true;
}

// Case Watch's way to a case's recording (7 Dec 2026). The reviewer did
// not play in the match, so this is not player_match_demo_link: watch_get has
// already checked the case was given to them. Signed the same way, with the
// server part empty so the box looks in every server's folder. The link lasts
// an hour, so a download that starts a little late still gets in.
bool InventoryManager::watch_box_demo_link(const std::string& file, std::string& urlOut,
                                           std::string& errorOut) const
{
    urlOut.clear();
    errorOut.clear();
    std::string name = file;
    std::replace(name.begin(), name.end(), '\\', '/');
    if (!plain_server_demo_name(name)) {
        errorOut = "the case's recording name is not one the game servers use (" + file + ")";
        return false;
    }
    const DemoDownloadSettings settings = demo_download_settings();
    if (settings.address.empty() || settings.secret.size() < 32) {
        errorOut = "recording downloads are not turned on on this host (csgo_project_demo_downloads.cfg)";
        return false;
    }
    const std::string server;  // empty: the box looks in every server's folder
    const long long expires = static_cast<long long>(std::time(nullptr)) + 60 * 60;
    const std::string signedText = "v1\n" + server + "\n" + name + "\n" + std::to_string(expires);
    const std::vector<std::uint8_t> key(settings.secret.begin(), settings.secret.end());
    hashing::Digest mac{};
    if (!hashing::hmac_sha256(key, signedText, mac)) {
        errorOut = "the host could not sign the download link";
        return false;
    }
    urlOut = settings.address + "/demo?server=&file=" + url_encode_component(name) + "&exp=" +
             std::to_string(expires) + "&sig=" + hashing::to_hex(mac);
    return true;
}

// Case Watch's anonymous copy of a case's recording (8 Dec 2026). The
// box makes it from the real recording the first time this link is used
// (plugin/tools/demo-share.py /watch, cs_watch_anon.py) and keeps it until the
// host deletes it, so the real names never leave the game servers. The
// suspect's Steam id is in the link so the box knows who "The Suspect" is;
// the reviewer never sees it (the launcher downloads the file itself). Signed
// with the same password as the other links, over a different text, so a
// /demo link cannot be turned into a /watch link or the other way round.
bool InventoryManager::watch_box_case_link(unsigned long long caseId, const std::string& file,
                                           unsigned long long suspect, std::string& urlOut,
                                           std::string& errorOut) const
{
    urlOut.clear();
    errorOut.clear();
    std::string name = file;
    std::replace(name.begin(), name.end(), '\\', '/');
    if (caseId == 0 || suspect < 76561190000000000ULL || !plain_server_demo_name(name)) {
        errorOut = "the case's recording name is not one the game servers use (" + file + ")";
        return false;
    }
    const DemoDownloadSettings settings = demo_download_settings();
    if (settings.address.empty() || settings.secret.size() < 32) {
        errorOut = "recording downloads are not turned on on this host (csgo_project_demo_downloads.cfg)";
        return false;
    }
    // Six hours: making the copy and a slow download both fit, and a
    // reviewer who leaves it overnight is simply given a fresh link.
    const long long expires = static_cast<long long>(std::time(nullptr)) + 6 * 60 * 60;
    const std::string caseText = std::to_string(caseId);
    const std::string suspectText = std::to_string(suspect);
    const std::string signedText =
        "v1watch\n" + caseText + "\n" + name + "\n" + suspectText + "\n" + std::to_string(expires);
    const std::vector<std::uint8_t> key(settings.secret.begin(), settings.secret.end());
    hashing::Digest mac{};
    if (!hashing::hmac_sha256(key, signedText, mac)) {
        errorOut = "the host could not sign the download link";
        return false;
    }
    urlOut = settings.address + "/watch?case=" + caseText + "&file=" + url_encode_component(name) +
             "&suspect=" + suspectText + "&exp=" + std::to_string(expires) + "&sig=" + hashing::to_hex(mac);
    return true;
}

// Makes the link that removes a finished Case Watch recording.
bool InventoryManager::watch_box_delete_link(unsigned long long caseId, std::string& urlOut,
                                             std::string& errorOut) const
{
    urlOut.clear();
    errorOut.clear();
    const DemoDownloadSettings settings = demo_download_settings();
    if (caseId == 0 || settings.address.empty() || settings.secret.size() < 32) {
        errorOut = "recording downloads are not turned on on this host";
        return false;
    }
    const long long expires = static_cast<long long>(std::time(nullptr)) + 60 * 60;
    const std::string caseText = std::to_string(caseId);
    const std::string signedText = "v1watchdelete\n" + caseText + "\n" + std::to_string(expires);
    const std::vector<std::uint8_t> key(settings.secret.begin(), settings.secret.end());
    hashing::Digest mac{};
    if (!hashing::hmac_sha256(key, signedText, mac)) {
        errorOut = "the host could not sign the delete link";
        return false;
    }
    urlOut = settings.address + "/watch/delete?case=" + caseText + "&exp=" + std::to_string(expires) +
             "&sig=" + hashing::to_hex(mac);
    return true;
}

#endif

void InventoryManager::set_demo_url_provider(DemoUrlProvider provider)
{
    std::lock_guard<std::mutex> lock(demoUrlMutex_);
    demoUrlProvider_ = std::move(provider);
}

void InventoryManager::set_watch_copy_deleter(WatchCopyDeleter deleter)
{
    std::lock_guard<std::mutex> lock(demoUrlMutex_);
    watchCopyDeleter_ = std::move(deleter);
}

// Adds the link of the recording to a report.
void InventoryManager::fill_demo_url(ReportRow& report) const
{
    if (report.demoFile.empty() || !report.demoUrl.empty()) {
        return;
    }
    DemoUrlProvider provider;
    {
        std::lock_guard<std::mutex> lock(demoUrlMutex_);
        provider = demoUrlProvider_;
    }
    const std::string base = provider ? provider() : std::string();
    if (base.empty()) {
        return;
    }
    // The upload script's layout (plugin/tools/demo-upload.sh):
    // every recording, gzipped, at the top of the bucket as <file name>.gz.
    // The name carries the map and the second it started, so two servers
    // never write the same one in practice.
    report.demoUrl = base + "/" + report.demoFile + ".gz";
}

}  // namespace cs
