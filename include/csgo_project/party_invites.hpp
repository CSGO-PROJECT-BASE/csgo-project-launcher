// ---------------------------------------------------------------------------
// Everybody in a party may invite (29 Dec 2026). The rules for a party's open
// invitations, in one place:
//
//   * Every member may invite, not only the leader. Removing players and
//     starting the search stay the leader's.
//   * One invitation per invited player, however many members invited them. It
//     remembers who did, oldest first.
//   * A limit per member, so nobody can use up the others' places. The
//     leader's is the ten it always was.
//   * Somebody who leaves or is removed takes their invitations with them. An
//     invitation another member sent as well stays open.
//   * The invited player reads the name of whoever invited them.
//
// Used by the host's matchmaking, under its lock. No state of its own.
// Tests: tools/run_party_invites_tests.sh.
// ---------------------------------------------------------------------------
#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace cs {
namespace party_invites {

constexpr std::size_t kLeaderMayHaveOpen = 10;
constexpr std::size_t kMemberMayHaveOpen = 4;

struct Invite {
    std::string targetId;    // the invited player
    std::string targetName;  // best-effort display name for the party's own screen
    long long createdAt = 0;
    std::vector<std::string> from;  // the members who invited them, oldest first
};

inline bool sent_by(const Invite& invite, const std::string& memberId)
{
    return std::find(invite.from.begin(), invite.from.end(), memberId) != invite.from.end();
}

/** Opens an invitation, or renews the one that is open. False: this member has too many open. */
inline bool add(std::vector<Invite>& invites, const std::string& targetId, const std::string& targetName,
                const std::string& memberId, bool isLeader, long long now)
{
    const auto open = std::find_if(invites.begin(), invites.end(),
                                   [&](const Invite& invite) { return invite.targetId == targetId; });
    if (open != invites.end() && sent_by(*open, memberId)) {
        open->createdAt = now;
        return true;
    }
    const auto mine = std::count_if(invites.begin(), invites.end(),
                                    [&](const Invite& invite) { return sent_by(invite, memberId); });
    if (static_cast<std::size_t>(mine) >= (isLeader ? kLeaderMayHaveOpen : kMemberMayHaveOpen)) {
        return false;
    }
    if (open != invites.end()) {
        open->createdAt = now;
        open->from.push_back(memberId);
    } else {
        invites.push_back(Invite{targetId, targetName, now, {memberId}});
    }
    return true;
}

/** The member is no longer in the party: what only they had sent is taken back. */
inline void member_left(std::vector<Invite>& invites, const std::string& memberId)
{
    for (Invite& invite : invites) {
        invite.from.erase(std::remove(invite.from.begin(), invite.from.end(), memberId), invite.from.end());
    }
    invites.erase(std::remove_if(invites.begin(), invites.end(),
                                 [](const Invite& invite) { return invite.from.empty(); }),
                  invites.end());
}

/** Whose name the invited player reads: the first member who invited them. */
template <typename Members>
std::string inviter_name(const Invite& invite, const Members& members)
{
    for (const std::string& id : invite.from) {
        for (const auto& member : members) {
            if (member.id == id) {
                return member.name;
            }
        }
    }
    return members.empty() ? std::string() : members.front().name;
}

}  // namespace party_invites
}  // namespace cs
