#pragma once

// ---------------------------------------------------------------------------
// The matchmaking / party wire protocol.
//
// The coordinator owns queue, teams, veto turns and side selection; a client
// POSTs intents to /v1/mm/<action> and gets back an authoritative "key=value"
// snapshot. Everything in this header is the READING of those snapshots and the
// WRITING of those request bodies -- and nothing else. No sockets, no state, no
// Win32, no repaint.
//
// It exists because two front ends now speak this protocol. Extracted from
// GraphicalClient's mm_parse_kv / mm_split / mm_split_pairs and the parsing
// halves of adopt_matchmaking_state / adopt_party_state, which mixed reading
// the wire with reacting to it -- playing a sound, fetching an avatar,
// invalidating a window. Only the reading is shared; each front end keeps its
// own reactions, because they are genuinely different.
//
// What this buys is that the wire format cannot drift: there is one parser, and
// it is testable without a window.
// ---------------------------------------------------------------------------

#include <array>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cs {
namespace mmproto {

using Fields = std::unordered_map<std::string, std::string>;

/** "a=1\nb=2\n" -> {a:1, b:2}. Lines without '=' are skipped, not an error. */
Fields parse_kv(const std::string& text);

/** Splits on `delimiter`. A trailing empty part is dropped, as the original did. */
std::vector<std::string> split(const std::string& text, char delimiter);

/** Splits an "id:name|id:name" list into (id, name) pairs. */
std::vector<std::pair<std::string, std::string>> split_pairs(const std::string& text);

/**
 * The ok/error frame every response shares.
 *
 * `ok` is false for a refusal, and then `error` carries the host's own words
 * (or `defaultError` when it sent none). Callers must not look at the snapshot
 * types below unless `ok` is true.
 */
struct Envelope {
    bool ok = false;
    std::string error;
    Fields values;
};

Envelope parse_envelope(const std::string& text, const std::string& defaultError);

/** One party snapshot. Plain data: no callbacks, no "did this change" flags. */
struct PartySnapshot {
    std::string partyId;
    std::string leaderId;
    bool searching = false;
    std::vector<std::pair<std::string, std::string>> members;
    // Each member's usual role, in member order ("" when not known; empty
    // from a host older than 2 Nov 2026).
    std::vector<std::string> memberRoles;
    std::vector<std::pair<std::string, std::string>> invites;
    // Invites this party has SENT and nobody has answered yet, as (steamId,
    // name). The host has always sent these as "pending="; the Party card
    // uses them to show who it is still waiting on.
    std::vector<std::pair<std::string, std::string>> sent;
    // 29 Dec 2026: every member may invite. False from an older host, which
    // refuses anybody but the leader.
    bool membersMayInvite = false;

    /**
     * The original's rule, kept verbatim: a party id alone is not a party. The
     * host sends an id with an empty roster while one is being torn down, and
     * treating that as "in a party" left the classic launcher offering Leave on
     * a party that no longer existed.
     */
    bool in_party() const { return !partyId.empty() && !members.empty(); }
};

PartySnapshot party_from(const Fields& values);

/**
 * One team chat message from the veto. The host only ever sends this player's
 * OWN team's messages, so everything here was written by a teammate (or by
 * this player).
 */
struct TeamChatLine {
    long long seq = 0;
    long long at = 0;  // unix seconds
    std::string senderId;
    std::string senderName;
    std::string text;
};

/**
 * One matchmaking snapshot.
 *
 * `phase` is the host's own word: idle | searching | ready_check | veto |
 * changing_map | complete | failed. Which fields are meaningful depends on it,
 * and this struct does not pretend otherwise -- it carries what the host sent
 * for the phase it sent, and the caller reads the ones that phase defines.
 */
struct MatchmakingSnapshot {
    std::string phase = "idle";

    /**
     * The host's clock when it answered (unix seconds), and how far ahead of
     * THIS PC's clock the host is, in seconds (host minus local). Every
     * deadline the host sends -- readyEndsAt, turnEndsAt, confirmEndsAt,
     * serverReadyAt -- is on the host's clock, so the page adds the offset to
     * its own clock before comparing. Without it a PC whose clock is set by
     * hand and runs a few minutes fast never showed the accept prompt at all:
     * by its clock the deadline had already passed. 0 from an older host,
     * which sends no hostNow. Carried forward between snapshots.
     */
    long long hostNow = 0;
    long long hostClockOffset = 0;

    // population -- global figures, sent in EVERY phase (idle included) so the
    // lobby card can always show how busy matchmaking is. `playersSearching` is
    // every player sitting in a queue right now; `playersInGame` is every player
    // in a lobby that has formed (veto through a live server). Carried forward
    // across snapshots the same way `queued`/`needed` are, so they never blink
    // to zero between polls when the host omits an unchanged value.
    int playersSearching = 0;
    int playersInGame = 0;

