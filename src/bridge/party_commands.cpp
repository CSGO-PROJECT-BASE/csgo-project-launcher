// ---------------------------------------------------------------------------
// Parties and looking for group: "party/...", "lfg/...", "maps/pool".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

namespace cs {
namespace bridge {

// Registers the commands for the party.
void register_party_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    MatchmakingSession& matchmaking = context.matchmaking;
    SessionOps& session = context.session;
    const HostIdentity& identity = context.identity;

    // -- party --------------------------------------------------------------
    //
    // The coordinator owns the party exactly as it owns the queue: these POST
    // an intent and adopt the party snapshot that comes back. Thread::Background
    // throughout, same as the matchmaking intents.

    const auto party_json = [](const MatchmakingSession& session) {
        const mmproto::PartySnapshot party = session.party();
        const std::string identity = session.identity();

        json::Value result = json::Value::object();
        result.set("known", session.known());
        result.set("inParty", party.in_party());
        result.set("partyId", party.partyId);
        result.set("searching", party.searching);
        // Whether YOU lead it. The host re-checks on every intent; this is what
        // decides whether the page offers Kick at all.
        const bool isLeader = !identity.empty() && party.leaderId == identity;
        result.set("isLeader", isLeader);
        // Who may invite (29 Dec 2026): everybody, unless the host is an older one.
        const bool canInvite = !party.in_party() || isLeader || party.membersMayInvite;
        result.set("canInvite", canInvite);

        json::Value members = json::Value::array();
        for (std::size_t i = 0; i < party.members.size(); ++i) {
            const auto& member = party.members[i];
            json::Value row = json::Value::object();
            row.set("steamId", member.first);
            // Their usual role (2 Nov 2026); "" when not known.
            row.set("role", i < party.memberRoles.size() ? party.memberRoles[i] : std::string());
            row.set("persona", member.second);
            row.set("leader", !member.first.empty() && member.first == party.leaderId);
            row.set("you", !identity.empty() && member.first == identity);
            members.push_back(std::move(row));
        }
        result.set("members", std::move(members));

        // Invites addressed TO this player. The pair is (partyId, inviter),
        // which is why accepting takes a party id and not a Steam id.
        json::Value invites = json::Value::array();
        for (const auto& invite : party.invites) {
            json::Value row = json::Value::object();
            row.set("partyId", invite.first);
            row.set("from", invite.second);
            invites.push_back(std::move(row));
        }
        result.set("invites", std::move(invites));

        // Invites this party has SENT that are still waiting for an answer.
        // Shown to everybody who can send them.
        json::Value sent = json::Value::array();
        if (canInvite) {
            for (const auto& pending : party.sent) {
                json::Value row = json::Value::object();
                row.set("steamId", pending.first);
                row.set("persona", pending.second);
                sent.push_back(std::move(row));
            }
        }
        result.set("sent", std::move(sent));
        return result;
    };

    dispatcher.register_command("party/state", Thread::Background,
        [&matchmaking, party_json](const json::Value&, Responder responder) {
            std::string error;
            if (!matchmaking.refresh_party(error)) {
                responder.fail(error);
                return;
            }
            responder.ok(party_json(matchmaking));
        });

    // create / leave take nothing; the host knows who is asking.
    struct PartyIntent {
        const char* command;
        const char* action;
    };
    static const PartyIntent kPartyIntents[] = {
        {"party/create", "party_create"},
        {"party/leave", "party_leave"},
    };
    for (const PartyIntent& intent : kPartyIntents) {
        dispatcher.register_command(intent.command, Thread::Background,
            [&host, &matchmaking, intent, party_json](const json::Value&, Responder responder) {
                // A party is queued by its leader, so the username rule that
                // guards mm/search has to guard the way INTO a party too --
                // otherwise a member with no username reaches a game server
                // through somebody else's press. Leaving is never blocked.
                if (std::string(intent.action) == "party_create") {
                    if (const char* refusal = username_refusal(host)) {
                        responder.fail(refusal);
                        return;
                    }
                }
                std::string error;
                if (!matchmaking.post(intent.action, std::string(), error)) {
                    responder.fail(error);
                    return;
                }
                responder.ok(party_json(matchmaking));
            });
    }

