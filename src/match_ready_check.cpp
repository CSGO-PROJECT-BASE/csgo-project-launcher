// The accept prompt before the map ban. What other files may use from here is
// listed in match_ready_check.hpp.

#include "csgo_project/match_ready_check.hpp"

namespace cs {

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void ReadyCheck::arm(long long deadline)
{
    required_.clear();
    accepted_.clear();
    endsAt_ = deadline;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
void ReadyCheck::require(const std::string& playerId)
{
    if (!playerId.empty()) {
        required_.insert(playerId);
    }
}

bool ReadyCheck::accept(const std::string& playerId)
{
    // An acceptance from someone not on the roster is meaningless, not an error:
    // a stray poll from a player whose seat was already torn down must not count
    // toward all_accepted() (it would let a check "complete" with a phantom).
    if (required_.count(playerId) == 0) {
        return false;
    }
    return accepted_.insert(playerId).second;
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
bool ReadyCheck::all_accepted() const
{
    // An empty roster is not "everyone is in": a lobby with nobody required
    // must never promote itself out of the ready check.
    if (required_.empty()) {
        return false;
    }
    // Every required id is in accepted_. accept() only ever inserts ids that
    // are also in required_, so a size comparison is exact here -- accepted_
    // can never hold an id that is not required.
    return accepted_.size() >= required_.size();
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::vector<std::string> ReadyCheck::not_accepted() const
{
    std::vector<std::string> missing;
    for (const std::string& id : required_) {
        if (accepted_.count(id) == 0) {
            missing.push_back(id);
        }
    }
    return missing;
}

}  // namespace cs
