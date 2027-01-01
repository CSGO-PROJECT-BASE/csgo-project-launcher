#pragma once

// ---------------------------------------------------------------------------
// A front-end-agnostic matchmaking/party session.
//
// It owns the last authoritative snapshot the coordinator sent, and the one way
// to change it: POST an intent, adopt the snapshot that comes back. That is the
// same contract GraphicalClient works to -- the coordinator owns queue, teams,
// veto turns and sides; a client only sends intents and renders answers.
//
// It is NOT a second implementation of the protocol: the reading and the
// request bodies come from matchmaking_protocol.hpp, which is shared. What is
// here is the state and the transport.
//
// The GDI client keeps its own copies of these fields (and its own poller), so
// this exists for the web front end. It is written front-end agnostic anyway,
// because the alternative -- a session that knows about a window -- is how the
// original ended up impossible to test.
// ---------------------------------------------------------------------------

#include "csgo_project/matchmaking_protocol.hpp"

#include <chrono>
#include <functional>
#include <filesystem>
#include <mutex>
#include <string>

namespace cs {

class MatchmakingSession {
public:
    struct Config {
        /** Where the matchmaking host lives. Re-read per call: it can change. */
        std::function<std::string()> baseUrl;
        /** This player's Steam id, or empty when there is nobody signed in. */
        std::function<std::string()> identity;
        std::function<std::string()> displayName;
        /**
         * The identity token the host issued this player (players.auth_token).
         * Sent with every request so the host can tell the real player from
         * someone typing their Steam id. Empty is allowed: the host decides
         * whether it still accepts a request without one.
         */
        std::function<std::string()> ptoken;
        std::function<std::string()> country;
        std::function<std::string()> activity;

        /**
         * Where to remember the queue's start instant across a restart.
         *
         * Empty disables persistence entirely, and the stamp is then merely
         * process-lifetime -- which is already enough to fix the bug it exists
         * for (see MatchmakingSnapshot::searchStartedAt). The file is what
         * makes a launcher that was closed and reopened mid-queue rejoin its
         * own clock rather than starting a fresh one, which is the same
         * reconnect the session already performs for the queue spot itself.
         *
         * One line, `identity<TAB>epochSeconds`. The identity is written with
         * it because a stamp belongs to a PLAYER: a second account signing in
         * on the same machine must not inherit the first one's queue time.
         */
        std::filesystem::path queueStampPath;
    };

    explicit MatchmakingSession(Config config);

    /**
     * POSTs /v1/mm/<action> and adopts the snapshot in the reply.
     *
     * Blocking. Returns false with `errorOut` set for a transport failure or an
     * `ok=0` refusal -- and in the refusal case the snapshot is left alone,
     * because the host declining an intent does not mean the state it last
     * reported has stopped being true.
     *
     * `noAnswer`, when given, is set when the host gave no usable answer at
     * all, so the intent may or may not have arrived (28 Dec 2026).
     */
    bool post(const std::string& action, const std::string& extra, std::string& errorOut, bool* noAnswer = nullptr);

    /**
     * POSTs /v1/mm/<action> and hands back the reply's key/value pairs.
     *
     * For requests whose answer is NOT a snapshot -- the admin views of the
     * matchmaking penalty ladder. Deliberately does not touch the cached
     * snapshot: an admin listing bans is not this launcher reporting on its
     * own queue, and adopting the reply would blank it.
     */
    bool raw_post(const std::string& action, const std::string& extra,
                  mmproto::Fields& valuesOut, std::string& errorOut) const;

    /**
     * What has happened to this player's place since, for a search whose
     * answer was lost (search_steps.hpp). `acted` moves when the player presses
     * anything but a search or a party button, `party` when they press a party
     * button or write to their team, `seen` when the host shows them in the queue, in a
     * ready check or in a match that is starting.
     */
    struct Moves {
        long long acted = 0;
        long long party = 0;
        long long seen = 0;
        std::string identity;
        bool operator==(const Moves& other) const
        {
            return acted == other.acted && party == other.party && seen == other.seen && identity == other.identity;
        }
    };
    Moves moves() const;

