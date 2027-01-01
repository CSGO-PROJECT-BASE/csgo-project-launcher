// ---------------------------------------------------------------------------
// Tests for the shared matchmaking/party wire protocol.
//
// Each case states a rule the original GraphicalClient code had. Every
// assertion here was proved load-bearing by mutating the implementation and
// confirming the suite fails -- see docs/MIGRATION.md section 20.
//
// The three pure helpers were additionally checked against the code cut
// verbatim out of git HEAD:src/gui_app.cpp over 200,000 random inputs; that
// differential harness needed the pre-extraction source, so it is not part of
// this suite. The explicit cases below are what guard them from here on.
//
// Build: cmake -DBUILD_BRIDGE_TESTS=ON, then run MatchmakingProtocolTests.
// ---------------------------------------------------------------------------
#include "csgo_project/matchmaking_protocol.hpp"
#include <cstdio>
#include <string>

using namespace cs::mmproto;

static int failures = 0;
static void check(bool ok, const char* what)
{
    if (!ok) { std::printf("FAIL: %s\n", what); ++failures; }
}

static MatchmakingSnapshot read(const std::string& body, const MatchmakingSnapshot& previous = {})
{
    const Envelope envelope = parse_envelope(body, "Matchmaking request failed.");
    check(envelope.ok, "envelope ok");
    return matchmaking_from(envelope.values, previous);
}

