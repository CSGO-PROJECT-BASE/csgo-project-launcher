#pragma once

// Who may see the personal coach (22 Dec 2026). the owner: "supporter or above
// only as its a paid thing". Decided on the host from its own records (staff
// list and the website's membership answer), never from what a launcher says.
//
// One player's coaching only ever goes to that player: the host's coach route
// takes the Steam ID from a checked sign-in token and answers for that ID
// alone. The public answers (a map's breakdown, a player's stats, the in-game
// stats) carry no coaching at all.
//
// Plain logic, no database: tested by tools/coach_access_tests.cpp.

#include <string>

namespace cs::coach_access {

enum class Access {
    Open,     // staff, Supporter or Supporter+: the coach is sent
    Locked,   // the website answered and they hold no membership
    Unknown,  // the membership could not be read: send nothing, say "try again"
};

// `role` is lookup_supporter_role's answer: "donator" (Supporter),
// "supporter" (Supporter+), any other word for "asked, not a member", and
// "" when the website could not be asked.
inline Access decide(bool staff, const std::string& role)
{
    if (staff) return Access::Open;
    if (role == "donator" || role == "supporter") return Access::Open;
    if (role.empty()) return Access::Unknown;
    return Access::Locked;
}

inline const char* name(Access access)
{
    switch (access) {
    case Access::Open: return "open";
    case Access::Locked: return "locked";
    case Access::Unknown: return "unknown";
    }
    return "unknown";
}

// The coach route's answer. `coach` is the player's own stored coach for the
// map ("" when there is none) and `role` their own role object ("" when not
// asked for). Neither is ever sent unless the access is Open.
inline std::string answer(Access access, const std::string& coach, const std::string& role,
                          const std::string& map = std::string())
{
    std::string out = std::string("{\"ok\":true,\"access\":\"") + name(access) + "\"";
    if (access == Access::Open) {
        out += ",\"coach\":" + (coach.empty() ? std::string("null") : coach);
        if (!role.empty()) out += ",\"coachRole\":" + role;
        if (!map.empty()) {
            std::string clean;
            for (char c : map) {
                if (c != '"' && c != '\\' && static_cast<unsigned char>(c) >= 0x20) clean.push_back(c);
            }
            out += ",\"map\":\"" + clean + "\"";
        }
    }
    return out + "}";
}

}  // namespace cs::coach_access
