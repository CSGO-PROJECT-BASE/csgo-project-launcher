#pragma once

// ---------------------------------------------------------------------------
// The match "ready check" (accept prompt).
//
// Between a full lobby being packed out of the search queue and the map veto
// beginning, every player the coordinator picked has to actively ACCEPT the
// match. This is what stops a lobby forming around someone who wandered off
// while the queue filled -- the veto used to start regardless, and a team that
// is a player short from the first second is a wasted match for nine people.
//
// This type is ONLY the bookkeeping of one such check: who has to accept, who
// has, and when the window closes. It owns no threads, no sockets and no
// matchmaking policy -- MatchmakingService drives it (promote on all-accepted,
// requeue the accepters and drop the rest on timeout) exactly as it drives a
// veto turn. Keeping it here rather than inline in the service is the same
// split the rest of matchmaking uses: the rule is testable without a lobby.
//
// A ReadyCheck lives on the Lobby it belongs to while that lobby is in the
// "ready_check" phase, and is inert (endsAt == 0, empty sets) once the lobby is
// promoted to "veto".
// ---------------------------------------------------------------------------

#include <string>
#include <unordered_set>
#include <vector>

namespace cs {

class ReadyCheck {
public:
    // Arms a fresh check that closes at `deadline` (epoch seconds). Clears any
    // roster and acceptances a previous, abandoned check left behind.
    void arm(long long deadline);

    // Adds a player who must accept. Empty ids are ignored (the queue can carry
    // a nameless local test identity, but never an empty one).
    void require(const std::string& playerId);

    // Records an acceptance. Returns true only when this is a NEW acceptance
    // from a required player -- so the caller can tell "everyone is now in" from
    // a duplicate poll, and log the first one and not the rest.
    bool accept(const std::string& playerId);

    bool is_required(const std::string& playerId) const { return required_.count(playerId) != 0; }
    bool has_accepted(const std::string& playerId) const { return accepted_.count(playerId) != 0; }

    // True once every required player has accepted. A check with no required
    // players is never "all accepted" -- an empty lobby must not promote itself.
    bool all_accepted() const;

    // The required players who have not accepted yet: the ones a timeout drops.
    std::vector<std::string> not_accepted() const;

    // True once `now` has reached the deadline. A zero deadline (an unarmed or
    // promoted check) never expires.
    bool expired(long long now) const { return endsAt_ != 0 && now >= endsAt_; }

    long long ends_at() const { return endsAt_; }
    int accepted_count() const { return static_cast<int>(accepted_.size()); }
    int required_count() const { return static_cast<int>(required_.size()); }

private:
    std::unordered_set<std::string> required_;
    std::unordered_set<std::string> accepted_;
    long long endsAt_ = 0;
};

}  // namespace cs
