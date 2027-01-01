// The address of each player's Steam picture. See steam_pictures.hpp.
#include "csgo_project/steam_pictures.hpp"

#include "csgo_project/database_manager.hpp"
#include "csgo_project/steam_avatars.hpp"

#ifdef _WIN32
#include "csgo_project/http_client.hpp"
#endif

#include <chrono>
#include <cstdlib>
#include <thread>
#include <vector>

namespace cs::steam_pictures {

namespace {

constexpr unsigned long long kFirstSteamId = 76561197960265728ULL;

std::string cell(const DbRow& row, std::size_t index)
{
    return index < row.columns.size() && row.columns[index] ? *row.columns[index] : std::string();
}

}  // namespace

// True for a picture address that is really Steam's.
bool good_address(const std::string& url)
{
    const std::string scheme = "https://";
    if (url.size() > kMostLetters || url.rfind(scheme, 0) != 0) {
        return false;
    }
    const std::size_t slash = url.find('/', scheme.size());
    if (slash == std::string::npos || slash + 1 >= url.size()) {
        return false;
    }
    // avatars.steamstatic.com, avatars.<one word>.steamstatic.com, and the older one.
    const std::string host = url.substr(scheme.size(), slash - scheme.size());
    if (host != "avatars.steamstatic.com" && host != "steamcdn-a.akamaihd.net") {
        const std::string start = "avatars.";
        const std::string end = ".steamstatic.com";
        if (host.size() <= start.size() + end.size() || host.rfind(start, 0) != 0 ||
            host.compare(host.size() - end.size(), end.size(), end) != 0) {
            return false;
        }
        for (std::size_t i = start.size(); i < host.size() - end.size(); ++i) {
            const char c = host[i];
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) {
                return false;
            }
        }
    }
    for (std::size_t i = slash; i < url.size(); ++i) {
        const char c = url[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/' || c == '_' ||
              c == '-' || c == '.')) {
            return false;
        }
    }
    return url.find("..", slash) == std::string::npos;
}

// Steam's public profile page for one player.
Answer ask_steam(unsigned long long steamId)
{
    Answer answer;
#ifdef _WIN32
    const HttpResponse response = http_get_url(profile_xml_url(steamId), kStepMs);
    answer.status = static_cast<int>(response.statusCode);
    answer.body = response.body;
#else
    static_cast<void>(steamId);
#endif
    return answer;
}

// Asks Steam for new names and pictures of the players who were on lately, a few
// at a time.
PassResult pass(DatabaseManager& database, const Ask& ask, const std::function<bool()>& keepGoing, long long now,
                int pauseMs, long long slowMs, long long passMs)
{
    PassResult result;
    std::vector<DbRow> due;
    // Signed in within the last day and not asked about for most of a day. In
    // no fixed order, so one profile Steam never answers for can't hold up the rest.
    if (!database.query("SELECT steam_id, steam_avatar_checked_at FROM players"
                        " WHERE steam_id > ? AND last_login_at >= ? AND last_login_at > steam_avatar_checked_at"
                        " AND steam_avatar_checked_at < ? ORDER BY RAND() LIMIT ?",
                        {kFirstSteamId, now - 86400, now - kAskAgainSeconds, kSignedInEachPass}, due)) {
        result.error = database.last_error();
        return result;
    }
    if (due.size() < static_cast<std::size_t>(kSignedInEachPass)) {
        // The one-time fill: never asked about, not here lately. After it, or
        // after a removal (steam_avatar_checked_at = the time), nobody matches.
        std::vector<DbRow> fill;
        if (!database.query("SELECT steam_id, steam_avatar_checked_at FROM players"
                            " WHERE steam_id > ? AND last_login_at < ? AND steam_avatar_checked_at = 0"
                            " ORDER BY RAND() LIMIT ?",
                            {kFirstSteamId, now - 86400, kFillEachPass}, fill)) {
            result.error = database.last_error();
            return result;
        }
        due.insert(due.end(), fill.begin(), fill.end());
    }

    using Clock = std::chrono::steady_clock;
    const auto since = [](Clock::time_point start) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
    };
    const Clock::time_point started = Clock::now();
    int failed = 0;
    for (std::size_t i = 0; i < due.size(); ++i) {
        if (!keepGoing() || since(started) >= passMs) {
            return result;  // whoever is left is still due the next time
        }
        if (i != 0 && pauseMs > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(pauseMs));
        }
        // As a number everywhere: a Steam id compared as text loses its last digits.
        const std::string idText = cell(due[i], 0);
        const unsigned long long steamId = std::strtoull(idText.c_str(), nullptr, 10);
        const long long checkedAt = std::strtoll(cell(due[i], 1).c_str(), nullptr, 10);
        const Clock::time_point askedAt = Clock::now();
        const Answer answer = ask(steamId);
        const bool slow = since(askedAt) > slowMs;
        ++result.asked;
        if (answer.status == 429 || answer.status == 403) {
            result.restSeconds = 3600;  // Steam says slow down
            return result;
        }
        if (slow || answer.status <= 0 || answer.status >= 500) {
            if (++failed >= 2) {
                result.restSeconds = 600;
                return result;
            }
            continue;
        }
        std::string url;
        if (answer.status == 200 && answer.body.find("<steamID64>" + idText + "</steamID64>") != std::string::npos) {
            url = avatar_url_from_profile_xml(answer.body);
        }
        const bool good = good_address(url);
        // Without a good answer the address already held stays. The old time in
        // the WHERE: a removal made while Steam was answering is never undone.
        const bool saved =
            good ? database.execute("UPDATE players SET steam_avatar_url = ?, steam_avatar_checked_at = ?"
                                    " WHERE steam_id = ? AND steam_avatar_checked_at = ?",
                                    {url, now, steamId, checkedAt})
                 : database.execute("UPDATE players SET steam_avatar_checked_at = ?"
                                    " WHERE steam_id = ? AND steam_avatar_checked_at = ?",
                                    {now, steamId, checkedAt});
        if (!saved) {
            result.error = database.last_error();
            return result;
        }
        result.saved += good ? 1 : 0;
    }
    return result;
}

}  // namespace cs::steam_pictures
