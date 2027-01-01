#pragma once

// ---------------------------------------------------------------------------
// Crash tickets (22 Dec 2026).
//
// the owner: when a player's game crashes in a new way, "it should save it and
// the launcher should tell them to open a ticket and where that file is
// located. It should have a button to auto create discord ticket for it".
//
// The crash file (.dmp) never leaves the player's PC. Only plain text about
// the crash travels: where it happened, when, the versions, and where the
// file is on their PC, so the ticket can ask them to drag it in.
//
// How the pieces fit (the same road as the identity unlock tickets):
//   launcher -> invsvc action "crash_ticket"        -> a row in crash_tickets
//   launcher -> invsvc action "crash_ticket_state"  -> has the bot opened it?
//   bot      -> GET  /v1/bot/crash/feed              -> the rows not handled yet
//   bot      -> POST /v1/bot/crash/done              -> "posted" with the
//               channel, or "not_in_server", or "failed"
//
// The launcher actions need the player's own identity token (a signed-in
// launcher). The bot routes use the bot's invite password, like /v1/bot/bans.
// Nothing secret is in the launcher.
//
// Rules:
//   * Only a launcher holding the account's identity token may ask.
//   * Only a player whose Discord account is linked (Connect Discord) gets a
//     row. Without a link the answer is state=no_discord and nothing is saved.
//   * One request per account per hour, and one waiting at a time. A request
//     the bot could not open because the player is not in the Discord server
//     does not start the hour, so they can join and press again, but every
//     request counts towards kMaxPerPlayerHour (round 2, 22 Dec 2026), so one
//     player can never use up the hourly limit for everybody.
//   * At most kMaxPerHourAll new requests an hour from everybody together.
//   * kWaitSeconds is the one time limit the launcher and the bot share
//     (round 2): the launcher waits that long, and after it the request is
//     "failed" for good. The feed only hands the bot requests with at least
//     kBotMarginSeconds left, so the bot never opens one after the launcher
//     has given up.
//   * The crash file may be a .dmp or the game's own .mdmp (round 2). Its
//     size in bytes travels to the bot, which never asks for a file over
//     Discord's limit (kDiscordFileLimit, 10,000,000 bytes) to be dragged in.
// ---------------------------------------------------------------------------

#include <cstddef>
#include <ctime>
#include <string>

namespace cs {

class DatabaseManager;

namespace crash_tickets {

constexpr long long kCooldownSeconds = 60 * 60;
constexpr long long kMaxPerHourAll = 60;
constexpr long long kMaxPerPlayerHour = 3;
constexpr long long kWaitSeconds = 3 * 60;
constexpr long long kBotMarginSeconds = 45;
constexpr long long kMaxFileSize = 1000LL * 1000 * 1000 * 1000;  // 1 TB: anything bigger is nonsense, read as 0
// Round 3 (22 Dec 2026): the one big file line on every side, exactly
// 10,000,000 bytes. A file above it is never asked to be dragged into Discord:
// the launcher, the bot (DISCORD_FILE_LIMIT) and the spec all use this number.
constexpr long long kDiscordFileLimit = 10000000LL;

// What the launcher sends. Every text is cleaned and cut on the host.
struct NewTicket {
    unsigned long long steamId = 0;
    long long crashedAt = 0;        // unix seconds, from the launcher
    std::string place;              // the part of the game and the place in it
    std::string code;               // the Windows error, in plain words
    std::string reason;             // the launcher's short reason, may be empty
    std::string launcherVersion;
    std::string gameVersion;
    std::string dumpPath;           // the .dmp or .mdmp on their PC, user name already swapped
    long long fileSize = 0;         // its size in bytes, 0 when the launcher did not say
    std::string logPath;            // the GAME CRASH .txt beside it, may be empty
    bool inMatch = false;
    std::string signature;          // short id of this kind of crash, may be empty
};

enum class OpenResult {
    Created,
    AlreadyWaiting,   // one is still waiting for the bot
    TooSoon,          // one was sent less than kCooldownSeconds ago
    TooManyTries,     // round 3: kMaxPerPlayerHour requests this hour already
    Busy,             // too many from everybody this hour
    Failed,
};

// The state the launcher is shown for one request.
//   new            waiting for the bot
//   posted         the ticket is open, channelUrl says where
//   not_in_server  the player is not in our Discord server
//   failed         the bot could not open it, or kWaitSeconds went by
//   unknown        no such request for this account
struct TicketState {
    std::string state;
    std::string channelUrl;
};

bool ensure_tables(DatabaseManager& database, std::string& errorOut);

// idOut is the new request, or the one that is still waiting (AlreadyWaiting)
// or the last one (TooSoon). waitOut is how many seconds until the next one is
// allowed (TooSoon only).
OpenResult open_ticket(DatabaseManager& database, const NewTicket& ticket, std::time_t now,
                       unsigned long long& idOut, long long& waitOut, std::string& errorOut);

// Only for the account that asked: another account's number reads "unknown".
bool ticket_state(DatabaseManager& database, unsigned long long id, unsigned long long steamId, std::time_t now,
                  TicketState& stateOut, std::string& errorOut);

// The rows the bot has not handled yet with at least kBotMarginSeconds of
// kWaitSeconds left, as {"ok":true,"tickets":[...]}. Each has "expiresIn",
// the seconds left by the host's clock, so the bot need not trust its own.
// Rows past kWaitSeconds are marked failed here.
bool feed_json(DatabaseManager& database, std::time_t now, std::string& jsonOut, std::string& errorOut);

// The bot's answer. result is "posted", "not_in_server" or "failed". Only a
// row still "new" and less than kWaitSeconds old changes, so a repeat is
// harmless. foundOut is false when the row was already handled or does not
// exist. Round 3: tooLateOut is true when the answer came after kWaitSeconds:
// the launcher has already shown "failed", so the row is marked failed and the
// bot tells the player in the ticket it just opened that it is the one to use.
bool mark_done(DatabaseManager& database, unsigned long long id, const std::string& result,
               const std::string& guildId, const std::string& channelId, std::time_t now, bool& foundOut,
               bool& tooLateOut, std::string& errorOut);

// Pure helpers, kept apart so they can be tested without a database.
std::string clean_text(const std::string& raw, std::size_t maxLength);
// A Windows path to a .dmp or .mdmp file, or empty. The part after "\Users\"
// is always %USERNAME%, so no Windows user name is ever saved.
std::string clean_dump_path(const std::string& raw);
// The same for the .txt crash log, or empty.
std::string clean_log_path(const std::string& raw);
bool valid_discord_id(const std::string& id);
bool valid_result(const std::string& result);
// The launcher's "filesize" line as bytes: digits only, 0 to kMaxFileSize,
// anything else (missing, negative, rubbish) is 0, "not known".
long long clean_file_size(const std::string& raw);

}  // namespace crash_tickets
}  // namespace cs
