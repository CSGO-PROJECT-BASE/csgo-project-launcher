// ---------------------------------------------------------------------------
// What launchers report: installs, PC details, why the launcher closed.
//
// Split out of stats_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "stats_service_internal.hpp"

#include "csgo_project/statistics_limits.hpp"

namespace cs {

namespace {

}  // namespace

// An installer says how an install went.
std::string StatsService::handle_install(const std::string& body, const std::string& peerAddress)
{
    std::string parseError;
    const json::Value root = json::parse(body, parseError);
    if (!root.is_object()) {
        return "{\"ok\":false,\"error\":\"bad request\"}";
    }
    const std::string event = root["event"].as_string();
    if (event != "start" && event != "finish" && event != "fail") {
        return "{\"ok\":false,\"error\":\"unknown event\"}";
    }
    const std::string installId = root["installId"].as_string();
    if (installId.size() != 32 ||
        !std::all_of(installId.begin(), installId.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; })) {
        return "{\"ok\":false,\"error\":\"bad install id\"}";
    }
    std::string kind = root["kind"].as_string();
    if (kind != "install" && kind != "update" && kind != "repair") {
        kind = "install";
    }
    std::string country = root["country"].as_string();
    if (country.size() != 2 || !std::isupper(static_cast<unsigned char>(country[0])) ||
        !std::isupper(static_cast<unsigned char>(country[1]))) {
        country.clear();
    }

    std::lock_guard<std::mutex> lock(mutex_);
    // A few reports per install is normal; hundreds from one address is not.
    const long long now = now_seconds();
    auto& rate = installRate_[peerAddress];
    if (now - rate.first > 3600) {
        rate = {now, 0};
    }
    if (++rate.second > statistics_limits::most(statistics_limits::kInstalls, peerAddress)) {
        return "{\"ok\":false,\"error\":\"slow down\"}";
    }
    if (installRate_.size() > 5000) {
        installRate_.clear();
    }
    std::string error;
    if (!ensure_ready_locked(error)) {
        return "{\"ok\":false,\"error\":\"not recording\"}";
    }
    database_.execute(
        "INSERT INTO stats_install (at, install_id, event, kind, installer_version, windows_version, country, fail_step)"
        " VALUES (?,?,?,?,?,?,?,?)",
        {now, installId, event, kind, clean_field(root["installerVersion"].as_string(), 16),
         clean_field(root["windows"].as_string(), 64), country, clean_field(root["step"].as_string(), 96)});
    return "{\"ok\":true}";
}

// A launcher says that it started, crashed or could not start the game.
std::string StatsService::handle_launcher_report(const std::string& action, const std::string& body,
                                                 const std::string& peerAddress)
{
    std::string parseError;
    const json::Value root = json::parse(body, parseError);
    if (!root.is_object()) {
        return "{\"ok\":false,\"error\":\"bad request\"}";
    }
    const std::string version = clean_field(root["version"].as_string(), 16);

    std::lock_guard<std::mutex> lock(mutex_);
    const long long now = now_seconds();
    auto& rate = installRate_["launcher:" + peerAddress];
    if (now - rate.first > 3600) {
        rate = {now, 0};
    }
    if (++rate.second > statistics_limits::most(statistics_limits::kLauncherReports, peerAddress)) {
        return "{\"ok\":false,\"error\":\"slow down\"}";
    }
    std::string error;
    if (!ensure_ready_locked(error)) {
        return "{\"ok\":false,\"error\":\"not recording\"}";
    }
    if (action == "session") {
        const long long offset = uk_offset_seconds(now);
        const long long day = ((now + offset) / kDay) * kDay - offset;
        database_.execute("INSERT INTO stats_session_day (day_at, version, sessions) VALUES (?,?,1)"
                          " ON DUPLICATE KEY UPDATE sessions = sessions + 1",
                          {day, version});
        // Launchers from 27 Sep 2026 send the installer's random id: the
        // first start of each install is the "launcher opened" step.
        std::string installId = root["installId"].as_string();
        for (char& c : installId) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        if (installId.size() == 32 && std::all_of(installId.begin(), installId.end(), [](char c) {
                return std::isxdigit(static_cast<unsigned char>(c)) != 0;
            })) {
            database_.execute("INSERT IGNORE INTO stats_install_step (install_id, step, first_at) VALUES (?,?,?)",
                              {installId, std::string("launcher_opened"), now});
        }
        return "{\"ok\":true}";
    }
    const long long crashedAt = root["at"].as_integer(0);
    const long long offsetInModule = root["offset"].as_integer(0);
    const long long code = root["code"].as_integer(0);
    // 22 Dec 2026: "detail", the crash record, printable text only.
    std::string detail;
    for (const char c : root["detail"].as_string()) {
        if (detail.size() >= 1500) {
            break;
        }
        const unsigned char u = static_cast<unsigned char>(c);
        detail.push_back(u >= 32 && u < 127 ? c : '_');
    }
    database_.execute(
        "INSERT INTO stats_crash (at, crashed_at, version, kind, module, code_offset, code, detail)"
        " VALUES (?,?,?,?,?,?,?,?)",
        {now, (crashedAt > 0 && crashedAt <= now) ? crashedAt : now, version,
         clean_field(root["kind"].as_string(), 48), clean_field(root["module"].as_string(), 64),
         static_cast<unsigned long long>(std::max(0LL, offsetInModule)),
         static_cast<unsigned long long>(std::max(0LL, code)), detail});
    return "{\"ok\":true}";
}

