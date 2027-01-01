// Reads the database settings from a file beside the host. The login is only
// in that file. What other files may use from here is listed in
// database_settings.hpp.

#include "csgo_project/database_settings.hpp"

#include <cstdlib>
#include <fstream>

namespace cs {

namespace {

std::string trim(const std::string& value)
{
    std::size_t start = 0;
    while (start < value.size() && std::isspace(static_cast<unsigned char>(value[start])) != 0) {
        ++start;
    }
    std::size_t end = value.size();
    while (end > start && std::isspace(static_cast<unsigned char>(value[end - 1])) != 0) {
        --end;
    }
    return value.substr(start, end - start);
}

}  // namespace

// Loads settings from `path`. Missing file or keys leave defaults intact
// (enabled defaults to false, so the launcher runs in local TSV mode).
DatabaseSettings load_database_settings(const std::filesystem::path& path)
{
    DatabaseSettings settings;

    std::ifstream file(path);
    if (!file) {
        return settings;
    }

    std::string line;
    while (std::getline(file, line)) {
        const std::string trimmed = trim(line);
        if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';') {
            continue;
        }
        const std::size_t separator = trimmed.find('=');
        if (separator == std::string::npos) {
            continue;
        }
        const std::string key = trim(trimmed.substr(0, separator));
        const std::string value = trim(trimmed.substr(separator + 1));

        if (key == "enabled") {
            settings.enabled = value == "1" || value == "true" || value == "yes";
        } else if (key == "host") {
            settings.host = value;
        } else if (key == "port") {
            settings.port = static_cast<unsigned int>(std::strtoul(value.c_str(), nullptr, 10));
        } else if (key == "user") {
            settings.user = value;
        } else if (key == "password") {
            settings.password = value;
        } else if (key == "database") {
            settings.database = value;
        } else if (key == "connect_timeout") {
            settings.connectTimeoutSeconds = std::atoi(value.c_str());
        } else if (key == "api_token") {
            settings.apiToken = value;
        } else if (key == "legal_terms_version") {
            settings.legalTermsVersion = value;
        } else if (key == "legal_eula_version") {
            settings.legalEulaVersion = value;
        } else if (key == "legal_privacy_version") {
            settings.legalPrivacyVersion = value;
        } else if (key == "legal_min_age") {
            settings.legalMinAge = std::atoi(value.c_str());
        } else if (key == "legal_change_note") {
            settings.legalChangeNote = value.substr(0, 300);
        } else if (key == "legal_fps") {
            settings.legalFps = value == "1" || value == "true" || value == "yes";
        } else if (key == "legal_fps_starts_on") {
            settings.legalFpsStartsOn = !(value == "0" || value == "false" || value == "no");
        } else if (key == "messages_page_open") {
            settings.messagesPageOpen = value == "1" || value == "true" || value == "yes";
        } else if (key == "join_skip_discord") {
            settings.joinSkipDiscord = value == "1" || value == "true" || value == "yes";
        } else if (key == "join_in_launcher") {
            settings.joinInLauncher = value == "1" || value == "true" || value == "yes";
        } else if (key == "web_verify_url") {
            // 22 Dec 2026: shown on the sign-up screen only once it is set.
            settings.webVerifyUrl = value.rfind("https://", 0) == 0 && value.size() < 300 ? value : std::string();
        } else if (key == "csfloat_api_key") {
            settings.csfloatApiKey = value;
        } else if (key == "csfloat_thin_market_rule") {
            settings.csfloatThinMarketRule = !(value == "0" || value == "false" || value == "no");
        }
        // "admin_token" is deliberately ignored: admin authority now comes
        // exclusively from the server-side admin_whitelist table.
    }

    return settings;
}

