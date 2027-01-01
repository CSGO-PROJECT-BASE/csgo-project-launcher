// ---------------------------------------------------------------------------
// Events the game servers send for the numbers.
//
// Split out of stats_service.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "stats_service_internal.hpp"

#include "csgo_project/statistics_limits.hpp"

namespace cs {

// 27 Sep 2026 evening: how the game ended or why it would not start (public,
// from launchers), the PC basics (public), and why players who stopped say they
// stopped (from the bot, with the token).
std::string StatsService::handle_game_event(const std::string& body, const std::string& peerAddress)
{
    std::string parseError;
    const json::Value root = json::parse(body, parseError);
    if (!root.is_object()) {
        return "{\"ok\":false,\"error\":\"bad request\"}";
    }
    const std::string kind = root["kind"].as_string();
    // 21 Nov 2026: a launcher finished uploading a highlight clip to YouTube
    // or TikTok (video_upload.cpp). Its own table, so it never counts as a
    // game ending.
    if (kind == "clip_upload") {
        const std::string site = root["site"].as_string();
        if (site != "youtube" && site != "tiktok") {
            return "{\"ok\":false,\"error\":\"unknown site\"}";
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (!rate_ok_locked("clip:" + peerAddress, statistics_limits::most(statistics_limits::kClips, peerAddress))) {
            return "{\"ok\":false,\"error\":\"slow down\"}";
        }
        std::string error;
        if (!ensure_ready_locked(error)) {
            return "{\"ok\":false,\"error\":\"not recording\"}";
        }
        database_.execute("INSERT INTO stats_clip_upload (at, steam_id, site) VALUES (?,?,?)",
                          {now_seconds(), clean_steam_id(root["steamId"].as_string()), site});
        return "{\"ok\":true}";
    }
    if (kind != "exit" && kind != "launch_failed") {
        return "{\"ok\":false,\"error\":\"unknown kind\"}";
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!rate_ok_locked("game:" + peerAddress, statistics_limits::most(statistics_limits::kGameReports, peerAddress))) {
        return "{\"ok\":false,\"error\":\"slow down\"}";
    }
    std::string error;
    if (!ensure_ready_locked(error)) {
        return "{\"ok\":false,\"error\":\"not recording\"}";
    }
    const long long code = root["exitCode"].as_integer(0);
    database_.execute(
        "INSERT INTO stats_game_event (at, install_id, steam_id, version, kind, exit_code, ran_seconds, in_match,"
        " phase, reason, memory) VALUES (?,?,?,?,?,?,?,?,?,?,?)",
        {now_seconds(), clean_install_id(root["installId"].as_string()), clean_steam_id(root["steamId"].as_string()),
         clean_field(root["version"].as_string(), 16), kind,
         static_cast<unsigned long long>(code < 0 ? 0 : code & 0xFFFFFFFFLL),
         std::max(0LL, std::min(root["ranSeconds"].as_integer(0), 30LL * 24 * 3600)),
         static_cast<long long>(root["inMatch"].as_bool() ? 1 : 0),
         clean_field(root["phase"].as_string(), 16),
         clean_text(root["reason"].as_string(), 96), clean_text(root["memory"].as_string(), 700)});
    return "{\"ok\":true}";
}

}  // namespace cs
