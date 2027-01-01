#include "csgo_project/discord_link_host.hpp"

#include "csgo_project/app_host.hpp"
#include "csgo_project/http_client.hpp"
#include "csgo_project/inventory_manager.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// The community host's side of reading Discord links (11 Nov 2026). See
// discord_link_host.hpp and discord_link_rules.hpp.

namespace cs::discord_link_host {
namespace {

using discord_link::LinkAnswer;

// How many look-ups one launcher may make in a minute. A player only ever
// asks about themselves, so this is only there to keep a broken or hostile
// launcher from hammering the bot; the Connect Discord screen asks every few
// seconds at most. An admin's look-ups have their own, equally small limit,
// so even a stolen admin account cannot sweep through Steam ids quickly.
constexpr int kOwnLookupsPerMinute = 30;
constexpr int kAdminLookupsPerMinute = 30;
// One answer per player is reused for this long, so a screen that asks four
// times as it opens costs the bot one question.
constexpr long long kAnswerReuseSeconds = 5;
// A player_discord row is written when something changed, or at most once an
// hour to move "last confirmed" on, never on every poll.
constexpr long long kRecordRefreshSeconds = 3600;
constexpr int kBotTimeoutMs = 4000;

const char* const kSettingsFile = "csgo_project_discord_status.cfg";
const char* const kNotSetUp = "Discord link checks are not set up on the community host yet.";
const char* const kBotAway = "Could not ask the community Discord bot just now. Try again shortly.";

struct Source {
    std::string url;    // the bot's address, no trailing slash
    std::string token;  // DISCORD_STATUS_TOKEN
};

// csgo_project_discord_status.cfg, read at most once a minute and made
// (empty, with instructions) the first time it is missing.
Source current_source()
{
    static std::mutex mutex;
    static Source cached;
    static long long readAt = 0;
    const long long now = static_cast<long long>(std::time(nullptr));
    std::lock_guard<std::mutex> lock(mutex);
    if (readAt != 0 && now - readAt < 60) {
        return cached;
    }
    readAt = now;
    const std::filesystem::path path = module_directory() / kSettingsFile;
    Source source;
    bool exists = false;
    {
        std::ifstream in(path);
        exists = static_cast<bool>(in);
        std::string line;
        while (std::getline(in, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
                line.pop_back();
            }
            if (line.rfind("bot_url=", 0) == 0) {
                source.url = line.substr(8);
            } else if (line.rfind("token=", 0) == 0) {
                source.token = line.substr(6);
            }
        }
    }
    while (!source.url.empty() && source.url.back() == '/') {
        source.url.pop_back();
    }
    // The address people copy from the launcher's discord_url is often the
    // callback; only the part before /v1/discord is the bot's base.
    const std::size_t endpoint = source.url.find("/v1/discord");
    if (endpoint != std::string::npos) {
        source.url.resize(endpoint);
    }
    if (!exists) {
        std::ofstream out(path, std::ios::trunc);
        out << "# Where the host asks the Discord bot which Discord account a player linked.\n"
            << "# bot_url: the bot's web address, the same one players' discord_url points at,\n"
            << "#          for example https://discord.example.com\n"
            << "# token:   a long random password you make up. Put the SAME password in the bot's\n"
            << "#          .env on the bot host as DISCORD_STATUS_TOKEN=<password>.\n"
            << "# Until both are filled in, launchers show \"Could not check right now\" for Discord.\n"
            << "bot_url=\n"
            << "token=\n";
        out.flush();
        if (!out) {
            debug_log("Could not write " + path.string() + "; Discord link checks stay off until it is filled in.");
        } else {
            debug_log("Made " + path.string() + ": fill in bot_url and token to turn on Discord link checks.");
        }
    }
    cached = source;
    return cached;
}

bool configured(const Source& source)
{
    return !source.url.empty() && source.token.size() >= 16;
}

std::string bearer(const Source& source)
{
    return "Authorization: Bearer " + source.token + "\r\n";
}

struct Recorded {
    bool linked = false;
    std::string discordUserId;
    std::string discordUsername;
    long long writtenAt = 0;
};

std::mutex g_mutex;  // guards everything below
discord_link::MinuteLimiter g_ownLimiter(kOwnLookupsPerMinute);
discord_link::MinuteLimiter g_adminLimiter(kAdminLookupsPerMinute);
struct Reused {
    LinkAnswer answer;
    long long at = 0;
};
std::unordered_map<unsigned long long, Reused> g_answers;
std::unordered_map<unsigned long long, Recorded> g_recorded;

// Saves a bot answer in player_discord unless the same was saved within the hour.
void remember(AppHost& host, unsigned long long subject, const LinkAnswer& answer)
{
    const long long now = static_cast<long long>(std::time(nullptr));
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        const auto found = g_recorded.find(subject);
        if (found != g_recorded.end() && found->second.linked == answer.linked &&
            found->second.discordUserId == answer.discordUserId &&
            found->second.discordUsername == answer.discordUsername &&
            now - found->second.writtenAt < kRecordRefreshSeconds) {
            return;
        }
        if (g_recorded.size() > 50000) {
            g_recorded.clear();
        }
        g_recorded[subject] = Recorded{answer.linked, answer.discordUserId, answer.discordUsername, now};
    }
    host.inventory().record_discord_link(subject, answer.linked, answer.discordUserId, answer.discordUsername);
}

// Reads a link from our own list.
LinkAnswer from_store(AppHost& host, unsigned long long subject, const std::string& whyNotBot)
{
    LinkAnswer answer;
    PlayerDiscordRow row;
    bool found = false;
    if (!host.inventory().stored_discord_link(subject, row, found) || !found ||
        discord_link::clean_discord_id(row.discordUserId).empty()) {
        answer.error = whyNotBot;
        return answer;
    }
    answer.answered = true;
    answer.fromStore = true;
    // A row marked unlinked still shows the id, so staff can match a ban; it
    // is the date that tells them it is old.
    answer.linked = true;
    answer.discordUserId = discord_link::clean_discord_id(row.discordUserId);
    answer.discordUsername = discord_link::clean_discord_name(row.discordUsername);
    answer.storedUnlinked = row.unlinkedAt != 0;
    answer.lastSeenAt = static_cast<long long>(row.unlinkedAt != 0 ? row.unlinkedAt : row.lastConfirmedAt);
    return answer;
}

}  // namespace