    // searching
    int queued = 0;
    int needed = 0;
    bool confirmPending = false;
    long long confirmEndsAt = 0;

    /**
     * When this queue was joined -- UNIX SECONDS, wall clock, 0 when not
     * searching.
     *
     * The queue clock used to be the PAGE's: Play.tsx stamped Date.now() the
     * first time it saw `searching` and kept it in component state. That state
     * lived and died with the page, so clicking Inventory and back restarted a
     * twenty-minute queue at zero -- the timer measured how long the player had
     * been LOOKING at the lobby, not how long they had been in it.
     *
     * It belongs here because it is a fact about the queue, and the queue
     * outlives every view of it. The host's own value is preferred where it
     * sends one (`searchStartedAt`); where it does not, MatchmakingSession
     * stamps the transition into `searching` once and every snapshot after it
     * carries the same instant forward.
     *
     * Wall clock rather than steady_clock, unlike snapshot_age_ms above: this
     * one is SENT, and both ends have to agree on what instant it names. The
     * page corrects for clock skew the way it does for every other deadline
     * the launcher sends it.
     */
    long long searchStartedAt = 0;

    // ready_check
    //
    // A full roster was found and every player is being asked to accept. It is
    // NOT a live lobby (see lobby_live below): no map, no lineup and no server
    // is committed until the last accept lands, because a lobby built around a
    // player who is not at their launcher is a lobby that stalls in the veto.
    long long readyEndsAt = 0;
    int readyAccepted = 0;
    int readyTotal = 0;
    /** Whether THIS player has already accepted -- the popup's own state. */
    bool readyYou = false;

    // The lobby that ENDED, when there is no longer one.
    //
    // A cancelled lobby is erased host-side, so the very next snapshot says
    // "idle" or "searching" and a veto screen full of maps simply becomes an
    // empty one. These two carry the missing sentence: why it went, and when.
    // The host sends them for a minute after the fact and on both lobby-less
    // phases, because "your match was called off" is the same fact whether or
    // not the queue took you back.
    //
    // Empty reason = nothing to say. A player who has simply never been in a
    // lobby is that case, and so is one whose match ended normally.
    long long lobbyEndedAt = 0;
    std::string lobbyEndedReason;
    // True when the lobby ended because the match was PLAYED, false when it
    // was called off. Both leave the player with no lobby; only one of them is
    // a problem, and a launcher that draws them the same way is a launcher
    // whose warnings stop meaning anything.
    bool lobbyEndedOk = false;
    // 6 Dec 2026: the host will put this player back in the queue by itself
    // as soon as they are off the game server (a match failed to start
    // because someone else never joined).
    bool requeueSoon = false;
    // 22 Dec 2026 (duel_gate.hpp): "you" or "party" while an honour duel keeps
    // this player or their party from searching; which duel, whether it has
    // started, and who in the party it is. And who made the party's search stop
    // in the last minute. All empty from an older host.
    std::string duelHold;
    std::string duelHoldId;
    bool duelHoldLive = false;
    std::string duelHoldName;
    std::string duelStoppedBy;
    long long duelStoppedAt = 0;
    // In a ready check: a team-mate who is in an honour duel, and roughly how
    // many minutes it has left (0 = cannot tell).
    std::string duelMate;
    int duelMateMinutes = 0;
    // 23 Dec 2026: how many players the match needs and how many are in the
    // game, while it waits for them. 0 needed = the host did not say.
    int joinExpected = 0;
    int joinHere = 0;
    // "crash_let_off" or "launch_let_off", and in how many days the next one
    // counts. "" = lobbyEndedReason is all there is.
    std::string lobbyEndedCode;
    int lobbyEndedDays = 0;
    // 6 Dec 2026: rating this player loses if they leave the lobby now
    // (breaking up a full ten player match). 0 = leaving costs no rating.
    int leaveRating = 0;