// Writes a commented template config (disabled by default) if — and only if — no
// file exists yet, so users know where to put their credentials.
void write_database_settings_template_if_missing(const std::filesystem::path& path)
{
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) {
        return;
    }

    std::ofstream file(path);
    if (!file) {
        return;
    }

    file << "# CS:GO Project — MariaDB connection settings\n"
            "# Set enabled=1 and fill in your credentials to make MariaDB the\n"
            "# authoritative inventory store. While enabled=0 (or the database is\n"
            "# unreachable) the launcher keeps using its local TSV state file.\n"
            "#\n"
            "# api_token: set a long random string to also HOST the inventory service\n"
            "# for remote players (their csgo_project_service.cfg must carry the\n"
            "# same token). Leave empty to keep the hosted service disabled.\n"
            "#\n"
            "# This file is read once at launcher startup. NEVER ship this file to\n"
            "# players — it contains the database password.\n"
            "enabled=0\n"
            "host=127.0.0.1\n"
            "port=3306\n"
            "user=csgo_project\n"
            "password=\n"
            "database=csgo_project\n"
            "connect_timeout=4\n"
            "api_token=\n"
            "\n"
            "# csfloat_api_key: the CSFloat key. With it this host prices every item from\n"
            "# CSFloat first (the sheet when CSFloat has none) and the launchers take their\n"
            "# prices from here. Keep it secret; leave it empty for sheet prices only.\n"
            "# It is only used while csgo_project_month_prices.cfg says month_prices=1.\n"
            "csfloat_api_key=\n"
            "# csfloat_thin_market_rule=1 (the default): use a CSFloat listing only when 3\n"
            "# are listed, else the middle of the last 5 sales, else the sheet. 0: the\n"
            "# cheapest listing, else the newest sale.\n"
            "csfloat_thin_market_rule=1\n";
}

namespace {

/**
 * Turns whatever somebody put in `discord_url` into a base URL the launcher
 * can append paths to.
 *
 * THIS IS NOT TIDINESS. Setting this up means copying a URL out of the Discord
 * developer portal and a second, different one into this file, and the two
 * look almost identical -- the portal wants the full CALLBACK address
 * (http://host:port/v1/discord/callback) and this wants only the part in front
 * of it. Pasting the callback here is the obvious mistake, and it failed in
 * the least helpful way available: the launcher appended its own path to the
 * end, producing ".../v1/discord/callback/v1/discord/status", which is not a
 * URL any server answers. The bridge call failed in about fifty microseconds
 * -- too fast to have touched the network -- and the page said only "Could not
 * check your Discord link. Try again shortly."
 *
 * So the three near-miss spellings are simply accepted:
 *
 *   no scheme          "host:8081"            -> https:// is assumed (26 Oct 2026)
 *   a trailing slash   "http://host:8081/"    -> removed
 *   the callback path  ".../v1/discord/..."   -> cut back to the base
 *
 * Anything else is left exactly as written. This corrects a known mistake; it
 * does not try to guess at a URL nobody can read.
 */
std::string normalise_discord_url(const std::string& raw)
{
    std::string url = trim(raw);
    if (url.empty()) {
        return url;
    }

    // Everything from the endpoint path onwards belongs to the launcher, not
    // to the setting. Matched on the shared prefix so the callback, the status
    // path or the authorise path are all cut back to the same base.
    const std::size_t endpoint = url.find("/v1/discord");
    if (endpoint != std::string::npos) {
        url.erase(endpoint);
    }

    while (!url.empty() && url.back() == '/') {
        url.pop_back();
    }

    // Scheme last, so it is not confused by the "//" in an address that
    // already had one.
    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) {
        url = "https://" + url;
    }
    return url;
}

// EVERYTHING GOES OVER HTTPS (26 Oct 2026). The host and the Discord bot
// both answer on secure addresses now. A settings file from an older
// launcher, or one a player never replaced, can still name the old plain
// addresses, so those two are swapped for the secure ones here, every time
// the file is read. Any other address is left exactly as written.
constexpr const char* kSecureHostUrl = "https://api.example.com";
constexpr const char* kSecureDiscordUrl = "https://discord.example.com";