// Finds the Discord account of a player: the bot first, our own list when it
// does not answer.
LinkAnswer lookup(AppHost& host, unsigned long long subject, bool storedFallback)
{
    const long long now = static_cast<long long>(std::time(nullptr));
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        const auto found = g_answers.find(subject);
        if (found != g_answers.end() && now - found->second.at < kAnswerReuseSeconds) {
            return found->second.answer;
        }
    }

    LinkAnswer answer;
    const Source source = current_source();
    if (!configured(source)) {
        if (storedFallback) {
            return from_store(host, subject, kNotSetUp);
        }
        answer.error = kNotSetUp;
        return answer;
    }
    const HttpResponse response = http_get_url(
        source.url + "/v1/discord/status?steamId=" + std::to_string(subject), kBotTimeoutMs, bearer(source));
    if (response.statusCode == 401) {
        debug_log("The Discord bot refused the host's password for /v1/discord/status: token= in " +
                  std::string(kSettingsFile) + " must match DISCORD_STATUS_TOKEN in the bot's .env.");
    }
    if (!response.success || response.statusCode != 200 || !discord_link::parse_bot_status(response.body, answer)) {
        if (storedFallback) {
            return from_store(host, subject, kBotAway);
        }
        answer = LinkAnswer();
        answer.error = kBotAway;
        return answer;
    }

    remember(host, subject, answer);
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_answers.size() > 20000) {
        g_answers.clear();
    }
    g_answers[subject] = Reused{answer, now};
    return answer;
}