    // The 5v5 team mode. teamsSearching is sent in every phase (how many
    // whole teams are in the team queue); teamQueue says THIS player's queue
    // group is a team; teamMatch that the lobby is a team match, with both
    // team labels (the opposing roster stays anonymous as usual).
    int teamsSearching = 0;
    // Game server pool use, every phase (0/0/false when the host has no pool
    // configured or is too old to say). serversFull: no server is free, so the
    // host is holding every search until a match ends.
    int serversTotal = 0;
    int serversBusy = 0;
    bool serversFull = false;
    // "competitive" or "wingman" for this player's search or lobby ("" when
    // neither), how many are searching for Wingman, and whether the host
    // offers it at all.
    std::string mode;
    int wingmanSearching = 0;
    bool wingmanEnabled = false;
    // Wingman is limited to a set number of game servers at once (normally
    // one). True while that many Wingman matches are already being played,
    // so a Wingman search waits for the Wingman server to free up.
    bool wingmanFull = false;
    // The host's party rank limits are switched on (party_rank_limits=1).
    // False when the host did not say, so no rule is shown by guesswork.
    bool partyRankLimits = false;
    // Every launcher open, matches being played, and the middle wait in
    // seconds of searches that found a match in the last hour, per mode.
    // -1 means unknown (older host, or fewer than three recent matches).
    int playersOnline = -1;
    int matchesRunning = -1;
    int typicalWait = -1;
    int typicalWaitWingman = -1;
    // The busiest four hours of the day, as UK clock hours (19 and 23 mean
    // 7pm to 11pm). -1 until the host has a week of figures.
    int busyFrom = -1;
    std::string pingTargets;
    int busyTo = -1;
    bool teamQueue = false;
    std::string teamQueueName;
    bool teamMatch = false;
    std::string teamMatchMine;
    std::string teamMatchOpponent;
    // The two team ids, so the launcher can fetch the logos it installs into
    // the game folder before CONNECT (team_logo_files.hpp).
    std::string teamMatchMineId;
    std::string teamMatchOpponentId;

    // veto / changing_map / complete / failed
    std::string lobbyId;
    std::string serverIp;
    // The host's account of how the server handoff went, set when the lobby
    // reaches `complete` or `failed`: which server confirmed the map change,
    // or why no server could be given one. The launcher never derives this --
    // whether a pool was busy, unreachable or unconfigured is knowable only
    // where the pool is, and "Server timed out" was the front end guessing.
    std::string serverMessage;
    int myTeam = 0;
    int turnTeamAbs = 0;
    long long turnEndsAt = 0;
    /**
     * When the veto resolved and the server handoff finished -- UNIX SECONDS,
     * 0 while the lobby is still in the veto.
     *
     * The five-minute connect window belongs to the GAME SERVER
     * (csgop_time_to_start), so its origin is the host's fact and not a view's.
     * Play.tsx used to stamp it in component state the first time it saw
     * `serverReady`, which restarted the countdown every time the player
     * navigated to another page, closed the game, or relaunched the launcher --
     * three ways to be told there were five minutes left with thirty seconds
     * to go. The host sends `serverReadyAt` (the lobby's completedAt) for as
     * long as the lobby exists, so every launcher and every page shows the
     * same deadline.
     */
    long long serverReadyAt = 0;
    std::vector<std::string> maps;
    std::vector<int> banOrder;
    // The Major (10 Nov 2026). vetoPlan: a best of 3's steps in order ('b' a
    // ban, 'p' a pick; banOrder then holds picks too). seriesOrder: the maps
    // the best of 3 plays, once its veto is done. Both empty otherwise.
    std::string vetoPlan;
    std::vector<int> seriesOrder;
    bool major = false;
    std::array<std::string, 2> teamNames{};
    std::array<std::string, 2> teamCaptains{};
    std::array<std::vector<std::pair<std::string, std::string>>, 2> teamPlayers{};
    // Per player, same order as teamPlayers: recent form as W/L/D letters,
    // newest first ("WLWWL"); empty when the host has none for them.
    std::array<std::vector<std::string>, 2> teamForm{};
    // Each roster player's usual role ("awper", "entry", "lurker", "anchor",
    // "support", "allround", or "" when not known), in roster order. Empty
    // from a host older than 2 Nov 2026.
    std::array<std::vector<std::string>, 2> teamRoles{};
    // True for the team whose identities the host withheld (the opposing
    // side during a match): its ids are synthetic ("anon-<team>-<seat>") and
    // its names are numbered, so nothing on the page may treat them as
    // Steam ids -- no avatar request, no profile link.
    std::array<bool, 2> teamAnonymous{};

    // Team chat: this player's own team only, oldest first. `chatLast` is the
    // newest message number the host has for this team (0 = nobody has said
    // anything), which is what the launcher watches to know a new line landed.
    std::vector<TeamChatLine> chat;
    long long chatLast = 0;

    /** True once the host has formed a real lobby: bans and side picks unlock. */
    bool lobby_live() const
    {
        return phase == "veto" || phase == "changing_map" || phase == "complete" || phase == "failed";
    }

    bool searching() const { return phase == "searching"; }

    /** The accept-match prompt is up. Mutually exclusive with both of the
     *  above: a player in a ready check is neither queueing nor in a lobby. */
    bool ready_check() const { return phase == "ready_check"; }

    /** How many players are still to answer. Never negative, because a host
     *  that omitted readyTotal must not make this read as a full lobby. */
    int ready_outstanding() const
    {
        const int outstanding = readyTotal - readyAccepted;
        return outstanding < 0 ? 0 : outstanding;
    }