    dispatcher.register_command("party/invite", Thread::Background,
        [&host, &matchmaking, party_json](const json::Value& params, Responder responder) {
            const unsigned long long target = parse_steam_id(trim_copy(params["steamId"].as_string()));
            if (target == 0) {
                responder.fail("That player could not be identified.");
                return;
            }

            // The display name is looked up from the roster rather than taken
            // from the page. It is only an aid -- the host sanitises it and
            // re-checks everything that matters -- but a name that reaches
            // other players should not be one the page chose.
            std::string persona;
            std::vector<FriendLinkRow> links;
            std::string ignored;
            if (host.inventory().list_friends(links, ignored)) {
                for (const FriendLinkRow& link : links) {
                    if (link.steamId == target) {
                        persona = link.persona;
                        break;
                    }
                }
            }
            // Anyone can be invited now, not only friends. For somebody who
            // is not on the friends list, the name comes from the same player
            // search the Invite window uses -- looked up by Steam id, so it
            // is still the backend's name for them and never the page's.
            if (persona.empty()) {
                std::vector<std::pair<unsigned long long, std::string>> found;
                if (host.inventory().search_players(std::to_string(target), found, ignored)) {
                    for (const auto& player : found) {
                        if (player.first == target) {
                            persona = player.second;
                            break;
                        }
                    }
                }
            }

            std::string error;
            if (!matchmaking.post("party_invite",
                                  "targetId=" + std::to_string(target) +
                                      "\ntargetName=" + sanitize_field_value(persona) + "\n",
                                  error)) {
                responder.fail(error);
                return;
            }
            responder.ok(party_json(matchmaking));
        });

    // ---- looking for group ---------------------------------------------
    //
    // "I want teammates now". The list lives on the matchmaking host; these
    // three post to it, take this player off it, and read it. Every reply is
    // the same shape: whether this player is listed, who else is, and the
    // maps they may say they like.
    const auto lfg_json = [](const mmproto::Fields& values) {
        const auto field = [&values](const std::string& key) {
            const auto found = values.find(key);
            return found == values.end() ? std::string() : found->second;
        };
        const auto list_of = [](const std::string& text) {
            json::Value list = json::Value::array();
            for (const std::string& item : mmproto::split(text, ',')) {
                if (!item.empty()) {
                    list.push_back(item);
                }
            }
            return list;
        };
        json::Value result = json::Value::object();
        result.set("mine", field("lfgMine") == "1");
        result.set("mineMode", field("lfgMineMode"));
        result.set("mineMaps", list_of(field("lfgMineMaps")));
        result.set("maps", list_of(field("lfgMaps")));
        result.set("wingmanMaps", list_of(field("lfgWingmanMaps")));
        json::Value entries = json::Value::array();
        const int count = std::atoi(field("lfgCount").c_str());
        for (int i = 0; i < count && i < 50; ++i) {
            const std::vector<std::string> parts = mmproto::split(field("lfg" + std::to_string(i)), '\t');
            if (parts.size() < 7 || parts[0].empty()) {
                continue;
            }
            json::Value entry = json::Value::object();
            entry.set("steamId", parts[0]);
            entry.set("name", parts[1]);
            entry.set("tier", parts[2]);
            entry.set("maps", list_of(parts[3]));
            entry.set("mode", parts[4]);
            entry.set("postedAt", static_cast<long long>(std::atoll(parts[5].c_str())));
            entry.set("partySize", std::atoi(parts[6].c_str()));
            // 2 Nov 2026: posted from the game's own Looking to Play button
            // (an older host sends only the first seven fields).
            entry.set("inGame", parts.size() > 9 && parts[9] == "1");
            entries.push_back(entry);
        }
        result.set("entries", entries);
        return result;
    };

    dispatcher.register_command("lfg/list", Thread::Background,
        [&matchmaking, lfg_json](const json::Value&, Responder responder) {
            mmproto::Fields values;
            std::string error;
            if (!matchmaking.raw_post("lfg_list", std::string(), values, error)) {
                responder.fail(error.empty() ? "The matchmaking host did not answer." : error);
                return;
            }
            responder.ok(lfg_json(values));
        });