int main()
{
    // -- the pure helpers -------------------------------------------------
    {
        const Fields values = parse_kv("a=1\r\nb=2\nnoequals\nc=\nd=has=equals\n");
        check(values.size() == 4, "lines without '=' are skipped, not errors");
        check(values.at("a") == "1", "trailing CR is stripped");
        check(values.at("c").empty(), "a key with an empty value is still a key");
        check(values.at("d") == "has=equals", "only the FIRST '=' separates");

        check(split("a|b|c", '|').size() == 3, "split");
        check(split("a||c", '|').size() == 3, "an interior empty part is kept");
        check(split("a|b|", '|').size() == 2, "a trailing empty part is dropped");
        check(split("", '|').empty(), "splitting nothing gives nothing");

        const auto pairs = split_pairs("1:Ana||3:|4|5:Bo:Cy");
        check(pairs.size() == 4, "empty entries are dropped from a pair list");
        check(pairs[1].first == "3" && pairs[1].second.empty(), "an empty name is kept");
        check(pairs[2].first == "4" && pairs[2].second.empty(), "a colon-less entry keeps the id");
        check(pairs[3].second == "Bo:Cy", "only the first colon separates a pair");
    }

    // -- request bodies ---------------------------------------------------
    {
        check(intent_body("7", "Ana", "") == "steamId=7\nname=Ana\n", "body with no extra");
        check(intent_body("7", "Ana", "targetId=9\n") == "steamId=7\nname=Ana\ntargetId=9\n",
              "extra is appended verbatim");
    }

    // -- envelope ---------------------------------------------------------
    {
        const Envelope bad = parse_envelope("ok=0\nerror=Queue is full\n", "fallback");
        check(!bad.ok && bad.error == "Queue is full", "the host's own refusal is kept");

        const Envelope silent = parse_envelope("ok=0\n", "Matchmaking request failed.");
        check(!silent.ok && silent.error == "Matchmaking request failed.", "silent refusal gets the default");

        const Envelope missing = parse_envelope("phase=searching\n", "fallback");
        check(!missing.ok, "a response with no ok= is a refusal, not a success");

        const Envelope truthy = parse_envelope("ok=true\n", "fallback");
        check(!truthy.ok, "only ok=1 is ok -- 'true' is not the wire format");
    }

    // -- searching --------------------------------------------------------
    {
        MatchmakingSnapshot previous;
        previous.queued = 7;
        previous.needed = 10;
        const MatchmakingSnapshot s = read("ok=1\nphase=searching\n", previous);
        check(s.searching(), "phase searching");
        check(s.queued == 7 && s.needed == 10, "omitted queued/needed carry forward");
        check(!s.lobby_live(), "searching is not a live lobby");

        const MatchmakingSnapshot moved =
            read("ok=1\nphase=searching\nqueued=9\nneeded=10\nconfirm=1\nconfirmEndsAt=1700000000\n", previous);
        check(moved.queued == 9, "sent queued wins over the carried one");
        check(moved.confirmPending && moved.confirmEndsAt == 1700000000LL, "anti-AFK confirm");

        const MatchmakingSnapshot junk =
            read("ok=1\nphase=searching\nqueued=nine\nconfirmEndsAt=soon\n", previous);
        check(junk.queued == 7, "unparseable queued falls back rather than throwing");
        check(junk.confirmEndsAt == 0, "unparseable deadline is 0, not a crash");
    }

    // -- ready check ------------------------------------------------------
    //
    // A full roster was matched and everybody is being asked to accept. The
    // rule that matters is what it is NOT: not a queue, and not a live lobby.
    // A ready check that read as either would either leave the queue counters
    // on screen or open the veto around a lineup nobody has confirmed.
    {
        MatchmakingSnapshot previous;
        previous.queued = 10;
        previous.needed = 10;
        previous.maps = {"Mirage", "Nuke", "Train"};

        const MatchmakingSnapshot s = read(
            "ok=1\nphase=ready_check\nlobbyId=mm-1\nmyTeam=1\n"
            "readyEndsAt=1700000020\nreadyAccepted=6\nreadyTotal=10\nreadyYou=1\n",
            previous);
        check(s.ready_check(), "phase ready_check");
        check(!s.searching() && !s.lobby_live(), "a ready check is neither a queue nor a lobby");
        check(s.lobbyId == "mm-1" && s.myTeam == 1, "lobby id and team travel with the prompt");
        check(s.readyEndsAt == 1700000020LL, "the deadline the ring counts down");
        check(s.readyAccepted == 6 && s.readyTotal == 10, "the tally");
        check(s.readyYou, "readyYou=1 is this player having accepted");
        check(s.ready_outstanding() == 4, "outstanding is total minus accepted");
        // The pool belongs to a lobby that has started, and this one has not.
        // Carrying it forward here is what would let a veto screen paint
        // itself before anybody had accepted anything.
        check(s.maps.empty(), "a ready check does NOT carry the previous map pool forward");

        const MatchmakingSnapshot fresh =
            read("ok=1\nphase=ready_check\nlobbyId=mm-2\nreadyTotal=10\n", previous);
        check(!fresh.readyYou && fresh.readyAccepted == 0, "an omitted tally is nobody, not a carry-forward");
        check(fresh.ready_outstanding() == 10, "nobody has answered yet");

        // A host that sent a tally the wrong way round must not make this read
        // as a lobby with players to spare.
        const MatchmakingSnapshot skewed =
            read("ok=1\nphase=ready_check\nreadyAccepted=10\nreadyTotal=4\n", previous);
        check(skewed.ready_outstanding() == 0, "outstanding never goes negative");
    }

    // -- idle -------------------------------------------------------------
    {
        MatchmakingSnapshot previous;
        previous.queued = 9;
        previous.serverIp = "10.0.0.1";
        previous.maps = {"Mirage", "Nuke"};
        const MatchmakingSnapshot s = read("ok=1\nphase=idle\n", previous);
        check(s.phase == "idle", "idle");
        // Idle is a full reset: nothing survives it, not even the map pool.
        check(s.queued == 0 && s.serverIp.empty() && s.maps.empty(), "idle carries nothing forward");
        check(!s.lobby_live() && !s.searching(), "idle is neither");
    }

    // -- the lobby that is no longer there ---------------------------------
    //
    // Both of these are "you have no lobby": the difference between a match
    // you played and a match that fell over is one flag, and the launcher
    // draws them differently on the strength of it.
    {
        const MatchmakingSnapshot done =
            read("ok=1\nphase=idle\nlobbyEndedAt=1700000500\nlobbyEndedReason=your match finished\n"
                 "lobbyEndedOk=1\n");
        check(done.lobbyEndedAt == 1700000500LL, "the end is timestamped");
        check(done.lobbyEndedReason == "your match finished", "and explained");
        check(done.lobbyEndedOk, "a played match is not a failure");

        const MatchmakingSnapshot cancelled =
            read("ok=1\nphase=searching\nqueued=3\nneeded=10\nlobbyEndedAt=1700000500\n"
                 "lobbyEndedReason=not everyone accepted the match in time\nlobbyEndedOk=0\n");
        check(!cancelled.lobbyEndedOk, "a cancelled match is");
        check(cancelled.searching(), "and the reason survives the searching branch");

        // Absent on an older host, and absent is the safe reading: unknown
        // ends are drawn as the apology, not as good news.
        const MatchmakingSnapshot old =
            read("ok=1\nphase=idle\nlobbyEndedAt=1700000500\nlobbyEndedReason=the match was called off\n");
        check(!old.lobbyEndedOk, "an old host's silence is not a completed match");
    }

    // -- how the veto ended -----------------------------------------------
    //
    // "complete" is the flag that unlocks CONNECT, and it is only honest when
    // an address came with it. The host is what guarantees that; this checks
    // the launcher relays BOTH halves rather than the address alone, because
    // a failed match with no reason attached is what produced "host is missing
    // server_ip" on a host whose config was correct.
    {
        const MatchmakingSnapshot done = read(
            "ok=1\nphase=complete\nlobbyId=L9\nserverIp=5.6.7.8:27015\n"
            "serverMessage=game server 5.6.7.8:27015 confirmed the map change to de_nuke.\n"
            "maps=Mirage|Nuke\nbanOrder=0\n");
        check(done.server_ready() && !done.server_failed(), "complete is ready");
        check(done.serverIp == "5.6.7.8:27015", "a ready match carries its address");
        check(done.serverMessage.find("confirmed the map change") != std::string::npos,
              "the host's account survives the wire");

        const MatchmakingSnapshot dead = read(
            "ok=1\nphase=failed\nlobbyId=L9\nserverIp=\n"
            "serverMessage=no game server in the pool was free.\nmaps=Mirage|Nuke\nbanOrder=0\n");
        check(!dead.server_ready() && dead.server_failed(), "failed is not ready");
        check(dead.serverIp.empty(), "a failed match has no address");
        check(dead.serverMessage == "no game server in the pool was free.",
              "the reason is relayed verbatim, not replaced with 'timed out'");

        // An older host sends no serverMessage at all. That must read as "no
        // reason given", not as a parse failure or a stale one.
        const MatchmakingSnapshot quiet =
            read("ok=1\nphase=failed\nlobbyId=L9\nmaps=Mirage|Nuke\nbanOrder=0\n");
        check(quiet.server_failed() && quiet.serverMessage.empty(), "an old host says nothing");
    }

    // -- veto -------------------------------------------------------------
    {
        const std::string body =
            "ok=1\nphase=veto\nlobbyId=L42\nmyTeam=1\nturnTeam=0\nserverIp=1.2.3.4:27015\n"
            "turnEndsAt=1700000030\nmaps=Mirage|Dust 2|Ancient|Nuke\nbanOrder=1,3\n"
            "team0Name=Alpha\nteam0Captain=76561198000000002\n"
            "team0Players=76561198000000002:Ana|76561198000000003:Bo\n"
            "team1Name=Bravo\nteam1Captain=76561198000000004\n"
            "team1Players=76561198000000004:Cy|nocolon|76561198000000005:Dee\n";
        const MatchmakingSnapshot s = read(body);
        check(s.lobby_live(), "veto is a live lobby");
        check(s.lobbyId == "L42" && s.serverIp == "1.2.3.4:27015", "lobby identity");
        check(s.serverMessage.empty(), "no server verdict while the veto is still running");
        check(s.myTeam == 1 && s.turnTeamAbs == 0, "teams");
        check(s.turnEndsAt == 1700000030LL, "server-owned turn deadline");
        check(s.maps.size() == 4 && s.maps[1] == "Dust 2", "map pool, spaces intact");
        check(s.banOrder.size() == 2 && s.banOrder[0] == 1 && s.banOrder[1] == 3, "ban order");
        check(s.teamNames[0] == "Alpha" && s.teamCaptains[1] == "76561198000000004", "team meta");
        check(s.teamPlayers[0].size() == 2 && s.teamPlayers[0][1].second == "Bo", "team roster");
        // A team entry with no ':' is DROPPED (the original's rule) rather than
        // kept as a nameless player in a lineup.
        check(s.teamPlayers[1].size() == 2 && s.teamPlayers[1][1].first == "76561198000000005",
              "colon-less team entry is dropped");

        // A team index outside 0..1 is clamped, not used to index an array.
        const MatchmakingSnapshot wild = read("ok=1\nphase=veto\nmyTeam=7\nturnTeam=-3\n");
        check(wild.myTeam == 1 && wild.turnTeamAbs == 0, "team indices are clamped");
    }

    // -- ban indices are filtered against THIS snapshot's maps -------------
    {
        const MatchmakingSnapshot s =
            read("ok=1\nphase=veto\nmaps=Mirage|Nuke\nbanOrder=0,5,-1,x,1\n");
        check(s.banOrder.size() == 2 && s.banOrder[0] == 0 && s.banOrder[1] == 1,
              "out-of-range and unparseable ban indices are dropped");

        // No map list on the wire keeps the previous pool, so the indices
        // against it stay meaningful.
        MatchmakingSnapshot previous;
        previous.maps = {"Mirage", "Dust 2", "Ancient"};
        const MatchmakingSnapshot kept = read("ok=1\nphase=changing_map\nbanOrder=2\n", previous);
        check(kept.maps.size() == 3, "an absent map pool carries forward");
        check(kept.banOrder.size() == 1 && kept.banOrder[0] == 2, "ban index survives with it");
    }

    // -- the veto, derived -------------------------------------------------
    {
        // Four maps, so three bans. myTeam=1 means slot parity is inverted:
        // slot 0 is absolute team 0, which is the ENEMY from here.
        const std::string base =
            "ok=1\nphase=veto\nmyTeam=1\nturnTeam=0\nmaps=Mirage|Dust 2|Ancient|Nuke\n"
            "team0Captain=111\nteam1Captain=222\n";
        const MatchmakingSnapshot s = read(base + "banOrder=1\n");
        check(s.ban_slots() == 3, "four maps means three bans");
        check(!s.bans_complete(), "one of three bans is not complete");
        check(s.ban_active(), "veto means banning is open");
        check(s.active_team() == 1, "turnTeam 0 while myTeam is 1 is the ENEMY's turn");
        check(s.slot_team(0) == 1 && s.slot_team(1) == 0, "slot parity is read through myTeam");
        check(s.map_banned(1) && !s.map_banned(0), "banned lookup");
        check(s.decider_index() == -1, "three maps left is not a decider");
        // Only the captain of MY team, and only against my team's slot.
        check(s.is_my_captain("222") && !s.is_my_captain("111"), "captain is read from my team");
        // The guard that matters: when the host sends NO captain for a team,
        // an empty identity would otherwise compare equal to it and every
        // client with no identity would believe it captains the side.
        const MatchmakingSnapshot headless =
            read("ok=1\nphase=veto\nmyTeam=0\nmaps=A|B\n");
        check(headless.teamCaptains[0].empty(), "no captain was sent");
        check(!headless.is_my_captain(""), "an empty identity captains nothing");

        const MatchmakingSnapshot done = read(base + "banOrder=1,3,0\n");
        check(done.bans_complete(), "three of three");
        check(done.decider_index() == 2, "the surviving map is the decider");
        check(!done.server_ready() && !done.server_failed(), "veto is neither ready nor failed");

        const MatchmakingSnapshot ready =
            read("ok=1\nphase=complete\nmaps=Mirage|Nuke\nbanOrder=0\n");
        check(ready.server_ready() && !ready.ban_active(), "complete unlocks connect, closes banning");

        const MatchmakingSnapshot failed =
            read("ok=1\nphase=failed\nmaps=Mirage|Nuke\nbanOrder=0\n");
        check(failed.server_failed() && !failed.server_ready(),
              "failed is NOT 'not ready yet' -- connect never unlocks");
        check(failed.lobby_live(), "a failed lobby is still a lobby, so the page can say so");

        // Turn parity when the teams are the other way round.
        const MatchmakingSnapshot mine =
            read("ok=1\nphase=veto\nmyTeam=0\nturnTeam=0\nmaps=A|B\n");
        check(mine.active_team() == 0 && mine.slot_team(0) == 0, "my turn, my slot");
    }

    // -- party ------------------------------------------------------------
    {
        const Envelope e = parse_envelope(
            "ok=1\npartyId=P7\nleaderId=76561198000000002\nsearching=1\n"
            "members=76561198000000002:Ana|76561198000000003:Bo|76561198000000009\n"
            "invites=76561198000000004:Cy\n", "Party request failed.");
        check(e.ok, "party envelope");
        const PartySnapshot p = party_from(e.values);
        check(p.partyId == "P7" && p.leaderId == "76561198000000002" && p.searching, "party meta");
        check(p.members.size() == 3, "a member with no name is KEPT (unlike a team slot)");
        check(p.members[2].first == "76561198000000009" && p.members[2].second.empty(), "nameless member");
        check(p.invites.size() == 1 && p.invites[0].second == "Cy", "invites");
        check(p.in_party(), "id plus members is a party");

        // searching=0 must read as false. The host sends the flag either way,
        // so "present" is not the same as "true".
        const PartySnapshot idle = party_from(parse_envelope(
            "ok=1\npartyId=P7\nsearching=0\nmembers=1:Ana\n", "x").values);
        check(!idle.searching, "searching=0 is not searching");

        const PartySnapshot torn = party_from(parse_envelope("ok=1\npartyId=P7\n", "x").values);
        check(!torn.in_party(), "an id with an empty roster is NOT a party");

        const PartySnapshot none = party_from(parse_envelope("ok=1\n", "x").values);
        check(!none.in_party() && !none.searching, "no party at all");
    }

    // -- the Major's best of 3 veto (10 Nov 2026) ----------------------------
    {
        const std::string head = "ok=1\nphase=veto\nmyTeam=0\nturnTeam=1\n"
                                 "maps=Mirage|Inferno|Nuke|Overpass|Ancient|Dust 2|Vertigo\n";
        // Vertigo banned, Ancient banned, Nuke picked (step 3).
        const MatchmakingSnapshot mid = read(head + "banOrder=6,4,2\nvetoPlan=bbppbb\nmajor=1\n");
        check(mid.major, "major=1 is read");
        check(mid.ban_slots() == 6, "a best of 3 has as many steps as its plan");
        check(!mid.bans_complete(), "three of six steps is not done");
        check(mid.map_banned(6) && mid.map_banned(4), "the two bans are bans");
        check(!mid.map_banned(2), "a picked map is not banned");
        check(mid.slot_is_pick(2) && !mid.slot_is_pick(0), "step 3 is a pick, step 1 a ban");
        check(mid.series_number(2) == 1, "the first pick is map 1 even before the host lists the series");
        check(mid.decider_index() == -1, "no map to connect to while the veto runs");

        const MatchmakingSnapshot done =
            read(head + "phase=changing_map\nbanOrder=6,4,2,1,3,5\nvetoPlan=bbppbb\nseriesOrder=2,1,0\n");
        check(done.bans_complete(), "six of six steps is done");
        check(done.decider_index() == 2, "the first map played is the first pick, not the map left over");
        check(done.series_number(1) == 2 && done.series_number(0) == 3, "map 2 is the second pick, map 3 the one left");
        check(done.series_number(5) == 0, "a banned map is not in the series");

        const MatchmakingSnapshot plain = read(head + "banOrder=0,1,2\n");
        check(plain.vetoPlan.empty() && plain.ban_slots() == 6, "no plan: the usual ban-only veto");
        check(plain.map_banned(2), "without a plan every step is a ban");
    }

    std::printf(failures ? "FAILURES: %d\n" : "ALL OK\n", failures);
    return failures != 0;
}