// Every request about Discord links comes in here.
std::string handle_service_request(AppHost& host, const std::string& body)
{
    unsigned long long asker = 0;
    std::string error;
    if (!host.inventory().verify_service_sender(body, asker, error)) {
        LinkAnswer refused;
        refused.error = error;
        return discord_link::service_answer_lines(refused);
    }

    // Whose link: the asker's own, unless an admin names somebody else.
    unsigned long long subject = asker;
    {
        std::string targetText;
        const std::string key = "\ntarget=";
        const std::string text = "\n" + body;
        const std::size_t at = text.find(key);
        if (at != std::string::npos) {
            const std::size_t start = at + key.size();
            const std::size_t end = text.find('\n', start);
            targetText = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (!targetText.empty() && targetText.back() == '\r') {
                targetText.pop_back();
            }
            subject = discord_link::parse_steam_id_text(targetText);
            if (subject == 0) {
                LinkAnswer refused;
                refused.error = "That player could not be identified.";
                return discord_link::service_answer_lines(refused);
            }
        }
    }
    const bool adminLookup = subject != asker;
    if (adminLookup && !host.inventory().is_staff(asker)) {
        debug_log("Refused a Discord link look-up of " + std::to_string(subject) + " by " +
                  std::to_string(asker) + ": not an admin.");
        LinkAnswer refused;
        refused.error = "Only admins can see another player's Discord account.";
        return discord_link::service_answer_lines(refused);
    }
    {
        const long long now = static_cast<long long>(std::time(nullptr));
        std::lock_guard<std::mutex> lock(g_mutex);
        const bool allowed = adminLookup ? g_adminLimiter.allow(asker, now) : g_ownLimiter.allow(asker, now);
        if (!allowed) {
            LinkAnswer refused;
            refused.error = "Too many Discord look-ups. Wait a minute and try again.";
            return discord_link::service_answer_lines(refused);
        }
    }
    return discord_link::service_answer_lines(lookup(host, subject, adminLookup));
}

// ---- the daily copy -------------------------------------------------------

namespace {

std::mutex g_copyMutex;
std::condition_variable g_copyWake;
bool g_copyStop = false;
std::thread g_copyThread;

// Copies the bot's links into our own list.
void copy_once(AppHost& host)
{
    const Source source = current_source();
    if (!configured(source)) {
        return;
    }
    const HttpResponse response = http_get_url(source.url + "/v1/discord/links", 20000, bearer(source));
    std::vector<discord_link::BotLink> links;
    if (!response.success || response.statusCode != 200 || !discord_link::parse_bot_links(response.body, links)) {
        debug_log("Discord links copy: the bot did not answer (" + std::to_string(response.statusCode) +
                  "); trying again tomorrow.");
        return;
    }
    std::unordered_set<unsigned long long> linkedNow;
    for (const discord_link::BotLink& link : links) {
        linkedNow.insert(link.steamId);
        LinkAnswer answer;
        answer.answered = true;
        answer.linked = true;
        answer.discordUserId = link.discordUserId;
        answer.discordUsername = link.discordUsername;
        remember(host, link.steamId, answer);
    }
    // Saved links the bot no longer has were disconnected. An empty list is
    // never taken as "everybody unlinked": that is far more likely a bot that
    // lost its records than a community that all pressed Disconnect.
    std::size_t unlinked = 0;
    if (!links.empty()) {
        std::vector<unsigned long long> saved;
        if (host.inventory().stored_linked_discord_steam_ids(saved)) {
            for (const unsigned long long steamId : saved) {
                if (linkedNow.count(steamId) == 0) {
                    LinkAnswer gone;
                    gone.answered = true;
                    remember(host, steamId, gone);
                    ++unlinked;
                }
            }
        }
    }
    debug_log("Discord links copy: " + std::to_string(links.size()) + " linked, " + std::to_string(unlinked) +
              " marked unlinked.");
}

}  // namespace

// The daily copy: every proven link the bot holds (GET /v1/discord/links) is
// saved in player_discord, and saved links the bot no longer has are marked
// unlinked.
void start_daily_copy(AppHost& host)
{
    std::lock_guard<std::mutex> lock(g_copyMutex);
    if (g_copyThread.joinable()) {
        return;
    }
    g_copyStop = false;
    g_copyThread = std::thread([&host]() {
        auto wait = std::chrono::minutes(3);
        for (;;) {
            {
                std::unique_lock<std::mutex> lock(g_copyMutex);
                if (g_copyWake.wait_for(lock, wait, [] { return g_copyStop; })) {
                    return;
                }
            }
            // A thread that throws ends the host: nothing here may escape.
            try {
                copy_once(host);
            } catch (...) {
                debug_log("Discord links copy failed; trying again tomorrow.");
            }
            wait = std::chrono::hours(24);
        }
    });
}

void stop_daily_copy()
{
    std::thread finishing;
    {
        std::lock_guard<std::mutex> lock(g_copyMutex);
        if (!g_copyThread.joinable()) {
            return;
        }
        g_copyStop = true;
        finishing = std::move(g_copyThread);
    }
    g_copyWake.notify_all();
    finishing.join();
}

}  // namespace cs::discord_link_host
