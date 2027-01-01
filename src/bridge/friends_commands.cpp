// ---------------------------------------------------------------------------
// Friends, the player search, and avatars and name colours for players on screen: "friends/...", "players/...".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

namespace cs {
namespace bridge {

// Registers every command the pages can call about friends.
void register_friends_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    const auto friendsCache = context.friendsCache;
    const auto profileCache = context.profileCache;

    // -- friends ------------------------------------------------------------
    //
    // Every command below is Thread::Background without exception: each one is
    // a blocking call into the inventory backend (MariaDB in host mode, HTTP in
    // remote mode). The GDI client already runs list_friends on a spawned
    // thread for exactly this reason, so the manager is built for it.
    //
    // None of these commands take a price, a relationship state, or a persona
    // from the page. They take a Steam id and a verb; the backend decides what
    // that means and re-authorises it. A web view is a document that can be
    // edited at runtime, and it is treated as one.

    dispatcher.register_command("friends/list", Thread::Background,
        [&host, friendsCache](const json::Value&, Responder responder) {
            json::Value result = json::Value::object();
            const InventoryManager::Status& status = host.inventory().status();
            // The GDI page has social_backend_active() for this. The web host
            // does not run the classic sign-in, so the equivalent test is the
            // one that actually matters: a Steam identity, and a backend ready
            // to answer for it.
            if (!host.inventory().ready() || status.steamId64 == 0) {
                result.set("available", false);
                result.set("friends", json::Value::array());
                result.set("requests", json::Value::array());
                responder.ok(std::move(result));
                return;
            }

            const std::string cacheKey = std::to_string(status.steamId64);
            if (friendsCache->serve(responder, cacheKey)) {
                return;
            }
            std::lock_guard<std::mutex> fetchLock(friendsCache->fetch_mutex());
            if (friendsCache->serve(responder, cacheKey)) {
                return;
            }

            std::vector<FriendLinkRow> links;
            std::string error;
            if (!host.inventory().list_friends(links, error)) {
                responder.fail(error.empty() ? "The friends list is unavailable right now." : error);
                return;
            }

            json::Value friends = json::Value::array();
            json::Value requests = json::Value::array();
            for (const FriendLinkRow& link : links) {
                json::Value row = json::Value::object();
                // Same reason as the account's own id: a 64-bit Steam id does
                // not survive a JS number, so it crosses as a string.
                row.set("steamId", std::to_string(link.steamId));
                row.set("persona", link.persona);
                row.set("addedAt", static_cast<long long>(link.addedAt));
                if (link.state == 1) {
                    // Presence, decided the same way the GDI row decides it:
                    // the status the last snapshot carried, then plain
                    // last-seen aging for hosts predating the presence
                    // protocol. The live heartbeat map the GDI client keeps is
                    // its own cache, not a different rule.
                    const FriendPresence presence = link.presence >= 0
                        ? presence_from_wire(link.presence)
                        : presence_from_last_seen(link.lastSeenAt);
                    row.set("presence", presence_label(presence));
                    row.set("online", presence != FriendPresence::Offline);
                    friends.push_back(std::move(row));
                } else if (link.state == 2 || link.state == 3) {
                    row.set("incoming", link.state == 2);
                    requests.push_back(std::move(row));
                }
                // Any other state is a relationship this client does not model.
                // Dropping it is deliberate: inventing a row for a state the
                // backend added later would be worse than showing nothing.
            }

            result.set("available", true);
            result.set("steamId", std::to_string(status.steamId64));
            result.set("friends", std::move(friends));
            result.set("requests", std::move(requests));
            friendsCache->store(cacheKey, result);
            responder.ok(std::move(result));
        });

    dispatcher.register_command("friends/search", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            const std::string query = trim_copy(params["query"].as_string());
            if (query.empty()) {
                responder.fail("Enter a username to search.");
                return;
            }

            std::vector<std::pair<unsigned long long, std::string>> players;
            std::string error;
            if (!host.inventory().search_players(query, players, error)) {
                responder.fail(error.empty() ? "Search failed." : error);
                return;
            }

            json::Value matches = json::Value::array();
            for (const auto& player : players) {
                json::Value row = json::Value::object();
                row.set("steamId", std::to_string(player.first));
                row.set("persona", player.second);
                matches.push_back(std::move(row));
            }
            json::Value result = json::Value::object();
            result.set("players", std::move(matches));
            responder.ok(std::move(result));
        });

    // add / accept / remove all take the same single parameter and all end the
    // same way, so they share one body rather than three near-copies that could
    // drift.
    struct FriendAction {
        const char* command;
        bool (InventoryManager::*call)(unsigned long long, std::string&);
        const char* success;
    };
    static const FriendAction kFriendActions[] = {
        {"friends/add", &InventoryManager::send_friend_request_to, "Friend request sent."},
        {"friends/accept", &InventoryManager::accept_friend_request_from, "Friend request accepted."},
        // One backend call covers declining an incoming request, cancelling an
        // outgoing one and removing an accepted friend -- the link is deleted
        // in both directions either way. The GDI client routes all three ids
        // into remove_friend_link_with for the same reason; only the wording
        // differs, and the page owns the wording because only the page knows
        // which row was pressed.
        {"friends/remove", &InventoryManager::remove_friend_link_with, "Done."},
    };

