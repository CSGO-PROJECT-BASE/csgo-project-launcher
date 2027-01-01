// TeamService, part two: teams, rosters, joining, "looking for a team".
//
// Every function here is a TeamService member called from handle() under
// mutex_ with an authorised, gated Caller (team_service.cpp). The rules the
// work order sets -- 20 games and the fee to create, one team at a time, the
// leave-cooldown ladder, eight per roster, two managers, owner-only
// rename/logo/transfer/disband -- are enforced HERE, on the host, and only
// mirrored by the launcher so its buttons can explain themselves.

#include "csgo_project/team_service.hpp"

#include "csgo_project/team_config.hpp"
#include "csgo_project/team_logo.hpp"
#include "csgo_project/text_filter.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>

namespace cs {

namespace {

unsigned long long id_of(const json::Value& value)
{
    if (value.is_string()) {
        return std::strtoull(value.as_string().c_str(), nullptr, 10);
    }
    if (value.is_number()) {
        return static_cast<unsigned long long>(value.as_integer(0));
    }
    return 0;
}

std::string trimmed(std::string text)
{
    while (!text.empty() && (text.back() == ' ' || text.back() == '\n' || text.back() == '\r' ||
                             text.back() == '\t')) {
        text.pop_back();
    }
    std::size_t lead = 0;
    while (lead < text.size() && (text[lead] == ' ' || text[lead] == '\t')) {
        ++lead;
    }
    return text.substr(lead);
}

std::string id_text(unsigned long long id)
{
    return std::to_string(id);
}

bool is_manager(const TeamMemberRow& member)
{
    return member.role == "owner" || member.role == "manager";
}

/**
 * Team name rules: 3-24 characters, printable ASCII letters, digits, spaces
 * and a little punctuation, no leading/trailing/double spaces, and the
 * profanity check. `nameOut` is the cleaned form.
 */
bool validate_team_name(const std::string& raw, std::string& nameOut, std::string& errorOut)
{
    std::string name = trimmed(raw);
    std::string cleaned;
    char previous = 0;
    for (unsigned char c : name) {
        const bool allowed = std::isalnum(c) || c == ' ' || c == '\'' || c == '-' || c == '.' || c == '_' ||
                             c == '&' || c == '!';
        if (!allowed) {
            errorOut = "Team names can use letters, digits, spaces and ' - . _ & ! only.";
            return false;
        }
        if (c == ' ' && previous == ' ') {
            continue;
        }
        cleaned.push_back(static_cast<char>(c));
        previous = static_cast<char>(c);
    }
    if (cleaned.size() < 3 || cleaned.size() > 24) {
        errorOut = "A team name is 3 to 24 characters.";
        return false;
    }
    std::string blocked;
    if (text_filter::contains_blocked_word(cleaned, blocked)) {
        errorOut = "That team name is not allowed.";
        return false;
    }
    nameOut = cleaned;
    return true;
}

/** Tag rules: 3-5 letters/digits, stored upper-case, profanity-checked. */
bool validate_team_tag(const std::string& raw, std::string& tagOut, std::string& errorOut)
{
    const std::string tag = trimmed(raw);
    if (tag.size() < 3 || tag.size() > 5) {
        errorOut = "A tag is 3 to 5 letters or digits.";
        return false;
    }
    std::string upper;
    for (unsigned char c : tag) {
        if (!std::isalnum(c)) {
            errorOut = "A tag is letters and digits only.";
            return false;
        }
        upper.push_back(static_cast<char>(std::toupper(c)));
    }
    std::string blocked;
    if (text_filter::contains_blocked_word(upper, blocked)) {
        errorOut = "That tag is not allowed.";
        return false;
    }
    tagOut = upper;
    return true;
}

/** LFT note: 120 chars, control characters stripped, profanity-checked. */
bool validate_note(const std::string& raw, std::string& noteOut, std::string& errorOut)
{
    std::string note;
    for (unsigned char c : trimmed(raw)) {
        if (c >= 32 || c == '\t') {
            note.push_back(static_cast<char>(c));
        }
    }
    if (note.size() > 120) {
        errorOut = "The note is 120 characters at most.";
        return false;
    }
    std::string blocked;
    if (text_filter::contains_blocked_word(note, blocked)) {
        errorOut = "That note is not allowed.";
        return false;
    }
    noteOut = note;
    return true;
}

std::string days_text(long long seconds)
{
    if (seconds <= 0) return "now";
    const long long days = seconds / 86400;
    if (days >= 2) return std::to_string(days) + " days";
    const long long hours = seconds / 3600;
    if (hours >= 1) return std::to_string(hours) + " hour" + (hours == 1 ? "" : "s");
    const long long minutes = seconds / 60;
    return std::to_string(minutes < 1 ? 1 : minutes) + " minute" + (minutes == 1 ? "" : "s");
}

}  // namespace

// ---------------------------------------------------------------------------
// JSON shapes
// ---------------------------------------------------------------------------

// Shared by the team actions.
json::Value TeamService::team_json(const TeamRow& team, const std::string& logo64) const
{
    json::Value entry = json::Value::object();
    entry.set("teamId", id_text(team.teamId));
    entry.set("name", team.name);
    entry.set("tag", team.tag);
    entry.set("hasLogo", team.logoUpdatedAt != 0 && !team.logoPath.empty());
    entry.set("logo64", logo64);
    entry.set("ownerSteamId", id_text(team.ownerSteamId));
    entry.set("createdAt", team.createdAt);
    entry.set("disbandedAt", team.disbandedAt);
    entry.set("memberCount", team.memberCount);
    entry.set("renamedAt", team.renamedAt);
    entry.set("createdSeasonId", id_text(team.createdSeasonId));
    return entry;
}

json::Value TeamService::member_json(const TeamMemberRow& member) const
{
    json::Value entry = json::Value::object();
    entry.set("steamId", id_text(member.steamId));
    entry.set("name", member.shownName);
    entry.set("role", member.role);
    entry.set("joinedAt", member.joinedAt);
    entry.set("lastSeenAt", member.lastSeenAt);
    entry.set("lastLoginAt", member.lastLoginAt);
    // The rating is hidden during placements, the same rule the profile
    // applies: a placement player shows 0 and the page says "placing".
    entry.set("skillRating", member.placementMatches < 10 ? 0 : member.skillRating);
    entry.set("placing", member.placementMatches < 10);
    return entry;
}

json::Value TeamService::request_json(const TeamJoinRequestRow& request) const
{
    json::Value entry = json::Value::object();
    entry.set("requestId", id_text(request.requestId));
    entry.set("teamId", id_text(request.teamId));
    entry.set("steamId", id_text(request.steamId));
    entry.set("name", request.shownName);
    entry.set("teamName", request.teamName);
    entry.set("teamTag", request.teamTag);
    entry.set("createdAt", request.createdAt);
    entry.set("status", request.status);
    return entry;
}

json::Value TeamService::invite_json(const TeamInviteRow& invite) const
{
    json::Value entry = json::Value::object();
    entry.set("inviteId", id_text(invite.inviteId));
    entry.set("teamId", id_text(invite.teamId));
    entry.set("steamId", id_text(invite.steamId));
    entry.set("name", invite.shownName);
    entry.set("invitedBy", id_text(invite.invitedBy));
    entry.set("invitedByName", invite.invitedByName);
    entry.set("teamName", invite.teamName);
    entry.set("teamTag", invite.teamTag);
    entry.set("createdAt", invite.createdAt);
    entry.set("expiresAt", invite.expiresAt);
    entry.set("status", invite.status);
    return entry;
}

// ---------------------------------------------------------------------------
// Shared rules
// ---------------------------------------------------------------------------

bool TeamService::roster_locked(unsigned long long teamId, std::string& reasonOut)
{
    // Step 4: true for a team qualified into a Major that has not finished.
    (void)teamId;
    reasonOut.clear();
    return false;
}

// When a leave/kick now would let the player join again, and which ladder rung.
long long TeamService::cooldown_after_leave(const Caller& caller, unsigned long long steamId, bool kicked, int& rungOut)
{
    const std::vector<long long> ladder = team_config::parse_int_list(caller.config.s("team_leave_cooldown_ladder"));
    const long long windowDays = caller.config.i("team_leave_ladder_window_days");
    int leaves = 0;
    if (!kicked) {
        repository_.count_leaves_since(steamId, caller.now - windowDays * 86400LL, leaves);
    }
    const std::size_t index = std::min(static_cast<std::size_t>(leaves), ladder.size() - 1);
    rungOut = static_cast<int>(index) + 1;
    const long long days = ladder[index];
    return days > 0 ? caller.now + days * 86400LL : 0;
}

void TeamService::notify_locked(unsigned long long steamId, const std::string& kind, const std::string& title,
                                const std::string& detail, const std::string& payload, long long now)
{
    if (steamId == 0) {
        return;
    }
    repository_.add_notification(steamId, kind, title, detail, payload, now);
}

// Removes a member with the right cooldown and the right notifications.
bool TeamService::remove_member_locked(const Caller& caller, const TeamRow& team, const TeamMemberRow& member,
                                       const std::string& reason, std::string& errorOut)
{
    int rung = 0;
    long long until = 0;
    if (reason == "left" || reason == "kicked") {
        until = cooldown_after_leave(caller, member.steamId, reason == "kicked", rung);
    }
    if (!repository_.remove_member(team.teamId, member.steamId, reason, caller.now, until, rung, errorOut)) {
        return false;
    }
    if (reason == "kicked") {
        notify_locked(member.steamId, "kicked", "Removed from " + team.name,
                      "A manager removed you from " + team.name + ".",
                      "{\"teamId\":\"" + id_text(team.teamId) + "\"}", caller.now);
    }
    return true;
}

// ---------------------------------------------------------------------------
// home: everything the Team page needs about the caller
// ---------------------------------------------------------------------------

// Step 2 -- teams, joining, LFT (src/team_service_teams.cpp).
TeamHttpReply TeamService::act_home(const Caller& caller)
{
    json::Value result = json::Value::object();

    TeamMemberRow me;
    bool onTeam = false;
    if (!repository_.membership_of(caller.steamId, me, onTeam)) {
        return fail(503, "Membership read failed: " + repository_.last_error());
    }

    TeamRow team;
    bool teamFound = false;
    if (onTeam && (!repository_.get_team(me.teamId, team, teamFound) || !teamFound)) {
        return fail(503, "Team read failed: " + repository_.last_error());
    }

    int badge = 0;
    if (onTeam) {
        std::string logo;
        repository_.get_logo(team.teamId, logo);
        json::Value teamEntry = team_json(team, std::string());
        result.set("team", std::move(teamEntry));
        result.set("logo256", logo);
        result.set("role", me.role);

        std::vector<TeamMemberRow> members;
        if (!repository_.list_members(team.teamId, members)) {
            return fail(503, "Roster read failed: " + repository_.last_error());
        }
        json::Value memberList = json::Value::array();
        for (const TeamMemberRow& member : members) {
            memberList.push_back(member_json(member));
        }
        result.set("members", std::move(memberList));

        if (is_manager(me)) {
            std::vector<TeamJoinRequestRow> requests;
            std::vector<TeamInviteRow> invites;
            repository_.list_join_requests_for_team(team.teamId, requests);
            repository_.list_invites_for_team(team.teamId, invites);
            json::Value requestList = json::Value::array();
            for (const TeamJoinRequestRow& request : requests) {
                requestList.push_back(request_json(request));
            }
            json::Value inviteList = json::Value::array();
            for (const TeamInviteRow& invite : invites) {
                if (invite.expiresAt > caller.now) {
                    inviteList.push_back(invite_json(invite));
                }
            }
            badge = static_cast<int>(requests.size());
            result.set("requests", std::move(requestList));
            result.set("invites", std::move(inviteList));
        }

        // The owner-inactivity claim: the longest-serving manager may take
        // over once the owner has been away for the configured days.
        bool canClaim = false;
        if (me.role == "manager") {
            long long ownerSeen = 0;
            repository_.get_last_login(team.ownerSteamId, ownerSeen);
            const long long inactiveAfter = caller.config.i("team_owner_inactive_days") * 86400LL;
            if (ownerSeen > 0 && caller.now - ownerSeen >= inactiveAfter) {
                const TeamMemberRow* longest = nullptr;
                for (const TeamMemberRow& member : members) {
                    if (member.role == "manager" && (longest == nullptr || member.joinedAt < longest->joinedAt)) {
                        longest = &member;
                    }
                }
                canClaim = longest != nullptr && longest->steamId == caller.steamId;
            }
        }
        result.set("canClaim", canClaim);
        std::string lockReason;
        result.set("rosterLocked", roster_locked(team.teamId, lockReason));
        result.set("rosterLockReason", lockReason);
    } else {
        result.set("team", json::Value());
        result.set("role", json::Value());
        result.set("members", json::Value::array());

        std::vector<TeamInviteRow> myInvites;
        std::vector<TeamJoinRequestRow> myRequests;
        repository_.list_invites_for_player(caller.steamId, caller.now, myInvites);
        repository_.list_join_requests_for_player(caller.steamId, myRequests);
        json::Value inviteList = json::Value::array();
        for (const TeamInviteRow& invite : myInvites) {
            inviteList.push_back(invite_json(invite));
        }
        json::Value requestList = json::Value::array();
        for (const TeamJoinRequestRow& request : myRequests) {
            requestList.push_back(request_json(request));
        }
        badge = static_cast<int>(myInvites.size());
        result.set("myInvites", std::move(inviteList));
        result.set("myRequests", std::move(requestList));
    }

    // The cooldown, the wallet, the games: what the Create button needs to
    // explain itself, computed by the same rules team_create enforces.
    TeamCooldownRow cooldown;
    bool onCooldown = false;
    repository_.get_cooldown(caller.steamId, cooldown, onCooldown);
    const long long cooldownUntil = onCooldown && cooldown.untilAt > caller.now ? cooldown.untilAt : 0;
    result.set("cooldownUntil", cooldownUntil);

    long long wallet = -1;
    int games = 0;
    repository_.get_wallet_balance(caller.steamId, wallet);
    repository_.count_completed_games(caller.steamId, games);
    const long long fee = caller.config.i("team_create_fee_cents");
    const long long minGames = caller.config.i("team_min_games");

    json::Value create = json::Value::object();
    json::Value reasons = json::Value::array();
    if (onTeam) reasons.push_back("You are already on a team.");
    if (cooldownUntil > 0) reasons.push_back("You left a team recently; you can join or create one again in " + days_text(cooldownUntil - caller.now) + ".");
    if (games < minGames) reasons.push_back("You need " + std::to_string(minGames) + " completed matches (you have " + std::to_string(games) + ").");
    if (wallet >= 0 && wallet < fee) reasons.push_back("The creation fee is " + std::to_string(fee / 100) + "." + (fee % 100 < 10 ? "0" : "") + std::to_string(fee % 100) + " and your wallet holds less.");
    create.set("allowed", reasons.size() == 0);
    create.set("reasons", std::move(reasons));
    create.set("feeCents", fee);
    create.set("minGames", minGames);
    result.set("create", std::move(create));
    result.set("walletCents", wallet);
    result.set("gamesPlayed", games);

    PlayerLftRow lft;
    repository_.get_lft(caller.steamId, lft);
    json::Value lftEntry = json::Value::object();
    lftEntry.set("enabled", lft.enabled && !onTeam);
    lftEntry.set("note", lft.note);
    result.set("lft", std::move(lftEntry));

    json::Value config = json::Value::object();
    config.set("maxMembers", caller.config.i("team_max_members"));
    config.set("maxManagers", caller.config.i("team_max_managers"));
    config.set("renameFeeCents", caller.config.i("team_rename_fee_cents"));
    config.set("renameCooldownDays", caller.config.i("team_rename_cooldown_days"));
    config.set("inviteExpiryDays", caller.config.i("team_invite_expiry_days"));
    config.set("maxPendingRequests", caller.config.i("team_max_pending_requests"));
    config.set("logoMaxBytes", caller.config.i("team_logo_max_bytes"));
    config.set("ownerInactiveDays", caller.config.i("team_owner_inactive_days"));
    result.set("config", std::move(config));

    // Step 3: the season row, the queue's eligibility and the post-match
    // line -- everything the Play page and the team
    // header ask about a team, in the one read the page already makes.
    if (onTeam) {
        TeamSeasonRow season;
        bool hasSeason = false;
        default_season_locked(caller.now, season, hasSeason);
        json::Value standing = json::Value::object();
        standing.set("seasonId", hasSeason ? id_text(season.seasonId) : std::string("0"));
        standing.set("seasonName", hasSeason ? season.name : std::string());
        standing.set("seasonRunning", hasSeason && season.status == "running");
        TeamSeasonPointsRow points;
        bool hasPoints = false;
        int rank = 0;
        if (hasSeason && new_league_season_locked(caller.config, season)) {
            // 24 Dec 2026: the new league's figures come from its own table.
            std::vector<TeamSeasonPointsRow> rows;
            std::map<unsigned long long, int> ranks;
            if (leaderboard_locked(caller.config, season.seasonId, rows, ranks)) {
                for (const TeamSeasonPointsRow& row : rows) {
                    if (row.teamId == team.teamId) {
                        points = row;
                        hasPoints = true;
                    }
                }
                rank = ranks.count(team.teamId) ? ranks[team.teamId] : 0;
            }
        } else if (hasSeason && repository_.get_season_points(team.teamId, season.seasonId, points, hasPoints)) {
            std::vector<TeamSeasonPointsRow> rows;
            std::map<unsigned long long, int> ranks;
            if (leaderboard_locked(caller.config, season.seasonId, rows, ranks)) {
                rank = ranks.count(team.teamId) ? ranks[team.teamId] : 0;
            }
        }
        standing.set("rank", rank);
        standing.set("points", hasPoints ? shown_points(caller.config, points.points) : 0LL);
        standing.set("wins", hasPoints ? points.wins : 0);
        standing.set("losses", hasPoints ? points.losses : 0);
        standing.set("matchesPlayed", hasPoints ? points.matchesPlayed : 0);
        standing.set("minMatches", caller.config.i("team_reward_min_matches"));
        result.set("standing", std::move(standing));

        json::Value queue = json::Value::object();
        json::Value queueReasons = json::Value::array();
        if (team.memberCount < 5) queueReasons.push_back("Your team needs at least five members.");
        // 20 Dec 2026: the old league's queue is closed, said in the words the
        // Play page shows as they are. An open Major match still goes through.
        std::string closed;
        const bool oldClosed = old_league_closed_locked(caller.config, caller.now, closed);
        const bool majorMatchOpen = major_match_open_locked(team.teamId, caller.now);
        if (oldClosed && !majorMatchOpen) {
            queueReasons.push_back(closed);
        } else if (!majorMatchOpen && (!hasSeason || season.status != "running")) {
            queueReasons.push_back("No team season is running right now.");
        }
        std::string lockReason;
        if (roster_locked(team.teamId, lockReason)) queueReasons.push_back(lockReason);
        queue.set("eligible", queueReasons.size() == 0);
        queue.set("reasons", std::move(queueReasons));
        queue.set("teamsSearching", caller.teamsSearching);
        // 24 Dec 2026: team challenges are gone; false keeps an older
        // launcher's challenge button hidden.
        queue.set("challengesEnabled", false);
        result.set("queue", std::move(queue));

        TeamMatchRow recent;
        bool hasRecent = false;
        repository_.latest_match_for_team(team.teamId, caller.now - 30 * 60, recent, hasRecent);
        result.set("recentMatch", hasRecent && recent.voidedAt == 0 ? match_json(recent, team.teamId) : json::Value());
        // "challenges" and "scheduled" were here until 24 Dec 2026: without
        // them an older launcher shows neither panel.
    }
    result.set("badge", badge);
    result.set("now", caller.now);
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// Reads: a team, the list, a player's team
// ---------------------------------------------------------------------------

// Request: one team, with what you may do there.
TeamHttpReply TeamService::act_team_get(const Caller& caller)
{
    const unsigned long long teamId = id_of(caller.params["teamId"]);
    TeamRow team;
    bool found = false;
    if (!repository_.get_team(teamId, team, found)) {
        return fail(503, "Team read failed: " + repository_.last_error());
    }
    if (!found) {
        return fail(404, "That team does not exist.");
    }
    std::string logo;
    repository_.get_logo(team.teamId, logo);
    std::vector<TeamMemberRow> members;
    if (!repository_.list_members(team.teamId, members)) {
        return fail(503, "Roster read failed: " + repository_.last_error());
    }
    json::Value memberList = json::Value::array();
    for (const TeamMemberRow& member : members) {
        memberList.push_back(member_json(member));
    }

    // The viewer's relation to this team decides the buttons.
    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    json::Value viewer = json::Value::object();
    viewer.set("role", onTeam && me.teamId == team.teamId ? json::Value(me.role) : json::Value());
    viewer.set("onAnotherTeam", onTeam && me.teamId != team.teamId);
    unsigned long long pendingRequestId = 0;
    if (!onTeam) {
        std::vector<TeamJoinRequestRow> mine;
        repository_.list_join_requests_for_player(caller.steamId, mine);
        for (const TeamJoinRequestRow& request : mine) {
            if (request.teamId == team.teamId) {
                pendingRequestId = request.requestId;
            }
        }
    }
    viewer.set("pendingRequestId", pendingRequestId == 0 ? json::Value() : json::Value(id_text(pendingRequestId)));
    json::Value reasons = json::Value::array();
    TeamCooldownRow cooldown;
    bool onCooldown = false;
    repository_.get_cooldown(caller.steamId, cooldown, onCooldown);
    if (team.disbanded()) reasons.push_back("This team has disbanded.");
    if (onTeam) reasons.push_back(me.teamId == team.teamId ? "You are on this team." : "You are already on a team.");
    if (onCooldown && cooldown.untilAt > caller.now) reasons.push_back("You left a team recently; you can join again in " + days_text(cooldown.untilAt - caller.now) + ".");
    if (team.memberCount >= caller.config.i("team_max_members")) reasons.push_back("This roster is full.");
    int pendingCount = 0;
    repository_.count_pending_requests(caller.steamId, pendingCount);
    if (!onTeam && pendingRequestId == 0 && pendingCount >= caller.config.i("team_max_pending_requests")) {
        reasons.push_back("You already have " + std::to_string(pendingCount) + " requests waiting.");
    }
    std::string lockReason;
    if (roster_locked(team.teamId, lockReason)) reasons.push_back(lockReason);
    viewer.set("canRequest", reasons.size() == 0 && pendingRequestId == 0);
    viewer.set("reasons", std::move(reasons));

    json::Value result = json::Value::object();
    result.set("team", team_json(team, std::string()));
    result.set("logo256", logo);
    result.set("members", std::move(memberList));
    result.set("viewer", std::move(viewer));
    if (onTeam && me.teamId == team.teamId && is_manager(me)) {
        std::vector<TeamJoinRequestRow> requests;
        std::vector<TeamInviteRow> invites;
        repository_.list_join_requests_for_team(team.teamId, requests);
        repository_.list_invites_for_team(team.teamId, invites);
        json::Value requestList = json::Value::array();
        for (const TeamJoinRequestRow& request : requests) requestList.push_back(request_json(request));
        json::Value inviteList = json::Value::array();
        for (const TeamInviteRow& invite : invites) {
            if (invite.expiresAt > caller.now) inviteList.push_back(invite_json(invite));
        }
        result.set("requests", std::move(requestList));
        result.set("invites", std::move(inviteList));
    }
    result.set("maxMembers", caller.config.i("team_max_members"));
    result.set("now", caller.now);
    return ok(std::move(result));
}

// Request: the list of teams.
TeamHttpReply TeamService::act_team_list(const Caller& caller)
{
    const std::string query = trimmed(caller.params["q"].as_string());
    const bool includeDisbanded = caller.params["includeDisbanded"].as_bool(false);
    std::vector<TeamRow> teams;
    if (!repository_.list_teams(query, includeDisbanded, 100, teams)) {
        return fail(503, "Team list failed: " + repository_.last_error());
    }
    std::vector<unsigned long long> ids;
    for (const TeamRow& team : teams) ids.push_back(team.teamId);
    std::map<unsigned long long, std::string> thumbs;
    repository_.get_logo_thumbs(ids, thumbs);
    json::Value list = json::Value::array();
    for (const TeamRow& team : teams) {
        const auto thumb = thumbs.find(team.teamId);
        list.push_back(team_json(team, thumb == thumbs.end() ? std::string() : thumb->second));
    }
    json::Value result = json::Value::object();
    result.set("teams", std::move(list));
    result.set("maxMembers", caller.config.i("team_max_members"));
    return ok(std::move(result));
}

// Request: which team is this player in.
TeamHttpReply TeamService::act_team_of(const Caller& caller)
{
    const unsigned long long steamId = id_of(caller.params["steamId"]);
    TeamMemberRow member;
    bool onTeam = false;
    if (!repository_.membership_of(steamId == 0 ? caller.steamId : steamId, member, onTeam)) {
        return fail(503, "Membership read failed: " + repository_.last_error());
    }
    json::Value result = json::Value::object();
    if (!onTeam) {
        result.set("team", json::Value());
        result.set("role", json::Value());
        return ok(std::move(result));
    }
    TeamRow team;
    bool found = false;
    if (!repository_.get_team(member.teamId, team, found) || !found) {
        result.set("team", json::Value());
        result.set("role", json::Value());
        return ok(std::move(result));
    }
    std::map<unsigned long long, std::string> thumbs;
    repository_.get_logo_thumbs({team.teamId}, thumbs);
    result.set("team", team_json(team, thumbs.count(team.teamId) ? thumbs[team.teamId] : std::string()));
    result.set("role", member.role);
    result.set("joinedAt", member.joinedAt);
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// Creating and running a team
// ---------------------------------------------------------------------------

// Request: make a team.
TeamHttpReply TeamService::act_team_create(const Caller& caller)
{
    std::string name;
    std::string tag;
    std::string error;
    if (!validate_team_name(caller.params["name"].as_string(), name, error) ||
        !validate_team_tag(caller.params["tag"].as_string(), tag, error)) {
        return fail(400, error);
    }

    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    if (onTeam) {
        return fail(409, "You are already on a team.");
    }
    TeamCooldownRow cooldown;
    bool onCooldown = false;
    repository_.get_cooldown(caller.steamId, cooldown, onCooldown);
    if (onCooldown && cooldown.untilAt > caller.now) {
        return fail(409, "You left a team recently; you can create one again in " + days_text(cooldown.untilAt - caller.now) + ".");
    }
    int games = 0;
    repository_.count_completed_games(caller.steamId, games);
    const long long minGames = caller.config.i("team_min_games");
    if (games < minGames) {
        return fail(409, "You need " + std::to_string(minGames) + " completed matches to create a team (you have " +
                             std::to_string(games) + ").");
    }
    TeamRow existing;
    bool taken = false;
    if ((repository_.find_team_by_name(name, existing, taken) && taken) ||
        (repository_.find_team_by_tag(tag, existing, taken) && taken)) {
        return fail(409, "That team name or tag is already taken.");
    }

    TeamSeasonRow season;
    bool hasSeason = false;
    repository_.current_season(caller.now, season, hasSeason);

    const long long fee = caller.config.i("team_create_fee_cents");
    TeamRow created;
    long long balanceAfter = -1;
    if (!repository_.create_team(name, tag, caller.steamId, hasSeason ? season.seasonId : 0, fee, caller.now,
                                 created, balanceAfter, error)) {
        return fail(409, error.empty() ? "The team could not be created." : error);
    }
    log("team '" + name + "' [" + tag + "] created by " + std::to_string(caller.steamId) + " for " +
        std::to_string(fee) + " cents");

    json::Value payload = json::Value::object();
    payload.set("teamId", id_text(created.teamId));
    json::Value ids = json::Value::array();
    ids.push_back(id_text(caller.steamId));
    payload.set("steamIds", std::move(ids));
    broadcast_locked("team", payload);

    json::Value result = json::Value::object();
    result.set("team", team_json(created, std::string()));
    result.set("balanceCents", balanceAfter);
    result.set("message", name + " is yours. Invite up to " + std::to_string(caller.config.i("team_max_members") - 1) +
                              " players.");
    return ok(std::move(result));
}

// Request: give the team another name.
TeamHttpReply TeamService::act_team_rename(const Caller& caller)
{
    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    if (!onTeam || me.role != "owner") {
        return fail(403, "Only the team's owner can rename it.");
    }
    TeamRow team;
    bool found = false;
    if (!repository_.get_team(me.teamId, team, found) || !found) {
        return fail(503, "Team read failed.");
    }
    std::string name;
    std::string tag;
    std::string error;
    if (!validate_team_name(caller.params.has("name") ? caller.params["name"].as_string() : team.name, name, error) ||
        !validate_team_tag(caller.params.has("tag") ? caller.params["tag"].as_string() : team.tag, tag, error)) {
        return fail(400, error);
    }
    if (name == team.name && tag == team.tag) {
        return fail(400, "Nothing changed.");
    }
    const long long cooldownDays = caller.config.i("team_rename_cooldown_days");
    if (team.renamedAt > 0 && caller.now - team.renamedAt < cooldownDays * 86400LL) {
        return fail(409, "The team was renamed recently; the next rename is possible in " +
                             days_text(team.renamedAt + cooldownDays * 86400LL - caller.now) + ".");
    }
    const long long fee = caller.config.i("team_rename_fee_cents");
    long long balanceAfter = -1;
    if (!repository_.rename_team(team.teamId, name, tag, caller.steamId, fee, caller.now, balanceAfter, error)) {
        return fail(409, error);
    }
    log("team " + std::to_string(team.teamId) + " renamed '" + team.name + "' -> '" + name + "' [" + tag + "] by " +
        std::to_string(caller.steamId));
    json::Value payload = json::Value::object();
    payload.set("teamId", id_text(team.teamId));
    broadcast_locked("team", payload);
    json::Value result = json::Value::object();
    result.set("balanceCents", balanceAfter);
    result.set("message", "Renamed to " + name + " [" + tag + "].");
    return ok(std::move(result));
}

// Request: give the team a logo.
TeamHttpReply TeamService::act_team_logo_set(const Caller& caller)
{
    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    if (!onTeam || me.role != "owner") {
        return fail(403, "Only the team's owner can change the logo.");
    }
    std::string bytes;
    if (!team_logo::base64_decode(caller.params["image"].as_string(), bytes)) {
        return fail(400, "The image could not be read.");
    }
    team_logo::Result processed;
    std::string error;
    if (!team_logo::process(bytes, static_cast<std::size_t>(caller.config.i("team_logo_max_bytes")), processed, error)) {
        return fail(400, error);
    }
    if (!repository_.set_logo(me.teamId, processed.png256Base64, processed.png64Base64, caller.steamId, caller.now)) {
        return fail(503, "The logo could not be saved: " + repository_.last_error());
    }
    log("team " + std::to_string(me.teamId) + " logo set by " + std::to_string(caller.steamId) + " (" +
        std::to_string(processed.sourceWidth) + "x" + std::to_string(processed.sourceHeight) + " source)");
    json::Value payload = json::Value::object();
    payload.set("teamId", id_text(me.teamId));
    broadcast_locked("team", payload);
    json::Value result = json::Value::object();
    result.set("logo256", processed.png256Base64);
    result.set("message", "Logo updated.");
    return ok(std::move(result));
}

TeamHttpReply TeamService::act_team_logo_clear(const Caller& caller)
{
    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    if (!onTeam || me.role != "owner") {
        return fail(403, "Only the team's owner can remove the logo.");
    }
    if (!repository_.clear_logo(me.teamId, caller.now)) {
        return fail(503, "The logo could not be removed: " + repository_.last_error());
    }
    json::Value payload = json::Value::object();
    payload.set("teamId", id_text(me.teamId));
    broadcast_locked("team", payload);
    json::Value result = json::Value::object();
    result.set("message", "Logo removed.");
    return ok(std::move(result));
}

// Request: end the team.
TeamHttpReply TeamService::act_team_disband(const Caller& caller)
{
    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    if (!onTeam || me.role != "owner") {
        return fail(403, "Only the team's owner can disband it.");
    }
    TeamRow team;
    bool found = false;
    if (!repository_.get_team(me.teamId, team, found) || !found) {
        return fail(503, "Team read failed.");
    }
    // The launcher's double confirmation ends with the team's name typed in;
    // the host insists on it too, so a stale page cannot disband by accident.
    if (trimmed(caller.params["confirm"].as_string()) != team.name) {
        return fail(400, "Type the team's name to confirm.");
    }
    std::string lockReason;
    if (roster_locked(team.teamId, lockReason)) {
        return fail(409, lockReason);
    }
    std::vector<TeamMemberRow> members;
    repository_.list_members(team.teamId, members);
    std::string error;
    if (!repository_.disband_team(team.teamId, caller.now, error)) {
        return fail(409, error);
    }
    log("team '" + team.name + "' disbanded by " + std::to_string(caller.steamId));
    json::Value ids = json::Value::array();
    for (const TeamMemberRow& member : members) {
        ids.push_back(id_text(member.steamId));
        if (member.steamId != caller.steamId) {
            notify_locked(member.steamId, "disbanded", team.name + " has disbanded",
                          "The owner disbanded " + team.name + ". You are free to join or create another team.",
                          "{\"teamId\":\"" + id_text(team.teamId) + "\"}", caller.now);
        }
    }
    json::Value payload = json::Value::object();
    payload.set("teamId", id_text(team.teamId));
    payload.set("steamIds", std::move(ids));
    broadcast_locked("team", payload);
    json::Value result = json::Value::object();
    result.set("message", team.name + " has disbanded. Its season record stays on the leaderboard.");
    return ok(std::move(result));
}

// Request: make somebody else the owner.
TeamHttpReply TeamService::act_team_transfer(const Caller& caller)
{
    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    if (!onTeam || me.role != "owner") {
        return fail(403, "Only the team's owner can hand it over.");
    }
    const unsigned long long target = id_of(caller.params["steamId"]);
    TeamMemberRow member;
    bool memberFound = false;
    repository_.membership_of(target, member, memberFound);
    if (!memberFound || member.teamId != me.teamId) {
        return fail(400, "That player is not on your team.");
    }
    if (target == caller.steamId) {
        return fail(400, "You already own this team.");
    }
    if (!repository_.set_team_owner(me.teamId, target, caller.steamId, caller.now)) {
        return fail(503, "Ownership could not be transferred: " + repository_.last_error());
    }
    TeamRow team;
    bool found = false;
    repository_.get_team(me.teamId, team, found);
    log("team " + std::to_string(me.teamId) + " ownership " + std::to_string(caller.steamId) + " -> " + std::to_string(target));
    notify_locked(target, "ownership", "You now own " + team.name,
                  me.shownName + " handed " + team.name + " over to you.",
                  "{\"teamId\":\"" + id_text(me.teamId) + "\"}", caller.now);
    json::Value payload = json::Value::object();
    payload.set("teamId", id_text(me.teamId));
    broadcast_locked("team", payload);
    json::Value result = json::Value::object();
    result.set("message", member.shownName + " now owns " + team.name + "; you are a manager.");
    return ok(std::move(result));
}

// Request: make somebody a manager, or a player again.
TeamHttpReply TeamService::act_team_role(const Caller& caller)
{
    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    if (!onTeam || me.role != "owner") {
        return fail(403, "Only the team's owner can promote or demote.");
    }
    const unsigned long long target = id_of(caller.params["steamId"]);
    const std::string role = caller.params["role"].as_string();
    if (role != "manager" && role != "member") {
        return fail(400, "A role is manager or member.");
    }
    TeamMemberRow member;
    bool memberFound = false;
    repository_.membership_of(target, member, memberFound);
    if (!memberFound || member.teamId != me.teamId || target == caller.steamId) {
        return fail(400, "That player is not on your team.");
    }
    if (member.role == role) {
        return fail(400, member.shownName + " is already a " + role + ".");
    }
    if (role == "manager") {
        int managers = 0;
        repository_.count_role(me.teamId, "manager", managers);
        const long long maxManagers = caller.config.i("team_max_managers");
        if (managers >= maxManagers) {
            return fail(409, "A team may have " + std::to_string(maxManagers) + " managers.");
        }
    }
    if (!repository_.set_member_role(me.teamId, target, role)) {
        return fail(503, "The role could not be changed: " + repository_.last_error());
    }
    TeamRow team;
    bool found = false;
    repository_.get_team(me.teamId, team, found);
    notify_locked(target, role == "manager" ? "promoted" : "demoted",
                  role == "manager" ? "You are now a manager of " + team.name : "You are no longer a manager of " + team.name,
                  role == "manager" ? "You can invite players and answer join requests."
                                    : "The owner changed your role to member.",
                  "{\"teamId\":\"" + id_text(me.teamId) + "\"}", caller.now);
    json::Value payload = json::Value::object();
    payload.set("teamId", id_text(me.teamId));
    broadcast_locked("team", payload);
    json::Value result = json::Value::object();
    result.set("message", member.shownName + " is now a " + role + ".");
    return ok(std::move(result));
}

// Request: remove somebody from the team.
TeamHttpReply TeamService::act_team_kick(const Caller& caller)
{
    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    if (!onTeam || !is_manager(me)) {
        return fail(403, "Only the owner or a manager can remove players.");
    }
    const unsigned long long target = id_of(caller.params["steamId"]);
    TeamMemberRow member;
    bool memberFound = false;
    repository_.membership_of(target, member, memberFound);
    if (!memberFound || member.teamId != me.teamId) {
        return fail(400, "That player is not on your team.");
    }
    if (target == caller.steamId) {
        return fail(400, "Use Leave to leave your own team.");
    }
    if (member.role == "owner" || (member.role == "manager" && me.role != "owner")) {
        return fail(403, "Only the owner can remove a manager.");
    }
    TeamRow team;
    bool found = false;
    repository_.get_team(me.teamId, team, found);
    std::string lockReason;
    if (roster_locked(team.teamId, lockReason)) {
        return fail(409, lockReason);
    }
    std::string error;
    if (!remove_member_locked(caller, team, member, "kicked", error)) {
        return fail(409, error);
    }
    log("team " + std::to_string(team.teamId) + ": " + std::to_string(target) + " kicked by " + std::to_string(caller.steamId));
    json::Value payload = json::Value::object();
    payload.set("teamId", id_text(team.teamId));
    json::Value ids = json::Value::array();
    ids.push_back(id_text(target));
    payload.set("steamIds", std::move(ids));
    broadcast_locked("team", payload);
    json::Value result = json::Value::object();
    result.set("message", member.shownName + " was removed from the team.");
    return ok(std::move(result));
}

// Request: leave the team.
TeamHttpReply TeamService::act_team_leave(const Caller& caller)
{
    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    if (!onTeam) {
        return fail(400, "You are not on a team.");
    }
    if (me.role == "owner") {
        return fail(409, "The owner cannot leave. Hand the team to somebody else first, or disband it.");
    }
    TeamRow team;
    bool found = false;
    repository_.get_team(me.teamId, team, found);
    std::string lockReason;
    if (roster_locked(team.teamId, lockReason)) {
        return fail(409, lockReason);
    }
    std::string error;
    if (!remove_member_locked(caller, team, me, "left", error)) {
        return fail(409, error);
    }
    TeamCooldownRow cooldown;
    bool onCooldown = false;
    repository_.get_cooldown(caller.steamId, cooldown, onCooldown);
    log("team " + std::to_string(team.teamId) + ": " + std::to_string(caller.steamId) + " left");
    json::Value payload = json::Value::object();
    payload.set("teamId", id_text(team.teamId));
    broadcast_locked("team", payload);
    json::Value result = json::Value::object();
    result.set("cooldownUntil", onCooldown ? cooldown.untilAt : 0);
    result.set("message", "You left " + team.name + "." +
                              (onCooldown && cooldown.untilAt > caller.now
                                   ? " You can join or create another team in " + days_text(cooldown.untilAt - caller.now) + "."
                                   : ""));
    return ok(std::move(result));
}

// Request: a manager takes over a team whose owner is gone.
TeamHttpReply TeamService::act_team_claim(const Caller& caller)
{
    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    if (!onTeam || me.role != "manager") {
        return fail(403, "Only a manager can claim an inactive owner's team.");
    }
    TeamRow team;
    bool found = false;
    if (!repository_.get_team(me.teamId, team, found) || !found) {
        return fail(503, "Team read failed.");
    }
    long long ownerSeen = 0;
    repository_.get_last_login(team.ownerSteamId, ownerSeen);
    const long long inactiveDays = caller.config.i("team_owner_inactive_days");
    if (ownerSeen <= 0 || caller.now - ownerSeen < inactiveDays * 86400LL) {
        return fail(409, "The owner has been active within the last " + std::to_string(inactiveDays) + " days.");
    }
    std::vector<TeamMemberRow> members;
    repository_.list_members(team.teamId, members);
    const TeamMemberRow* longest = nullptr;
    for (const TeamMemberRow& member : members) {
        if (member.role == "manager" && (longest == nullptr || member.joinedAt < longest->joinedAt)) {
            longest = &member;
        }
    }
    if (longest == nullptr || longest->steamId != caller.steamId) {
        return fail(403, "The longest-serving manager is the one who may claim the team.");
    }
    const unsigned long long previousOwner = team.ownerSteamId;
    if (!repository_.set_team_owner(team.teamId, caller.steamId, previousOwner, caller.now)) {
        return fail(503, "Ownership could not be claimed: " + repository_.last_error());
    }
    log("team " + std::to_string(team.teamId) + " claimed by manager " + std::to_string(caller.steamId) +
        " (owner " + std::to_string(previousOwner) + " inactive)");
    notify_locked(previousOwner, "ownership", "Ownership of " + team.name + " passed on",
                  me.shownName + " claimed the team after " + std::to_string(inactiveDays) + " days without you.",
                  "{\"teamId\":\"" + id_text(team.teamId) + "\"}", caller.now);
    json::Value payload = json::Value::object();
    payload.set("teamId", id_text(team.teamId));
    broadcast_locked("team", payload);
    json::Value result = json::Value::object();
    result.set("message", "You now own " + team.name + ".");
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// Join requests
// ---------------------------------------------------------------------------

// Request: ask to join a team.
TeamHttpReply TeamService::act_request_create(const Caller& caller)
{
    const unsigned long long teamId = id_of(caller.params["teamId"]);
    TeamRow team;
    bool found = false;
    if (!repository_.get_team(teamId, team, found) || !found || team.disbanded()) {
        return fail(404, "That team does not exist.");
    }
    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    if (onTeam) {
        return fail(409, "You are already on a team.");
    }
    TeamCooldownRow cooldown;
    bool onCooldown = false;
    repository_.get_cooldown(caller.steamId, cooldown, onCooldown);
    if (onCooldown && cooldown.untilAt > caller.now) {
        return fail(409, "You left a team recently; you can join again in " + days_text(cooldown.untilAt - caller.now) + ".");
    }
    if (team.memberCount >= caller.config.i("team_max_members")) {
        return fail(409, "That roster is full.");
    }
    int pending = 0;
    repository_.count_pending_requests(caller.steamId, pending);
    const long long maxPending = caller.config.i("team_max_pending_requests");
    if (pending >= maxPending) {
        return fail(409, "You already have " + std::to_string(pending) + " requests waiting; cancel one first.");
    }
    std::string lockReason;
    if (roster_locked(team.teamId, lockReason)) {
        return fail(409, lockReason);
    }
    unsigned long long requestId = 0;
    std::string error;
    if (!repository_.create_join_request(team.teamId, caller.steamId, caller.now, requestId, error)) {
        return fail(409, error);
    }
    std::string myName;
    repository_.get_shown_name(caller.steamId, myName);
    std::vector<TeamMemberRow> members;
    repository_.list_members(team.teamId, members);
    json::Value ids = json::Value::array();
    for (const TeamMemberRow& member : members) {
        if (is_manager(member)) {
            ids.push_back(id_text(member.steamId));
            notify_locked(member.steamId, "request", myName + " wants to join " + team.name,
                          "Answer the request on your Team page.",
                          "{\"teamId\":\"" + id_text(team.teamId) + "\",\"requestId\":\"" + id_text(requestId) + "\"}",
                          caller.now);
        }
    }
    json::Value payload = json::Value::object();
    payload.set("teamId", id_text(team.teamId));
    payload.set("steamIds", std::move(ids));
    broadcast_locked("team", payload);
    json::Value result = json::Value::object();
    result.set("requestId", id_text(requestId));
    result.set("message", "Request sent to " + team.name + ".");
    return ok(std::move(result));
}

// Request: take that back.
TeamHttpReply TeamService::act_request_cancel(const Caller& caller)
{
    const unsigned long long requestId = id_of(caller.params["requestId"]);
    TeamJoinRequestRow request;
    bool found = false;
    if (!repository_.get_join_request(requestId, request, found) || !found || request.steamId != caller.steamId) {
        return fail(404, "That request is not yours.");
    }
    if (request.status != "pending") {
        return fail(409, "That request was already answered.");
    }
    if (!repository_.resolve_join_request(requestId, "cancelled", caller.steamId, caller.now)) {
        return fail(409, "That request was already answered.");
    }
    json::Value payload = json::Value::object();
    payload.set("teamId", id_text(request.teamId));
    broadcast_locked("team", payload);
    json::Value result = json::Value::object();
    result.set("message", "Request withdrawn.");
    return ok(std::move(result));
}

// Request: say yes or no to somebody who asked.
TeamHttpReply TeamService::act_request_resolve(const Caller& caller)
{
    const unsigned long long requestId = id_of(caller.params["requestId"]);
    const bool accept = caller.params["accept"].as_bool(false);
    TeamJoinRequestRow request;
    bool found = false;
    if (!repository_.get_join_request(requestId, request, found) || !found) {
        return fail(404, "That request does not exist.");
    }
    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    if (!onTeam || me.teamId != request.teamId || !is_manager(me)) {
        return fail(403, "Only that team's owner or a manager can answer this.");
    }
    if (request.status != "pending") {
        return fail(409, "That request was already answered.");
    }
    TeamRow team;
    bool teamFound = false;
    repository_.get_team(request.teamId, team, teamFound);

    if (!accept) {
        repository_.resolve_join_request(requestId, "declined", caller.steamId, caller.now);
        notify_locked(request.steamId, "request_declined", team.name + " declined your request",
                      "You can ask another team, or tick \"Looking for a team\".",
                      "{\"teamId\":\"" + id_text(team.teamId) + "\"}", caller.now);
        json::Value payload = json::Value::object();
        payload.set("teamId", id_text(team.teamId));
        json::Value ids = json::Value::array();
        ids.push_back(id_text(request.steamId));
        payload.set("steamIds", std::move(ids));
        broadcast_locked("team", payload);
        json::Value result = json::Value::object();
        result.set("message", "Declined.");
        return ok(std::move(result));
    }

    // Accepting re-checks everything that may have changed since the ask.
    if (team.memberCount >= caller.config.i("team_max_members")) {
        return fail(409, "The roster is full.");
    }
    TeamMemberRow other;
    bool otherOnTeam = false;
    repository_.membership_of(request.steamId, other, otherOnTeam);
    if (otherOnTeam) {
        repository_.resolve_join_request(requestId, "cancelled", caller.steamId, caller.now);
        return fail(409, request.shownName + " has joined another team in the meantime.");
    }
    TeamCooldownRow cooldown;
    bool onCooldown = false;
    repository_.get_cooldown(request.steamId, cooldown, onCooldown);
    if (onCooldown && cooldown.untilAt > caller.now) {
        return fail(409, request.shownName + " is on a leave cooldown for another " + days_text(cooldown.untilAt - caller.now) + ".");
    }
    std::string lockReason;
    if (roster_locked(team.teamId, lockReason)) {
        return fail(409, lockReason);
    }
    std::string error;
    if (!repository_.resolve_join_request(requestId, "accepted", caller.steamId, caller.now)) {
        return fail(409, "That request was already answered.");
    }
    if (!repository_.add_member(team.teamId, request.steamId, "member", caller.now, error)) {
        return fail(409, error);
    }
    log("team " + std::to_string(team.teamId) + ": " + std::to_string(request.steamId) + " joined (request accepted by " +
        std::to_string(caller.steamId) + ")");
    notify_locked(request.steamId, "request_accepted", "Welcome to " + team.name,
                  "Your request to join " + team.name + " was accepted.",
                  "{\"teamId\":\"" + id_text(team.teamId) + "\"}", caller.now);
    json::Value payload = json::Value::object();
    payload.set("teamId", id_text(team.teamId));
    json::Value ids = json::Value::array();
    ids.push_back(id_text(request.steamId));
    payload.set("steamIds", std::move(ids));
    broadcast_locked("team", payload);
    json::Value result = json::Value::object();
    result.set("message", request.shownName + " joined the team.");
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// Invites
// ---------------------------------------------------------------------------

// Request: invite somebody.
TeamHttpReply TeamService::act_invite_create(const Caller& caller)
{
    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    if (!onTeam || !is_manager(me)) {
        return fail(403, "Only the owner or a manager can invite players.");
    }
    const unsigned long long target = id_of(caller.params["steamId"]);
    if (target == 0 || target == caller.steamId) {
        return fail(400, "Which player?");
    }
    bool exists = false;
    repository_.player_exists(target, exists);
    if (!exists) {
        return fail(404, "That player is not registered with this community.");
    }
    TeamRow team;
    bool found = false;
    repository_.get_team(me.teamId, team, found);
    if (team.memberCount >= caller.config.i("team_max_members")) {
        return fail(409, "Your roster is full.");
    }
    TeamMemberRow other;
    bool otherOnTeam = false;
    repository_.membership_of(target, other, otherOnTeam);
    if (otherOnTeam) {
        return fail(409, other.teamId == team.teamId ? "That player is already on your team." : "That player is on another team.");
    }
    std::string lockReason;
    if (roster_locked(team.teamId, lockReason)) {
        return fail(409, lockReason);
    }
    const long long expiresAt = caller.now + caller.config.i("team_invite_expiry_days") * 86400LL;
    unsigned long long inviteId = 0;
    std::string error;
    if (!repository_.create_invite(team.teamId, target, caller.steamId, caller.now, expiresAt, inviteId, error)) {
        return fail(409, error);
    }
    std::string targetName;
    repository_.get_shown_name(target, targetName);
    notify_locked(target, "invite", team.name + " invited you",
                  me.shownName + " invited you to join " + team.name + " [" + team.tag + "]. Answer on your Team page.",
                  "{\"teamId\":\"" + id_text(team.teamId) + "\",\"inviteId\":\"" + id_text(inviteId) + "\"}", caller.now);
    json::Value payload = json::Value::object();
    payload.set("teamId", id_text(team.teamId));
    json::Value ids = json::Value::array();
    ids.push_back(id_text(target));
    payload.set("steamIds", std::move(ids));
    broadcast_locked("team", payload);
    json::Value result = json::Value::object();
    result.set("inviteId", id_text(inviteId));
    result.set("message", "Invite sent to " + targetName + ".");
    return ok(std::move(result));
}

// Request: take that back.
TeamHttpReply TeamService::act_invite_cancel(const Caller& caller)
{
    const unsigned long long inviteId = id_of(caller.params["inviteId"]);
    TeamInviteRow invite;
    bool found = false;
    if (!repository_.get_invite(inviteId, invite, found) || !found) {
        return fail(404, "That invite does not exist.");
    }
    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    if (!onTeam || me.teamId != invite.teamId || !is_manager(me)) {
        return fail(403, "Only that team's owner or a manager can withdraw this.");
    }
    if (!repository_.resolve_invite(inviteId, "cancelled", caller.now)) {
        return fail(409, "That invite was already answered.");
    }
    json::Value payload = json::Value::object();
    payload.set("teamId", id_text(invite.teamId));
    json::Value ids = json::Value::array();
    ids.push_back(id_text(invite.steamId));
    payload.set("steamIds", std::move(ids));
    broadcast_locked("team", payload);
    json::Value result = json::Value::object();
    result.set("message", "Invite withdrawn.");
    return ok(std::move(result));
}

// Request: say yes or no to an invite.
TeamHttpReply TeamService::act_invite_resolve(const Caller& caller)
{
    const unsigned long long inviteId = id_of(caller.params["inviteId"]);
    const bool accept = caller.params["accept"].as_bool(false);
    TeamInviteRow invite;
    bool found = false;
    if (!repository_.get_invite(inviteId, invite, found) || !found || invite.steamId != caller.steamId) {
        return fail(404, "That invite is not yours.");
    }
    if (invite.status != "pending") {
        return fail(409, "That invite was already answered.");
    }
    if (invite.expiresAt <= caller.now) {
        repository_.resolve_invite(inviteId, "expired", caller.now);
        return fail(409, "That invite has expired.");
    }
    TeamRow team;
    bool teamFound = false;
    repository_.get_team(invite.teamId, team, teamFound);
    if (!teamFound || team.disbanded()) {
        repository_.resolve_invite(inviteId, "cancelled", caller.now);
        return fail(409, "That team no longer exists.");
    }

    if (!accept) {
        repository_.resolve_invite(inviteId, "declined", caller.now);
        std::string myName;
        repository_.get_shown_name(caller.steamId, myName);
        notify_locked(invite.invitedBy, "invite_declined", myName + " declined your invite",
                      myName + " turned down the invite to " + team.name + ".",
                      "{\"teamId\":\"" + id_text(team.teamId) + "\"}", caller.now);
        json::Value payload = json::Value::object();
        payload.set("teamId", id_text(team.teamId));
        broadcast_locked("team", payload);
        json::Value result = json::Value::object();
        result.set("message", "Invite declined.");
        return ok(std::move(result));
    }

    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    if (onTeam) {
        return fail(409, "You are already on a team.");
    }
    TeamCooldownRow cooldown;
    bool onCooldown = false;
    repository_.get_cooldown(caller.steamId, cooldown, onCooldown);
    if (onCooldown && cooldown.untilAt > caller.now) {
        return fail(409, "You left a team recently; you can join again in " + days_text(cooldown.untilAt - caller.now) + ".");
    }
    if (team.memberCount >= caller.config.i("team_max_members")) {
        return fail(409, "That roster is full now.");
    }
    std::string lockReason;
    if (roster_locked(team.teamId, lockReason)) {
        return fail(409, lockReason);
    }
    if (!repository_.resolve_invite(inviteId, "accepted", caller.now)) {
        return fail(409, "That invite was already answered.");
    }
    std::string error;
    if (!repository_.add_member(team.teamId, caller.steamId, "member", caller.now, error)) {
        return fail(409, error);
    }
    log("team " + std::to_string(team.teamId) + ": " + std::to_string(caller.steamId) + " joined (invite accepted)");
    std::string myName;
    repository_.get_shown_name(caller.steamId, myName);
    notify_locked(invite.invitedBy, "invite_accepted", myName + " joined " + team.name,
                  myName + " accepted your invite.", "{\"teamId\":\"" + id_text(team.teamId) + "\"}", caller.now);
    json::Value payload = json::Value::object();
    payload.set("teamId", id_text(team.teamId));
    json::Value ids = json::Value::array();
    ids.push_back(id_text(caller.steamId));
    ids.push_back(id_text(invite.invitedBy));
    payload.set("steamIds", std::move(ids));
    broadcast_locked("team", payload);
    json::Value result = json::Value::object();
    result.set("teamId", id_text(team.teamId));
    result.set("message", "Welcome to " + team.name + ".");
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// Looking for a team, and finding players
// ---------------------------------------------------------------------------

// Request: say that you look for a team.
TeamHttpReply TeamService::act_lft_set(const Caller& caller)
{
    const bool enabled = caller.params["enabled"].as_bool(false);
    std::string note;
    std::string error;
    if (!validate_note(caller.params["note"].as_string(), note, error)) {
        return fail(400, error);
    }
    if (enabled) {
        TeamMemberRow me;
        bool onTeam = false;
        repository_.membership_of(caller.steamId, me, onTeam);
        if (onTeam) {
            return fail(409, "You are on a team; leave it first if you are looking for another.");
        }
    }
    if (!repository_.set_lft(caller.steamId, enabled, note, caller.now)) {
        return fail(503, "The setting could not be saved: " + repository_.last_error());
    }
    json::Value payload = json::Value::object();
    broadcast_locked("lft", payload);
    json::Value result = json::Value::object();
    result.set("enabled", enabled);
    result.set("note", note);
    result.set("message", enabled ? "You are listed as looking for a team." : "You are no longer listed.");
    return ok(std::move(result));
}

// Request: who looks for a team.
TeamHttpReply TeamService::act_lft_list(const Caller& caller)
{
    std::vector<PlayerLftRow> rows;
    if (!repository_.list_lft(caller.now, rows)) {
        return fail(503, "The list could not be read: " + repository_.last_error());
    }
    TeamMemberRow me;
    bool onTeam = false;
    repository_.membership_of(caller.steamId, me, onTeam);
    json::Value list = json::Value::array();
    for (const PlayerLftRow& row : rows) {
        json::Value entry = json::Value::object();
        entry.set("steamId", id_text(row.steamId));
        entry.set("name", row.shownName);
        entry.set("note", row.note);
        entry.set("skillRating", row.placementMatches < 10 ? 0 : row.skillRating);
        entry.set("placing", row.placementMatches < 10);
        entry.set("gamesPlayed", row.gamesPlayed);
        entry.set("lastSeenAt", std::max(row.lastSeenAt, row.lastLoginAt));
        entry.set("since", row.updatedAt);
        list.push_back(std::move(entry));
    }
    json::Value result = json::Value::object();
    result.set("players", std::move(list));
    result.set("canInvite", onTeam && is_manager(me));
    result.set("now", caller.now);
    return ok(std::move(result));
}

// Request: find a player.
TeamHttpReply TeamService::act_player_search(const Caller& caller)
{
    const std::string query = trimmed(caller.params["q"].as_string());
    if (query.size() < 2) {
        return fail(400, "Type at least two characters.");
    }
    std::vector<std::pair<unsigned long long, std::string>> players;
    if (!repository_.search_players(query, 20, players)) {
        return fail(503, "Search failed: " + repository_.last_error());
    }
    json::Value list = json::Value::array();
    for (const auto& player : players) {
        TeamMemberRow member;
        bool onTeam = false;
        repository_.membership_of(player.first, member, onTeam);
        json::Value entry = json::Value::object();
        entry.set("steamId", id_text(player.first));
        entry.set("name", player.second);
        entry.set("onTeam", onTeam);
        list.push_back(std::move(entry));
    }
    json::Value result = json::Value::object();
    result.set("players", std::move(list));
    return ok(std::move(result));
}

// ---------------------------------------------------------------------------
// Admin: the Teams section
// ---------------------------------------------------------------------------

// Staff request: the list of teams.
TeamHttpReply TeamService::act_admin_teams(const Caller& caller)
{
    const std::string query = trimmed(caller.params["q"].as_string());
    const unsigned long long teamId = id_of(caller.params["teamId"]);
    json::Value result = json::Value::object();
    if (teamId != 0) {
        TeamRow team;
        bool found = false;
        if (!repository_.get_team(teamId, team, found) || !found) {
            return fail(404, "That team does not exist.");
        }
        std::vector<TeamMemberRow> members;
        repository_.list_members(teamId, members);
        json::Value memberList = json::Value::array();
        for (const TeamMemberRow& member : members) {
            json::Value entry = member_json(member);
            TeamCooldownRow cooldown;
            bool onCooldown = false;
            repository_.get_cooldown(member.steamId, cooldown, onCooldown);
            entry.set("cooldownUntil", onCooldown ? cooldown.untilAt : 0);
            memberList.push_back(std::move(entry));
        }
        std::string logo;
        repository_.get_logo(teamId, logo);
        result.set("team", team_json(team, std::string()));
        result.set("logo256", logo);
        result.set("members", std::move(memberList));
        return ok(std::move(result));
    }
    std::vector<TeamRow> teams;
    if (!repository_.list_teams(query, true, 200, teams)) {
        return fail(503, "Team list failed: " + repository_.last_error());
    }
    json::Value list = json::Value::array();
    for (const TeamRow& team : teams) {
        list.push_back(team_json(team, std::string()));
    }
    result.set("teams", std::move(list));
    return ok(std::move(result));
}

// Staff request: change a team by hand.
TeamHttpReply TeamService::act_admin_team_action(const Caller& caller)
{
    const std::string what = caller.params["action"].as_string();
    const unsigned long long teamId = id_of(caller.params["teamId"]);
    const unsigned long long steamId = id_of(caller.params["steamId"]);

    if (what == "cooldown_clear") {
        if (steamId == 0) {
            return fail(400, "Which player?");
        }
        if (!repository_.clear_cooldown(steamId)) {
            return fail(503, "The cooldown could not be cleared: " + repository_.last_error());
        }
        repository_.audit_admin_action(caller.steamId, "team_cooldown_clear", steamId, "");
        json::Value payload = json::Value::object();
        json::Value ids = json::Value::array();
        ids.push_back(id_text(steamId));
        payload.set("steamIds", std::move(ids));
        broadcast_locked("team", payload);
        json::Value result = json::Value::object();
        result.set("message", "Cooldown cleared.");
        return ok(std::move(result));
    }

    TeamRow team;
    bool found = false;
    if (!repository_.get_team(teamId, team, found) || !found) {
        return fail(404, "That team does not exist.");
    }
    std::string message;
    std::string detail;
    if (what == "logo_clear") {
        if (!repository_.clear_logo(teamId, caller.now)) {
            return fail(503, "The logo could not be removed: " + repository_.last_error());
        }
        message = "Logo removed from " + team.name + ".";
    } else if (what == "rename") {
        std::string name;
        std::string tag;
        std::string error;
        if (!validate_team_name(caller.params.has("name") ? caller.params["name"].as_string() : team.name, name, error) ||
            !validate_team_tag(caller.params.has("tag") ? caller.params["tag"].as_string() : team.tag, tag, error)) {
            return fail(400, error);
        }
        long long balanceAfter = -1;
        // payer 0: an admin rename charges nobody.
        if (!repository_.rename_team(teamId, name, tag, 0, 0, caller.now, balanceAfter, error)) {
            return fail(409, error);
        }
        detail = team.name + " [" + team.tag + "] -> " + name + " [" + tag + "]";
        message = "Renamed to " + name + " [" + tag + "].";
        notify_locked(team.ownerSteamId, "renamed", "Your team was renamed",
                      "An admin renamed " + team.name + " to " + name + " [" + tag + "].",
                      "{\"teamId\":\"" + id_text(teamId) + "\"}", caller.now);
    } else if (what == "transfer") {
        TeamMemberRow member;
        bool memberFound = false;
        repository_.membership_of(steamId, member, memberFound);
        if (!memberFound || member.teamId != teamId) {
            return fail(400, "That player is not on this team.");
        }
        if (!repository_.set_team_owner(teamId, steamId, team.ownerSteamId, caller.now)) {
            return fail(503, "Ownership could not be transferred: " + repository_.last_error());
        }
        detail = std::to_string(team.ownerSteamId) + " -> " + std::to_string(steamId);
        message = member.shownName + " now owns " + team.name + ".";
        notify_locked(steamId, "ownership", "You now own " + team.name, "An admin made you the owner.",
                      "{\"teamId\":\"" + id_text(teamId) + "\"}", caller.now);
    } else if (what == "disband") {
        std::vector<TeamMemberRow> members;
        repository_.list_members(teamId, members);
        std::string error;
        if (!repository_.disband_team(teamId, caller.now, error)) {
            return fail(409, error);
        }
        for (const TeamMemberRow& member : members) {
            notify_locked(member.steamId, "disbanded", team.name + " was disbanded",
                          "An admin disbanded " + team.name + ".", "{\"teamId\":\"" + id_text(teamId) + "\"}", caller.now);
        }
        message = team.name + " disbanded.";
    } else if (what == "kick") {
        TeamMemberRow member;
        bool memberFound = false;
        repository_.membership_of(steamId, member, memberFound);
        if (!memberFound || member.teamId != teamId) {
            return fail(400, "That player is not on this team.");
        }
        if (member.role == "owner") {
            return fail(409, "Transfer ownership first; the owner cannot be removed.");
        }
        std::string error;
        // 'admin' as the reason: no cooldown, it was not the player's choice.
        if (!repository_.remove_member(teamId, steamId, "admin", caller.now, 0, 0, error)) {
            return fail(409, error);
        }
        notify_locked(steamId, "kicked", "Removed from " + team.name, "An admin removed you from " + team.name + ".",
                      "{\"teamId\":\"" + id_text(teamId) + "\"}", caller.now);
        detail = std::to_string(steamId);
        message = member.shownName + " removed from " + team.name + ".";
    } else {
        return fail(400, "Unknown team action.");
    }
    repository_.audit_admin_action(caller.steamId, "team_" + what, steamId,
                                   "team=" + std::to_string(teamId) + " " + detail);
    log("admin " + std::to_string(caller.steamId) + " " + what + " on team " + std::to_string(teamId) + " " + detail);
    json::Value payload = json::Value::object();
    payload.set("teamId", id_text(teamId));
    broadcast_locked("team", payload);
    json::Value result = json::Value::object();
    result.set("message", message);
    return ok(std::move(result));
}

}  // namespace cs