    dispatcher.register_command("maps/pool", Thread::Background,
        [&matchmaking](const json::Value&, Responder responder) {
            mmproto::Fields values;
            std::string error;
            if (!matchmaking.raw_post("lfg_list", std::string(), values, error)) {
                responder.fail(error.empty() ? "The matchmaking host did not answer." : error);
                return;
            }
            const auto pool_of = [&values](const char* key) {
                json::Value list = json::Value::array();
                const auto found = values.find(key);
                if (found == values.end()) {
                    return list;
                }
                for (const std::string& name : mmproto::split(found->second, ',')) {
                    if (name.empty()) {
                        continue;
                    }
                    json::Value entry = json::Value::object();
                    entry.set("label", pretty_map_name(name));
                    entry.set("art", map_art_file(name));
                    list.push_back(std::move(entry));
                }
                return list;
            };
            json::Value result = json::Value::object();
            result.set("competitive", pool_of("lfgMaps"));
            result.set("wingman", pool_of("lfgWingmanMaps"));
            responder.ok(std::move(result));
        });

    dispatcher.register_command("lfg/post", Thread::Background,
        [&matchmaking, lfg_json](const json::Value& params, Responder responder) {
            std::string maps;
            const json::Value& chosen = params["maps"];
            if (chosen.is_array()) {
                for (std::size_t i = 0; i < chosen.size() && i < 3; ++i) {
                    maps += (maps.empty() ? "" : ",") + sanitize_field_value(chosen[i].as_string());
                }
            }
            const std::string mode = params["mode"].as_string() == "wingman" ? "wingman" : "competitive";
            mmproto::Fields values;
            std::string error;
            if (!matchmaking.raw_post("lfg_post", "mode=" + mode + "\nmaps=" + maps + "\n", values, error)) {
                responder.fail(error.empty() ? "The matchmaking host did not answer." : error);
                return;
            }
            responder.ok(lfg_json(values));
        });

    dispatcher.register_command("lfg/remove", Thread::Background,
        [&matchmaking, lfg_json](const json::Value&, Responder responder) {
            mmproto::Fields values;
            std::string error;
            if (!matchmaking.raw_post("lfg_remove", std::string(), values, error)) {
                responder.fail(error.empty() ? "The matchmaking host did not answer." : error);
                return;
            }
            responder.ok(lfg_json(values));
        });

    dispatcher.register_command("party/kick", Thread::Background,
        [&matchmaking, party_json](const json::Value& params, Responder responder) {
            const unsigned long long target = parse_steam_id(trim_copy(params["steamId"].as_string()));
            if (target == 0) {
                responder.fail("That player could not be identified.");
                return;
            }
            std::string error;
            if (!matchmaking.post("party_kick", "targetId=" + std::to_string(target) + "\n", error)) {
                responder.fail(error);
                return;
            }
            responder.ok(party_json(matchmaking));
        });

    // accept / decline are addressed by PARTY id, which is what the invite
    // carries -- two people can invite you, and the id is what tells them apart.
    struct PartyReply {
        const char* command;
        const char* action;
    };
    static const PartyReply kPartyReplies[] = {
        {"party/accept", "party_accept"},
        {"party/decline", "party_decline"},
    };
    for (const PartyReply& reply : kPartyReplies) {
        dispatcher.register_command(reply.command, Thread::Background,
            [&host, &matchmaking, reply, party_json](const json::Value& params, Responder responder) {
                // Same rule as party/create: no username, no joining a party
                // that somebody else will queue. Declining is always allowed.
                if (std::string(reply.action) == "party_accept") {
                    if (const char* refusal = username_refusal(host)) {
                        responder.fail(refusal);
                        return;
                    }
                }
                const std::string partyId = trim_copy(params["partyId"].as_string());
                // A party id is opaque, so it is length-capped and checked for
                // the newline that would let it forge extra fields in the
                // key=value body below. Nothing else about it is this side's
                // business.
                if (partyId.empty() || partyId.size() > 128 ||
                    partyId.find_first_of("\r\n") != std::string::npos) {
                    responder.fail("That invite is no longer valid.");
                    return;
                }
                std::string error;
                if (!matchmaking.post(reply.action, "partyId=" + partyId + "\n", error)) {
                    responder.fail(error);
                    return;
                }
                responder.ok(party_json(matchmaking));
            });
    }
}

}  // namespace bridge
}  // namespace cs
