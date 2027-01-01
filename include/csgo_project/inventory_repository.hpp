// The players', items' and tables' database code: making and moving on the
// tables, and the shared parts. Each feature's reads and writes are in
// src/inventory_repository.

#pragma once

#include "csgo_project/weapon_charms.hpp"
#include "csgo_project/database_manager.hpp"
#include "csgo_project/member_perks.hpp"
#include "csgo_project/missions.hpp"
#include "csgo_project/models.hpp"
#include "csgo_project/player_lookup.hpp"
#include "csgo_project/quick_sell_wear.hpp"
#include "csgo_project/referral_rewards.hpp"
#include "csgo_project/season_rewards.hpp"

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cs {

struct ItemCatalogEntry;  // item_catalog.hpp

/** A friend this player brought in with their friend code. */
struct ReferralFriend {
    unsigned long long steamId = 0;
    std::string name;
    int matches = 0;        // finished 5v5 and Wingman matches (maps not left early)
    bool rewarded = false;  // both players have been given their cases
    bool refused = false;   // no reward for this one (the same PC)
    std::string caseName;   // what the VIEWER received for this friend ("" = not yet)
    int cases = 0;          // how many cases that was; 0 for the one case of before 20 Dec 2026
};

/** One thing staff should look at about friend and creator codes. */
struct ReferralAlert {
    unsigned long long id = 0;
    std::string kind;  // many, part_pc, no_pc, inviter_pc, used_pc
    unsigned long long inviterSteamId = 0;
    std::string inviterName;
    unsigned long long newSteamId = 0;
    std::string newName;
    bool creator = false;
    int paidCount = 0;
    long long createdAt = 0;
};

/** A creator code, with how many players used it and how many of those earned the reward. */
struct CreatorCodeRow {
    std::string code;
    unsigned long long steamId = 0;
    std::string ownerName;
    std::string label;
    long long createdAt = 0;
    long long joined = 0;
    long long finished = 0;
};

struct ReferralDesk {
    std::vector<CreatorCodeRow> codes;
    bool settingsKnown = false;  // false: the host is too old for what follows
    bool mayChange = false;      // this admin may change the amounts
    referral::Settings settings;
    std::vector<ReferralAlert> alerts;  // the last 60 days, newest first
};

/** The Missions page's "Invite a friend" panel. */
struct ReferralView {
    std::string code;          // this player's own friend code
    std::string referredBy;    // who brought them in ("" = nobody)
    bool canEnterCode = false; // new enough to still enter a friend's code
    std::string joinedCase;    // what this player received for joining ("" = not yet)
    int joinedCases = 0;       // how many cases that was; 0 for the one case of before 20 Dec 2026
    int matchesNeeded = 5;
    int rewardCases = 0;       // how many cases each of the two gets
    // Players who used this player's creator codes: numbers only. Who they
    // are is never sent, not even to the creator.
    int creatorUsed = -1;      // -1 = not a creator
    int creatorRewarded = 0;
    std::vector<ReferralFriend> friends;
};

// H4: how many admin actions were performed but NOT written to the audit log
// (see audit_admin_action). Non-zero means the audit trail has holes and the
// database was refusing writes while admins were working -- shown on the host
// heartbeat line.
unsigned long long admin_audit_failure_count();

// One equipped-loadout row (player_loadouts table).
struct LoadoutSlotRow {
    int team = 0;              // 0=Both, 1=CT, 2=T
    std::string slotName;      // e.g. "rifle_ak47", "knife", "gloves"
    unsigned long long itemInstanceId = 0;
};

// One storage container row (storage_units table).
struct StorageUnitRow {
    unsigned long long storageUnitId = 0;
    std::string unitName;
    std::time_t createdAt = 0;
};

// One friends-list relationship as seen from one player (friends table).
struct FriendLinkRow {
    unsigned long long steamId = 0;  // the other player
    std::string persona;
    int state = 0;  // 1 = accepted friend, 2 = incoming pending request, 3 = outgoing pending request
    std::time_t addedAt = 0;
    std::time_t lastSeenAt = 0;  // players.last_seen_at of the other player (presence)
    // Live status filled in by the inventory service (not persisted):
    // 0 = offline, 1 = online, 2 = away, 3 = queuing, 4 = in game,
    // -1 = not provided (older host; derive from lastSeenAt instead).
    int presence = -1;
};

// One trade offer (trade_history table).
struct TradeRow {
    unsigned long long tradeId = 0;
    unsigned long long senderSteamId = 0;    // player_a — created the offer
    unsigned long long receiverSteamId = 0;  // player_b — must accept it
    std::string senderPersona;
    std::string receiverPersona;
    // 0 = pending, 1 = completed, 2 = cancelled (sender), 3 = declined (receiver),
    // 4 = expired (nobody answered within kTradeOfferTtlSeconds),
    // 5 = countered (the receiver answered with an offer of their own; see
    //     counterOfTradeId on the offer that replaced this one).
    int status = 0;
    std::time_t createdAt = 0;
    std::time_t resolvedAt = 0;
    // When a pending offer stops being one. 0 on a row written by a host
    // without the column, which the launcher shows as "no expiry" and the
    // host treats as never expiring -- the backfill in ensure_schema makes
    // that a transient state on any host that has run this build once.
    std::time_t expiresAt = 0;
    // Up to 200 characters the sender attached. '' when none.
    std::string note;
    // The offer this one was sent in answer to, or 0. Set on a counter offer;
    // the original carries status 5 from the same transaction.
    unsigned long long counterOfTradeId = 0;

    // Money each side puts in, in US cents -- the same unit the price sheet
    // and the wallet use. Both may be non-zero; only the NET moves, and it
    // moves when the offer is ACCEPTED, inside the same transaction as the
    // items. Nothing is held while an offer is pending, which is why a
    // cancelled or declined offer needs no refund.
    long long senderCents = 0;    // player_a puts in
    long long receiverCents = 0;  // player_b puts in

    // Why the trade ended, when nobody ended it. A trade carrying a storage
    // unit cancels ITSELF (status 2) when the unit's contents change before
    // it is accepted; this is the sentence the page shows for that. Empty
    // for every trade a person resolved.
    std::string cancelReason;
};

// A player this player has blocked (player_blocks table, rows the player
// created). The other direction is never listed to anybody.
struct BlockRow {
    unsigned long long steamId = 0;  // the blocked player
    std::string persona;
    std::time_t createdAt = 0;
};

// One "looking for" entry (trade_wants table): a skin the player wants, with
// the wear range and StatTrak choice they set.
struct TradeWantRow {
    unsigned long long wantId = 0;
    unsigned long long definitionId = 0;
    std::string displayName;
    double wearMin = 0.0;
    double wearMax = 1.0;
    int statTrak = -1;  // -1 any, 0 must not be StatTrak, 1 must be
    std::time_t createdAt = 0;
};

// One owner of an item that satisfies a want (the answer to lfmatch). The
// item carries the same display fields a trade item does so the launcher
// draws it with the ordinary card and prices it from its own cache.
struct TradeWantMatchRow {
    unsigned long long wantId = 0;
    unsigned long long ownerSteamId = 0;
    std::string ownerPersona;
    std::time_t ownerLastSeenAt = 0;
    int ownerPresence = -1;  // filled by the inventory service (not persisted)
    InventoryItem item;
};

// One row of the Looking-for catalog search (item_definitions).
struct DefinitionSearchRow {
    unsigned long long definitionId = 0;
    std::string displayName;
    int itemType = 0;
    int rarity = 0;
};

// One item attached to a trade offer (trade_items joined with instance +
// definition display data so launchers can render and price it).
struct TradeItemRow {
    unsigned long long tradeId = 0;
    unsigned long long originalOwner = 0;
    unsigned long long newOwner = 0;
    InventoryItem item;  // dbItemId + display fields (name, float, seed, ...)
    // Non-zero when this item is not offered but CARRIED: it was inside the
    // storage unit with this item_id when the offer was made (the
    // trade_unit_contents snapshot). The unit itself is an ordinary row with
    // insideUnitItemId 0; its contents hang off it by this id.
    unsigned long long insideUnitItemId = 0;
};

// Per-admin capability flags (admin_whitelist table). The hosted service
// re-reads these on EVERY privileged request — a launcher build, config flag
// or client-reported role is never trusted.
struct AdminPermissions {
    bool spawnItems = false;       // grant items into any player's inventory
    bool banPlayers = false;       // ban / unban accounts
    bool manageInvites = false;    // generate / revoke invitation codes
    bool moderateReports = false;  // view / resolve player reports
    /**
     * Credit money into any wallet, and edit what a season pays out.
     *
     * A FIFTH FLAG rather than a reuse of spawnItems, which gates the shop on
     * the reasoning that stocking a shelf decides what enters inventories.
     * Money is different in kind: an item grant is one named thing, visible in
     * an inventory and traceable to a catalog entry, and money is fungible and
     * buys whatever the shop happens to stock -- including whatever the person
     * crediting it just put there. The two authorities are given and taken
     * separately because they are separate authorities.
     */
    bool creditWallet = false;
    bool any() const
    {
        return spawnItems || banPlayers || manageInvites || moderateReports || creditWallet;
    }
};

// Where a ban bites.
//
// The two enforcement points are genuinely different doors -- the backend
// service gate (every inventory/social/save call, i.e. the launcher itself)
// and the matchmaking queue gate -- and they used to share one row, so a
// search ban applied by mistake could only be undone by unbanning the account
// outright. `All` is the historical behaviour and the default.
enum class BanScope {
    All = 0,          // the account: launcher and matchmaking alike
    Launcher = 1,     // backend/inventory only
    Matchmaking = 2,  // may use the launcher, may not search for a game
};

// The wire/database spelling of a scope, and back. Unknown text reads as All,
// because a row nobody can classify must not silently stop being a ban.
const char* ban_scope_text(BanScope scope);
BanScope ban_scope_from_text(const std::string& text);

// One active or historical ban (player_bans table).
// LIFTING A BAN NEEDS A REASON (11 Dec 2026). In November two cheating bans
// were lifted within an hour and never put back, and nothing said why. Every
// lift by a person, from the Bans page or the Auto bans list, must say why;
// the reason is kept on the ban (player_bans.lift_reason) and in the admin
// audit. Bans that simply run out need none.
constexpr std::size_t kLiftReasonShortest = 5;
constexpr const char* kLiftReasonNeeded =
    "Say why the ban is being lifted (at least 5 letters). It is kept with the ban.";

// The reason with the spaces off each end, cut to 255 bytes on a whole
// character.
inline std::string trim_lift_reason(const std::string& reason)
{
    std::size_t start = 0;
    std::size_t end = reason.size();
    while (start < end && static_cast<unsigned char>(reason[start]) <= ' ') ++start;
    while (end > start && static_cast<unsigned char>(reason[end - 1]) <= ' ') --end;
    std::string out = reason.substr(start, end - start);
    if (out.size() > 255) {
        std::size_t at = 255;
        while (at > 0 && (static_cast<unsigned char>(out[at]) & 0xC0) == 0x80) --at;
        out.resize(at);
    }
    return out;
}

inline bool lift_reason_ok(const std::string& reason)
{
    return trim_lift_reason(reason).size() >= kLiftReasonShortest;
}

struct BanRow {
    unsigned long long banId = 0;
    unsigned long long steamId = 0;
    std::string persona;           // joined from players (may be empty)
    std::string reason;
    std::string discordId;         // from player_discord, "" when unknown (list_permanent_bans only)
    BanScope scope = BanScope::All;
    unsigned long long bannedBy = 0;
    std::time_t createdAt = 0;
    std::time_t expiresAt = 0;     // 0 = permanent
    // list_recently_lifted_bans only (11 Dec 2026).
    std::time_t liftedAt = 0;
    std::string liftReason;
};

// One player_discord row (11 Nov 2026): the Discord account a player linked,
// as the host last heard it from the Discord bot. Kept after an unlink
// (unlinkedAt set) so a ban can still be matched to the Discord id.
struct PlayerDiscordRow {
    unsigned long long steamId = 0;
    std::string discordUserId;     // as text: a 64-bit id
    std::string discordUsername;
    std::time_t linkedAt = 0;
    std::time_t lastConfirmedAt = 0;
    std::time_t unlinkedAt = 0;    // 0 = still linked
};

// One invitation code (invite_codes table).
struct InviteCodeRow {
    std::string code;
    unsigned long long createdBy = 0;
    std::time_t createdAt = 0;
    int maxUses = 1;
    int useCount = 0;
    std::time_t revokedAt = 0;     // 0 = live
    // When the code lapses if nobody uses it. Pushed a week forward by every
    // redemption. 0 = no deadline, which only legacy rows carry.
    std::time_t expiresAt = 0;
};

// One consumed invitation (invite_redemptions table).
struct InviteRedemptionRow {
    std::string code;
    unsigned long long steamId = 0;
    std::string persona;           // joined from players (may be empty)
    std::time_t redeemedAt = 0;
};

/**
 * How long a profile bio may be, in CHARACTERS.
 *
 * One number, here, because four layers have an opinion about it and three of
 * them being wrong is how a field silently truncates: the column is
 * VARCHAR(240), the repository truncates to this, the bridge refuses past it,
 * and the page's textarea counts down to it. The TypeScript mirror is
 * ProfileView.bioMaxLength, which the launcher SENDS rather than the page
 * hard-coding -- so a change here reaches the input box without a second edit.
 *
 * Characters and not bytes: the column is utf8mb4, and a limit counted in
 * bytes would give a bio written in Cyrillic a third of the room an English
 * one gets.
 */
constexpr std::size_t kMaxBioCharacters = 240;

/**
 * How many LINES a bio may occupy.
 *
 * Bios are multi-line: people format them, and flattening a three-line bio
 * into one was a bug. But the character cap alone does not bound the HEIGHT of
 * the block -- 240 newlines is 240 characters and would push the rest of
 * somebody's profile off the screen for everyone who opened it. This is what
 * actually bounds it; the sanitiser also collapses runs of blank lines, so the
 * limit cannot be spent on emptiness.
 */
constexpr std::size_t kMaxBioLines = 8;

/**
 * The chosen display name (players.display_name): length bounds, in
 * characters, and how often it may change. The column is VARCHAR(48), wide
 * enough for the maximum in any script; the bridge sends the maximum to the
 * page (ProfileView.nameMaxLength) rather than the page hard-coding it.
 */
constexpr std::size_t kDisplayNameMinLength = 2;
constexpr std::size_t kDisplayNameMaxLength = 24;
constexpr long long kDisplayNameCooldownSeconds = 24 * 60 * 60;
/**
 * What a name change costs when nobody has set a price, in US cents (the
 * wallet's unit). 1250 cents is 10 pounds at the launcher's GBP rate (0.80).
 * The live price is host_settings.name_change_price_cents, which admins change
 * from Items & Shop; this is only the column default and the fallback.
 *
 * NAMES ARE LOCKED ONCE CHOSEN (27 Sep 2026). A player's FIRST chosen name is
 * free -- they cannot queue without one -- and every change after that,
 * including going back to the Steam name, is bought in the Shop.
 */
constexpr long long kDefaultNameChangePriceCents = 1250;
/** Bounds an admin may set the price between: 1 cent to 1,000 dollars. */
constexpr long long kMinNameChangePriceCents = 1;
constexpr long long kMaxNameChangePriceCents = 100000;
/**
 * The characters a chosen name may contain, besides ASCII letters and digits:
 * a space, and these three. Nothing else -- the name is forced onto the
 * player on the game server and printed into chat, the console, the match
 * config and the Elo report, and every one of those has its own idea about
 * quotes, backslashes, semicolons, colour bytes and non-ASCII text (see the
 * mojibake'd item names of 2026-09-13). Mirrored by the profile page's
 * editor, which the bridge tells about it through ProfileView.nameAllowedExtra.
 */
constexpr const char* kDisplayNameAllowedExtra = " _-.";

// One chat message copied onto a chat report (player_report_chat table,
// 9 Dec 2026; see report_chat.hpp). Only the reported player's own messages.
struct ReportChatLine {
    std::time_t at = 0;
    std::string name;      // the name they had when they typed it
    std::string source;    // "game" (in a game server) or "lobby" (launcher veto chat)
    bool teamOnly = false; // team chat rather than all chat
    std::string matchId;
    std::string map;
    std::string text;
};

// One player report (player_reports table).
struct ReportRow {
    unsigned long long reportId = 0;
    unsigned long long reporterSteamId = 0;
    unsigned long long subjectSteamId = 0;
    std::string reporterPersona;
    std::string subjectPersona;
    std::string reason;
    std::time_t createdAt = 0;
    std::time_t resolvedAt = 0;    // 0 = open
    unsigned long long resolvedBy = 0;
    // Filed from a match scoreboard: the match, and its recording if the game
    // server reported one (file name and the game server's address). The
    // link is built by whoever knows where demos are uploaded.
    std::string matchId;
    std::string demoFile;
    std::string demoServer;
    std::string demoUrl;
    // Abusive text chat reports (9 Dec 2026): the reported player's newest
    // messages from the 3 days before the report, oldest first. Empty for
    // every other kind of report.
    std::vector<ReportChatLine> chat;
};

// One stored season window (shop_seasons table).
//
// The window itself is DERIVED, not decided -- cs::season_for() computes it
// from the calendar, and every client agrees without asking. The row exists so
// that season-scoped data has something to hang off: the shop rotation keys on
// season_number, and the end-of-season rank rewards will too. Writing the
// window down also makes "when did season 7 actually run?" answerable a year
// later, when the code that computes it may have moved on.
struct SeasonRow {
    int seasonNumber = 0;
    std::time_t startsAt = 0;
    std::time_t endsAt = 0;

    /**
     * True when an ADMIN set this window rather than the calendar.
     *
     * This is the flag that decides whether ensure_season may re-assert the
     * arithmetic over the row. Without it, the derived window would silently
     * overwrite an operator's edit on the very next request -- which is the
     * behaviour ensure_season had before seasons became editable, and was
     * correct then precisely because nothing else could write here.
     */
    bool overridden = false;
    unsigned long long updatedBy = 0;  // 0 = derived
    std::time_t updatedAt = 0;         // 0 = never edited

    /**
     * What a PLAYER is shown, or empty to derive it from the number.
     *
     * EMPTY IS NOT MISSING. It is the instruction to fall back to
     * cs::season_name(), which is what the launcher has always done and what
     * every row written before this column means -- so clearing a name is how
     * an operator puts a season back under the derived one, rather than
     * leaving it nameless.
     *
     * Separate from `overridden`, which is about the WINDOW. A name decides
     * nothing: not which shelf was on sale, not which matches counted. That is
     * why a season whose rewards have been paid can still be renamed while its
     * window is frozen.
     */
    std::string displayName;
};

// One shelf slot for one season (shop_rotation table).
//
// kind is "case" or "capsule" and decides which of the shop's two sections the
// row is drawn in. A season with no rows at all falls back to the launcher's
// built-in shelf, which is what every season before this feature existed did.
struct ShopRotationRow {
    int seasonNumber = 0;
    std::string kind;       // "case" | "capsule"
    int slot = 0;           // display order within the kind
    std::string itemName;   // resolved against the item catalog before it sells

    /**
     * The admin's nudge off the price sheet, as a percentage in -10..+10.
     *
     * THE PRICE IS NOT STORED, THE OFFSET IS. What a container is worth is a
     * fact the price sheet already knows, and a number typed into a panel
     * three months ago is a worse answer than the sheet's -- so the shelf
     * price is computed at read time from sheet_cents_for_key(itemName) and
     * this offset, and it follows the sheet the moment the sheet is
     * regenerated. The band is deliberately narrow: an admin may lean on a
     * price, not invent one.
     */
    int priceOffsetPercent = 0;

    /**
     * The price in US cents as it was computed when this row was saved.
     *
     * A FALLBACK, not the source of truth: read only when the price sheet has
     * no row for itemName at all (an unpriced container, EMPTY1 in the
     * sheet), so a shelf can still quote something rather than silently
     * dropping the item. Every other read recomputes.
     */
    int price = 0;
};

// One flash round (shop_flash_rounds table).
//
// GLOBAL SCARCITY: stockSold is a count across every player on the backend, and
// it is the reason a flash round cannot be a client-side idea. The claim is a
// row lock on the host (see claim_flash_stock); the shop page only ever draws
// what the host says is left.
struct FlashRoundRow {
    unsigned long long flashId = 0;
    int seasonNumber = 0;
    std::string itemName;

    /**
     * The admin's nudge off the price sheet, as a percentage in -35..+35.
     *
     * THE PRICE IS NOT STORED, THE OFFSET IS -- the same rule the shelf
     * follows, arrived at for the same reason. The band is far wider than the
     * shelf's ten percent because a flash round that is not visibly cheaper
     * than the shelf is not an event; it is a rounding error with a countdown
     * on it.
     */
    int priceOffsetPercent = 0;

    /**
     * The price in US cents as it was computed when this row was saved.
     *
     * A FALLBACK, not the source of truth: read only when the price sheet
     * cannot value itemName at all, so a round can still quote something
     * rather than silently vanishing. It is also what a round scheduled before
     * the offset column existed keeps selling at -- an offset of 0 on those
     * rows would mean "the sheet price exactly", which is not what anybody
     * scheduled them at.
     */
    int price = 0;
    int stockTotal = 0;
    int stockSold = 0;
    std::time_t startsAt = 0;
    std::time_t endsAt = 0;
    unsigned long long createdBy = 0;
    std::time_t createdAt = 0;
    std::time_t cancelledAt = 0;  // 0 = live
};

// Schema-aware data access layer for the CS:GO Project MariaDB backend.
//
// Owns all SQL for the inventory tables. Static item data (item_definitions)
// is kept strictly separate from owned instances (item_instances); the
// launcher's InventoryItem is mapped onto both on save and re-assembled on
// load. Every write path runs inside a transaction.
class InventoryRepository;




class InventoryRepository {
public:
    explicit InventoryRepository(DatabaseManager& database)
        : database_(database)
    {
    }

    // Creates every table if it does not exist (mirrors sql/csgo_project_schema.sql).
    bool ensure_schema();

    // Inserts the player on first login or refreshes persona/last-login.
    // Returns the player's current inventory_version.
    bool upsert_player(unsigned long long steamId64, const std::string& personaName, int& inventoryVersionOut);

    // Per-player identity token (players.auth_token). Issued once by the
    // hosted inventory service so a launcher can prove it is the same client
    // that first claimed a Steam id. Empty string = no token issued yet.
    bool get_player_auth_token(unsigned long long steamId64, std::string& tokenOut);
    bool set_player_auth_token(unsigned long long steamId64, const std::string& token);

    /**
     * The profile blurb (players.bio).
     *
     * PUBLIC. Anybody who can open a profile can read it, which is the point
     * of writing one and also why it is the first field here a player can use
     * to abuse another. `set_player_bio` is therefore the only text field in
     * this repository that sanitises: it trims, strips control characters
     * (including the newlines that would let one bio push the rest of a
     * profile off the card), and truncates to the column width, so a caller
     * cannot store something the page then has to defend against.
     *
     * Empty is the normal state and means "none written" -- not "unknown" --
     * so an empty string is a valid value to set, and is how a bio is cleared.
     *
     * `get_player_bio` answers true with an empty string for a player who has
     * never been seen; not knowing somebody is not an error when the question
     * is "what does their profile say".
     */
    bool get_player_bio(unsigned long long steamId64, std::string& bioOut);

    // Commends: how many a player has received, and giving one to a teammate
    // from a match in the last 7 days (once per teammate per match).
    bool count_commends(unsigned long long steamId64, long long& countOut);
    // Round MVPs across every recorded map (elo_history.mvps).
    bool count_mvps(unsigned long long steamId64, long long& countOut);
    // One match's commends: how many each player received in it, and which
    // players the viewer commended in it.
    bool match_commends(const std::string& matchId, unsigned long long viewerSteamId,
                        std::vector<std::pair<unsigned long long, long long>>& countsOut,
                        std::vector<unsigned long long>& givenByViewerOut);
    bool commend_player(unsigned long long fromSteamId, unsigned long long toSteamId,
                        const std::string& matchId, std::string& errorOut);
    // The role a player picked for the personal coach on each side ("" = let
    // the coach work it out), and whether they lead the team. Read by the
    // coach and the Stats page only, never by team balancing or the lobby.
    bool set_coach_role(unsigned long long steamId64, const std::string& tRole, const std::string& ctRole,
                        bool igl, std::string& errorOut);
    bool set_player_bio(unsigned long long steamId64, const std::string& bio,
                        std::string& errorOut);

    // 19 Nov 2026: the player's social media accounts, as "site=name;"
    // pieces (player_socials.hpp). Empty for a player who has linked none.
    bool get_player_socials(unsigned long long steamId64, std::string& socialsOut);
    // Cleans `socials` with clean_player_socials and stores it; refused with
    // the reason when a piece is not a known site or acceptable name.
    bool set_player_socials(unsigned long long steamId64, const std::string& socials,
                            std::string& errorOut);

    // 30 Nov 2026: three loadouts to switch between (loadout_sets.hpp). The
    // loadout that is on stays in player_loadouts and player_default_equips;
    // each one that is off is a row of text in player_loadout_sets.
    //
    // What the Loadout page asks for when it opens: which loadout is on, and
    // which of the three have been used (with how many items each names).
    // `pendingOut` is true when the host has switched to `activeOut` but the
    // launcher never confirmed it had put it on; the text to put on is then
    // in pendingEquipsOut / pendingDefaultsOut.
    struct LoadoutSetRow {
        int number = 0;
        int itemCount = 0;
        // False for a row that only exists because the loadout was given a
        // name: it has never been switched to, so it still starts as a copy.
        bool used = true;
        // The player's own name for it; empty when not named.
        std::string name;
    };
    bool get_loadout_sets(unsigned long long steamId64, int& activeOut, std::vector<LoadoutSetRow>& usedOut,
                          bool& pendingOut, std::string& pendingEquipsOut, std::string& pendingDefaultsOut);
    // Switches the player to loadout `to`, in one transaction: what is on now
    // (currentEquips / currentDefaults) is kept under the loadout being left,
    // and the text of `to` is handed back. `freshOut` is true when `to` has
    // never been used, in which case there is nothing to put on and it starts
    // as a copy of what is on now. `applyOut` is true when the launcher must
    // put equipsOut / defaultsOut on and then call confirm_loadout_set.
    bool switch_loadout_set(unsigned long long steamId64, int to, const std::string& currentEquips,
                            const std::string& currentDefaults, int& activeOut, bool& freshOut, bool& applyOut,
                            std::string& equipsOut, std::string& defaultsOut, std::string& errorOut);
    // The launcher has put loadout `number` on.
    bool confirm_loadout_set(unsigned long long steamId64, int number);
    // Names loadout `number` (clean_loadout_set_name decides what is kept;
    // an empty name takes the name off). Works for a loadout never used.
    bool rename_loadout_set(unsigned long long steamId64, int number, const std::string& name,
                            std::string& cleanNameOut, std::string& errorOut);

    // 19 Nov 2026, free and paid limits: highlight clips a player made on the
    // UK day starting at `dayStart`. add_clip_use counts one more and answers
    // the new total.
    bool clip_uses(unsigned long long steamId64, long long dayStart, int& usesOut);
    bool add_clip_use(unsigned long long steamId64, long long dayStart, int& usesOut);

    // Referrals (see the .cpp): this player's own friend code, who brought
    // them in, the friends they brought in, and entering a friend's code.
    // The reward (cases for each of the two players) is given by
    // InventoryManager::pay_due_referrals_locked, which needs the item
    // catalog; the repository only records who is owed and who was paid.
    bool referral_view(unsigned long long steamId64, ReferralView& viewOut);
    bool set_referrer(unsigned long long steamId64, const std::string& code, std::string& errorOut);
    static int referral_matches_needed();
    // The reward itself: the database side of referral::Store, see
    // referral_rewards.hpp for what each one has to promise.
    bool due_referrals(unsigned long long steamId64, std::vector<referral::Due>& duesOut);
    bool referral_pc_match(const referral::Due& due, referral::PcMatch& matchOut);
    bool decide_referral(const referral::Reward& reward, const std::string& refusedWhy, long long now,
                         bool& firstOut);
    bool open_referral_rewards(unsigned long long steamId64, std::vector<referral::Reward>& rewardsOut);
    // Fills in itemId for every case that exists already.
    bool find_referral_cases(std::vector<referral::CaseLine>& cases);
    bool mark_referral_case(unsigned long long newSteamId, const referral::CaseLine& line);
    bool mark_referral_money(unsigned long long newSteamId);
    bool finish_referral(const referral::Reward& reward, long long now);
    bool referral_others_paid(const referral::Reward& reward, long long since, int& countOut);
    bool add_referral_alert(const std::string& ref, const std::string& kind, const referral::Due& due, int count,
                            long long now);
    bool referral_alerts(long long since, std::vector<ReferralAlert>& alertsOut);
    bool referrals_to_take_back(long long now, int days, std::vector<referral::Reward>& rewardsOut);
    // Who holds the item now; 0 = nobody, it was opened or deleted.
    bool item_owner(long long itemId, unsigned long long& ownerOut);
    bool referral_taken_back(unsigned long long newSteamId, long long now);
    bool restore_referrals_after_lifted_bans();
    bool referral_settings(referral::Settings& settingsOut);
    bool set_referral_settings(const referral::Settings& settings, unsigned long long adminSteamId,
                               std::string& errorOut);
    // How many players used this player's creator codes; -1 = not a creator.
    bool creator_code_uses(unsigned long long steamId64, int& usedOut);

    // Creator codes (admin): custom friend codes for video makers.
    bool list_creator_codes(std::vector<CreatorCodeRow>& rowsOut);
    bool add_creator_code(const std::string& code, unsigned long long ownerSteamId, const std::string& label,
                          unsigned long long actorSteamId, std::string& errorOut);
    bool remove_creator_code(const std::string& code, std::string& errorOut);

    /**
     * The chosen display name (players.display_name).
     *
     * Shown in place of the Steam persona everywhere a name is read for
     * display (see CS_SHOWN_NAME in the .cpp) while it is non-empty; the
     * persona column keeps following Steam underneath, so clearing the chosen
     * name -- setting it to "" -- is how a player goes back to their Steam
     * name. Sanitised like the bio (trimmed, control characters out, runs of
     * spaces collapsed), bounded by kDisplayNameMin/MaxLength, unique among
     * chosen names case-insensitively, limited to ASCII letters, digits and
     * kDisplayNameAllowedExtra, and rate-limited to one change per
     * kDisplayNameCooldownSeconds; a refusal says which in `errorOut`.
     */
    bool get_player_display_name(unsigned long long steamId64, std::string& nameOut);
    bool set_player_display_name(unsigned long long steamId64, const std::string& name,
                                 std::string& errorOut);

    /**
     * A PAID name change, bought in the Shop. One transaction: the name is
     * checked (same rules as above), the wallet is locked and debited at the
     * host's own price, the name is written and a wallet_ledger row
     * ('name_change') records it. No cooldown -- the price is the limit.
     *
     * `requestKey` is the launcher's idempotency key: a retried request with
     * the same key charges nothing and answers with what the first one did.
     * Refused for a player who has never chosen a name (their first is free,
     * on the profile page).
     */
    bool buy_display_name_change(unsigned long long steamId64, const std::string& name,
                                 const std::string& requestKey, std::string& storedOut,
                                 long long& chargedCentsOut, long long& balanceCentsOut,
                                 std::string& errorOut);

    /** The live name-change price (host_settings), or the default when unset. */
    bool name_change_price_cents(long long& centsOut);
    /** Sets it. Audited. Refuses a price outside kMin/kMaxNameChangePriceCents. */
    bool set_name_change_price_cents(long long cents, unsigned long long adminSteamId,
                                     std::string& errorOut);

    /**
     * What a Supporter or Supporter+ membership gives (7 Oct 2026, see
     * member_perks.hpp): host_settings.member_perks, or the defaults when
     * nothing has been saved yet.
     */
    bool member_perks(MemberPerks& perksOut);
    /** Saves them. Audited. */
    bool set_member_perks(const MemberPerks& perks, unsigned long long adminSteamId, std::string& errorOut);

    // Loads the player's main inventory (storage units excluded), ordered by
    // position, including per-item equip state (player_loadouts) and the
    // player's default_equips. Fills InventoryItem::dbItemId; itemId is
    // derived from the database id when it fits in an int, otherwise left 0
    // for the caller to assign a local id.
    bool load_inventory(unsigned long long steamId64,
                        std::vector<InventoryItem>& itemsOut,
                        std::vector<DefaultEquip>& defaultEquipsOut);
    // The same read for a list of host item ids, any owner (11 Nov 2026, the
    // website's Skins Database). Same columns and heals as load_inventory,
    // stickers included; deleted items are left out. Read only.
    bool load_items_by_ids(const std::vector<unsigned long long>& itemIds,
                           std::vector<InventoryItem>& itemsOut);

    // Full synchronisation of the player's inventory in one transaction:
    //   * items with dbItemId==0 are INSERTed (permanent id assigned by the DB;
    //     reported through assignedIdsOut as {local itemId, new dbItemId})
    //   * items with a known dbItemId are UPDATEd
    //   * database rows absent from `items` are soft-deleted (deleted=1)
    //   * player_loadouts + player_default_equips are rewritten from the
    //     items' equippedState / defaultEquips
    //   * players.inventory_version is incremented
    // ---- what a player's own save is allowed to change ---------------------
    //
    // One refusal, named, so the launcher can drop the offending entry locally
    // and the host can write an integrity_events row. Silent
    // acceptance-with-correction was considered and rejected: it lets a
    // cheater probe the boundary for free.
    struct SaveRefusal {
        std::string kind;       // refused_new_item | refused_attr_change | refused_balance
        std::string clientUid;  // the uid the client sent, when it sent one
        long long dbItemId = 0;
        std::string detail;     // e.g. "float_value 0.000000 -> 0.412000"
        // 5 Dec 2026: refused as usual, but not written to integrity_events.
        // Only an older launcher's own pattern for a skin stored with none.
        bool quiet = false;
    };

    bool save_inventory(unsigned long long steamId64,
                        std::vector<InventoryItem>& items,
                        const std::vector<DefaultEquip>& defaultEquips,
                        std::vector<std::pair<int, long long>>& assignedIdsOut,
                        int& inventoryVersionOut,
                        bool trustedDefinitions = true,
                        std::vector<SaveRefusal>* refusalsOut = nullptr,
                        std::vector<long long>* omittedRowsOut = nullptr,
                        // M23: whether the items' `locked` flags are the
                        // caller's answer (a launcher that sends `locks=1`,
                        // or the host's own save) or absent (an older
                        // launcher), in which case the stored lock stands.
                        bool applyLocks = false,
                        // M31: (localId, dbItemId) of every sent row whose uid
                        // the host knows but that is NOT a live row of this
                        // owner -- deleted, traded away, consumed. The caller
                        // tells the launcher to DROP them (DEAD lines); until
                        // now they were answered as ASSIGNED and re-sent on
                        // every save, one uid lookup each, forever.
                        std::vector<std::pair<int, long long>>* deadRowsOut = nullptr);

    /**
     * A SAVE NEVER DELETES (2026-09-06, M19). Every row is created host-side
     * now -- a mint, a trade, a grant -- so a client has no way to remove
     * one except by asking. `save_inventory` used to soft-delete every live
     * row the sent list omitted, and the launcher omits rows for reasons that
     * have nothing to do with the player: it read the game's inventory.txt
     * while the game was still writing it and took the missing tail (623
     * items, one evening) as removals. Those rows are now REPORTED back in
     * `omittedRowsOut` and left alone; the launcher re-fetches them.
     *
     * Removal is this, explicit and audited: the owner's live rows named
     * here are soft-deleted with an ownership_history line whose reason is
     * `reason` (player_delete | player_clear | player_clear_under), their inventories, sticker
     * and loadout rows dropped exactly as the save used to do. Refused
     * whole -- nothing deleted -- when any named row is not the owner's, is
     * already gone, is inside a storage unit that a pending trade carries,
     * or is itself reserved by a pending trade.
     */
    bool delete_items(unsigned long long ownerSteamId64,
                      const std::vector<long long>& dbItemIds,
                      const std::string& reason,
                      int& deletedCountOut,
                      int& inventoryVersionOut,
                      std::string& errorOut);

    /**
     * STICKER STUDIO (21 Oct 2026): a craft composed in the launcher, as ONE
     * host operation. The player places up to ten of their own sticker items
     * on one of their guns in the launcher's 3D view and presses Make craft;
     * this puts every sticker on at once and uses the sticker items up, or
     * does nothing at all.
     *
     * In one transaction: the gun is locked FOR UPDATE and must be the
     * owner's, live, a gun (not a knife, not gloves, not any other kind of
     * item), out of any storage unit and out of any pending trade; every
     * named slot must be free on it; every sticker item is locked the same
     * way and must be the owner's, live, a sticker whose kit is the one the
     * launcher placed (the host reads the kit from the definition, never from
     * the request), out of any unit and any trade. Then the item_stickers
     * rows are written with their placements (wear 0: a fresh sticker), the
     * sticker items are soft-deleted with an ownership_history reason of
     * `consumed_craft` (the same shape a mint's consume writes, so the audit
     * and the restore action tell a craft from a delete), and the owner's
     * inventory_version is bumped once.
     *
     * `scrapeSlots` (21 Oct 2026): stickers already on the gun that come off
     * in the same transaction, scraped as the game scrapes them -- gone, not
     * handed back. Each must have a sticker on it now; a slot scraped here
     * may take a new sticker in the same craft. A craft may scrape only.
     *
     * The result carries the gun's WHOLE sticker layout afterwards, so the
     * launcher adopts what the host holds rather than what it asked for.
     */
    struct CraftSticker {
        int slot = -1;                // 0..kGcStickerSlots-1, a slot the gun has free
        long long stickerItemId = 0;  // the owner's sticker item that goes on (consumed)
        int kit = 0;                  // the kit the launcher placed; must match the item's
        StickerPlacement placement;   // where it goes; set == false keeps the slot's own spot
    };
    struct CraftResult {
        int inventoryVersion = 0;
        std::vector<long long> consumedItemIds;       // the sticker rows used up
        std::vector<int> stickerKits;                 // the gun's layout after the craft,
        std::vector<float> stickerWears;              // kGcStickerSlots entries each
        std::vector<StickerPlacement> stickerPlacements;
    };
    bool craft_stickers(unsigned long long ownerSteamId64,
                        long long weaponItemId,
                        const std::vector<CraftSticker>& stickers,
                        const std::vector<int>& scrapeSlots,
                        CraftResult& resultOut,
                        std::string& errorOut);

    // Charms and sticker slabs on guns (6 Dec 2026, weapon_charms.hpp): the
    // owner's guns that carry one, and putting one on, moving it or taking it
    // off. One host transaction: the wallet pays the host's price, a slab's
    // sticker is used up, the charm row is written, or nothing happens. A
    // repeat of the same request key charges nothing twice.
    bool list_weapon_charms(unsigned long long ownerSteamId64, std::vector<WeaponCharm>& out, std::string& errorOut);
    // The charms on these items, whoever owns them (11 Dec 2026): for the mark
    // an item card wears in an inventory, a trade or an auction. Items with
    // no charm are simply left out. At most kItemCharmsMost ids are read.
    static constexpr std::size_t kItemCharmsMost = 600;
    bool list_item_charms(const std::vector<long long>& itemIds, std::vector<WeaponCharm>& out, std::string& errorOut);
    struct CharmApply {
        long long weaponItemId = 0;    // the gun (database id)
        int charmId = 0;               // CharmPlacement::CharmId; 0 = take the charm off
        long long stickerItemId = 0;   // a new sticker slab: the sticker item used up (database id)
        int stickerKit = 0;            // and its kit as the launcher read it (0 = take the host's)
        std::uint32_t placement = 0;   // CharmPlacement::Encode
        std::string requestKey;        // the wallet ledger's idempotency key
        int pattern = 0;               // a CS2 charm's pattern, 0 to 100000 (8 Dec 2026)
        long long priceCents = -1;     // set by the HOST: a CS2 charm's price in that pattern (-1 = the list price)
        long long expectedCents = -1;  // the price the player was shown; the host refuses a higher one (-1 = any)
    };
    struct CharmApplyResult {
        WeaponCharm charm;             // what the gun has afterwards (charmId 0 = none)
        long long consumedItemId = 0;  // the sticker used up, or 0
        long long chargedCents = 0;
        long long walletAfterCents = -1; // -1 = no money moved
        int inventoryVersion = 0;
        bool alreadyApplied = false;
    };
    bool apply_weapon_charm(unsigned long long ownerSteamId64, const CharmApply& request,
                            CharmApplyResult& resultOut, std::string& errorOut);
    // item_charms, made if missing, with the pattern column (8 Dec 2026)
    bool ensure_item_charms_table(std::string& errorOut);

    /**
     * M35 (5.2): the restore action -- the SQL that has been run by hand
     * after every loss this month, as one host operation.
     *
     * Brings back the rows `owner` lost through deletes whose
     * ownership_history reason is `reason` ("player_clear", "player_delete",
     * "admin_delete", any of the consumed_* kinds, or "" for any delete)
     * between `fromEpoch` and `toEpoch`: `deleted = 0`, `gc_item_id = 0` (the
     * game re-adopts them under new keys and binds by uid), an `inventories`
     * link at the end of the owner's ordering, an ownership_history row with
     * reason "restored", and the owner's inventory_version bumped so their
     * launcher reloads. Rows that came back some other way in the meantime
     * (already live, or already linked) are skipped. `dryRun` counts and
     * names without writing. The names are for the eye ("what is about to
     * come back") and are capped.
     */
    struct RestoreResult {
        int matched = 0;   // rows the window and reason selected
        int restored = 0;  // rows actually brought back (0 on a dry run)
        std::vector<std::pair<std::string, int>> namesByCount;  // capped at 60
    };
    bool restore_removed_items(unsigned long long owner, const std::string& reason, long long fromEpoch,
                               long long toEpoch, bool dryRun, RestoreResult& resultOut, std::string& errorOut);

    /**
     * Rating given back by a moderator (6 Dec 2026). For a player who lost
     * rating through no fault of their own, such as a game crash in the final
     * round after playing the whole match.
     *
     * elo_refund_list: the player's maps from the last 14 days of the current
     * season, newest first, as one JSON document, each saying whether its loss
     * can be given back and, if not, why.
     *
     * elo_refund_give: gives back EXACTLY what one map took, once. Only a map
     * that lost rating, in the current season, no older than 14 days, and
     * never a League or cup map (those move no rating). The amount
     * is never typed by anyone, so this cannot be used to boost a rating. A
     * moderator can never give rating back to their own account. The row in
     * elo_refunds is the "only once" guard.
     */
    bool elo_refund_list(unsigned long long target, std::string& jsonOut, std::string& errorOut);
    struct EloRefundDone {
        int amount = 0;
        int ratingBefore = 0;
        int ratingAfter = 0;
        std::string mode;
        std::string mapName;
        std::string playerName;
    };
    bool elo_refund_give(unsigned long long actor, unsigned long long target, const std::string& matchId,
                         const std::string& reason, EloRefundDone& doneOut, std::string& errorOut);

    /** M36 (6.2): the drift canaries' counts. See InventoryManager::run_drift_canaries_locked. */
    struct DriftCounts {
        long long unlinkedRows = 0;          // deleted = 0, no inventories link
        long long zeroDefinitionsInUse = 0;  // def_index = 0 or paint_kit = 0, held by a live row
        long long sharedKeys = 0;            // (owner, gc_item_id) held by more than one live row
        std::string sharedKeyExamples;       // up to three "owner:key" pairs
    };
    bool drift_counts(DriftCounts& countsOut);
    /** True when an unresolved integrity event of `kind` with exactly `detail` exists. */
    bool has_open_integrity_event(const std::string& kind, const std::string& detail);
    /** 5 Dec 2026: the same, for one player, written at or after `since` (unix
     *  seconds). Read along ix_integrity_events_player, so it only looks at
     *  that player's recent lines. */
    bool has_recent_open_integrity_event(unsigned long long steamId64, const std::string& kind,
                                         const std::string& detail, long long since);

    // M39: the profile showcase. load_ returns the item ids in slot order,
    // already filtered to what the player still holds; set_ replaces the
    // whole list (empty clears it) after checking every id is theirs.
    static constexpr std::size_t kShowcaseSlots = 8;
    bool load_showcase(unsigned long long steamId64, std::vector<long long>& itemIdsOut);
    bool set_showcase(unsigned long long steamId64, const std::vector<long long>& itemIds, std::string& errorOut);

    bool load_loadout(unsigned long long steamId64, std::vector<LoadoutSlotRow>& rowsOut);
    bool load_storage_units(unsigned long long steamId64, std::vector<StorageUnitRow>& rowsOut);

    // Duplication canary: excess live rows sharing (owner, definition, seed,
    // kit, float). Non-zero means something is minting copies of physical items.
    bool count_duplicate_rows(long long& duplicateRowsOut);

    // Every registered player (steam id + persona), for the admin spawn-target
    // picker.
    bool list_players(std::vector<std::pair<unsigned long long, std::string>>& playersOut);

    // Current inventory_version without touching anything else (cheap change
    // detection for remote launchers). Version 0 when the player is unknown.
    bool get_inventory_version(unsigned long long steamId64, int& versionOut);

    // Append-only admin grant: inserts the given items into the player's
    // inventory (origin 'admin_spawn') in one transaction and bumps
    // inventory_version. Existing items are never touched or deleted.
    // `beforeCommit` (23 Dec 2026, match drops) is run in the same
    // transaction, last: when it answers false nothing is given, so a note
    // that the items were given can never disagree with the items.
    bool spawn_items(unsigned long long steamId64, std::vector<InventoryItem>& items, int& inventoryVersionOut,
                     const std::function<bool()>& beforeCommit = {});

    // --- The inventory limit (6 Dec 2026, item_limits.hpp) ------------------

    /**
     * How many items the player's MAIN inventory holds: live, not inside a
     * storage unit, and not a key (keys never count). `cap` > 0 stops counting
     * there, so a check against the limit never walks a 200,000-item
     * inventory; 0 counts them all.
     */
    bool count_main_inventory(unsigned long long steamId64, long long cap, long long& countOut);
    /** How many storage units the player owns (live). */
    bool count_storage_units(unsigned long long steamId64, long long& countOut);
    /**
     * What a quick sell's rate needs, read straight from the auction house's
     * tables: its settings (empty when the table is missing), and how far the
     * player's recent quick sells have worn the rate down (not at all when
     * that table is missing or could not be read, and by the newest records
     * alone when only the rest could not). Used to pay for a drop that does
     * not fit, at the rate a quick sell of it would get.
     */
    void load_quick_sell_config(std::map<std::string, std::string>& configOut);
    quick_sell::Wear quick_sell_wear_by_record(unsigned long long steamId64, const quick_sell::Rules& rules,
                                               long long now);

    // --- Players / credits / presence --------------------------------------

    // Case-insensitive persona substring (or exact steam id) search across
    // registered players, capped at 25 rows.
    bool search_players(const std::string& query,
                        std::vector<std::pair<unsigned long long, std::string>>& playersOut);

    /**
     * Everything the fill-in boxes search (player_lookup.hpp, 20 Dec 2026):
     * every player's names, the names they used before, and their Discord
     * name. Reads the whole players table, so the host does it now and then
     * and keeps the answer, never once per key.
     */
    bool load_player_lookup(std::vector<PlayerLookupEntry>& playersOut);
    /** One player by Steam id, for an id the kept list has not got yet. */
    bool load_player_lookup_one(unsigned long long steamId64, std::vector<PlayerLookupEntry>& playersOut);
    /** Which of these players are banned right now (any kind of ban). */
    bool banned_among(const std::vector<unsigned long long>& steamIds, std::set<unsigned long long>& bannedOut);

    /**
     * The shown name for each of a set of Steam ids, in ONE query.
     *
     * For lists that arrive as bare ids from somewhere with no view of the
     * players table -- the matchmaking host's penalty ladder is the case this
     * was written for, and its rows were unreadable strings of digits until
     * this existed. The alternative was a search_players call per row, which
     * is twenty round trips to put twenty names on a screen.
     *
     * Ids with no player row are simply ABSENT from the result rather than
     * present with an empty name. A player who has never signed in through
     * the launcher has no name to show, and the caller has the id already.
     */
    bool player_names(const std::vector<unsigned long long>& steamIds,
                      std::vector<std::pair<unsigned long long, std::string>>& namesOut);

    // Wallet credits are tied to the Steam id (players.wallet_credits).
    // The wallet, in US cents (players.wallet_balance_cents). -1 out means
    // "no row for this player", which is not the same as a zero balance.
    bool get_wallet_balance_cents(unsigned long long steamId64, long long& centsOut);
    bool set_wallet_balance_cents(unsigned long long steamId64, long long cents);

    // Cheap presence: refreshed by every service touch (load/save/version
    // poll), so "online" == last_seen_at within the poll interval.
    bool touch_player_last_seen(unsigned long long steamId64);
    // When the host last heard from this player since it started, to the
    // second; 0 for not yet. The saved last_seen_at can be a minute behind.
    std::time_t last_heard_from(unsigned long long steamId64) const;

    // --- Friends ------------------------------------------------------------

    // Creates a pending request from -> to. When the reverse request is
    // already pending it is accepted instead (both wanted the link).
    bool send_friend_request(unsigned long long fromSteamId, unsigned long long toSteamId, std::string& errorOut);

    // Accepts the pending request fromSteamId -> ownerSteamId (reciprocal
    // accepted rows are written for both players).
    bool accept_friend_request(unsigned long long ownerSteamId, unsigned long long fromSteamId, std::string& errorOut);

    // Deletes the relationship in both directions: declines an incoming
    // request, cancels an outgoing one, or removes an accepted friend.
    bool remove_friend_link(unsigned long long ownerSteamId, unsigned long long otherSteamId, std::string& errorOut);

    // Everything the friends tab needs for one player: accepted friends plus
    // pending requests in both directions.
    bool list_friend_links(unsigned long long steamId64, std::vector<FriendLinkRow>& linksOut);
    // Accepted friends only (state 1), safe to show on ANY player's public
    // profile: pending requests are excluded so a viewer can never see who
    // somebody has asked or been asked by.
    bool list_public_friends(unsigned long long steamId64, std::vector<FriendLinkRow>& linksOut);

    // --- Trades -------------------------------------------------------------

    // Creates a pending trade offer in one transaction. Every item is
    // validated (owned by the right side, not deleted, not trade-locked, not
    // in a storage unit, not part of another pending trade) so items are
    // effectively locked while an offer references them.
    //
    // senderCents/receiverCents are money the two sides put in. They are
    // checked against the live balances here so an impossible offer is refused
    // at the door -- but that check is ADVISORY, because a balance can move
    // while the offer sits. accept_trade is the authority.
    //
    // The rules around an offer (2026-09-14 trades overhaul), all enforced
    // HERE so a hand-rolled client is refused the same as the launcher:
    // neither player has blocked the other; the receiver's offers_from
    // setting admits the sender; no receiver-side item is on the receiver's
    // not-for-trade list; the sender has fewer than kMaxOpenOffers open
    // offers, none of them to this receiver, and was not declined by this
    // receiver within kOfferCooldownSeconds. `note` is up to
    // kTradeNoteMaxChars characters shown to the receiver.
    //
    // counterOfTradeId, when non-zero, makes this a COUNTER OFFER: the caller
    // must be the receiver of that (pending, unexpired) trade, which is
    // resolved as status 5 inside the same transaction -- releasing its items
    // -- before the new offer is validated and written with
    // counter_of_trade_id pointing back at it. The per-pair and cooldown
    // rules do not apply to a counter.
    bool create_trade(unsigned long long senderSteamId, unsigned long long receiverSteamId,
                      const std::vector<unsigned long long>& senderItemIds,
                      const std::vector<unsigned long long>& receiverItemIds,
                      long long senderCents, long long receiverCents,
                      unsigned long long& tradeIdOut, std::string& errorOut,
                      const std::string& note = std::string(),
                      unsigned long long counterOfTradeId = 0);

    // Atomically executes a pending trade: re-validates ownership of every
    // item under row locks, moves all items (or none on any failure), writes
    // ownership_history and bumps both players' inventory_version so online
    // launchers pick the change up.
    //
    // The money moves here too, in the SAME transaction: the net of the two
    // sides' cash is debited from one wallet and credited to the other under
    // FOR UPDATE, with a wallet_ledger row per side keyed on the trade id. An
    // offer whose payer has since spent the money fails here and says so.
    //
    // An offer past its expires_at is flipped to status 4 (that flip is
    // committed, not rolled back -- it is the truth) and refused.
    bool accept_trade(unsigned long long tradeId, unsigned long long acceptorSteamId, std::string& errorOut);

    // Resolves a pending trade without executing it: the sender cancels
    // (status 2), the receiver declines (status 3).
    bool cancel_trade(unsigned long long tradeId, unsigned long long actorSteamId, std::string& errorOut);

    // Flips every pending offer whose expires_at has passed to status 4.
    // Called once at host start, at the top of every trade list read (so the
    // list signature moves and the launcher refetches), and from the host's
    // periodic sweep. flippedOut is how many rows changed. A host without the
    // column returns true and flips nothing.
    bool expire_due_trades(std::time_t now, int& flippedOut);

    // Pending offers plus recent history (newest first, pending first,
    // capped at 100 trades) for one player, with the attached item rows.
    bool list_trades(unsigned long long steamId64,
                     std::vector<TradeRow>& tradesOut,
                     std::vector<TradeItemRow>& itemsOut);

    // An admin's view of one player's offers: every pending one plus the last
    // 20 resolved, same row shapes as list_trades. Gated by the caller.
    bool list_trades_for_admin(unsigned long long steamId64,
                               std::vector<TradeRow>& tradesOut,
                               std::vector<TradeItemRow>& itemsOut);

    // Admin cancel of a pending offer: status 2 with cancel_reason set so both
    // players see it was not the sender's decision. Audit is the caller's job.
    bool cancel_trade_as_admin(unsigned long long tradeId, std::string& errorOut);

    // --- Blocks / who may send offers --------------------------------------

    // One row per direction. block_player also resolves every pending offer
    // between the two (cancel_reason "Blocked") and drops any pending friend
    // request between them, in one transaction.
    bool block_player(unsigned long long steamId64, unsigned long long targetSteamId, std::string& errorOut);
    bool unblock_player(unsigned long long steamId64, unsigned long long targetSteamId, std::string& errorOut);
    // Only the rows this player created.
    bool list_blocks(unsigned long long steamId64, std::vector<BlockRow>& blocksOut);
    // True when either has blocked the other. A failed read answers "blocked":
    // refusing an offer is recoverable, sending one past a block is not.
    bool blocked_either_way(unsigned long long a, unsigned long long b);

    // players.offers_from: 0 anyone, 1 friends only, 2 nobody.
    bool get_offers_from(unsigned long long steamId64, int& offersFromOut);
    bool set_offers_from(unsigned long long steamId64, int offersFrom, std::string& errorOut);
    // players.wants_reverse_view: whether the Looking-for tab also shows who
    // is looking for this player's items.
    bool get_wants_reverse_view(unsigned long long steamId64, bool& enabledOut);
    bool set_wants_reverse_view(unsigned long long steamId64, bool enabled, std::string& errorOut);

    // --- Looking for / not for trade ----------------------------------------

    // Catalog search for the Looking-for composer: item_definitions whose
    // display_name contains `query`, capped, skins first. Public data.
    bool search_definitions(const std::string& query, std::vector<DefinitionSearchRow>& rowsOut);

    bool list_wants(unsigned long long steamId64, std::vector<TradeWantRow>& wantsOut);
    bool add_want(unsigned long long steamId64, unsigned long long definitionId,
                  double wearMin, double wearMax, int statTrak,
                  unsigned long long& wantIdOut, std::string& errorOut);
    bool remove_want(unsigned long long steamId64, unsigned long long wantId, std::string& errorOut);

    // For each of the player's wants, the owners of a matching item RIGHT NOW:
    // main inventory only, not trade-locked, not reserved by a pending offer,
    // not on the owner's not-for-trade list, owner not blocked either way,
    // owner's offers_from admits this player. Capped per want. Presence is
    // left at -1 for the caller to fill.
    bool match_wants(unsigned long long steamId64, std::vector<TradeWantMatchRow>& matchesOut);

    // The reverse: other players' wants that one of THIS player's items would
    // satisfy, with the same filters applied from the seeker's side. Each row
    // names the seeker as "owner" and the player's own item.
    bool match_wanted_from_me(unsigned long long steamId64, std::vector<TradeWantMatchRow>& matchesOut);

    // The not-for-trade set, keyed by owner. set_ replaces the whole set; ids
    // the player does not own (or that are gone) are dropped, not refused.
    bool list_no_offers(unsigned long long steamId64, std::vector<unsigned long long>& itemIdsOut);
    bool set_no_offers(unsigned long long steamId64, const std::vector<unsigned long long>& itemIds,
                       std::string& errorOut);

    // --- Admin whitelist / audit ---------------------------------------------

    // What the sender may do as an admin. isAdminOut is false (and permsOut
    // all-false) when the steam id is not on admin_whitelist. Called per
    // privileged request — never cached across requests server-side.
    //
    // 22 Dec 2026: also false for an account on the list whose sign-in was not
    // proved through Steam; needsProofOut is true then. See admin_proof.hpp.
    bool get_admin_permissions(unsigned long long steamId64, AdminPermissions& permsOut, bool& isAdminOut,
                               bool* needsProofOut = nullptr);
    // The bare list, for what admin_proof.hpp says is not a right being used.
    bool get_listed_admin_permissions(unsigned long long steamId64, AdminPermissions& permsOut, bool& isAdminOut);

    // Append-only audit trail for every privileged action (who, what, target,
    // when + free-form detail). This method only ever INSERTs.
    bool audit_admin_action(unsigned long long actorSteamId, const std::string& action,
                            unsigned long long targetSteamId, const std::string& detail);

    // --- Bans -----------------------------------------------------------------

    // True (bannedOut) when the steam id has a ban row that is not lifted, not
    // expired, and in force at the door named by `at`: a row scoped `all`
    // answers every door, a scoped row only its own. Expired rows are
    // auto-lifted here so history stays intact.
    bool get_active_ban(unsigned long long steamId64, bool& bannedOut, BanRow& banOut,
                        BanScope at = BanScope::All);

    // Inserts a ban row (expiresAt 0 = permanent). Fails when an active ban
    // already covers the same door, or the target is whitelisted as an admin.
    bool ban_player(unsigned long long steamId64, const std::string& reason,
                    unsigned long long bannedBy, std::time_t expiresAt, BanScope scope,
                    std::string& errorOut);

    // Marks the steam id's active ban rows as lifted. `scope` lifts only the
    // rows written with exactly that scope; nullptr lifts all of them.
    bool unban_player(unsigned long long steamId64, unsigned long long liftedBy,
                      const BanScope* scope, const std::string& reason, std::string& errorOut);

    // Currently active bans (not lifted, not expired), newest first.
    bool list_bans(std::vector<BanRow>& bansOut);
    // Every permanent ban that has not been lifted (lifted_at 0, expires_at 0),
    // all scopes, no limit: the Discord bot's GET /v1/bot/bans (10 Nov 2026).
    bool list_permanent_bans(std::vector<BanRow>& bansOut);
    // Permanent bans a member of staff lifted since `since` (11 Dec 2026), with
    // the reason they gave, so the Discord bot can say why when it lifts the
    // Discord ban and tell the player. Newest first, at most 200.
    bool list_recently_lifted_bans(long long since, std::vector<BanRow>& bansOut);

    // --- Discord links (player_discord, 11 Nov 2026) -----------------------
    // Saves a link the Discord bot confirmed: id, name, last confirmed now,
    // and clears any unlinked mark. linked_at is kept while the same Discord
    // account stays linked and starts again when it changes or comes back.
    bool upsert_player_discord(unsigned long long steamId, unsigned long long discordUserId,
                               const std::string& discordUsername, std::time_t now);
    // Marks a saved link as unlinked (the id stays, for matching bans).
    bool mark_player_discord_unlinked(unsigned long long steamId, std::time_t now);
    bool get_player_discord(unsigned long long steamId, PlayerDiscordRow& rowOut, bool& foundOut);
    // Steam ids whose saved link is not marked unlinked.
    bool list_linked_player_discord(std::vector<unsigned long long>& steamIdsOut);

    // --- Invite codes -----------------------------------------------------------

    bool player_exists(unsigned long long steamId64, bool& existsOut);

    // True when this steam id already consumed an invitation code (used to
    // make signup idempotent when account creation is retried).
    bool has_invite_redemption(unsigned long long steamId64, bool& redeemedOut);

    bool create_invite_code(const std::string& code, unsigned long long createdBy, int maxUses);
    bool revoke_invite_code(const std::string& code, std::string& errorOut);
    bool list_invite_codes(std::vector<InviteCodeRow>& codesOut,
                           std::vector<InviteRedemptionRow>& redemptionsOut);

    // Atomically consumes one use of the code for the steam id (row lock,
    // validity + use-count checks inside the transaction).
    bool redeem_invite_code(const std::string& code, unsigned long long steamId64, std::string& errorOut);

    // Join in the launcher, no code (27 Dec 2026, inventory_repository_join.cpp).
    // One row per Steam account in join_approvals: the Discord bot's yes.
    // Only via launcher or website (Steam proved the owner); anything else is
    // "ignored". resultOut: marked, replaced (a newer application over an unused
    // mark), already, ignored, expired or taken_back. approvedAt: when it was
    // approved (0 = now); an unused mark counts for 7 days from it (29 Dec 2026).
    bool join_mark(unsigned long long steamId64, const std::string& application, const std::string& via,
                   const std::string& by, std::string& resultOut, long long approvedAt = 0);
    // allowed:false. Takes the row out unless an account was made from it, and
    // only when it names the same application as the yes that made the row: a
    // no for another application (for example a Discord form about somebody
    // else's Steam link) never touches it. resultOut: removed, already_used,
    // other_application or none.
    bool join_unmark(unsigned long long steamId64, const std::string& application, std::string& resultOut);
    bool join_mark_state(unsigned long long steamId64, bool& markedOut, bool& usedOut, std::string& viaOut);
    // At sign-in: ONE transaction makes a one-use code for this Steam account,
    // uses it and marks the row used. usedOut false when there is no unused row.
    bool join_use_mark(unsigned long long steamId64, const std::string& code, bool& usedOut, std::string& errorOut);

    // The Discord bot's codes (POST /v1/invites/for-player, 28 Sep 2026). A
    // code made for a Steam account can only be redeemed by that account, so
    // somebody who applied on Discord with a friend's high-ranked account
    // cannot use the code on their own. find_ returns the newest still-usable
    // code for the account (codeOut empty when there is none) and gives it a
    // fresh week, so asking twice hands out the same code, not a second one.
    bool find_player_invite_code(unsigned long long forSteamId, std::string& codeOut);
    bool create_player_invite_code(const std::string& code, unsigned long long forSteamId);

    // 22 Dec 2026: where a new player's request for a code is up to, for the
    // launcher's sign-up screen. has_waiting_ only looks: unlike find_ above
    // it never gives the code a fresh week. The check state is what the
    // Discord bot last told the host (POST /v1/invites/for-player with a
    // "state"): checking, staff, fix or denied, with when they may try again
    // (0 = not said). stateOut is empty when there is none, or it is older
    // than two weeks.
    bool has_waiting_player_invite_code(unsigned long long forSteamId, bool& waitingOut);
    bool get_invite_check_state(unsigned long long steamId64, std::string& stateOut, long long& retryAtOut);
    bool set_invite_check_state(unsigned long long steamId64, const std::string& state, long long retryAt);
    bool clear_invite_check_state(unsigned long long steamId64);
    // Verified on the website rather than Discord (invite_web_verified).
    bool mark_web_verified(unsigned long long steamId64);
    bool is_web_verified(unsigned long long steamId64, bool& verifiedOut);
    // 23 Dec 2026: a code made through the website's check, and whether one
    // proves the website mark: made for the website, for this account, not
    // cancelled, and used by this account (invite_web_codes).
    bool record_web_invite_code(const std::string& code, unsigned long long steamId64);
    bool web_code_proves(const std::string& code, unsigned long long steamId64, bool& provesOut);

    // --- Shop: seasons, rotation, flash rounds -------------------------------

    // Writes the window for `seasonNumber` if it is not already stored, then
    // reads it back. Idempotent and safe to call from any request: the row is
    // INSERT ... ON DUPLICATE KEY UPDATE of values that never change for a
    // given season number, so two clients racing to be the first into a new
    // season cannot disagree about it.
    bool ensure_season(const SeasonRow& season, SeasonRow& storedOut);

    /**
     * The stored season whose window contains `when`, if there is one.
     *
     * THIS IS WHAT MAKES AN EDITED WINDOW REAL. Everything that used to ask
     * cs::season_for(now) and take the answer now asks here first, so a season
     * an admin extended keeps its shelf, its number and its countdown past the
     * calendar boundary. `foundOut` false means nothing stored covers that
     * instant and the caller falls back to the arithmetic -- which is the
     * normal case on a backend nobody has ever edited.
     */
    bool resolve_season_at(std::time_t when, SeasonRow& seasonOut, bool& foundOut);

    /** One stored season by number. `foundOut` false = never recorded. */
    bool get_season(int seasonNumber, SeasonRow& seasonOut, bool& foundOut);

    /** Stored seasons in [fromNumber, toNumber], ascending. */
    bool list_seasons(int fromNumber, int toNumber, std::vector<SeasonRow>& seasonsOut);

    /**
     * True when at least one player was actually paid for this season -- a
     * season_reward_grants row with items, money, or a completed status.
     *
     * NOT "has a finished run row". A run that failed, or paid nobody because
     * the season had not been played, also finishes; freezing a window over
     * that locked operators out of a season nobody had been paid for.
     */
    bool season_rewards_are_paid(int seasonNumber, bool& paidOut);

    /** How many players hold a paid grant for this season; 0 = nobody. */
    bool season_rewards_paid_count(int seasonNumber, int& paidPlayersOut);

    /**
     * Moves one season's window, and its neighbours' edges to match.
     *
     * CONTIGUOUS OR NOTHING. Seasons tile the calendar; a gap between two of
     * them is an instant that belongs to no season, and an overlap is one that
     * belongs to two. Neither has a sensible answer for "which shelf is on
     * sale right now", so editing a season's start also moves the previous
     * season's end and editing its end moves the next season's start, all in
     * one transaction. The neighbours are materialised from the calendar first
     * if they have never been stored, so the chain is complete before it is
     * adjusted.
     *
     * REFUSED FOR A SEASON THAT HAS BEEN PAID, and for a neighbour that has:
     * the reward ledger records what each player got for a window, and moving
     * that window afterwards changes which matches counted. Editing the future
     * is scheduling; editing the past is falsifying a receipt.
     */
    bool set_season_window(int seasonNumber, std::time_t startsAt, std::time_t endsAt,
                           unsigned long long updatedBy, std::string& errorOut);

    /**
     * Renames one season, or clears the name back to the derived one.
     *
     * ALLOWED ON A PAID SEASON, unlike moving its window. What a season is
     * CALLED decides nothing: not which matches counted, not which shelf was
     * on sale, not what any ledger row means. Freezing the name too would
     * only mean a typo in "Seson 4" could never be fixed.
     *
     * An empty or whitespace-only `name` CLEARS it, and the season goes back
     * under cs::season_name(). That is the undo, and it is why this does not
     * refuse an empty string.
     *
     * The row is materialised from the calendar first if it has never been
     * stored, so a season nobody has shopped in yet can still be named -- which
     * is exactly when an operator wants to.
     */
    bool set_season_name(int seasonNumber, const std::string& name,
                         unsigned long long updatedBy, std::string& errorOut);

    /**
     * Adds a season to the END of the chain.
     *
     * ONLY AT THE END, and starting exactly where the last one finishes. A
     * season inserted in the middle would either renumber every season after
     * it -- and `season_number` is the key every season-scoped row hangs off,
     * so renumbering rewrites history -- or leave the gap and overlap that
     * set_season_window exists to prevent. Appending is the one shape that
     * needs neither.
     *
     * `startsAt` is therefore NOT a parameter: it is the newest stored
     * season's end. Nor is `endsAt` -- the caller passes a LENGTH IN DAYS,
     * because an end date is only meaningful against a start the caller cannot
     * see, and a date field somebody cannot reconcile with the chain is a
     * field that gets typed wrong. The same window rules apply as to an edit.
     *
     * `createdOut` is the row as stored, including the number it was given.
     */
    bool create_season(int days, const std::string& name, unsigned long long updatedBy,
                       SeasonRow& createdOut, std::string& errorOut);

    /**
     * Removes the newest season, when nothing has happened in it yet.
     *
     * DELETING A SEASON IS UNSCHEDULING ONE. Every other reading of it is
     * destruction: a season with a shelf, a flash round, a reward run or a
     * match in it is a season players have LIVED in, and the rows that name it
     * would be orphaned by the row's removal. So this refuses everything
     * except a season that
     *
     *   - is the newest stored season (deleting from the middle leaves a gap),
     *   - has not started (`startsAt` is in the future),
     *   - is not the live one,
     *   - has never been paid, and
     *   - has no rotation rows and no flash rounds hanging off it.
     *
     * `errorOut` names which of those it was, because "cannot delete" without
     * the reason is a button an operator will simply press again.
     */
    bool delete_season(int seasonNumber, std::string& errorOut);

    /** The highest stored season number; 0 when the table is empty. */
    bool newest_season_number(int& numberOut);

    // The shelf for one season, in display order. An EMPTY result is a real
    // answer -- "this season has not been stocked" -- and the caller falls back
    // to the built-in shelf rather than showing an empty shop.
    bool get_shop_rotation(int seasonNumber, std::vector<ShopRotationRow>& rowsOut);

    // Replaces the whole shelf for one season in one transaction. All or
    // nothing: a half-written rotation would be a shop with two cases in it.
    bool set_shop_rotation(int seasonNumber, const std::vector<ShopRotationRow>& rows,
                           std::string& errorOut);

    // Flash rounds, newest first. `liveOnly` drops cancelled rounds and rounds
    // whose window has closed -- what a player may see. The admin panel asks
    // for everything, because a round that has not started yet is exactly the
    // thing it exists to schedule.
    bool list_flash_rounds(bool liveOnly, std::time_t now, std::vector<FlashRoundRow>& rowsOut);

    // One round by id, whatever its state -- sold out, ended, pulled -- so a
    // caller that has already CLAIMED a unit can price it. The live list
    // cannot serve that caller: a claim of the last unit takes stock_sold to
    // stock_total, which is exactly what the live filter hides, and the mint
    // that followed the claim was reading the round it had just bought out as
    // "no longer running". False only when the query failed (last_error says
    // why); an unknown id succeeds with roundOut.flashId left at 0.
    bool get_flash_round(unsigned long long flashId, FlashRoundRow& roundOut);

    // Schedules one. flashIdOut is the new row's id.
    bool create_flash_round(const FlashRoundRow& round, unsigned long long& flashIdOut,
                            std::string& errorOut);

    // Ends one early. Stock already claimed stays claimed -- those players have
    // their items -- so this closes the round rather than undoing it.
    bool cancel_flash_round(unsigned long long flashId, std::string& errorOut);

    // Takes ONE unit of a flash round's global stock, atomically.
    //
    // This is the whole of the scarcity guarantee, and it is why it is a row
    // lock and not a read-then-write: two players clicking Buy on the last unit
    // at the same instant must produce one purchase and one refusal, and any
    // check performed outside the transaction produces two purchases. The
    // window and the cancellation are re-checked HERE, under the same lock, for
    // the same reason -- the round may have closed between the page drawing it
    // and the click arriving.
    //
    // Fails with a player-facing sentence when the round is over, cancelled or
    // sold out. On success remainingOut is what is left AFTER this claim.
    // 7 Oct 2026: whether any item, live or not, already carries this
    // idempotency uid. For the admin spawn's optional retry reference.
    bool client_uid_exists(const std::string& clientUid, bool& existsOut);

    bool claim_flash_stock(unsigned long long flashId, unsigned long long steamId64,
                           std::time_t now, FlashRoundRow& roundOut, int& remainingOut,
                           std::string& errorOut);

    // Hands a claimed unit back when the grant that followed it failed. The
    // mirror of shop/purchase's credit refund, and for the same reason: a unit
    // of global stock consumed by a purchase that did not happen is a unit
    // nobody can ever buy.
    bool release_flash_stock(unsigned long long flashId, unsigned long long steamId64);

    // --- Season rewards ----------------------------------------------------
    //
    // The tables behind these are documented in
    // sql/csgo_project_schema.sql (sections 27-31) and the rules that use
    // them in include/csgo_project/season_rewards.hpp. What lives here is
    // only the SQL: every decision about WHO is paid and WHAT is stayed out of
    // this class deliberately, so the rollover can be tested without MariaDB.

    // The current policy. Seeded rows are returned like any other; there is no
    // "unset" state, because a fresh database is seeded by ensure_schema.
    bool get_season_reward_tiers(std::vector<SeasonRewardTier>& tiersOut);
    bool set_season_reward_tier(const SeasonRewardTier& tier, unsigned long long updatedBy,
                                std::string& errorOut);

    bool get_season_reward_bands(std::vector<SeasonRewardBand>& bandsOut);
    // Replaces the whole band set in one transaction. All or nothing: a
    // half-written set is a price range that belongs to nothing.
    bool set_season_reward_bands(const std::vector<SeasonRewardBand>& bands,
                                 unsigned long long updatedBy, std::string& errorOut);

    /**
     * Everybody with at least one scored map inside [startsAt, endsAt).
     *
     * elo_history is the only season-answerable record of play in this
     * database -- match_id + timestamp per scored map -- so it, and not
     * players.last_seen_at, is what "played this season" means. The rating and
     * the placement count come from player_elo, and the ban state from
     * player_bans, so the caller can skip a player AND record why.
     *
     * A player with matches but no player_elo row cannot happen (the Elo
     * service writes both together) but is handled anyway: no row means no
     * rating, which means no tier, which means skipped rather than paid at
     * whatever zero happens to tier as.
     */
    bool get_season_participants(std::time_t startsAt, std::time_t endsAt,
                                 std::vector<SeasonParticipant>& playersOut);

    /**
     * How many matches one player has played in [startsAt, endsAt) -- the
     * number the payout compares with kSeasonRewardMinGames, for the
     * Rewards tab's "12 of 25 games" line.
     */
    bool count_season_games(unsigned long long steamId, std::time_t startsAt, std::time_t endsAt,
                            int& gamesOut);

    // The run row, and the claim. `ownedOut` is the whole answer: true means
    // this caller now owns the run and must do the work.
    bool claim_season_reward_run(int seasonNumber, unsigned long long actor, std::time_t now,
                                 std::time_t staleAfter, SeasonRewardRun& runOut, bool& ownedOut,
                                 std::string& errorOut);
    bool finish_season_reward_run(const SeasonRewardRun& run, std::string& errorOut);
    bool list_season_reward_runs(int limit, std::vector<SeasonRewardRun>& runsOut);
    // Whether a season already has a run row, and whether that run finished.
    // Read by the automatic rollover check so it only starts a run for a
    // season that has not been paid yet.
    bool get_season_reward_run_state(int seasonNumber, bool& existsOut, bool& finishedOut);

    // The ledger. claim_season_reward_grant INSERT IGNOREs and, when the
    // insert loses, REPLACES rowInOut with the stored row -- including its
    // recorded roll, which a retry must re-grant rather than re-roll.
    bool claim_season_reward_grant(SeasonRewardGrant& rowInOut, bool& insertedOut,
                                   std::string& errorOut);
    bool update_season_reward_grant(const SeasonRewardGrant& row, std::string& errorOut);
    bool list_season_reward_grants(int seasonNumber, std::vector<SeasonRewardGrant>& rowsOut);

    // The season reset: each player's rounded rating written and their
    // placements cleared, in ONE transaction. All or nothing -- a ladder where
    // some players carried their rating over and some did not is worse than one
    // that never reset. Idempotent; see SeasonRewardStore::reset_ratings.
    bool reset_season_ratings(const std::vector<SeasonRatingReset>& resets, std::string& errorOut);
    // Everyone with a competitive or Wingman rating above zero, for the
    // season reset (4 Dec 2026: the reset covers everyone with a rank).
    bool list_rated_players(std::vector<SeasonRatingReset>& playersOut);

    // The most recent season this database has a shop_seasons row for. 0 when
    // it has none -- which is a fresh backend, not an error.
    bool get_latest_stored_season(int& seasonNumberOut);

    // --- Wallet ledger -------------------------------------------------------

    /**
     * Moves money, once, and writes down why.
     *
     * `refKey` IS the idempotency guarantee: it goes into wallet_ledger's
     * UNIQUE column inside the same transaction as the balance change, so a
     * second call carrying the same key is refused by the database rather than
     * by a flag somebody remembered to check. That refusal is reported as
     * SUCCESS with alreadyAppliedOut set, because the money is already where
     * the caller wanted it -- which is the only thing they were asking for.
     *
     * The balance is read FOR UPDATE and written in the same transaction, so
     * two credits landing at once cannot both read the same starting figure.
     * This is the one wallet path that is safe under concurrency;
     * set_wallet_balance_cents (the launcher's own sync) still is not, and
     * still cannot be, because it carries a whole balance rather than a delta.
     */
    bool credit_wallet_cents(unsigned long long steamId64, long long deltaCents,
                             const std::string& reason, const std::string& refKey,
                             unsigned long long actorSteamId, const std::string& note,
                             long long& balanceAfterOut, bool& alreadyAppliedOut,
                             std::string& errorOut);

    // --- Missions ------------------------------------------------------------
    //
    // See missions.hpp. Progress is READ from elo_history, a claim is a
    // wallet_ledger row, and the only table of its own is the reward override.

    /**
     * Maps played and won, from elo_history, for one player.
     *
     * WHERE disconnected = 0 on both counts: a player who left before the map
     * ended has neither played it nor won it as far as the board is concerned.
     * Won is rounds_won > rounds_lost, the same rule the leaderboard uses.
     */
    bool mission_progress(unsigned long long steamId64, MissionProgress& progressOut);

    /** Mission ids this player has already been paid for -- the ledger's ref_keys. */
    bool mission_claimed_ids(unsigned long long steamId64, std::vector<int>& idsOut);

    /** Every admin-set reward. Absent ids pay the catalog default. */
    bool get_mission_rewards(std::vector<MissionRewardRow>& rowsOut);

    /**
     * Sets what one mission pays. Bounds-checked by validate_mission_reward;
     * refused for an id the catalog does not have. Setting the catalog's own
     * figure again is stored as an override all the same -- an operator who
     * typed it meant it, and the panel shows which rows are overridden.
     */
    bool set_mission_reward(int missionId, long long rewardCents, unsigned long long updatedBy,
                            std::string& errorOut);

    /**
     * Removes the money override, putting the mission back on the catalog
     * figure. A Stars override on the same row stays (6 Nov 2026): the row is
     * only deleted once neither is set.
     */
    bool clear_mission_reward(int missionId, std::string& errorOut);

    /**
     * 6 Nov 2026: sets what one mission pays in Season Pass Stars
     * (mission_rewards.reward_stars). `stars` 0..kMaxMissionStars is stored --
     * 0 meaning "no Stars", which is a setting, not the default -- and a
     * negative `stars` clears it back to NULL, the catalog's figure. A row
     * made only for its Stars carries reward_cents 0, which
     * effective_mission_reward has always read as "the catalog's money".
     */
    bool set_mission_reward_stars(int missionId, int stars, unsigned long long updatedBy, std::string& errorOut);

    /**
     * Pays one mission, once.
     *
     * Every rule in one place: the id must exist, the objective must be met on
     * the host's own count, and the ledger must not already hold this claim --
     * which credit_wallet_cents decides by the UNIQUE ref_key, so a double
     * click and a replayed request both land as "already claimed" rather than
     * as a second payment. `awardedCentsOut` is what was paid THIS time (0 when
     * it had already been), `balanceAfterOut` the wallet afterwards.
     */
    bool claim_mission(unsigned long long steamId64, int missionId, long long& awardedCentsOut,
                       long long& balanceAfterOut, bool& alreadyClaimedOut, std::string& errorOut,
                       long long* awardedStarsOut = nullptr);

    // =====================================================================
    // Minting
    //
    // The ONE way an item comes into existence for a player. Every in-game
    // path (unbox, both trade-up contracts, store purchase, gift) arrives
    // here, and `save` cannot create anything at all any more.
    //
    // ONE TRANSACTION per request: prove ownership of every input, consume
    // them, insert the results, bump the versions, write the mint_events row,
    // commit. A replay carrying the same client_uid returns the row the first
    // attempt created and consumes nothing -- the unique index on
    // item_instances.client_uid is what enforces that, not a flag anyone has
    // to remember to check.
    // =====================================================================

    struct MintRequest {
        unsigned long long requesterSteamId = 0;  // who asked, and whose inputs are consumed
        std::string kind;                         // unbox | tradeup | red_tradeup | purchase | gift
        std::vector<long long> consumeDbItemIds;  // must all be live and owned by the requester
        std::string oddsProfile = "base";         // "base" or "admin2x" -- recorded, never trusted
        long long priceCents = 0;                 // > 0 debits the requester's wallet
        std::string detail;                       // free text for the event row
        // 7 Oct 2026: a flash round purchase names its round here, and the
        // transaction then needs (and uses up) a unit this player is holding
        // from claim_flash_stock. 0 for everything else.
        unsigned long long flashId = 0;
    };

    // One item the roll produced. `ownerSteamId` is the requester for every
    // path except a gift, where each roll belongs to the recipient the game
    // server named.
    struct MintedRow {
        unsigned long long ownerSteamId = 0;
        InventoryItem item;  // clientUid MUST be set: it is the idempotency key
    };

    /**
     * Consumes, rolls-result-in-hand, and commits.
     *
     * `itemsInOut` carries the items the caller already rolled (the roll is
     * GcMint's, in the launcher's mint_service); on return each has its
     * permanent dbItemId. `replayOut` is set when every uid was already
     * present, in which case nothing was consumed and nothing was inserted --
     * report that as SUCCESS, because the caller asked for those items to
     * exist once and they do.
     */
    bool mint_items(const MintRequest& request,
                    std::vector<MintedRow>& itemsInOut,
                    bool& replayOut,
                    int& requesterVersionOut,
                    long long& walletBalanceAfterOut,
                    std::string& errorOut);

    // =====================================================================
    // THE SEASON PASS AND ITS STARS (6 Nov 2026, PASS_LINK_SPEC.md)
    //
    // The host is the one source of truth for the pass: the launcher's page
    // and the game's pages show what these say, and every grant and spend is
    // one transaction here. Three tables:
    //
    //   star_ledger  every Star that is not a match: a mission's (earned AND
    //                balance), a pass +5 tier's and an admin's (balance, or
    //                earned with it), an Armory spend (balance, negative).
    //                ref_key UNIQUE, so each lands once.
    //   pass_laps    the six cases rolled for one (player, season, lap), kept
    //                so a price-sheet change never changes a lap already shown.
    //   pass_claims  one row per (player, season, lap, tier) given -- that
    //                PRIMARY KEY is the "a drop is given once" guarantee, for
    //                the launcher page and the game alike.
    //
    // MATCH STARS ARE COUNTED, NEVER WRITTEN: earned = kStarsPerMatch x the
    // player's elo_history rows in the season with disconnected = 0, plus the
    // ledger's earned_delta. balance = earned + the ledger's balance_delta.
    // =====================================================================

    /** The season Stars, laps and claims belong to: mission_season_window's. */
    struct StarSeason {
        int number = 0;
        long long startsAt = 0;
        long long endsAt = 0;
    };
    StarSeason star_season_at(long long now);

    struct StarTotals {
        long long matches = 0;  // the elo_history rows counted
        long long earned = 0;   // drives the pass; never goes down
        long long balance = 0;  // what the Armory can spend
    };
    /** One player's Stars in one season. Plain reads; callable inside a transaction. */
    bool star_totals(unsigned long long steamId64, const StarSeason& season, StarTotals& totalsOut);

    /**
     * One star_ledger row under a unique key. `alreadyAppliedOut` (a success)
     * when the key is already there: nothing is written a second time.
     * reason: mission / pass_bonus / armory / admin.
     */
    bool credit_stars(unsigned long long steamId64, int season, long long earnedDelta, long long balanceDelta,
                      const std::string& reason, const std::string& refKey, unsigned long long actorSteamId,
                      const std::string& note, bool& alreadyAppliedOut, std::string& errorOut);

    /** The stored cases of one lap (pass_laps); `foundOut` false when the lap was never rolled. */
    bool get_pass_lap_cases(unsigned long long steamId64, int season, int lap, std::vector<std::string>& casesOut,
                            bool& foundOut);
    /** Stores a lap's roll unless one is there already (INSERT IGNORE: the first roll stays). */
    bool store_pass_lap_cases(unsigned long long steamId64, int season, int lap,
                              const std::vector<std::string>& cases);

    /** Every lap of the season with something claimed: lap -> claimed bit mask (season_pass::claimed_bit). */
    bool pass_claimed_masks(unsigned long long steamId64, int season, std::map<int, std::uint32_t>& masksOut);

    /**
     * Adds the new track's three CS2 case slots to a lap stored with six
     * (20 Dec 2026). Only while the row still holds `before`, so a lap is
     * filled once and the first fill stays.
     */
    bool add_pass_lap_cs2_cases(unsigned long long steamId64, int season, int lap,
                                const std::vector<std::string>& before, const std::vector<std::string>& filled);

    /**
     * host_settings.new_pass_from_season (20 Dec 2026): the first normal
     * season with the new pass track and the new mission Stars. Not set (0)
     * yet: set once, here, to the season after `currentSeason` -- the next
     * one to start, so a running season never changes rules halfway. False,
     * with fromOut 0 (the old rules), when it cannot be read.
     */
    bool new_pass_from_season(int currentSeason, int& fromOut);

    /** host_settings.season_pass_everyone: the pass is live for every player, not only admins. */
    bool season_pass_everyone(bool& onOut);
    bool set_season_pass_everyone(bool on, unsigned long long adminSteamId);

    /** One tier of one lap, as grant_pass_tier gives it. */
    struct PassGrant {
        unsigned long long steamId64 = 0;
        int season = 0;
        int lap = 0;                // 0-based
        int tier = 0;               // 1..20
        std::string kind;           // season_pass::kind_name: cases | stars | collection | classified | covert
        bool automatic = false;     // pass_claims.auto: given because the lap ended
        long long bonusStars = 0;   // > 0: a balance-only star_ledger row, reason pass_bonus
        std::string bonusRefKey;    // season_pass::grant_key
        std::string detail;         // the mint_events / ledger text
    };

    /**
     * Gives one tier, in ONE transaction: the pass_claims row first (a
     * duplicate key is `alreadyClaimedOut`, a success that gives nothing),
     * then the items like a mint (insert_minted_rows, a mint_events row of
     * kind "pass"), the +5 Stars row, the version bump. The items arrive
     * rolled, with season_pass::grant_item_uid uids; on return each has
     * its dbItemId.
     */
    bool grant_pass_tier(const PassGrant& grant, std::vector<MintedRow>& itemsInOut, bool& alreadyClaimedOut,
                         int& versionOut, std::string& errorOut);

    /** One Armory purchase (the in-game shop, mint_op_redeem). */
    struct ArmoryRedeem {
        unsigned long long steamId64 = 0;
        StarSeason season;
        long long points = 0;       // the entry's price, already checked against the page's
        std::string detail;         // the entry's item_name, for the event row and the ledger note
    };

    /**
     * Spends Stars on one Armory item, in ONE transaction: the balance
     * re-read under the player's row lock and checked, the star_ledger debit
     * (ref "armory:<uid>"), the item (mint_events kind "armory"), the version
     * bump. A uid already on the host is `replayOut` -- the first attempt's
     * item, with its dbItemId set, and no second debit.
     */
    bool redeem_armory(const ArmoryRedeem& redeem, MintedRow& itemInOut, bool& replayOut, int& versionOut,
                       std::string& errorOut);

    /**
     * 18 Oct 2026: one unit of a batched mint -- one container opened, or one
     * contract run -- inside mint_batch's single transaction. Each unit keeps
     * its own idempotency key, its own consumed rows and its own mint_events
     * row, so the ledger, replays and the integrity panel see exactly what a
     * run of single mints would have written.
     */
    struct MintUnit {
        std::string kind;                         // unbox | tradeup | red_tradeup
        std::vector<long long> consumeDbItemIds;  // the crate, or the contract's inputs
        std::string detail;                       // the event row's text
        MintedRow minted;                         // the requester's new item (clientUid set)
    };

    /**
     * Many mints for one requester in ONE transaction (quick open and auto
     * trade-up). The same rules as mint_items -- every consumed row locked
     * FOR UPDATE and re-proved live and owned, the pending-trade check under
     * the lock, tombstones and ownership history, one item and one ledger row
     * per unit -- with the statements written once per batch instead of once
     * per unit, and one inventory_version bump.
     *
     * All or nothing: any unit that cannot be consumed fails the whole batch
     * and nothing is written (the caller retries per unit for the reasons).
     * `replayOut` is set when every unit's uid already exists -- the batch
     * committed earlier and its answer was lost -- and each unit then carries
     * its stored dbItemId; nothing is consumed or inserted.
     */
    bool mint_batch(unsigned long long requesterSteamId,
                    const std::string& oddsProfile,
                    std::vector<MintUnit>& unitsInOut,
                    bool& replayOut,
                    int& requesterVersionOut,
                    std::string& errorOut);

    /// 8 Nov 2026: true when the last mint_items failed only because the
    /// database was busy (see DatabaseManager::last_error_was_busy). Nothing
    /// was written -- the transaction was rolled back -- so it is safe to run
    /// the same mint again.
    bool last_mint_was_busy() const { return lastMintBusy_; }

    /// uid -> item_id for every one of `uids` that already names a row.
    bool find_client_uids(const std::vector<std::string>& uids,
                          std::unordered_map<std::string, long long>& foundOut);

    /**
     * The rows a contract is about to consume, as the roll needs to see them.
     *
     * Ownership, liveness, trade locks and casket membership are all checked
     * HERE, against the database, before anything is rolled -- the client's
     * opinion about what it owns never enters the decision.
     */
    /**
     * One item the host has already minted, reloaded from its row.
     *
     * For an EXACT replay: when a repeated uid is answered, the description
     * sent back has to be the stored item's, not the fresh roll's. Unlike
     * load_items_for_mint this does not refuse a trade-locked or stored item --
     * a freshly minted item is usually trade-locked, and that is not a reason
     * to fail to describe it. Owner is still proved.
     */
    bool load_minted_item(unsigned long long ownerSteamId, long long dbItemId,
                          InventoryItem& itemOut, std::string& errorOut);

    bool load_items_for_mint(unsigned long long steamId64,
                             const std::vector<long long>& dbItemIds,
                             std::vector<InventoryItem>& itemsOut,
                             std::string& errorOut);

    /**
     * Quick sell (22 Oct 2026): load_items_for_mint's tests and
     * load_minted_item's description for a whole selection at once, item by
     * item rather than all-or-nothing. A hundred skins were four statements
     * each, twice (quote, then sell), and a remote database turned that into
     * a request that outlived the launcher's wait. Now: the pending-trade
     * read, the rows and the stickers, one statement each per 200 items.
     *
     * `itemsOut` and `errorsOut` line up with `dbItemIds`; an empty error
     * means the item passed (its own, live, not trade locked, not in a
     * storage unit, not in a pending trade). Returns false only when the
     * read itself failed (`errorOut`).
     */
    // The operator's definition name aliases (definition_aliases), as
    // ensure_schema reads them on connect. For a second repository on its own
    // connection that never runs ensure_schema (22 Oct 2026, evening). False
    // when they could not be read, and then it has none.
    bool load_definition_aliases();

    /**
     * The inventory limit (6 Dec 2026): every item in the player's main
     * inventory that a quick sell might take -- live, not in a storage unit,
     * not trade locked, no stickers stuck on it (those are worth more than
     * the sheet says, so the "cheapest first" clear-out keeps them), not a
     * key and not a storage unit. Read in pages so a 200,000-item inventory
     * is never all in memory; `each` is called once per item.
     */
    bool for_each_quick_sell_candidate(unsigned long long ownerSteamId,
                                       const std::function<void(const InventoryItem&)>& each);

    bool load_items_for_listing(unsigned long long ownerSteamId,
                                const std::vector<long long>& dbItemIds,
                                std::vector<InventoryItem>& itemsOut,
                                std::vector<std::string>& errorsOut,
                                std::string& errorOut);

    // (resolve_gc_item_ids lived here. It resolved a csgo_gc file key against
    // item_instances.gc_item_id -- a column that is only populated after the
    // GAME has written the item to its file and the launcher has imported that
    // write, so it found nothing for any case the launcher had granted. The
    // translation belongs in the launcher, which holds all three ids: see
    // ClientState::db_item_ids_for_gc_keys.)

    /**
     * One row of mint_events, joined to the player who asked for it.
     *
     * This is the ledger the "is the host actually rolling?" question is
     * answered from. It exists because an item that appeared and a roll that
     * happened are different facts, and only one of them is visible in an
     * inventory.
     */
    struct MintEventRow {
        unsigned long long mintId = 0;
        unsigned long long steamId = 0;
        std::string persona;
        std::string kind;          // unbox | tradeup | red_tradeup | purchase | gift
        std::string oddsProfile;   // base | admin2x
        int consumedCount = 0;
        int producedCount = 0;
        int topRarity = 0;         // 99 = rare special ("gold")
        std::string clientUid;
        long long priceCents = 0;
        std::string detail;        // "Chroma 3 Case -> AK-47 | Redline"
        std::time_t createdAt = 0;
    };

    /**
     * Newest first. `limit` is clamped to something a panel can render.
     *
     * `player` narrows to one person: a substring of their in-game name, or
     * an exact SteamID64. Blank is everybody, which is what the feed shows by
     * default.
     *
     * THE FILTER IS IN THE QUERY, not in the panel, and that distinction is
     * the whole point of the parameter. Filtering the newest hundred rows
     * client-side answers "what has this player done in the last hundred
     * rolls the community made", which on a busy evening is a question about
     * the last ten minutes -- and it reports somebody who unboxed all
     * afternoon as having done nothing. Narrowing here means the limit
     * applies to THEIR rolls.
     */
    bool list_mint_events(int limit, const std::string& player,
                          std::vector<MintEventRow>& rowsOut);

    // --- integrity events --------------------------------------------------

    struct IntegrityEventRow {
        unsigned long long eventId = 0;
        unsigned long long steamId = 0;
        std::string persona;
        std::string kind;
        std::string detail;
        std::time_t createdAt = 0;
        unsigned long long resolvedBy = 0;
        std::time_t resolvedAt = 0;
    };

    /**
     * Records something the host refused, or something it cannot explain.
     *
     * Deliberately fire-and-forget from the caller's point of view: a failure
     * to WRITE an alert must never turn into a failure to REFUSE. It logs and
     * returns false; the refusal has already happened either way.
     */
    bool record_integrity_event(unsigned long long steamId64, const std::string& kind,
                                const std::string& detail);

    bool list_integrity_events(int limit, bool unresolvedOnly,
                               std::vector<IntegrityEventRow>& rowsOut);











    // `reason` must pass lift_reason_ok (11 Dec 2026); false otherwise.
    bool lift_ban_by_id(unsigned long long banId, unsigned long long liftedBy, const std::string& reason,
                        bool& liftedOut);




    bool resolve_integrity_event(unsigned long long eventId, unsigned long long resolvedBy,
                                 std::string& errorOut);

    // --- the economy epoch -------------------------------------------------

    /**
     * The moment this community's economy started, and what it cost to start it.
     *
     * WHY THERE IS SUCH A MOMENT AT ALL. Every item that existed before the
     * host began minting was created by a CLIENT: the launcher rolled it, or
     * inventory.txt was edited, or a `save` call described it. Phase 1b stopped
     * the host accepting any of those, which fixed the future and left the past
     * sitting in `item_instances` -- rows whose provenance is exactly the thing
     * the strike removed. Worse, they are not inert: a pre-mint case is a case,
     * and consuming one to mint a knife would launder a forgery into a
     * host-signed item, which is the one outcome the whole work order exists to
     * prevent.
     *
     * So the cutover is a DATE. Rows that predate it are retired; everything
     * after it came from the host and can prove it. That is what "items only
     * ever come from the host" means once you admit the host started late.
     *
     * `establishedAt == 0` means the epoch has not been established yet, which
     * on a running host only happens if the statement failed -- see
     * establish_economy_epoch.
     */
    struct EconomyEpoch {
        std::time_t establishedAt = 0;
        long long retiredItems = 0;
        long long retiredPlayers = 0;
        std::string note;
    };

    /**
     * Establishes the epoch if it does not exist, and reports it either way.
     *
     * Runs ONCE in the life of a database, from ensure_schema, and is a no-op
     * on every startup after that: the presence of the `economy_epoch` row is
     * the marker, so there is no flag to keep in sync and no way to retire the
     * same rows twice.
     *
     * Retirement is `deleted = 1`, never DELETE. Three reasons, in order of how
     * much they cost to learn: `ownership_history` references item_instances
     * with no cascade, so a hard delete of anything ever spawned fails the FK
     * and takes the schema setup -- and with it the host -- down; a soft delete
     * is one UPDATE away from being undone if an operator decides the wipe was
     * a mistake; and the rows remain readable, so "what did this player lose"
     * stays a query. `origin` is stamped so the retired set is identifiable
     * without knowing the date.
     *
     * Returns false only if the epoch could not be established. A host whose
     * epoch failed is NOT safe to mint on -- pre-mint cases would still be
     * consumable -- so ensure_schema treats that as fatal, unlike a migration.
     */
    bool establish_economy_epoch(EconomyEpoch& epochOut);

    /** Reads the epoch without establishing one. Empty struct if there is none. */
    bool economy_epoch(EconomyEpoch& epochOut);

    /**
     * The host-wide master switch for the admin unbox profile.
     *
     * What it is NOT: a way to set odds. The multiplier's value and the three
     * grades it applies to are compiled into csgo_gc (case_opening.h,
     * HostAdminRarityMultiplier) and are unreachable from the database, from a
     * config file and from any request -- the audit in
     * csgo_gc/tools/run_case_odds_tests.sh exists to keep it that way.
     *
     * What it IS: a boolean that gates whether a whitelisted admin rolls that
     * profile at all. It can only ever narrow what already happens, so the
     * worst a compromised switch can do is turn boosted odds OFF.
     *
     * Absent row => false. A host that has never been told otherwise boosts
     * nobody, which is why the column defaults to 0 rather than 1.
     */
    bool admin_odds_enabled(bool& enabledOut);

    /**
     * Flips the switch, and writes WHO and WHEN into the same row plus the
     * admin audit log -- the two questions anybody looking at an unusual unbox
     * run will ask, and neither is answerable from the flag alone.
     */
    bool set_admin_odds_enabled(bool enabled, unsigned long long adminSteamId);

    /**
     * The inventory voucher secret (host_settings.voucher_secret). Empty when
     * none has been generated yet; the manager then makes one and stores it
     * with set_voucher_secret, which only writes into an EMPTY slot so two
     * host processes starting together cannot each keep a different key.
     * Returns the value actually stored, whichever process got there first.
     */
    bool get_voucher_secret(std::string& secretOut);
    bool set_voucher_secret_if_empty(const std::string& secret, std::string& storedOut);

    /**
     * This admin's OWN toggle (admin_whitelist.odds_boost). True for a
     * whitelisted admin who has never turned it off; false for one who has,
     * and false for anyone not on the whitelist. On a database whose
     * migration never added the column (see get_admin_permissions for why
     * that host exists) it reads as ON, which is the pre-toggle behaviour.
     */
    bool admin_odds_preference(unsigned long long steamId64, bool& enabledOut);
    bool set_admin_odds_preference(unsigned long long steamId64, bool enabled);

    /**
     * Float medals (2026-09-06): where each of a player's skins stands among
     * every live copy of THAT SKIN on the host, by float, lowest first.
     *
     * Only ranks 1-3 are returned -- gold, silver, bronze -- so the answer is
     * small however large the inventory. `contenders` is how many copies the
     * skin has on the host in total, so the card can say "lowest of 14".
     *
     * A skin is (definition, paint_kit_override): a Doppler Ruby ranks
     * against Rubies, not against every Doppler. StatTrak and Souvenir copies
     * compete with plain ones -- a float is a float. Items inside storage
     * units are out (theirs would be a medal nobody could see), so are base
     * weapons, vanilla knives and any row whose float is exactly 0 (a stored
     * unknown, never a real wear). Ties break on item_id: the older item wins.
     */
    struct FloatRank {
        long long dbItemId = 0;
        int rank = 0;        // 1..3 for the lowest floats, 0 for none
        int contenders = 0;  // live copies of the skin on the host, this one included
        // 8 Nov 2026: 1..3 when this is one of the three HIGHEST floats of the
        // skin on the host (the cracked medal), 0 otherwise. Never set
        // together with rank.
        int worstRank = 0;
    };
    bool float_ranks(unsigned long long steamId64, std::vector<FloatRank>& ranksOut);
    // 8 Nov 2026: float_ranks reads the float_medals table the host upkeep
    // keeps (host_upkeep.hpp), a few milliseconds. float_ranks_live is the
    // old statement that ranks the whole community on the spot (4 to 9
    // seconds on the live database); it is only used until the first
    // upkeep pass has finished, or when the upkeep is turned off.
    bool float_ranks_live(unsigned long long steamId64, std::vector<FloatRank>& ranksOut);

    /**
     * Match drops (28 Sep 2026): items a game server dropped to a player at
     * the end of a match. The plugin grants those through /v1/invsvc/spawn
     * with origin 1, so they are the rows whose origin is 'drop'. Newest
     * first, with who received them.
     *
     * Two readers: the Home page's big drops feed (every player, the last
     * seven days, skins only, priced and filtered by the caller) and the
     * after-match screen (one player, since a moment, anything). Rows the
     * host later deleted are left out.
     *
     * Read from ownership_history's 'drop' row, not from the item: a trade
     * moves the item's owner and resets its created_at, so reading the item
     * would show a skin traded today as "dropped just now" to whoever
     * received it. The history row keeps who it dropped to and when.
     *
     * ownerSteamId 0 means every player. skinsOnly keeps to weapon skins,
     * which are the only drops that can be worth the feed's threshold.
     * beforeHistoryId pages backwards (0 = from the newest); each row
     * carries its historyId for the next page.
     */
    struct RecentDrop {
        InventoryItem item;
        unsigned long long ownerSteamId = 0;
        std::string ownerName;
        std::time_t droppedAt = 0;
        long long priceCents = 0;  // US cents, set by the caller; 0 = not priced
        unsigned long long historyId = 0;
    };
    bool recent_drops(long long sinceEpoch, unsigned long long ownerSteamId, bool skinsOnly, int limit,
                      std::vector<RecentDrop>& dropsOut, unsigned long long beforeHistoryId = 0);

    /**
     * Who has held ONE item, newest first: every ownership_history row for
     * it (the trade, drop, unbox, trade-up, admin spawn ... that put it in
     * each hand), each with the holder's shown name. The item's present
     * holder comes separately from item_instances, so an item older than
     * the history log (or one whose log was pruned) still has an owner.
     *
     * PUBLIC in the same sense a profile backpack is: whoever can see the
     * item on a profile or in a trade may ask who held it before. Reads only;
     * a deleted item answers with its last holder and `deleted` set.
     */
    struct OwnershipRecord {
        unsigned long long historyId = 0;
        unsigned long long previousOwner = 0;  // 0 = the item was created here
        unsigned long long newOwner = 0;
        std::string newOwnerName;
        std::time_t changedAt = 0;
        std::string reason;  // ownership_history.reason vocabulary
    };
    struct ItemOwnership {
        unsigned long long currentOwner = 0;
        std::string currentOwnerName;
        bool deleted = false;
        std::vector<OwnershipRecord> history;  // newest first
    };
    bool load_item_ownership(unsigned long long itemId, ItemOwnership& out);

    /**
     * Recent mint counts for one player: how many, and how many were gold or
     * Covert. DETECTION ONLY -- nothing acts on this; it decides whether a row
     * appears in the integrity panel for a human to look at.
     */
    bool mint_streak_stats(unsigned long long steamId64, int lastN,
                           int& mintsOut, int& goldOut, int& redOut,
                           std::string& oddsProfileOut);

    // --- Player reports ----------------------------------------------------------

    bool create_report(unsigned long long reporterSteamId, unsigned long long subjectSteamId,
                       const std::string& reason, std::string& errorOut,
                       const std::string& matchId = std::string());
    bool list_reports(std::vector<ReportRow>& reportsOut);
    bool resolve_report(unsigned long long reportId, unsigned long long resolvedBy, std::string& errorOut);

    const std::string& last_error() const { return database_.last_error(); }

private:
    bool finished_match_count(unsigned long long steamId64, int& countOut);
    bool own_referral_code(unsigned long long steamId64, std::string& codeOut);

    // -1 unknown, 0 absent, 1 present. See trade_cash_supported().
    int tradeCashColumns_ = -1;
    // The same, for trade_history.cancel_reason. See trade_reason_supported().
    int tradeReasonColumn_ = -1;
    // The same again for the 2026-09-14 trades-overhaul columns:
    // trade_history.expires_at / note / counter_of_trade_id and
    // players.offers_from. One probe each, remembered.
    int tradeExpiryColumn_ = -1;
    int tradeNoteColumn_ = -1;
    int tradeCounterColumn_ = -1;
    int playerOffersFromColumn_ = -1;
    // The same for shop_flash_purchases.claim_open (7 Oct 2026). See
    // flash_claim_supported().
    int flashClaimColumn_ = -1;

    // Generic column probe behind the *_supported() readers: -1 unknown, then
    // 0/1 remembered in `cache`. A probe that could not run answers "absent".
    bool column_supported(int& cache, const char* table, const char* column);
    bool trade_expiry_supported();
    bool trade_note_supported();
    bool trade_counter_supported();
    bool player_offers_from_supported();
    // 7 Oct 2026: whether a flash round's held units are tracked
    // (shop_flash_purchases.claim_open). On a host where the column could not
    // be added, flash rounds work the way they did before it existed.
    bool flash_claim_supported();
    // Lets go of flash round units that were held and never paid for, at most
    // once a minute. See claim_flash_stock for what a held unit is.
    void release_stale_flash_holds(std::time_t now);
    long long staleFlashHoldsSweptAt_ = 0;

    // The SQL for "this trade_history row is a live, unexpired offer", for
    // the alias the caller's query uses ('' for none). Every query that
    // decides whether an item is reserved by an offer uses this, so expiry
    // releases a hold at the instant it passes, whether or not the sweep has
    // flipped the row yet. `now` is written into the SQL as a literal -- it
    // is our own integer, and it keeps the callers' parameter lists intact.
    std::string pending_trade_sql(const char* alias, std::time_t now) ;

    // Finds or creates the item_definitions row for a display name; static
    // data (def_index, paint kit, rarity, ...) is resolved from the built-in
    // item catalog when the name matches exactly.
    // allowUpdate=false (peer saves) inserts missing definitions but never
    // rewrites an existing one — a peer could otherwise change a definition's
    // rarity/def_index/kit for every player on the server (D2).
    bool upsert_definition(const InventoryItem& item, unsigned long long& definitionIdOut, bool allowUpdate);

    // The storage units on one side of a trade: storage_unit_id -> unit
    // name, for the two things a validation needs to know about them --
    // which units' contents are travelling, and what to call one in a
    // refusal.
    using TradeUnits = std::unordered_map<unsigned long long, std::string>;

    // Locks (FOR UPDATE) and validates every item of one trade side inside
    // the current transaction. Fails when an item is not owned by
    // expectedOwner, deleted, trade-locked, stored in a storage unit, or —
    // when checkPendingTrades — referenced by another pending trade.
    //
    // The stored-item refusal has one exception. `unitsInTrade` names the
    // storage units on this side of the trade; with `itemsAreUnitContents`
    // the ids ARE those units' contents and may sit inside one of them.
    // Without it they are the loose offer, and a loose item found inside one
    // of those units is refused with a message that names the unit.
    // Whether an open (status 0) trade offer names this item, in either
    // direction. What load_items_for_mint and the mint's consume step ask
    // before destroying anything; a query failure answers "reserved".
    bool item_in_pending_trade(unsigned long long itemId);
    bool lock_and_validate_trade_items(const std::vector<unsigned long long>& itemIds,
                                       unsigned long long expectedOwner,
                                       bool checkPendingTrades,
                                       unsigned long long ignoreTradeId,
                                       std::string& errorOut,
                                       const TradeUnits* unitsInTrade = nullptr,
                                       bool itemsAreUnitContents = false);

    // The storage_units row behind an item, when the item IS a storage unit:
    // unitIdOut stays 0 for any other item. False only on a database error.
    bool storage_unit_of_item(unsigned long long casketItemId, unsigned long long& unitIdOut,
                              std::string& unitNameOut);

    // Every live (not deleted) item inside one unit, ascending by item_id.
    bool storage_unit_contents(unsigned long long storageUnitId,
                               std::vector<unsigned long long>& itemIdsOut);

    // Resolves a pending trade as cancelled BY NOBODY: status 2, resolved
    // now, and the reason stored for the page. Runs inside whatever
    // transaction the caller holds. No-op on a trade that is not pending.
    bool cancel_trade_with_reason(unsigned long long tradeId, const std::string& reason);

    // Cancels every pending trade whose snapshot names one of these units --
    // the proactive half of "a unit trade cancels itself when the contents
    // change", called by sync_inventory when a storage link moves.
    bool cancel_trades_touching_units(const std::vector<unsigned long long>& storageUnitIds);

    // Whether trade_history really has cancel_reason. Same scar, same fix as
    // trade_cash_supported below.
    bool trade_reason_supported();

    bool bump_inventory_version(unsigned long long steamId64);

    /**
     * Whether trade_history really has the money columns.
     *
     * The ALTER that adds them lives in kMigrationStatements, which is
     * MariaDB-only syntax and deliberately non-fatal -- so there is a real host
     * on which they never appear. get_admin_permissions already carries the
     * same scar (see the note there); this is the same fix in a form the trade
     * paths can share, asked ONCE and remembered, because it is a fact about
     * the schema and not about a request.
     *
     * A failed probe answers "no", which costs a host with the columns nothing
     * but the ability to trade money -- and keeps a host without them able to
     * trade items at all, which is the half that matters.
     */
    bool trade_cash_supported();

    /**
     * Adds one column if the database really does not have it.
     *
     * The migration list uses `ADD COLUMN IF NOT EXISTS`, which is MariaDB
     * syntax that MySQL 8 REJECTS OUTRIGHT -- and the list is deliberately
     * non-fatal and silent, so on a MySQL host every one of those repairs is
     * quietly skipped and the column simply never appears. That is not a
     * theory: it is why an admin panel shipped with a Wallet tab that nobody
     * could see, because the flag gating it was in a column that was never
     * added.
     *
     * So this probes information_schema and, only when the column is genuinely
     * absent, issues a PLAIN `ADD COLUMN` -- which both engines accept. It runs
     * after kMigrationStatements, so on MariaDB it finds the column already
     * there and does nothing.
     *
     * Never fatal, for the same reason the migration list is not: a repair that
     * can refuse to start the host is worse than the fault it repairs.
     */
    void ensure_column(const char* table, const char* column, const char* definition);

    /**
     * ensure_column for EVERY `ADD COLUMN IF NOT EXISTS` in kMigrationStatements.
     *
     * Parsed out of the list rather than repeated beside it, so a column added
     * to the migrations reaches MySQL without anybody remembering a second
     * place to write it -- which is how the shop_seasons window columns went
     * missing on exactly the host whose admin was trying to edit a season.
     */
    void ensure_migration_columns();

    // Every season read goes through here: the full SELECT, then the one
    // without the columns the migration adds. Same reason as the flash rounds
    // below -- a host that could not migrate must still be able to shop.
    bool query_seasons(const std::string& suffix, const std::vector<DbValue>& params,
                       std::vector<SeasonRow>& rowsOut);

    // Every flash-round read goes through here: the full SELECT, then the
    // pre-offset one if the database has never heard of price_offset_percent.
    // `suffix` is everything after "FROM shop_flash_rounds ".
    bool query_flash_rounds(const std::string& suffix, const std::vector<DbValue>& params,
                            std::vector<FlashRoundRow>& rowsOut);

public:
    // M28: a cheap signature of the player's trade list; equal signatures
    // mean an unchanged list. See the definition.
    bool trade_list_signature(unsigned long long steamId64, std::string& signatureOut);

    // M24 (Phase 3.4): the repository's catalog lookup (all six catalogs,
    // prefix heal), for callers that need a definition's numbers without a
    // database round trip -- the host's contract guard, above all.
    static const ItemCatalogEntry* catalog_entry(const std::string& displayName);

private:
    DatabaseManager& database_;

    // 8 Nov 2026: see last_mint_was_busy().
    bool lastMintBusy_ = false;

    // M28: when each player's last_seen_at was last written (throttle).
    std::unordered_map<unsigned long long, std::time_t> lastSeenWrittenAt_;
    // 19 Dec 2026: see last_heard_from(). Under the caller's lock, as above.
    std::unordered_map<unsigned long long, std::time_t> lastHeardAt_;
    static constexpr int kLastSeenWriteIntervalSeconds = 60;

    // M24 (Phase 3.3): definition_aliases, read at ensure_schema. Rewrites a
    // stored display name to the catalog's before any catalog lookup.
    std::unordered_map<std::string, std::string> definitionAliases_;
    void heal_definition_name(std::string& displayName) const;
    // One row of load_inventory's SELECT (columns 0-18) as an item, with its
    // heals. Shared with load_items_by_ids so the two reads cannot drift.
    void fill_loaded_item(const DbRow& row, InventoryItem& item) const;

    /**
     * 18 Oct 2026: the INSERT half of a mint, for any number of rows, in a
     * handful of statements -- shared by mint_items and mint_batch. Writes
     * each row's definition (read once; upserted only when missing or
     * stale), its item_instances row, its inventories row (next position per
     * owner, in row order), its ownership_history row and its stickers, and
     * sets every row's dbItemId. `kinds[i]` names row i's mint ("unbox",
     * "purchase", ...): its origin is "mint_<kind>". Inside the caller's
     * transaction; false leaves errorOut set (or empty for a database error).
     */
    bool insert_minted_rows(const std::vector<MintedRow*>& rows, const std::vector<std::string>& kinds,
                            long long now, std::string& errorOut);
};

}  // namespace cs
