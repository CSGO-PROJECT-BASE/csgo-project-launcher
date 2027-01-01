// Reads the database settings from a file beside the host. The login is only
// in that file.

#pragma once

#include <filesystem>
#include <string>

namespace cs {

// Connection settings for the MariaDB backend, loaded from
// csgo_project_db.cfg next to the launcher executable. Credentials live
// only in that file (gitignored) — never hardcoded in the source.
struct DatabaseSettings {
    bool enabled = false;
    std::string host = "127.0.0.1";
    unsigned int port = 3306;
    std::string user = "csgo_project";
    std::string password;
    std::string database = "csgo_project";
    int connectTimeoutSeconds = 4;
    // How long one statement may run before the connection gives up on it.
    // 0 = the same as connectTimeoutSeconds, which is right for the players'
    // requests. The host upkeep's own connection sets a long one (8 Nov 2026):
    // its background jobs are meant to take a while, and at 4 seconds the
    // float medal pass and the quick sell index never finished.
    int readTimeoutSeconds = 0;
    // Shared secret required from remote launchers when this machine hosts the
    // inventory service. Empty = hosted service disabled (local play only).
    std::string apiToken;
    // 22 Dec 2026: the website's page for verifying without Discord (Discord
    // is blocked in Russia). Empty = not live yet, and the launcher's sign-up
    // screen does not offer it. Only an https:// address is kept.
    std::string webVerifyUrl;
    // 22 Dec 2026: accepting the terms (legal_rules.hpp). The version of each
    // page players must have accepted; raising one asks everyone once more.
    // legal_min_age can only raise the lowest age. legal_change_note: one or
    // two English lines on what changed, shown when asking again. legal_fps:
    // 1 once the launcher really collects FPS, which shows the FPS switch.
    std::string legalTermsVersion = "1";
    std::string legalEulaVersion = "1";
    std::string legalPrivacyVersion = "1";
    int legalMinAge = 13;
    std::string legalChangeNote;
    bool legalFps = false;
    // 23 Dec 2026: where the FPS switch starts for a player never asked before
    // (legal_fps_starts_on, 1 or 0). the owner wants on; a solicitor must say
    // whether that is allowed, so it is one setting. Nothing is collected
    // while legal_fps is 0, whatever this says.
    bool legalFpsStartsOn = true;
    // 23 Dec 2026: messages_page_open=1 shows the launcher's Messages button
    // (the website's Messages page). Off until that page has passed review
    // and is live.
    bool messagesPageOpen = false;
    // 27 Dec 2026: join_in_launcher=1 lets new players join in the launcher with
    // no code (join_launcher_rules.hpp). Missing or anything else means off.
    bool joinInLauncher = false;
    // 29 Dec 2026: join_skip_discord=1 lets players who joined in the launcher
    // put off the Discord step while the Messages page isn't open. Off unless set.
    bool joinSkipDiscord = false;
    // NOTE: the old admin_token shared secret is gone. Admin authority now
    // comes exclusively from the server-side admin_whitelist table, checked
    // per request against the sender's authenticated Steam id.
    // 20 Dec 2026: the CSFloat key. Only the host has it (the launchers ask
    // the host for prices); never printed or logged. Empty = no live prices,
    // the sheet answers as before.
    std::string csfloatApiKey;
    // 20 Dec 2026 (review; the owner said yes): the thin-market rule, ON by
    // default: a listing price only when 3 listings come back, else the
    // middle of the last 5 sales, else the sheet. csfloat_thin_market_rule=0
    // turns it off.
    bool csfloatThinMarketRule = true;
};

// Connection settings for player machines: where the hosted inventory service
// lives. Shipped with the launcher (csgo_project_service.cfg) — contains
// no database credentials, only a URL and the shared access token.
struct ServiceSettings {
    std::string serviceUrl;  // e.g. http://203.0.113.10:3100 — empty = disabled
    std::string token;
    /**
     * Where the Discord link endpoints live, when that is not the inventory
     * service.
     *
     * A SEPARATE URL because they are a separate machine. The Discord link
     * flow needs an OAuth client secret and the ability to rename members in
     * the Discord server, and only the community bot has either -- so
     * /v1/discord/authorize-url, /status and /unlink are answered by the bot,
     * which is hosted somewhere else entirely from the inventory service.
     *
     * Empty falls back to the inventory service URL, which is what every
     * launcher did before this field existed.
     */
    std::string discordUrl;
};

// Loads settings from `path`. Missing file or keys leave defaults intact
// (enabled defaults to false, so the launcher runs in local TSV mode).
DatabaseSettings load_database_settings(const std::filesystem::path& path);

// Writes a commented template config (disabled by default) if — and only if —
// no file exists yet, so users know where to put their credentials.
void write_database_settings_template_if_missing(const std::filesystem::path& path);

ServiceSettings load_service_settings(const std::filesystem::path& path);
void write_service_settings_template_if_missing(const std::filesystem::path& path);

}  // namespace cs