    for (const FriendAction& action : kFriendActions) {
        dispatcher.register_command(action.command, Thread::Background,
            [&host, action, friendsCache, profileCache](const json::Value& params, Responder responder) {
                const std::string raw = trim_copy(params["steamId"].as_string());
                const unsigned long long target = parse_steam_id(raw);
                if (target == 0) {
                    responder.fail("That player could not be identified.");
                    return;
                }
                std::string error;
                if (!(host.inventory().*action.call)(target, error)) {
                    // The backend's own refusal, unedited. It is the only side
                    // that knows why -- already friends, request already open,
                    // blocked, or simply unreachable.
                    responder.fail(error.empty() ? "The community host refused that." : error);
                    return;
                }
                // The roster just changed by this player's own hand; the page
                // re-reads immediately, and it must not be handed the cached
                // pre-action list. Profiles carry friendship state too.
                friendsCache->invalidate();
                profileCache->invalidate();
                json::Value result = json::Value::object();
                result.set("message", action.success);
                responder.ok(std::move(result));
            });
    }

    // Avatar URLs for players on screen.
    //
    // The URL only: WebView2 fetches and caches the image, and index.html
    // allow-lists the Steam avatar CDNs. The classic client downloads the
    // bitmap because it draws the pixels itself; asking the launcher to do that
    // here would mean a second image cache that the browser already has.
    //
    // Resolved once per id and remembered, including the NEGATIVE answer: a
    // player with no public avatar must not be re-asked every time their name
    // scrolls past. The cache lives for the run, which is the same lifetime the
    // classic client's bitmap cache has.
    dispatcher.register_command("players/avatars", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            static std::mutex cacheMutex;
            static std::unordered_map<std::string, std::string> cache;

            std::vector<unsigned long long> missing;
            json::Value known = json::Value::object();
            {
                std::lock_guard<std::mutex> lock(cacheMutex);
                for (const json::Value& entry : params["steamIds"].items()) {
                    const std::string id = trim_copy(entry.as_string());
                    if (parse_steam_id(id) == 0) {
                        continue;
                    }
                    const auto found = cache.find(id);
                    if (found != cache.end()) {
                        if (!found->second.empty()) {
                            known.set(id, found->second);
                        }
                        continue;
                    }
                    missing.push_back(parse_steam_id(id));
                    // Claim it now so two overlapping requests for the same
                    // screenful do not both go to Steam for it.
                    cache.emplace(id, std::string());
                }
            }

            if (missing.empty()) {
                json::Value result = json::Value::object();
                result.set("avatars", std::move(known));
                responder.ok(std::move(result));
                return;
            }
            // Steam caps a summaries batch at 100.
            // 7 Oct 2026: every id above was marked "asked, no picture" before
            // anything was fetched, so that two requests do not fetch the same
            // one. Two cases left that mark in place for ids that were never
            // really asked about, and those players then had no avatar until
            // the launcher was restarted: ids beyond the first 100, and every
            // id when Steam did not answer at all. Both are now forgotten
            // again so the next request tries them.
            const auto forget = [](const std::vector<unsigned long long>& ids, std::size_t from) {
                std::lock_guard<std::mutex> lock(cacheMutex);
                for (std::size_t index = from; index < ids.size(); ++index) {
                    const auto found = cache.find(std::to_string(ids[index]));
                    if (found != cache.end() && found->second.empty()) {
                        cache.erase(found);
                    }
                }
            };
            if (missing.size() > 100) {
                forget(missing, 100);
                missing.resize(100);
            }

            std::unordered_map<std::string, std::string> resolved;
            const std::string apiKey = host.settings().steamWebApiKey;
            if (!apiKey.empty()) {
                const HttpResponse response =
                    http_get_url(player_summaries_url(apiKey, missing), 5000);
                if (response.success && !response.body.empty()) {
                    resolved = avatar_urls_from_summaries(response.body);
                } else {
                    forget(missing, 0);  // Steam did not answer: try again next time
                }
            } else {
                // No key: one public profile document per id. Slower, and the
                // reason the cache above matters.
                //
                // SPEED (28 Sep 2026): up to four fetched at once instead of
                // one after the other. Each is a third of a second or more,
                // so a scoreboard of ten players waited three seconds and
                // more for its pictures. Same requests, same answers, same
                // result -- only side by side, and still gentle on Steam.
                std::vector<std::string> urls(missing.size());
                std::atomic<std::size_t> next{0};
                std::exception_ptr failure;
                std::mutex failureMutex;
                const auto fetch = [&]() {
                    for (std::size_t index = next.fetch_add(1); index < missing.size();
                         index = next.fetch_add(1)) {
                        try {
                            const HttpResponse response = http_get_url(profile_xml_url(missing[index]), 5000);
                            if (response.success && !response.body.empty()) {
                                urls[index] = avatar_url_from_profile_xml(response.body);
                            }
                        } catch (...) {
                            // Rethrown below, so a failure still fails the
                            // command exactly as it did one at a time.
                            std::lock_guard<std::mutex> lock(failureMutex);
                            if (!failure) {
                                failure = std::current_exception();
                            }
                        }
                    }
                };
                std::vector<std::thread> helpers;
                const std::size_t helperCount = std::min<std::size_t>(missing.size(), 4) - 1;
                try {
                    for (std::size_t index = 0; index < helperCount; ++index) {
                        helpers.emplace_back(fetch);
                    }
                } catch (...) {
                    // Fewer helpers than asked for; this thread does the rest.
                }
                fetch();
                for (std::thread& helper : helpers) {
                    helper.join();
                }
                if (failure) {
                    std::rethrow_exception(failure);
                }
                for (std::size_t index = 0; index < missing.size(); ++index) {
                    if (!urls[index].empty()) {
                        resolved.emplace(std::to_string(missing[index]), urls[index]);
                    }
                }
            }

            {
                std::lock_guard<std::mutex> lock(cacheMutex);
                for (const auto& entry : resolved) {
                    cache[entry.first] = entry.second;
                    known.set(entry.first, entry.second);
                }
            }
            json::Value result = json::Value::object();
            result.set("avatars", std::move(known));
            responder.ok(std::move(result));
        });
}

}  // namespace bridge
}  // namespace cs