    // -- veto, derived ------------------------------------------------------
    //
    // Pure functions of the fields above. They live here rather than in either
    // front end because they are the RULES of the veto -- which slot belongs to
    // whom, which map survives -- and a rule computed twice is a rule that can
    // disagree with itself.
    //
    // GraphicalClient keeps its own copies, because it also has an offline demo
    // veto with no server assigning absolute teams. These are the online half
    // only, which is the half a second front end needs.

    /** Bans continue until one map remains (a best of 3: until its plan is done). */
    int ban_slots() const
    {
        return vetoPlan.empty() ? static_cast<int>(maps.size()) - 1 : static_cast<int>(vetoPlan.size());
    }

    /** True when veto step `slot` is a pick (a Major best of 3). */
    bool slot_is_pick(int slot) const
    {
        return slot >= 0 && slot < static_cast<int>(vetoPlan.size()) && vetoPlan[static_cast<std::size_t>(slot)] == 'p';
    }

    bool bans_complete() const { return static_cast<int>(banOrder.size()) >= ban_slots(); }

    /** Only during "veto" -- the host decides when banning is open. */
    bool ban_active() const { return phase == "veto"; }

    /**
     * The team on the clock, RELATIVE: 0 is this player's team, 1 the enemy.
     * The host thinks in absolute teams; every screen thinks in "us" and
     * "them", and this is the one place that translates.
     */
    int active_team() const { return turnTeamAbs == myTeam ? 0 : 1; }

    /** Which relative team owns ban slot `slot`. Slot parity is absolute. */
    int slot_team(int slot) const { return (slot % 2) == myTeam ? 0 : 1; }

    /** The map that survives, or -1 while more than one remains. A best of 3:
     *  the first map it plays, once the veto is done. */
    int decider_index() const
    {
        if (!vetoPlan.empty()) {
            return bans_complete() && !seriesOrder.empty() ? seriesOrder.front() : -1;
        }
        int remaining = -1;
        for (std::size_t index = 0; index < maps.size(); ++index) {
            bool banned = false;
            for (const int ban : banOrder) {
                if (ban == static_cast<int>(index)) {
                    banned = true;
                    break;
                }
            }
            if (!banned) {
                if (remaining >= 0) {
                    return -1;  // more than one map left
                }
                remaining = static_cast<int>(index);
            }
        }
        return remaining;
    }

    bool map_banned(int index) const
    {
        for (std::size_t slot = 0; slot < banOrder.size(); ++slot) {
            if (banOrder[slot] == index) {
                return !slot_is_pick(static_cast<int>(slot));
            }
        }
        return false;
    }

    /** Where map `index` sits in a best of 3 (1, 2 or 3), or 0. */
    int series_number(int index) const
    {
        for (std::size_t i = 0; i < seriesOrder.size(); ++i) {
            if (seriesOrder[i] == index) return static_cast<int>(i) + 1;
        }
        // A pick made before the host's seriesOrder line arrived.
        int picks = 0;
        for (std::size_t slot = 0; slot < banOrder.size(); ++slot) {
            if (slot_is_pick(static_cast<int>(slot))) {
                ++picks;
                if (banOrder[slot] == index) return picks;
            }
        }
        return 0;
    }

    /**
     * The server has confirmed the map change and CONNECT may unlock. The host
     * reports "complete" only once the game server actually switched -- so this
     * is the difference between offering a connection and offering one that
     * would drop the player onto the wrong map.
     */
    bool server_ready() const { return phase == "complete"; }

    /** The server request timed out; the match is cancelled and CONNECT never
     *  unlocks. Distinct from "not ready yet", and it must read that way. */
    bool server_failed() const { return phase == "failed"; }

    /** True when `identity` captains this player's team. Only a captain bans. */
    bool is_my_captain(const std::string& identity) const
    {
        const auto slot = static_cast<std::size_t>(myTeam < 0 || myTeam > 1 ? 0 : myTeam);
        return !identity.empty() && teamCaptains[slot] == identity;
    }
};

/**
 * Reads a snapshot.
 *
 * `previous` supplies three fallbacks and nothing else:
 *
 *  - `queued` and `needed`, because the host omits them rather than resending
 *    them when they have not moved, and defaulting to zero would blink
 *    "0 / 10 players found" between polls;
 *  - `maps`, because the host does not resend the pool on every snapshot.
 *
 * A caller with its own default map pool passes it in `previous.maps`.
 *
 * `banOrder` is filtered against the resulting `maps`: an index that is not a
 * map in this snapshot is dropped rather than trusted, because the caller uses
 * these to index a parallel array.
 */
MatchmakingSnapshot matchmaking_from(const Fields& values, const MatchmakingSnapshot& previous);

/**
 * The body every intent POST starts with. `extra` is appended verbatim and is
 * expected to end with its own newline when it is not empty.
 */
std::string intent_body(const std::string& identity,
                        const std::string& displayName,
                        const std::string& extra);

}  // namespace mmproto
}  // namespace cs
