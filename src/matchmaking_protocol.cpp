// The text form of what the launcher and the host say about matchmaking. What
// other files may use from here is listed in matchmaking_protocol.hpp.

#include "csgo_project/matchmaking_protocol.hpp"

#include <algorithm>
#include <sstream>

namespace cs {
namespace mmproto {
namespace {

// The host omits a field rather than sending an empty one, so "absent" and
// "present but unparseable" both fall back rather than throw across a parser
// that sits on a network boundary.
std::string text_field(const Fields& values, const std::string& key)
{
    const auto found = values.find(key);
    return found == values.end() ? std::string() : found->second;
}

int int_field(const Fields& values, const std::string& key, int fallback)
{
    const auto found = values.find(key);
    if (found == values.end()) {
        return fallback;
    }
    try {
        return std::stoi(found->second);
    } catch (...) {
        return fallback;
    }
}

long long ll_field(const Fields& values, const std::string& key, long long fallback)
{
    const auto found = values.find(key);
    if (found == values.end()) {
        return fallback;
    }
    try {
        return std::stoll(found->second);
    } catch (...) {
        return fallback;
    }
}

int clamp_team(int value)
{
    return std::min(1, std::max(0, value));
}

// Team rosters are not split_pairs.
//
// A party member without a ':' is kept with an empty name -- the host does send
// an id it has no persona for. A TEAM entry without one is dropped instead.
// That asymmetry is in the original and is preserved deliberately: a nameless
// party member is a row you can still act on, while a nameless team slot would
// draw an empty player into a lineup.
std::vector<std::pair<std::string, std::string>> split_team(const std::string& text)
{
    std::vector<std::pair<std::string, std::string>> players;
    for (const std::string& entry : split(text, '|')) {
        const std::size_t separator = entry.find(':');
        if (separator == std::string::npos) {
            continue;
        }
        players.emplace_back(entry.substr(0, separator), entry.substr(separator + 1));
    }
    return players;
}

}  // namespace

// "a=1\nb=2\n" -> {a:1, b:2}. Lines without '=' are skipped, not an error.
Fields parse_kv(const std::string& text)
{
    Fields values;
    std::istringstream stream(text);
    std::string line;
    while (std::getline(stream, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
            line.pop_back();
        }
        const std::size_t separator = line.find('=');
        if (separator == std::string::npos) {
            continue;
        }
        values[line.substr(0, separator)] = line.substr(separator + 1);
    }
    return values;
}

// Splits on `delimiter`. A trailing empty part is dropped, as the original did.
std::vector<std::string> split(const std::string& text, char delimiter)
{
    std::vector<std::string> parts;
    std::string current;
    for (char c : text) {
        if (c == delimiter) {
            parts.push_back(current);
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    if (!current.empty()) {
        parts.push_back(current);
    }
    return parts;
}

// Splits an "id:name|id:name" list into (id, name) pairs.
std::vector<std::pair<std::string, std::string>> split_pairs(const std::string& text)
{
    std::vector<std::pair<std::string, std::string>> pairs;
    for (const std::string& entry : split(text, '|')) {
        if (entry.empty()) {
            continue;
        }
        const std::size_t separator = entry.find(':');
        if (separator == std::string::npos) {
            pairs.emplace_back(entry, std::string());
        } else {
            pairs.emplace_back(entry.substr(0, separator), entry.substr(separator + 1));
        }
    }
    return pairs;
}

Envelope parse_envelope(const std::string& text, const std::string& defaultError)
{
    Envelope envelope;
    envelope.values = parse_kv(text);
    const auto okIt = envelope.values.find("ok");
    if (okIt == envelope.values.end() || okIt->second != "1") {
        const auto errorIt = envelope.values.find("error");
        envelope.error = errorIt != envelope.values.end() ? errorIt->second : defaultError;
        return envelope;
    }
    envelope.ok = true;
    return envelope;
}

// Reads a party from its text form.
PartySnapshot party_from(const Fields& values)
{
    PartySnapshot party;
    party.partyId = text_field(values, "partyId");
    party.leaderId = text_field(values, "leaderId");
    party.searching = text_field(values, "searching") == "1";
    party.members = split_pairs(text_field(values, "members"));
    if (values.count("memberRoles") != 0) {
        const std::string roles = text_field(values, "memberRoles");
        std::size_t start = 0;
        while (true) {
            const std::size_t bar = roles.find('|', start);
            party.memberRoles.push_back(roles.substr(start, bar == std::string::npos ? std::string::npos : bar - start));
            if (bar == std::string::npos) {
                break;
            }
            start = bar + 1;
        }
    }
    party.invites = split_pairs(text_field(values, "invites"));
    party.sent = split_pairs(text_field(values, "pending"));
    party.membersMayInvite = text_field(values, "membersMayInvite") == "1";
    return party;
}

// Reads a snapshot. `previous` supplies three fallbacks and nothing else: -
// `queued` and `needed`, because the host omits them rather than resending them
// when they have not moved, and defaulting to zero would blink "0 / 10 players
// found" between polls; - `maps`, because the host does not resend the pool on
// every snapshot.
MatchmakingSnapshot matchmaking_from(const Fields& values, const MatchmakingSnapshot& previous)
{
    MatchmakingSnapshot snapshot;
    const auto phaseIt = values.find("phase");
    snapshot.phase = phaseIt != values.end() ? phaseIt->second : "idle";
    // The host's clock; the offset itself is measured by MatchmakingSession
    // when the answer arrives (it needs this PC's clock at that moment).
    snapshot.hostNow = ll_field(values, "hostNow", 0);
    snapshot.hostClockOffset = previous.hostClockOffset;

    // Global population, parsed before any phase branch so it survives even the
    // idle snapshot. Carried forward from `previous` when the host omits it, so
    // an unchanged figure does not blink to zero between polls.
    snapshot.playersSearching = int_field(values, "playersSearching", previous.playersSearching);
    snapshot.playersInGame = int_field(values, "playersInGame", previous.playersInGame);

    // Why the last lobby ended, on the two phases that have none. Parsed before
    // the branch for the same reason the population figures are: it belongs to
    // both of them, and the idle branch returns immediately.
    snapshot.lobbyEndedAt = ll_field(values, "lobbyEndedAt", 0);
    snapshot.lobbyEndedReason = text_field(values, "lobbyEndedReason");
    snapshot.lobbyEndedOk = int_field(values, "lobbyEndedOk", 0) != 0;
    // 6 Dec 2026. Both absent from an older host, which means "no".
    snapshot.requeueSoon = int_field(values, "requeueSoon", 0) != 0;
    snapshot.duelHold = text_field(values, "duelHold");
    snapshot.duelHoldId = text_field(values, "duelHoldId");
    snapshot.duelHoldLive = int_field(values, "duelHoldLive", 0) != 0;
    snapshot.duelHoldName = text_field(values, "duelHoldName");
    snapshot.duelStoppedBy = text_field(values, "duelStoppedBy");
    snapshot.duelStoppedAt = ll_field(values, "duelStoppedAt", 0);
    snapshot.duelMate = text_field(values, "duelMate");
    snapshot.duelMateMinutes = int_field(values, "duelMateMinutes", 0);
    snapshot.joinExpected = std::max(0, int_field(values, "joinExpected", 0));
    snapshot.joinHere = std::max(0, int_field(values, "joinHere", 0));
    snapshot.lobbyEndedCode = text_field(values, "lobbyEndedCode");
    snapshot.lobbyEndedDays = int_field(values, "lobbyEndedDays", 0);
    snapshot.leaveRating = std::max(0, int_field(values, "leaveRating", 0));
    // Team mode. teamsSearching is population (carried forward like the
    // others); the flags belong to whichever phase sends them.
    snapshot.teamsSearching = int_field(values, "teamsSearching", previous.teamsSearching);
    // Server pool use. Not carried forward: an old host that never sends them
    // must read as "unknown" (zero), not as the last figure a newer one sent.
    snapshot.serversTotal = int_field(values, "serversTotal", 0);
    snapshot.serversBusy = int_field(values, "serversBusy", 0);
    snapshot.serversFull = int_field(values, "serversFull", 0) != 0;
    snapshot.mode = text_field(values, "mode");
    snapshot.wingmanSearching = int_field(values, "wingmanSearching", 0);
    snapshot.wingmanEnabled = int_field(values, "wingmanEnabled", 0) != 0;
    snapshot.wingmanFull = int_field(values, "wingmanFull", 0) != 0;
    // Missing (an older host) reads as off, so the screen never shows a rule it was not told about.
    snapshot.partyRankLimits = int_field(values, "partyRankLimits", 0) != 0;
    // Everyone online, matches running and the typical waits (-1 = not
    // enough recent matches to say, or an older host that does not send it).
    snapshot.playersOnline = int_field(values, "playersOnline", -1);
    snapshot.matchesRunning = int_field(values, "matchesRunning", -1);
    snapshot.typicalWait = int_field(values, "typicalWait", -1);
    snapshot.typicalWaitWingman = int_field(values, "typicalWaitWingman", -1);
    snapshot.busyFrom = int_field(values, "busyFrom", -1);
    snapshot.pingTargets = text_field(values, "pingTargets");
    snapshot.busyTo = int_field(values, "busyTo", -1);
    snapshot.teamQueue = int_field(values, "teamQueue", 0) != 0;
    snapshot.teamQueueName = text_field(values, "teamQueueName");
    snapshot.teamMatch = int_field(values, "teamMatch", 0) != 0;
    snapshot.teamMatchMine = text_field(values, "teamMatchMine");
    snapshot.teamMatchOpponent = text_field(values, "teamMatchOpponent");
    snapshot.teamMatchMineId = text_field(values, "teamMatchMineId");
    snapshot.teamMatchOpponentId = text_field(values, "teamMatchOpponentId");

    if (snapshot.phase == "idle") {
        return snapshot;
    }

    if (snapshot.phase == "searching") {
        // Carried forward, not defaulted: the host stops resending these once
        // they stop moving, and a zero here would blink "0 / 10 players found"
        // between polls.
        snapshot.queued = int_field(values, "queued", previous.queued);
        snapshot.needed = int_field(values, "needed", previous.needed);
        snapshot.confirmPending = int_field(values, "confirm", 0) != 0;
        snapshot.confirmEndsAt = ll_field(values, "confirmEndsAt", 0);
        // The host's word first, the previous snapshot's second. Carried
        // forward for the same reason the queue counters are -- the host does
        // not resend a value that has not moved -- but this one must ALSO
        // survive a host that never sends it at all, which is why
        // MatchmakingSession stamps a 0 that comes out of here. Deliberately
        // not defaulted to `now`: that would restamp the queue on every poll.
        snapshot.searchStartedAt =
            ll_field(values, "searchStartedAt", previous.searchStartedAt);
        return snapshot;
    }

    if (snapshot.phase == "ready_check") {
        // Deliberately does NOT carry `maps` forward from `previous`. The map
        // pool belongs to a lobby that has started, and a ready check has not:
        // handing the caller a pool here would let a veto screen paint itself
        // before anybody had accepted anything.
        snapshot.lobbyId = text_field(values, "lobbyId");
        snapshot.myTeam = clamp_team(int_field(values, "myTeam", 0));
        snapshot.readyEndsAt = ll_field(values, "readyEndsAt", 0);
        snapshot.readyAccepted = int_field(values, "readyAccepted", 0);
        snapshot.readyTotal = int_field(values, "readyTotal", 0);
        snapshot.readyYou = int_field(values, "readyYou", 0) != 0;
        return snapshot;
    }

    // veto / changing_map / complete / failed
    snapshot.lobbyId = text_field(values, "lobbyId");
    snapshot.myTeam = clamp_team(int_field(values, "myTeam", 0));
    snapshot.turnTeamAbs = clamp_team(int_field(values, "turnTeam", 0));
    snapshot.serverIp = text_field(values, "serverIp");
    snapshot.serverMessage = text_field(values, "serverMessage");
    snapshot.turnEndsAt = ll_field(values, "turnEndsAt", 0);
    // Carried forward, like the map pool below: it is set once when the veto
    // resolves and a snapshot that omitted it would restart the connect
    // countdown, which is the exact bug the host-owned stamp exists to fix.
    snapshot.serverReadyAt = ll_field(values, "serverReadyAt", previous.serverReadyAt);
    // An absent or empty map list KEEPS the previous one. The host does not
    // resend the pool on every snapshot, and clearing it would drop every ban
    // index below with it -- the classic launcher's `if (!maps.empty())` guard,
    // moved here so both front ends inherit it.
    snapshot.maps = split(text_field(values, "maps"), '|');
    if (snapshot.maps.empty()) {
        snapshot.maps = previous.maps;
    }

    for (const std::string& part : split(text_field(values, "banOrder"), ',')) {
        try {
            const int index = std::stoi(part);
            // Filtered against THIS snapshot's map list, because the caller
            // uses these to index a parallel array. A stale or malformed index
            // from the host is dropped rather than trusted.
            if (index >= 0 && index < static_cast<int>(snapshot.maps.size())) {
                snapshot.banOrder.push_back(index);
            }
        } catch (...) {
        }
    }

    // The Major (10 Nov 2026): a best of 3's ban-and-pick plan and its maps.
    for (const char step : text_field(values, "vetoPlan")) {
        if (step == 'b' || step == 'p') snapshot.vetoPlan.push_back(step);
    }
    for (const std::string& part : split(text_field(values, "seriesOrder"), ',')) {
        try {
            const int index = std::stoi(part);
            if (index >= 0 && index < static_cast<int>(snapshot.maps.size())) {
                snapshot.seriesOrder.push_back(index);
            }
        } catch (...) {
        }
    }
    snapshot.major = int_field(values, "major", 0) == 1;

    for (int team = 0; team < 2; ++team) {
        const std::string prefix = "team" + std::to_string(team);
        const auto slot = static_cast<std::size_t>(team);
        snapshot.teamNames[slot] = text_field(values, prefix + "Name");
        snapshot.teamCaptains[slot] = text_field(values, prefix + "Captain");
        snapshot.teamPlayers[slot] = split_team(text_field(values, prefix + "Players"));
        snapshot.teamAnonymous[slot] = text_field(values, prefix + "Anonymous") == "1";
        // One entry per player, split on the same '|' as the roster; a host
        // that predates form sends nothing, which reads as no entries.
        snapshot.teamForm[slot].clear();
        const std::string form = text_field(values, prefix + "Form");
        if (values.count(prefix + "Form") != 0) {
            std::size_t start = 0;
            while (true) {
                const std::size_t bar = form.find('|', start);
                snapshot.teamForm[slot].push_back(
                    form.substr(start, bar == std::string::npos ? std::string::npos : bar - start));
                if (bar == std::string::npos) {
                    break;
                }
                start = bar + 1;
            }
        }
        // Roles, split the same way (2 Nov 2026).
        snapshot.teamRoles[slot].clear();
        if (values.count(prefix + "Roles") != 0) {
            const std::string roles = text_field(values, prefix + "Roles");
            std::size_t start = 0;
            while (true) {
                const std::size_t bar = roles.find('|', start);
                snapshot.teamRoles[slot].push_back(
                    roles.substr(start, bar == std::string::npos ? std::string::npos : bar - start));
                if (bar == std::string::npos) {
                    break;
                }
                start = bar + 1;
            }
        }
    }

    // Team chat. One "chat<i>" line per message: seq, time, sender id, sender
    // name and text, tab separated, with the text last so nothing after it
    // can be misread. A host that predates chat sends none of these, which
    // reads as an empty chat.
    snapshot.chatLast = ll_field(values, "chatLast", 0);
    const int chatCount = int_field(values, "chatCount", 0);
    for (int i = 0; i < chatCount && i < 200; ++i) {
        const std::string raw = text_field(values, "chat" + std::to_string(i));
        if (raw.empty()) {
            continue;
        }
        std::vector<std::string> parts;
        std::size_t start = 0;
        for (int field = 0; field < 4; ++field) {
            const std::size_t tab = raw.find('\t', start);
            if (tab == std::string::npos) {
                break;
            }
            parts.push_back(raw.substr(start, tab - start));
            start = tab + 1;
        }
        if (parts.size() != 4) {
            continue;
        }
        TeamChatLine line;
        try {
            line.seq = std::stoll(parts[0]);
            line.at = std::stoll(parts[1]);
        } catch (...) {
            continue;
        }
        line.senderId = parts[2];
        line.senderName = parts[3];
        line.text = raw.substr(start);
        snapshot.chat.push_back(std::move(line));
    }

    return snapshot;
}

std::string intent_body(const std::string& identity,
                        const std::string& displayName,
                        const std::string& extra)
{
    return "steamId=" + identity + "\nname=" + displayName + "\n" + extra;
}

}  // namespace mmproto
}  // namespace cs