    /** POSTs /v1/mm/state. Also the reconnect path: a relaunched client
     *  rediscovers its queue spot or live lobby from the same endpoint. */
    bool refresh(std::string& errorOut) { return post("state", std::string(), errorOut); }

    /** POSTs /v1/mm/party_state. */
    bool refresh_party(std::string& errorOut) { return post("party_state", std::string(), errorOut); }

    // Copies rather than references: callers read these from a different thread
    // than the one that writes them.
    mmproto::MatchmakingSnapshot matchmaking() const;
    mmproto::PartySnapshot party() const;

    /**
     * The identity this session acts as, or empty when nobody is signed in.
     * Exposed because "am I my team's captain" is a question about the snapshot
     * AND about who is asking, and only this object knows the second half.
     */
    std::string identity() const;

    /**
     * The game server for this match, straight from the host.
     *
     * Deliberately reachable only from native code: the launcher connects the
     * game, so nothing needs to hand a server address to a document that can
     * be inspected at runtime.
     */
    std::string server_ip() const;

    /** True once any snapshot has been adopted, so "idle" can be told from
     *  "nothing has been asked yet" -- which read the same in the original and
     *  made a signed-in player briefly look queue-less. */
    bool known() const;

    /**
     * How long ago the matchmaking snapshot was last adopted, in milliseconds.
     *
     * Exists so a caller can answer "what is the state" WITHOUT going back to
     * the network when something else already asked a moment ago. The launcher
     * polls this session once a second while a ready check or a veto is live,
     * so by the time the page asks, the answer is almost always already here --
     * and the round trip the page used to make was a round trip that could
     * fail, on a deadline the player was being asked to beat.
     *
     * Returns a very large number before the first successful refresh, so
     * `age > bound` reads correctly as "no, go and ask".
     */
    long long snapshot_age_ms() const;

private:
    // ptoken= and country= lines sent ahead of every request's own lines.
    std::string credential_lines() const;
    Config config_;
    mutable std::mutex mutex_;
    mmproto::MatchmakingSnapshot matchmaking_;
    mmproto::PartySnapshot party_;
    bool known_ = false;
    // When `matchmaking_` was last adopted. steady_clock because this is a
    // duration question and a wall clock that steps (NTP, a VM resuming) would
    // make a fresh snapshot look ancient or a stale one look current.
    std::chrono::steady_clock::time_point matchmakingAt_{};
    bool matchmakingStamped_ = false;

    /**
     * The queue's start instant, UNIX seconds, 0 when not searching.
     *
     * Held here rather than only on the snapshot because the snapshot is
     * REPLACED wholesale by every poll, and this must not be: it is the one
     * value in matchmaking that the launcher itself decides and then must not
     * change its mind about until the queue ends.
     */
    long long queueStamp_ = 0;

    /** Under `mutex_`: see moves(). */
    long long acted_ = 0;
    long long partyActed_ = 0;
    long long seen_ = 0;

    /**
     * Stamps the queue's start instant onto `snapshot` when nothing else has.
     *
     * Called under `mutex_`, with the snapshot the host just answered with.
     * Three cases, in order:
     *
     *   searching, already stamped  -- left alone. This is the whole point:
     *                                  the instant must not move while the
     *                                  player is still in the queue.
     *   searching, no stamp yet     -- the edge into the queue, or a relaunch
     *                                  that found one. The remembered stamp is
     *                                  adopted if it belongs to this player,
     *                                  otherwise the clock is read now.
     *   not searching               -- cleared, here and on disk. A queue that
     *                                  has ended has no start time, and a
     *                                  stale one would be adopted by the next.
     */
    void stamp_queue_clock_locked(mmproto::MatchmakingSnapshot& snapshot);

    /** Reads back a stamp written by this player. 0 for anything else. */
    long long remembered_queue_stamp(const std::string& identity) const;

    /** Writes, or clears when `startedAt` is 0. Failures are ignored: a queue
     *  clock that cannot be remembered is worth less than a launcher that
     *  refuses to queue. */
    void remember_queue_stamp(const std::string& identity, long long startedAt) const;
};

}  // namespace cs