std::string secure_service_url(const std::string& raw)
{
    return raw == "http://api.example.com" ? std::string(kSecureHostUrl) : raw;
}

std::string secure_discord_url(const std::string& url)
{
    if (url == "http://discord.example.com") {
        return kSecureDiscordUrl;
    }
    return url;
}

}  // namespace

// Reads which host the launcher talks to.
ServiceSettings load_service_settings(const std::filesystem::path& path)
{
    ServiceSettings settings;
    bool discordUrlGiven = false;

    std::ifstream file(path);
    if (!file) {
        return settings;
    }

    std::string line;
    while (std::getline(file, line)) {
        const std::string trimmed = trim(line);
        if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';') {
            continue;
        }
        const std::size_t separator = trimmed.find('=');
        if (separator == std::string::npos) {
            continue;
        }
        const std::string key = trim(trimmed.substr(0, separator));
        const std::string value = trim(trimmed.substr(separator + 1));

        if (key == "service_url") {
            // A slash on the end (9 Dec 2026: a player typed
            // https://host.example.com/) made every address start
            // "//v1/...", which the host answers with not_found. Dropped here.
            std::string url = secure_service_url(value);
            while (!url.empty() && url.back() == '/') {
                url.pop_back();
            }
            settings.serviceUrl = url;
        } else if (key == "token") {
            settings.token = value;
        } else if (key == "discord_url") {
            settings.discordUrl = secure_discord_url(normalise_discord_url(value));
            discordUrlGiven = true;
        }
    }

    // The community's Discord bot, for a file with no discord_url line at all.
    //
    // The copy of this file that ships in the game folder was made before the
    // setting existed, so it names only service_url and token. Without a
    // discord_url the launcher asked the HOST about the player's Discord link,
    // the host answered "not found" (the bot answers that, not the host), and
    // every player saw "Could not check your Discord link" (23 September 2026).
    //
    // Only when the line is missing: "discord_url=" written out and left
    // empty still means "use service_url", exactly as before, and any address
    // written in the file wins. If the bot moves, put its new address in the
    // shipped file, or change it here.
    if (!discordUrlGiven && !settings.serviceUrl.empty()) {
        settings.discordUrl = kSecureDiscordUrl;
    }

    return settings;
}

// Writes an example of that file when there is none.
void write_service_settings_template_if_missing(const std::filesystem::path& path)
{
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) {
        return;
    }

    std::ofstream file(path);
    if (!file) {
        return;
    }

    file << "# CS:GO Project — inventory service connection\n"
            "# Point service_url at the machine hosting the community database\n"
            "# (the launcher instance running with a filled-in csgo_project_db.cfg).\n"
            "# The token must match that host's api_token.\n"
            "#\n"
            "# Admin abilities are granted server-side (admin_whitelist table keyed by\n"
            "# Steam id) — there is no admin secret in this file, and adding one does\n"
            "# nothing.\n"
            "#\n"
            "# This file is safe to ship with the launcher — it contains no database\n"
            "# credentials. Leave service_url empty to play with local inventory only.\n"
            "service_url=\n"
            "token=\n"
            "\n"
            "# Where the Discord link lives, when it is not the inventory service.\n"
            "#\n"
            "# The Connect Discord button needs an OAuth client secret and the ability\n"
            "# to rename people in the Discord server, and only the community bot has\n"
            "# either — so the bot answers those endpoints, and it is hosted somewhere\n"
            "# else entirely. Point this at the bot, with no trailing slash, e.g.\n"
            "#   discord_url=https://discord.example.com\n"
            "#\n"
            "# Leave it empty to use service_url, which is what every launcher did\n"
            "# before this setting existed. This file is shipped to players, so this\n"
            "# must be an address their machines can reach — not a LAN address.\n"
            "discord_url=\n";
}

}  // namespace cs
