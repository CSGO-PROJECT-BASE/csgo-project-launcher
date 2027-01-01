#pragma once

// ---------------------------------------------------------------------------
// Identity token reset requests (14 Nov 2026).
//
// Every player's launcher holds an identity token for their Steam account
// (players.auth_token). The first launcher to sign in to an account is given
// it, and from then on the host only accepts that account's requests from a
// launcher holding the same token. A new PC, a fresh Windows or a deleted
// AppData folder loses the token, and the host then refuses the account with
// "identity_mismatch|...".
//
// The owner's rules for that case:
//   * The launcher makes it obvious and does NOT let the player into the
//     account (the old launcher quietly carried on with the local inventory).
//   * The lock screen has a button that opens a ticket. The ticket carries
//     everything staff need to decide on a reset.
//   * Only a moderator resets the token, from the Discord bot (a button on
//     the ticket, or /cs mod resettoken). Nothing resets by itself.
//
// How the pieces fit:
//   launcher  -> invsvc action "identity_ticket"  -> a row in identity_tickets
//   bot       -> GET  /v1/bot/identity/feed       -> the rows not posted yet
//   bot       -> POST /v1/bot/identity/posted     -> "I opened a ticket for it"
//   moderator -> POST /v1/bot/identity/reset      -> auth_token emptied, the
//                next sign-in from the player's launcher is given a new one
//   moderator -> POST /v1/bot/identity/refuse     -> the request is closed
//
// The bot routes use the bot's invite password, like /v1/bot/bans.
// ---------------------------------------------------------------------------

#include <cstddef>
#include <ctime>
#include <string>

namespace cs {

class DatabaseManager;
namespace json { class Value; }

namespace identity_tickets {

// One LAUNCHER may send one request every this many seconds, and only one of
// its requests can be waiting at a time. Anyone can send one for any Steam id
// (the launcher that sends it is, by definition, not trusted for that account).
//
// 22 Dec 2026: counted for each launcher, not for the account. Counted for the
// account, a stranger could keep one request waiting for somebody else for
// ever, and that player could never send their own. What keeps the staff
// channel from being flooded is the number from one address in an hour.
constexpr long long kCooldownSeconds = 15 * 60;
constexpr int kPerAddressAnHour = 6;

// The player's own words are cut to this many characters.
constexpr std::size_t kMaxNoteLength = 300;

struct NewTicket {
    unsigned long long steamId = 0;
    std::string persona;          // Steam name the launcher sees
    std::string note;             // what the player typed, may be empty
    std::string installId;        // %APPDATA%\CsgoProject\install_id.txt
    std::string launcherVersion;
    std::string pcName;           // the Windows computer name
    bool hadLocalToken = false;   // false: new install or new PC
    std::string peerAddress;      // where the request came from
    // 22 Dec 2026: sha256 of a key only the asking launcher holds. A yes from
    // staff opens the account to that launcher and to nobody else.
    std::string challenge;
    // Admins only: made up by the host for this request, "7A3F-09BC", and typed
    // into the VPS file. A player has none, and staff are never asked for one
    // (the owner, 23 Dec 2026: "Keep token resets as they were").
    std::string matchCode;
    int mostFromAddress = kPerAddressAnHour;
    // An admin's, for when Steam is down: never shown to the bot. Only the
    // file on the VPS can say yes to it.
    bool forVps = false;
};

enum class OpenResult {
    Created,
    AlreadyWaiting,  // this launcher's own request is still open
    TooSoon,         // it sent one less than kCooldownSeconds ago, or the address many
    Failed,
};

// Creates the two tables the first time it is called (cheap after that).
bool ensure_tables(DatabaseManager& database, std::string& errorOut);

// Opens a request. idOut is the new (or the still waiting) request number, and
// codeOut an admin's code for the VPS.
OpenResult open_ticket(DatabaseManager& database, const NewTicket& ticket, std::time_t now,
                       unsigned long long& idOut, std::string& codeOut, std::string& errorOut);

// The requests the bot has not posted yet, with what the host knows about
// each account and its ban (add_ban), as {"ok":true,"tickets":[...]}. For staff
// only: nothing but the Discord bot's own route (with its key) may ask.
bool feed_json(DatabaseManager& database, std::string& jsonOut, std::string& errorOut);

// Puts the account's ban as it stands now into an answer for staff: "banned"
// says whether a ban keeps it out of the launcher; "banReason" and "banUntil"
// (0 = no end) come with it. All three are left out when the bans could not be
// read. Never for an answer a player gets.
void add_ban(DatabaseManager& database, unsigned long long steamId, json::Value& answer);

// The bot opened a ticket channel (or staff post) for request `id`.
bool mark_posted(DatabaseManager& database, unsigned long long id, const std::string& channelId,
                 std::time_t now, std::string& errorOut);

// Empties the account's identity token. byWho is the moderator, as the bot
// words it ("name (Discord id)"). ticketId may be 0 (the slash command).
// shownNameOut is the account's name; hadTokenOut is false when there was
// no token to reset. foundOut is false when there is no such account.
//
// 22 Dec 2026: a brand new player who cannot open Steam's website has no
// account yet. A yes to THEIR request (ticketId) is found all the same,
// newAccountOut is true, and their launcher may make the account.
//
// 23 Dec 2026: with a ticketId that is not open any more, closedOut is true and
// nothing at all was changed.
bool reset_token(DatabaseManager& database, unsigned long long steamId, const std::string& byWho,
                 unsigned long long ticketId, std::time_t now, std::string& shownNameOut, bool& foundOut,
                 bool& hadTokenOut, bool& newAccountOut, bool& closedOut, std::string& errorOut);

// ---- 22 Dec 2026: a yes from staff is for one launcher (account_claim_rules.hpp)
//
// How long that launcher has to use it.
constexpr long long kGrantSeconds = 48LL * 3600;

// How long a yes typed on the VPS can be used.
constexpr long long kVpsGrantSeconds = 30 * 60;

// Whether anybody ever reset this account's sign-in.
bool was_reset(DatabaseManager& database, unsigned long long steamId, bool& resetOut, std::string& errorOut);

// The number of this launcher's request that the VPS said yes to, else 0.
bool find_vps_grant(DatabaseManager& database, unsigned long long steamId, const std::string& challenge,
                    std::time_t now, unsigned long long& ticketOut, std::string& errorOut);

// Whether staff said yes to a launcher for this account and it has not come
// yet, and the request's number when `challenge` is that launcher's (else 0).
bool find_grant(DatabaseManager& database, unsigned long long steamId, const std::string& challenge, std::time_t now,
                bool& waitingOut, unsigned long long& ticketOut, std::string& errorOut);
// Uses it up. usedOut is false when somebody was quicker.
bool use_grant(DatabaseManager& database, unsigned long long ticketId, std::time_t now, bool& usedOut,
               std::string& errorOut);
// The player let themselves in: their waiting requests are finished, and a yes
// that was not used yet is taken back.
bool close_waiting(DatabaseManager& database, unsigned long long steamId, const std::string& byWho, std::time_t now,
                   std::string& errorOut);

// Closes a request without a reset.
bool refuse(DatabaseManager& database, unsigned long long id, const std::string& byWho, std::time_t now,
            bool& foundOut, std::string& errorOut);

// Pure helpers, kept apart so they can be tested without a database.
std::string clean_text(const std::string& raw, std::size_t maxLength);
bool valid_steam_id(unsigned long long steamId);

}  // namespace identity_tickets
}  // namespace cs