// A launcher says what kind of PC it runs on, only when the player agreed.
std::string StatsService::handle_pc(const std::string& body, const std::string& peerAddress)
{
    std::string parseError;
    const json::Value root = json::parse(body, parseError);
    if (!root.is_object()) {
        return "{\"ok\":false,\"error\":\"bad request\"}";
    }
    const std::string installId = clean_install_id(root["installId"].as_string());
    if (installId.empty()) {
        return "{\"ok\":false,\"error\":\"bad install id\"}";
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!rate_ok_locked("pc:" + peerAddress, statistics_limits::most(statistics_limits::kPcDetails, peerAddress))) {
        return "{\"ok\":false,\"error\":\"slow down\"}";
    }
    std::string error;
    if (!ensure_ready_locked(error)) {
        return "{\"ok\":false,\"error\":\"not recording\"}";
    }
    database_.execute(
        "REPLACE INTO stats_install_pc (install_id, updated_at, windows, memory_gb, graphics, processor, threads, screen)"
        " VALUES (?,?,?,?,?,?,?,?)",
        {installId, now_seconds(), clean_text(root["windows"].as_string(), 48),
         std::max(0LL, std::min(root["memoryGb"].as_integer(0), 4096LL)), clean_text(root["graphics"].as_string(), 160),
         clean_text(root["processor"].as_string(), 96), std::max(0LL, std::min(root["threads"].as_integer(0), 1024LL)),
         clean_field(root["screen"].as_string(), 16)});
    return "{\"ok\":true}";
}

std::string StatsService::handle_exit_reason_locked(const std::string& body)
{
    // From the Discord bot (with the dashboard token): a player who stopped
    // playing answered "what stopped you?". Sent again whenever the player
    // adds a written reason, which replaces the empty one.
    std::string parseError;
    const json::Value root = json::parse(body, parseError);
    if (!root.is_object()) {
        return "{\"ok\":false,\"error\":\"bad request\"}";
    }
    const unsigned long long steamId = clean_steam_id(root["steamId"].as_string());
    const std::string answer = clean_field(root["answer"].as_string(), 24);
    if (steamId == 0 || answer.empty()) {
        return "{\"ok\":false,\"error\":\"steamId and answer are needed\"}";
    }
    const long long now = now_seconds();
    long long at = root["at"].as_integer(now);
    if (at <= 0 || at > now + 600) {
        at = now;
    }
    if (!database_.execute(
            "INSERT INTO stats_exit_reason (at, steam_id, answer, reason, asked) VALUES (?,?,?,?,?)"
            " ON DUPLICATE KEY UPDATE reason = IF(VALUES(reason) = '', reason, VALUES(reason)), asked = VALUES(asked)",
            {at, steamId, answer, clean_text(root["reason"].as_string(), 500), clean_field(root["asked"].as_string(), 16)})) {
        return "{\"ok\":false,\"error\":\"not stored\"}";
    }
    return "{\"ok\":true}";
}

}  // namespace cs
