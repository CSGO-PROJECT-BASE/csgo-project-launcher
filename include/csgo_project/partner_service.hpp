#pragma once
// ---------------------------------------------------------------------------
// PartnerService (22 Nov 2026): the partner API, for sites such as
// cstracker.gg that show CS:GO Project players' profiles, ranks, stats,
// match history and bans on their own pages.
//
// Every route is a read under /v1/partner/ and needs a partner key, sent as
// "Authorization: Bearer <key>". The keys live in csgo_project_partners.cfg
// beside the host, one line per partner:
//
//     key.cstracker=csp_3f9a...
//
// Writing "new" as a key (key.othersite=new) makes the host put a fresh key
// there itself, within a minute, with no restart. Deleting a line cancels that
// partner's key, again within a minute.
//
// What the API shows follows the launcher's own rules: no rating, rank or
// rating change while a player is in placements; 5v5 and Wingman kept apart;
// league and cup maps never move a rating. It never gives out money,
// inventory, Discord, PC details, addresses, country, friends or reports, and
// a ban only says what kind it was and who decided it, never the proof.
//
// The public description for partners is website/developers (the
// developers.example.com site). Keep the two in step.
//
// Routes:
//   GET /v1/partner/me                          which partner the key is, limits left
//   GET /v1/partner/players/{steamId}           profile, ranks, league team, ban status
//   GET /v1/partner/players?steamIds=a,b,c      the same for up to 25 players
//   GET /v1/partner/players/{steamId}/stats     totals, recorded averages, skill ratings, maps
//   GET /v1/partner/players/{steamId}/matches   match history, newest first
//   GET /v1/partner/players/{steamId}/bans      every ban the player has had
//   GET /v1/partner/matches/{matchId}           one map's full scoreboard
//   GET /v1/partner/bans?since=                 new, lifted and ended bans, oldest first
//   GET /v1/partner/leaderboard                 the ladder, live or for a past season
//
// ---------------------------------------------------------------------------

#include "csgo_project/database_manager.hpp"
#include "csgo_project/database_settings.hpp"

#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace cs {

struct PartnerRequest {
    std::string method;
    std::string path;           // without the query, e.g. /v1/partner/players/7656...
    std::string query;          // raw, without the '?'
    std::string authorization;  // the Authorization header as sent
    std::string peer;           // the caller's address, for the log
};

struct PartnerReply {
    int status = 404;
    std::string body;
    std::string cacheControl;
    // Extra response headers (the rate limit ones). Names and values never
    // carry line breaks; LocalCoordinator strips them anyway.
    std::vector<std::pair<std::string, std::string>> headers;
};

class PartnerService {
public:
    struct Settings {
        bool enabled = true;
        std::string publicUrl = "https://api.example.com";
        int perMinute = 60;
        int perDay = 20000;
        // partner name -> key
        std::map<std::string, std::string> keys;
    };

    void set_logger(std::function<void(const std::string&)> logger);

    // Reads (and on first run writes) csgo_project_partners.cfg, and the
    // database settings from csgo_project_db.cfg, in configDirectory.
    void configure(const std::filesystem::path& configDirectory);

    // For the tests: no files, the given keys and database.
    void configure_for_tests(const Settings& settings, const DatabaseSettings& database);

    // For the tests: a fixed clock (0 = the real one).
    void set_clock_for_tests(long long now) { testNow_ = now; }

    PartnerReply handle(const PartnerRequest& request);

private:
    struct Usage {
        long long minute = -1;
        int minuteCount = 0;
        long long day = -1;
        int dayCount = 0;
    };

    long long now() const;
    void log(const std::string& line) const;
    void reload_if_changed();
    void load_file();
    bool ensure_connected(std::string& errorOut);

    std::function<void(const std::string&)> logger_;
    mutable std::mutex mutex_;
    Settings settings_;
    DatabaseSettings databaseSettings_;
    DatabaseManager database_;
    std::filesystem::path configFile_;
    std::filesystem::file_time_type configWritten_{};
    long long lastConfigCheck_ = 0;
    bool fromFile_ = false;
    std::map<std::string, Usage> usage_;
    long long testNow_ = 0;
};

}  // namespace cs
